#include "dialogs.h"
#include "jobs.h"
#include "navigator.h"
#include "window.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QFile>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QStatusBar>
#include <QtConcurrent/QtConcurrentRun>
#include <QTimer>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
// clang-format off
#include <QWinEventNotifier>
#include <qt_windows.h>
#include <shellapi.h>
// clang-format on
#endif
#include <QProcess>
#include <QUuid>

namespace az
{
namespace
{

// Document editors often replace files by rename. A timestamp or size alone
// cannot identify the revision that the user reviewed.
QByteArray fingerprint (
    const QString&                path,
    const std::function<bool ()>& cancelled,
    const QString&                copy     = {},
    bool                          document = true
)
{
    const QFileInfo before ( path );
    if ( !before.isFile () || detail::linked ( before ) )
        throw Error{ "文件已被移走或替换。", path };
    if ( document )
    {
        std::error_code ec;
        if ( detail::linked ( QFileInfo ( before.absolutePath () ) )
             || std::filesystem::hard_link_count ( before.filesystemFilePath (), ec ) != 1 || ec )
            throw Error{ "临时副本已被替换为链接或无法检查其来源。", path };
    }
    const auto size = before.size ();
    const auto time = before.lastModified ();
    QFile      in ( path ), out ( copy );
    if ( !in.open ( QIODevice::ReadOnly ) )
        throw Error{ "暂时无法读取文件，请先保存并关闭外部编辑器。", path };
    if ( !copy.isEmpty () && !out.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) )
        throw Error{ "无法创建编辑快照。", out.errorString () };
    QCryptographicHash hash ( QCryptographicHash::Sha256 );
    QByteArray         bytes ( 1024 * 1024, Qt::Uninitialized );
    while ( !in.atEnd () )
    {
        if ( cancelled && cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto n = in.read ( bytes.data (), bytes.size () );
        if ( n <= 0 )
            throw Error{ "无法读取文件。", in.errorString () };
        hash.addData ( QByteArrayView ( bytes.constData (), n ) );
        if ( out.isOpen () && out.write ( bytes.constData (), n ) != n )
            throw Error{ "无法保存编辑快照。", out.errorString () };
    }
    if ( out.isOpen () && !out.flush () )
        throw Error{ "无法保存编辑快照。", out.errorString () };
    const QFileInfo after ( path );
    if ( in.pos () != size || after.size () != size || after.lastModified () != time || detail::linked ( after )
         || !after.isFile () )
        throw Error{ "文件仍在写入。请在保存完成后重试。", path };
    return hash.result ();
}

class DocumentDialog final : public QDialog
{
    Options&                          prefs;
    QString&                          secret;
    const Archive&                    source;
    const Entry                       item;
    const QString                     file;
    const QByteArray                  original, archiveHash;
    QByteArray                        previous, current;
    QFileSystemWatcher                watch;
    QFutureWatcher<QByteArray>        probe;
    std::shared_ptr<std::atomic_bool> stopping = std::make_shared<std::atomic_bool> ( false );
    QTimer                            delay;
    int                               revision = 0, checking = -1;
    bool                              busy = false, conflict = false;
    bool                              childExited = false;
    bool                              autoClose   = false;
#ifdef Q_OS_WIN
    std::shared_ptr<void> childProcess;
#endif
    QPushButton *        update, *save, *cancel;
    QLabel *             status, *note;
    static constexpr int settleMs = 380;

#ifdef Q_OS_WIN
    bool launchTracked ( const QString& viewer )
    {
        if ( !QFileInfo::exists ( file ) )
            return false;
        const auto        path     = QDir::toNativeSeparators ( file );
        const auto        program  = QDir::toNativeSeparators ( viewer.isEmpty () ? file : viewer );
        const auto        argument = '"' + path + '"';
        SHELLEXECUTEINFOW request{};
        request.cbSize       = sizeof ( request );
        request.fMask        = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        request.hwnd         = reinterpret_cast<HWND> ( winId () );
        request.lpVerb       = L"open";
        request.lpFile       = reinterpret_cast<LPCWSTR> ( program.utf16 () );
        request.lpParameters = viewer.isEmpty () ? nullptr : reinterpret_cast<LPCWSTR> ( argument.utf16 () );
        request.nShow        = SW_SHOWNORMAL;
        if ( !ShellExecuteExW ( &request ) )
            return false;
        // Associations may hand the file to an existing editor via DDE.
        // Without a new process handle the manual close path remains active.
        if ( !request.hProcess )
            return true;
        childRunning = true;
        childProcess = std::shared_ptr<void> (
            request.hProcess,
            [] ( void* h )
            {
                CloseHandle ( h );
            }
        );
        auto* notifier = new QWinEventNotifier ( childProcess.get (), this );
        connect (
            notifier,
            &QWinEventNotifier::activated,
            this,
            [ this, notifier ]
            {
                notifier->setEnabled ( false );
                notifier->deleteLater ();
                childRunning = false;
                childExited  = true;
                // Require a fresh, settled content check after the exit. Changes
                // still need the user's explicit write-back or Save As decision.
                changed ();
            }
        );
        return true;
    }
#endif

    bool isChildRunning () const
    {
#ifdef Q_OS_WIN
        if ( childProcess )
            return WaitForSingleObject ( childProcess.get (), 0 ) == WAIT_TIMEOUT;
#endif
        return childRunning;
    }

    void describe ( const QString& title, const QString& message, bool enabled = false )
    {
        status->setText ( title );
        note->setText ( message );
        update->setEnabled ( enabled );
    }
    void changed ()
    {
        ++revision;
        previous.clear ();
        current.clear ();
        update->setEnabled ( false );
        save->setEnabled ( false );
        cancel->setText ( "取消" );
        if ( busy || stopping->load () )
            return;
        describe ( "正在检查修改…", "请先在外部编辑器中保存并关闭文档。" );
        delay.start ( settleMs );
    }
    void inspect ()
    {
        if ( busy || checking >= 0 )
            return;
        checking = revision;
        if ( !watch.files ().contains ( file ) && QFileInfo::exists ( file ) && !detail::linked ( QFileInfo ( file ) ) )
            watch.addPath ( file );
        probe.setFuture (
            QtConcurrent::run (
                [ path = file, stop = stopping ]
                {
                    try
                    {
                        return fingerprint (
                            path,
                            [ & ]
                            {
                                return stop->load ();
                            }
                        );
                    }
                    catch ( const Error& )
                    {
                        return QByteArray{};
                    }
                }
            )
        );
    }
    void inspected ()
    {
        const int request = checking;
        checking          = -1;
        if ( busy || stopping->load () )
            return;
        if ( request != revision )
        {
            delay.start ( settleMs );
            return;
        }
        const auto hash = probe.result ();
        if ( hash.isEmpty () )
        {
            previous.clear ();
            current.clear ();
            save->setEnabled ( false );
            describe ( "暂时无法读取副本", "请检查文件是否正在保存、被占用或已被移动。稍后将自动重试。" );
        }
        else if ( hash != previous && hash != original )
        {
            previous = hash;
            current.clear ();
            save->setEnabled ( false );
            describe ( "正在确认文件已保存…", "等待写入完成后，再决定是否更新压缩包。" );
            delay.start ( settleMs );
            return;
        }
        else
        {
            previous = current = hash;
            save->setEnabled ( true );
            const bool modified = hash != original;
            if ( autoClose && childExited && !modified )
            {
                accept ();
                return;
            }
            cancel->setText ( modified ? "取消并保留副本" : "关闭" );
            const QFileInfo disk ( source.path );
            const bool      stale = conflict || disk.size () != source.size || disk.lastModified () != source.modified
                                 || !disk.isFile () || detail::linked ( disk );
            if ( archiveHash.isEmpty () )
            {
                describe (
                    modified ? "副本已修改 · 压缩包只读" : "正在使用外部程序 · 压缩包只读",
                    "此压缩包不支持直接更新。可以另存文档，或在取消后保留已修改的副本。"
                );
            }
            else if ( stale )
            {
                describe ( "原压缩包已改变", "为防止覆盖其他修改，已停止回写。请将文档另存为新文件。" );
            }
            else if ( modified )
            {
                describe (
                    "文档已修改。是否更新压缩包？",
                    "请先保存并关闭外部程序。更新将替换压缩包中的原文档。",
                    true
                );
            }
            else
            {
                describe ( "等待外部程序保存文档", "请先保存并关闭外部程序。关闭此窗口时，会清理未修改的临时副本。" );
            }
        }
        // A periodic full-content check also works on paths without watcher
        // support. Avoid continuously rereading a large document.
        delay.start ( QFileInfo ( file ).size () > 16 * 1024 * 1024 ? 12000 : 1800 );
    }
    void commit ( bool replace )
    {
        if ( busy || current.isEmpty () || ( replace && !update->isEnabled () ) )
            return;
        const auto confirmed = current;
        QString    target;
        if ( !replace )
        {
            target = QFileDialog::getSaveFileName (
                this,
                "另存为新文件",
                QFileInfo ( source.path ).dir ().filePath ( item.name () ),
                "所有文件 (*)",
                nullptr,
                QFileDialog::DontConfirmOverwrite
            );
            if ( target.isEmpty () )
                return;
        }
        busy = true;
        delay.stop ();
        if ( replace && editing )
            editing ( true );
        const auto restoreState = qScopeGuard (
            [ & ]
            {
                busy = false;
                if ( replace && editing )
                    editing ( false );
            }
        );
        const bool ok = runJob (
            this,
            prefs,
            replace ? "正在更新压缩包" : "正在另存文档",
            [ & ] ( Engine& engine )
            {
                QTemporaryDir temp ( scratchTemplate ( engine.temporaryRoot ) );
                if ( !temp.isValid () )
                    throw Error{ "无法创建编辑快照。", temp.errorString () };
                const auto snapshot = temp.filePath ( item.name () );
                if ( fingerprint ( file, engine.cancelled, snapshot ) != confirmed )
                    throw Error{ "副本已再次改变，请确认最新内容后重试。" };
                if ( !replace )
                {
                    const QFileInfo dst ( target );
                    const auto      relative = QFileInfo ( file ).dir ().relativeFilePath ( dst.absoluteFilePath () );
                    if ( ( !relative.startsWith ( "../" ) && !QDir::isAbsolutePath ( relative ) )
                         || !validPath ( dst.fileName () ) || dst.exists () || detail::linked ( dst ) )
                        throw Error{ "请在临时目录之外指定尚不存在的新文件。", target };
                    detail::ensureDirectory ( dst.absolutePath () );
                    const auto stagedPath   = dst.absolutePath () + "/.astrazip-save-"
                                            + QUuid::createUuid ().toString ( QUuid::WithoutBraces );
                    bool       committed    = false;
                    const auto removeStaged = qScopeGuard (
                        [ & ]
                        {
                            if ( !committed )
                                QFile::remove ( stagedPath );
                        }
                    );
                    {
                        QFile staged ( stagedPath );
                        if ( !staged.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) )
                            throw Error{ "无法创建目标目录临时文件。", staged.errorString () };
                        QFile in ( snapshot );
                        if ( !in.open ( QIODevice::ReadOnly ) )
                            throw Error{ "无法读取编辑快照。", in.errorString () };
                        QByteArray buf ( 1024 * 1024, Qt::Uninitialized );
                        while ( !in.atEnd () )
                        {
                            if ( engine.cancelled && engine.cancelled () )
                                throw Error{ "已取消", {}, Error::Cancelled };
                            const auto n = in.read ( buf.data (), buf.size () );
                            if ( n <= 0 || staged.write ( buf.constData (), n ) != n )
                                throw Error{ "另存写入失败，已有文件未被覆盖。", target };
                        }
                        if ( !staged.flush () )
                            throw Error{ "另存写入失败，已有文件未被覆盖。", target };
                    }
                    if ( engine.copyZone )
                        detail::copyOrigin ( source.path, stagedPath );
#ifdef Q_OS_WIN
                    const auto srcNative = QDir::toNativeSeparators ( stagedPath );
                    const auto dstNative = QDir::toNativeSeparators ( target );
                    if ( !MoveFileExW (
                             reinterpret_cast<LPCWSTR> ( srcNative.utf16 () ),
                             reinterpret_cast<LPCWSTR> ( dstNative.utf16 () ),
                             0
                         ) )
                        throw Error{ "另存失败，已有文件未被覆盖。", target };
#else
                    if ( QFileInfo::exists ( target ) || !QFile::rename ( stagedPath, target ) )
                        throw Error{ "另存失败，已有文件未被覆盖。", target };
#endif
                    committed = true;
                    return;
                }
                // The source stays untouched until the staged archive passes its
                // normal test and this exact member has been read back and compared.
                engine.verifyChanges     = true;
                const auto checkOriginal = [ & ]
                {
                    try
                    {
                        detail::unchanged ( source );
                        if ( fingerprint ( source.path, engine.cancelled, {}, false ) == archiveHash )
                            return;
                    }
                    catch ( const Error& e )
                    {
                        if ( e.type != Error::General )
                            throw;
                    }
                    conflict = true;
                    throw Error{ "原压缩包已被其他程序修改，请将文档另存为新文件。" };
                };
                try
                {
                    engine.edit (
                        source,
                        { Edit::Document, { snapshot }, item.parent () },
                        [ & ] ( const Archive& candidate )
                        {
                            const auto dir = temp.filePath ( "verify" );
                            if ( candidate.files != source.files || candidate.format != source.format
                                 || engine.extract ( candidate, { dir, { item.path }, Conflict::Skip }, secret ).written
                                        != 1
                                 || fingerprint ( QDir ( dir ).filePath ( item.path ), engine.cancelled ) != confirmed )
                                throw Error{ "更新内容校验失败，原压缩包未更改。", item.path };
                            checkOriginal ();
                            if ( fingerprint ( file, engine.cancelled ) != confirmed )
                                throw Error{ "文档已再次保存，请重新确认。" };
                        },
                        secret
                    );
                }
                catch ( const Error& e )
                {
                    // An out-of-date source can also fail the engine's metadata
                    // comparison before the final document check is reached.
                    if ( !conflict && e.type == Error::General )
                        checkOriginal ();
                    throw;
                }
            },
            replace ? &secret : nullptr
        );
        busy = false;
        if ( !ok )
        {
            changed ();
            return;
        }
        acceptedHash = confirmed;
        updated      = replace;
        savedAs      = target;
        accept ();
    }

public:
    std::function<void ( bool )> editing;
    bool                         updated = false, opened = false, childRunning = false;
    QByteArray                   acceptedHash;
    QString                      savedAs;
    bool                         hasRunningChild () const
    {
        return isChildRunning ();
    }
    DocumentDialog (
        QWidget*       parent,
        Options&       options,
        const Archive& archive,
        const Entry&   entry,
        QString        path,
        QByteArray     initial,
        QByteArray     sourceHash,
        QString&       sessionPassword,
        const QString& viewer
    )
        : QDialog ( parent )
        , prefs ( options )
        , secret ( sessionPassword )
        , source ( archive )
        , item ( entry )
        , file ( std::move ( path ) )
        , original ( std::move ( initial ) )
        , archiveHash ( std::move ( sourceHash ) )
        , autoClose ( options.enabled ( "deleteTempOnExit" ) )
        , acceptedHash ( original )
    {
        setWindowTitle ( "外部编辑" );
        setObjectName ( "externalEdit" );
        setMinimumWidth ( 540 );
        auto* layout = new QVBoxLayout ( this );
        layout->setContentsMargins ( 18, 18, 18, 14 );
        layout->setSpacing ( 12 );
        auto* top       = new QHBoxLayout;
        auto* thumbnail = new QLabel;
        thumbnail->setPixmap (
            entryIcon ( item.name (), false, 36 ).pixmap ( QSize ( 36, 36 ), devicePixelRatioF () )
        );
        auto* heading = new QVBoxLayout;
        status        = new QLabel;
        status->setObjectName ( "editStatus" );
        auto font = status->font ();
        font.setBold ( true );
        status->setFont ( font );
        note = new QLabel;
        note->setWordWrap ( true );
        note->setObjectName ( "muted" );
        heading->addWidget ( status );
        heading->addWidget ( note );
        top->addWidget ( thumbnail );
        top->addLayout ( heading, 1 );
        top->setSpacing ( 10 );
        layout->addLayout ( top );
        auto* details = new QFormLayout;
        details->setSpacing ( 8 );
        auto line = [ & ] ( const QString& label, const QString& value )
        {
            auto* field = new QLineEdit ( QDir::toNativeSeparators ( value ) );
            field->setReadOnly ( true );
            field->setToolTip ( field->text () );
            field->setCursorPosition ( int ( field->text ().size () ) );
            details->addRow ( label, field );
        };
        line ( "原压缩包", source.path );
        line ( "包内文档", item.path );
        line ( "临时副本", file );
        layout->addLayout ( details );
        auto* buttons = new QHBoxLayout;
        auto* refresh = button ( "重新检查" );
        update        = button ( "更新压缩包", true );
        update->setObjectName ( "editUpdate" );
        save = button ( "另存为..." );
        save->setObjectName ( "editSaveAs" );
        cancel = button ( "关闭" );
        cancel->setObjectName ( "editCancel" );
        buttons->setSpacing ( 8 );
        buttons->addWidget ( refresh );
        buttons->addStretch ();
        buttons->addWidget ( update );
        buttons->addWidget ( save );
        buttons->addWidget ( cancel );
        layout->addLayout ( buttons );
        save->setEnabled ( false );
        describe ( "正在打开文档…", "请先在外部编辑器中保存并关闭文档。" );
        delay.setSingleShot ( true );
        connect ( &delay, &QTimer::timeout, this, &DocumentDialog::inspect );
        connect ( &probe, &QFutureWatcher<QByteArray>::finished, this, &DocumentDialog::inspected );
        connect ( &watch, &QFileSystemWatcher::fileChanged, this, &DocumentDialog::changed );
        connect ( &watch, &QFileSystemWatcher::directoryChanged, this, &DocumentDialog::changed );
        connect ( refresh, &QPushButton::clicked, this, &DocumentDialog::changed );
        connect ( cancel, &QPushButton::clicked, this, &QDialog::reject );
        connect (
            update,
            &QPushButton::clicked,
            this,
            [ this ]
            {
                commit ( true );
            }
        );
        connect (
            save,
            &QPushButton::clicked,
            this,
            [ this ]
            {
                commit ( false );
            }
        );
        QTimer::singleShot (
            0,
            this,
            [ this, viewer ]
            {
                watch.addPaths ( { file, QFileInfo ( file ).absolutePath () } );
#ifdef Q_OS_WIN
                if ( autoClose || !viewer.isEmpty () )
                    opened = launchTracked ( viewer );
                else
                    opened = QDesktopServices::openUrl ( QUrl::fromLocalFile ( file ) );
#else
                opened = viewer.isEmpty () ? QDesktopServices::openUrl ( QUrl::fromLocalFile ( file ) )
                                           : QProcess::startDetached ( viewer, { file } );
#endif
                if ( !opened )
                {
                    reject ();
                    return;
                }
                delay.start ( 100 );
            }
        );
    }
    ~DocumentDialog () override
    {
        delay.stop ();
        watch.disconnect ( this );
        stopping->store ( true );
        probe.waitForFinished ();
    }
};

} // namespace

void Window::editDocument ( const Entry& entry, bool viewing, const QString& viewer )
{
    const auto    source   = archive;
    const bool    writable = !viewing && back.isEmpty () && source.canUpdateDocument ( entry )
                          && !detail::linked ( QFileInfo ( source.path ) );
    const QString prompt   = writable ? "将提取临时副本并使用关联程序打开。保存后，你可以确认是否更新压缩包。"
                                      : "将提取临时副本并使用关联程序打开。此压缩包为只读，修改后可以另存文档。";
    // A media viewer has already passed the external-open confirmation.
    if ( !viewing
         && !confirm (
             this,
             "打开外部文档",
             prompt + "\n\n" + entry.name () + "\n仅打开来自可信来源的文档。",
             "打开副本"
         ) )
        return;
    const QString workRoot = prefs.temporaryRoot ();
    QTemporaryDir work (
        QDir ( workRoot.isEmpty () ? QDir::tempPath () : workRoot ).filePath ( "AstraZip-edit-XXXXXX" )
    );
    if ( !work.isValid () )
    {
        report ( this, "打开文件", "无法创建临时目录。" );
        return;
    }
    const auto file = work.filePath ( entry.name () );
    QByteArray initial, sourceHash;
    const bool scan = prefs.enabled ( "scanFirst" );
    // Only update the session password once the document copy is ready.
    auto secret = password;
    if ( !runJob (
             this,
             prefs,
             "正在准备文档副本",
             [ & ] ( Engine& engine )
             {
                 QTemporaryDir extracted ( work.filePath ( "files-XXXXXX" ) );
                 if ( !extracted.isValid () )
                     throw Error{ "无法创建提取目录。", extracted.errorString () };
                 const auto dir = extracted.filePath ( "content" );
                 if ( writable )
                     sourceHash = fingerprint ( source.path, engine.cancelled, {}, false );
                 if ( engine.extract ( source, { dir, { entry.path }, Conflict::Skip, scan }, secret ).written != 1
                      || !QFile::rename ( QDir ( dir ).filePath ( entry.path ), file ) )
                     throw Error{ "无法提取指定文档。", entry.path };
                 initial = fingerprint ( file, engine.cancelled );
             },
             &secret
         ) )
        return;
    password = std::move ( secret );

    bool       updated = false, childRunning = false;
    QByteArray accepted;
    QString    savedAs;
    {
        DocumentDialog dialog (
            this,
            prefs,
            source,
            entry,
            file,
            initial,
            sourceHash,
            password,
            viewing ? viewer : documentEditor
        );
        if ( viewing )
            dialog.setWindowTitle ( "外部查看" );
        dialog.editing = [ this ] ( bool writing )
        {
            if ( writing )
                readLock.reset ();
            else
                refreshReadLock ();
        };
        dialog.exec ();
        if ( !dialog.opened )
        {
            report ( this, "打开文件", "系统未找到可用的关联程序。" );
            return;
        }
        updated      = dialog.updated;
        childRunning = dialog.hasRunningChild ();
        accepted     = dialog.acceptedHash;
        savedAs      = dialog.savedAs;
    }
    // A save may race with Cancel, or happen just as the archive is committed.
    // Do not remove an unreadable or uncommitted revision on dialog dismissal.
    bool keep = true;
    runJob (
        this,
        prefs,
        "正在检查最后一次保存",
        [ & ] ( Engine& engine )
        {
            try
            {
                keep = childRunning || fingerprint ( file, engine.cancelled ) != accepted;
            }
            catch ( const Error& e )
            {
                if ( e.type == Error::Cancelled )
                    throw;
            }
        }
    );
    // Save As in a separate application can place a *second* document next
    // to the original. It must not disappear with the temporary directory.
    auto siblings =
        QDir ( work.path () ).entryList ( QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot );
    siblings.removeAll ( entry.name () );
    if ( keep || !siblings.isEmpty () )
    {
        work.setAutoRemove ( false );
        const QString reason   = childRunning        ? "外部程序仍在使用该副本，已保留临时文件。"
                               : siblings.isEmpty () ? "有未提交的修改，或无法确认最后一次保存。"
                                                     : "外部程序已在临时目录中创建其他文件，整个文件夹已保留。";
        const auto    location = siblings.isEmpty () && QFileInfo::exists ( file ) ? file : work.path ();
        showInfo (
            this,
            "已保留文档副本",
            reason + "请及时将文档移到安全位置。\n\n" + QDir::toNativeSeparators ( location )
        );
    }
    if ( updated )
    {
        if ( openFile ( source.path, source.codepage, password, entry.parent () ) )
        {
            nav->selectPath ( entry.path );
            statusBar ()->showMessage ( "压缩包中的文档已更新，并通过完整性测试。", 6000 );
        }
    }
    else if ( !savedAs.isEmpty () )
        statusBar ()->showMessage ( "已另存文档：" + QDir::toNativeSeparators ( savedAs ), 6000 );
}
} // namespace az
