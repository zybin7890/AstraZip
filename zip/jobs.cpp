#include "jobs.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFormLayout>
#include <QFrame>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QtConcurrentRun>
#include <QTimer>
#ifdef Q_OS_WIN
// clang-format off
#include <windows.h>
#include <wincred.h>
// clang-format on
#endif

namespace az
{
namespace
{
struct Credential
{
    QString name, secret;
    ~Credential ()
    {
        secret.fill ( QChar ( 0 ) );
    }
};
#ifdef Q_OS_WIN
const QString     prefix = "AstraZip:Archive:";
QList<Credential> entries ()
{
    QList<Credential> list;
    DWORD             count  = 0;
    PCREDENTIALW*     items  = nullptr;
    auto              filter = ( prefix + "*" ).toStdWString ();
    if ( CredEnumerateW ( filter.c_str (), 0, &count, &items ) )
    {
        for ( DWORD i = 0; i < count; ++i )
        {
            const auto* s = items[ i ];
            if ( s->Type != CRED_TYPE_GENERIC )
                continue;
            auto key = QString::fromWCharArray ( s->TargetName );
            if ( !key.startsWith ( prefix ) )
                continue;
            list.append (
                Credential{
                    key.mid ( prefix.size () ),
                    QString::fromUtf8 ( reinterpret_cast<const char*> ( s->CredentialBlob ), s->CredentialBlobSize )
                }
            );
        }
        CredFree ( items );
    }
    return list;
}
bool storeSecret ( const Credential& s )
{
    CREDENTIALW c{};
    auto        target   = ( prefix + s.name ).toStdWString ();
    auto        data     = s.secret.toUtf8 ();
    c.Type               = CRED_TYPE_GENERIC;
    c.TargetName         = target.data ();
    c.CredentialBlob     = reinterpret_cast<LPBYTE> ( data.data () );
    c.CredentialBlobSize = DWORD ( data.size () );
    c.Persist            = CRED_PERSIST_LOCAL_MACHINE;
    bool ok              = CredWriteW ( &c, 0 );
    data.fill ( '\0' );
    return ok;
}
bool removeSecret ( const QString& name )
{
    return CredDeleteW ( ( prefix + name ).toStdWString ().c_str (), CRED_TYPE_GENERIC, 0 );
}
#else
// No password is written to a file or sent through a shell. On desktops
// without a keyring backend, manually saved passwords live for this session.
QList<Credential> session;
QList<Credential> entries ()
{
    return session;
}
bool removeSecret ( const QString& name )
{
    return session.removeIf (
               [ & ] ( const Credential& x )
               {
                   return x.name == name;
               }
           )
         > 0;
}
bool storeSecret ( const Credential& s )
{
    removeSecret ( s.name );
    session.append ( s );
    return true;
}
#endif

class Progress final : public QDialog
{
    std::atomic_bool        stopped{ false }, paused{ false };
    std::mutex              mutex;
    std::condition_variable wake;
    QLabel *                name, *percent, *time, *eta, *stateLabel;
    QProgressBar*           bar;
    QPushButton *           stop, *pause;
    QTimer                  timer;
    QElapsedTimer           elapsed;
    int                     lastPercent = -1;
#ifdef Q_OS_WIN
    bool priorityChanged = false;
    void setLowPriority ( bool enabled )
    {
        // Do not override an existing idle, background or custom priority.
        const auto process = GetCurrentProcess ();
        const auto current = GetPriorityClass ( process );
        if ( enabled && current == NORMAL_PRIORITY_CLASS )
            priorityChanged = SetPriorityClass ( process, BELOW_NORMAL_PRIORITY_CLASS );
        else if ( !enabled && priorityChanged )
        {
            if ( current == BELOW_NORMAL_PRIORITY_CLASS )
                SetPriorityClass ( process, NORMAL_PRIORITY_CLASS );
            priorityChanged = false;
        }
    }
#endif

public:
    ~Progress () override
    {
#ifdef Q_OS_WIN
        setLowPriority ( false );
#endif
    }
    explicit Progress ( QWidget* p, const QString& title, bool allowPause, Options& options )
        : QDialog ( p )
    {
        const bool  applicationModal = options.enabled ( "modalProgress" );
        const auto& c                = colors ();
        setWindowTitle ( title );
        setObjectName ( "jobDialog" );
        setWindowModality ( applicationModal ? Qt::ApplicationModal : Qt::WindowModal );
        setFixedWidth ( 492 );

        auto* layout = new QVBoxLayout ( this );
        layout->setContentsMargins ( 20, 18, 20, 16 );
        layout->setSpacing ( 14 );

        auto* top = new QHBoxLayout;
        top->setSpacing ( 10 );
        auto* badge = new QLabel;
        badge->setPixmap ( icon ( Glyph::Zip, 23, c.accent ).pixmap ( QSize ( 23, 23 ), devicePixelRatioF () ) );
        top->addWidget ( badge );
        name = new QLabel ( title );
        name->setTextFormat ( Qt::PlainText );
        QFont nf = name->font ();
        nf.setWeight ( QFont::DemiBold );
        nf.setPixelSize ( 15 );
        name->setFont ( nf );
        name->setSizePolicy ( QSizePolicy::Ignored, QSizePolicy::Preferred );
        top->addWidget ( name, 1 );

        percent = new QLabel ( "处理中" );
        percent->setObjectName ( "jobPercentChip" );
        QFont pf = percent->font ();
        pf.setWeight ( QFont::DemiBold );
        pf.setPixelSize ( 18 );
        pf.setFeature ( QFont::Tag ( "tnum" ), 1 );
        percent->setFont ( pf );
        percent->setStyleSheet ( QString ( "color:%1" ).arg ( c.accent.name () ) );
        top->addWidget ( percent );
        layout->addLayout ( top );
        bar = new QProgressBar;
        bar->setTextVisible ( false );
        bar->setFixedHeight ( 6 );
        bar->setRange ( 0, 0 );
        bar->setStyleSheet ( QString (
            "QProgressBar{background:%1;border:none;border-radius:3px;}"
            "QProgressBar::chunk{background:%2;border-radius:3px;}"
        )
                .arg ( c.line.name (), c.accent.name () ) );
        layout->addWidget ( bar );

        auto* statsRow = new QHBoxLayout;
        statsRow->setSpacing ( 10 );
        auto addStat = [ & ] ( const QString& caption, QLabel*& valueOut )
        {
            auto* column = new QVBoxLayout;
            column->setSpacing ( 3 );
            auto* cap = new QLabel ( caption );
            cap->setObjectName ( "muted" );
            valueOut = new QLabel ( "—" );
            QFont vf = valueOut->font ();
            vf.setPixelSize ( 15 );
            vf.setWeight ( QFont::DemiBold );
            vf.setFeature ( QFont::Tag ( "tnum" ), 1 );
            valueOut->setFont ( vf );
            column->addWidget ( cap );
            column->addWidget ( valueOut );
            statsRow->addLayout ( column, 1 );
        };
        addStat ( "已用时间", time );
        time->setText ( "00:00" );
        addStat ( "预计剩余", eta );
        eta->setText ( "计算中" );
        addStat ( "状态", stateLabel );
        stateLabel->setText ( "正在运行" );
        layout->addLayout ( statsRow );

        // Bottom controls
        auto* bottom = new QHBoxLayout;
        bottom->setSpacing ( 8 );
#ifdef Q_OS_WIN
        auto* low = new QCheckBox ( "低优先级" );
        low->setObjectName ( "jobLowPriority" );
        low->setChecked ( options.enabled ( "lowProcessPriority" ) );
        low->setToolTip ( "在操作期间降低 AstraZip 的进程优先级，结束后恢复。" );
        if ( low->isChecked () )
            setLowPriority ( true );
        connect (
            low,
            &QCheckBox::toggled,
            this,
            [ this, &options ] ( bool on )
            {
                options.set ( "lowProcessPriority", on );
                setLowPriority ( on );
            }
        );
        bottom->addWidget ( low );
#endif
        bottom->addStretch ();
        pause = button ( "暂停" );
        pause->setVisible ( allowPause );
        stop = button ( "停止" );
        pause->setIcon ( icon ( Glyph::Pause, 16, c.text ) );
        stop->setIcon ( icon ( Glyph::Stop, 16, c.text ) );
        pause->setMinimumWidth ( 88 );
        stop->setMinimumWidth ( 88 );
        bottom->addWidget ( pause );
        bottom->addWidget ( stop );
        layout->addLayout ( bottom );

        connect ( stop, &QPushButton::clicked, this, &Progress::reject );
        connect (
            pause,
            &QPushButton::clicked,
            this,
            [ this ]
            {
                paused = !paused.load ();
                pause->setText ( paused ? "继续" : "暂停" );
                pause->setIcon ( icon ( paused ? Glyph::Resume : Glyph::Pause, 16, colors ().text ) );
                stateLabel->setText ( paused ? "已暂停" : "正在运行" );
                wake.notify_all ();
            }
        );
        connect (
            &timer,
            &QTimer::timeout,
            this,
            [ this ]
            {
                const qint64 s = elapsed.elapsed () / 1000;
                time->setText (
                    QString ( "%1:%2" ).arg ( s / 60, 2, 10, QChar ( '0' ) ).arg ( s % 60, 2, 10, QChar ( '0' ) )
                );
                if ( lastPercent > 0 && lastPercent < 100 && s > 0 && !paused.load () )
                {
                    const qint64 rem =
                        std::max<qint64> ( 0, qint64 ( double ( s ) * ( 100 - lastPercent ) / lastPercent ) );
                    eta->setText ( QString ( "%1:%2" )
                            .arg ( rem / 60, 2, 10, QChar ( '0' ) )
                            .arg ( rem % 60, 2, 10, QChar ( '0' ) ) );
                }
                else if ( lastPercent >= 100 )
                    eta->setText ( "00:00" );
            }
        );
        elapsed.start ();
        timer.start ( 400 );
    }
    void reject () override
    {
        stopped = true;
        paused  = false;
        stop->setEnabled ( false );
        pause->setEnabled ( false );
        stop->setText ( "正在停止" );
        stateLabel->setText ( "正在停止…" );
        wake.notify_all ();
    }
    bool cancellation ()
    {
        if ( paused.load () )
        {
            std::unique_lock guard ( mutex );
            while ( paused.load () && !stopped.load () )
                wake.wait_for ( guard, std::chrono::milliseconds ( 120 ) );
        }
        return stopped.load ();
    }
    void setValue ( int value, const QString& text )
    {
        QMetaObject::invokeMethod (
            this,
            [ this, value, text ]
            {
                name->setToolTip ( text );
                name->setText ( name->fontMetrics ().elidedText ( text, Qt::ElideMiddle, 326 ) );
                lastPercent = value;
                if ( value < 0 )
                {
                    bar->setRange ( 0, 0 );
                    percent->setText ( "处理中" );
                    eta->setText ( "计算中" );
                }
                else
                {
                    bar->setRange ( 0, 100 );
                    bar->setValue ( value );
                    percent->setText ( QString::number ( value ) + "%" );
                    if ( !paused.load () && !stopped.load () )
                        stateLabel->setText ( value >= 100 ? "即将完成" : "正在运行" );
                }
            },
            Qt::QueuedConnection
        );
    }
};
} // namespace

void configure ( Engine& engine, const Options& opts )
{
    engine.forceExternal    = !opts.enabled ( "parallel", true );
    engine.threads          = std::clamp ( opts.number ( "threads" ), 0, 32 );
    engine.memoryMiB        = std::clamp ( opts.number ( "memory", 384 ), 32, 384 );
    engine.verifyChanges    = opts.enabled ( "testEdit", true );
    engine.copyZone         = opts.enabled ( "copyZone", true );
    engine.zipUnixUtf8      = opts.enabled ( "zipUnixUtf8" );
    engine.tarUtf8          = opts.enabled ( "tarUtf8", true );
    engine.sharedSources    = opts.enabled ( "sharedSources", true );
    engine.combineTar       = opts.enabled ( "combineTar", true );
    engine.combineLargeTar  = opts.enabled ( "combineLargeTar", true );
    engine.utf8Comment      = opts.enabled ( "utf8Comment" );
    engine.preallocate      = opts.enabled ( "preallocate", true );
    engine.longPaths        = opts.enabled ( "longPaths", true );
    engine.temporaryRoot    = opts.temporaryRoot ();
    engine.maxDictionaryGiB = std::clamp ( opts.number ( "maxDictionaryGiB", 12 ), 1, 64 );
}

bool runJob (
    QWidget*                               parent,
    Options&                               options,
    const QString&                         title,
    const std::function<void ( Engine& )>& task,
    QString*                               password,
    bool                                   canPause
)
{
    for ( ;; )
    {
        Progress             dialog ( parent, title, canPause, options );
        QEventLoop           loop;
        QFutureWatcher<void> watcher;
        std::optional<Error> error;
        QTimer               show;
        show.setSingleShot ( true );
        QObject::connect ( &show, &QTimer::timeout, &loop, &QEventLoop::quit );
        QObject::connect ( &watcher, &QFutureWatcher<void>::finished, &loop, &QEventLoop::quit );
        Engine engine;
        configure ( engine, options );
        engine.cancelled = [ & ]
        {
            return dialog.cancellation ();
        };
        engine.progress = [ & ] ( int percent, const QString& message )
        {
            dialog.setValue ( percent, message );
        };
        auto future = QtConcurrent::run (
            [ & ]
            {
                try
                {
                    task ( engine );
                }
                catch ( const Error& e )
                {
                    error = e;
                }
                catch ( const std::exception& ex )
                {
                    error = Error{ "操作失败。", QString::fromUtf8 ( ex.what () ) };
                }
                catch ( ... )
                {
                    error = Error{ "处理文件时发生未知错误。" };
                }
            }
        );
        watcher.setFuture ( future );
        show.start ( 180 );
        // The nested loop prevents changes to the archive snapshot. Modal progress
        // is delayed to avoid flashing a dialog for ordinary small archives.
        loop.exec ( QEventLoop::ExcludeUserInputEvents );
        if ( !future.isFinished () )
        {
            dialog.show ();
            loop.exec ();
        }
        future.waitForFinished ();
        show.stop ();
        dialog.hide ();
        if ( !error )
            return true;
        if ( error->type == Error::Cancelled )
            return false;
        if ( error->type == Error::Password && password )
        {
            auto next = promptPassword ( parent, false, error->message );
            if ( !next )
                return false;
            *password = *next;
            continue;
        }
        report ( parent, title, error->message, error->detail );
        return false;
    }
}

std::optional<QString> promptPassword ( QWidget* parent, bool repeat, const QString& message, const QString& initial )
{
    QDialog dialog ( parent );
    dialog.setWindowTitle ( "输入密码" );
    dialog.setObjectName ( "passwordDialog" );
    dialog.setMinimumWidth ( 440 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 20, 18, 20, 18 );
    layout->setSpacing ( 14 );
    auto* heading = new QHBoxLayout;
    heading->setSpacing ( 10 );
    auto* lock = new QLabel;
    lock->setPixmap ( icon ( Glyph::Lock, 22, colors ().accent ).pixmap ( QSize ( 22, 22 ), dialog.devicePixelRatioF () ) );
    heading->addWidget ( lock );
    auto* title = new QLabel ( repeat ? "设置压缩包密码" : "输入压缩包密码" );
    auto font = title->font ();
    font.setPixelSize ( 16 );
    font.setWeight ( QFont::DemiBold );
    title->setFont ( font );
    heading->addWidget ( title, 1 );
    layout->addLayout ( heading );
    if ( !message.isEmpty () )
    {
        auto* desc = new QLabel ( message );
        desc->setObjectName ( "muted" );
        desc->setTextFormat ( Qt::PlainText );
        desc->setWordWrap ( true );
        layout->addWidget ( desc );
    }
    auto* form = new QFormLayout;
    form->setVerticalSpacing ( 10 );
    form->setHorizontalSpacing ( 14 );
    auto* first  = new QLineEdit ( initial );
    auto* second = new QLineEdit ( initial );
    first->setObjectName ( "password" );
    second->setObjectName ( "confirmPassword" );
    first->setEchoMode ( QLineEdit::Password );
    second->setEchoMode ( QLineEdit::Password );
    form->addRow ( "输入密码", first );
    form->addRow ( "确认密码", second );
    form->setRowVisible ( second, repeat );
    layout->addLayout ( form );
    auto* show = new QCheckBox ( "显示密码" );
    form->addRow ( show );
    auto* row = new QHBoxLayout;
    row->setSpacing ( 8 );
    auto* manager = button ( "密码管理器…" );
    auto* ok      = button ( "确定", true );
    auto* cancel  = button ( "取消" );
    ok->setMinimumWidth ( 84 );
    cancel->setMinimumWidth ( 84 );
    row->addWidget ( manager );
    row->addStretch ();
    row->addWidget ( ok );
    row->addWidget ( cancel );
    layout->addLayout ( row );
    QObject::connect (
        manager,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            QString value;
            showPasswords ( &dialog, &value );
            if ( !value.isEmpty () )
            {
                first->setText ( value );
                second->setText ( value );
            }
        }
    );
    QObject::connect (
        show,
        &QCheckBox::toggled,
        &dialog,
        [ = ] ( bool visible )
        {
            for ( auto* box : { first, second } )
                box->setEchoMode ( visible ? QLineEdit::Normal : QLineEdit::Password );
        }
    );
    QObject::connect ( cancel, &QPushButton::clicked, &dialog, &QDialog::reject );
    QObject::connect (
        ok,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            if ( !repeat && first->text ().isEmpty () )
            {
                first->setFocus ();
                return;
            }
            if ( repeat && first->text () != second->text () )
            {
                report ( &dialog, "输入密码", "两次输入的密码不一致。" );
                second->selectAll ();
                second->setFocus ();
                return;
            }
            dialog.accept ();
        }
    );
    ok->setDefault ( true );
    first->selectAll ();
    if ( dialog.exec () == QDialog::Accepted )
        return first->text ();
    return {};
}

void showPasswords ( QWidget* parent, QString* choice )
{
    QDialog dialog ( parent );
    dialog.setWindowTitle ( "密码管理器" );
    dialog.resize ( 420, 305 );
    auto* layout = new QVBoxLayout ( &dialog );
#ifdef Q_OS_WIN
    layout->addWidget ( new QLabel ( "手动保存的密码由当前 Windows 用户的凭据管理器保管。" ) );
#else
    layout->addWidget ( new QLabel ( "密码仅保留至本次程序退出，不写入磁盘。" ) );
#endif
    auto* list = new QListWidget;
    layout->addWidget ( list, 1 );
    auto* row    = new QHBoxLayout;
    auto *create = button ( "添加" ), *edit = button ( "编辑" ), *remove = button ( "删除" );
    auto* ok = button ( choice ? "使用" : "关闭", true );
    row->addWidget ( create );
    row->addWidget ( edit );
    row->addWidget ( remove );
    row->addStretch ();
    row->addWidget ( ok );
    layout->addLayout ( row );
    auto saved   = entries ();
    auto refresh = [ & ]
    {
        list->clear ();
        for ( const auto& e : std::as_const ( saved ) )
            list->addItem ( e.name );
        list->setCurrentRow ( list->count () > 0 ? 0 : -1 );
        edit->setEnabled ( !saved.isEmpty () );
        remove->setEnabled ( !saved.isEmpty () );
        ok->setEnabled ( !choice || !saved.isEmpty () );
    };
    refresh ();
    auto change = [ & ] ( int index )
    {
        QDialog editor ( &dialog );
        editor.setWindowTitle ( "密码信息" );
        editor.setMinimumWidth ( 330 );
        auto* form   = new QFormLayout ( &editor );
        auto* name   = new QLineEdit;
        auto* secret = new QLineEdit;
        if ( index >= 0 )
        {
            name->setText ( saved.at ( index ).name );
            secret->setText ( saved.at ( index ).secret );
        }
        name->setReadOnly ( index >= 0 );
        secret->setEchoMode ( QLineEdit::Password );
        auto* reveal = new QCheckBox ( "显示密码" );
        form->addRow ( "显示名称", name );
        form->addRow ( "密码", secret );
        form->addRow ( "", reveal );
        auto* save = button ( "确定", true );
        form->addRow ( "", save );
        QObject::connect (
            reveal,
            &QCheckBox::toggled,
            &editor,
            [ = ] ( bool yes )
            {
                secret->setEchoMode ( yes ? QLineEdit::Normal : QLineEdit::Password );
            }
        );
        QObject::connect (
            save,
            &QPushButton::clicked,
            &editor,
            [ & ]
            {
                Credential s{ name->text ().trimmed (), secret->text () };
                if ( s.name.isEmpty () || s.secret.isEmpty () )
                {
                    report ( &editor, "密码信息", "请输入名称和密码。" );
                    return;
                }
                if ( index < 0
                     && std::any_of (
                         saved.begin (),
                         saved.end (),
                         [ & ] ( const auto& item )
                         {
                             return item.name.compare ( s.name, Qt::CaseInsensitive ) == 0;
                         }
                     ) )
                {
                    report ( &editor, "密码信息", "名称已存在。" );
                    return;
                }
                if ( !storeSecret ( s ) )
                {
                    report ( &editor, "密码信息", "无法保存到系统凭据管理器。" );
                    return;
                }
                editor.accept ();
            }
        );
        if ( editor.exec () == QDialog::Accepted )
        {
            saved = entries ();
            refresh ();
        }
    };
    QObject::connect (
        create,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            change ( -1 );
        }
    );
    QObject::connect (
        edit,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            if ( list->currentRow () >= 0 )
                change ( list->currentRow () );
        }
    );
    QObject::connect (
        remove,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            if ( list->currentRow () < 0 )
                return;
            auto name = saved.at ( list->currentRow () ).name;
            if ( confirm ( &dialog, "密码管理器", "删除保存的密码 “" + name + "”？", "删除" ) )
            {
                if ( removeSecret ( name ) )
                {
                    saved = entries ();
                    refresh ();
                }
                else
                    report ( &dialog, "密码管理器", "未能删除密码。" );
            }
        }
    );
    QObject::connect (
        ok,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            if ( choice && list->currentRow () >= 0 )
                *choice = saved.at ( list->currentRow () ).secret;
            dialog.accept ();
        }
    );
    QObject::connect (
        list,
        &QListWidget::itemDoubleClicked,
        &dialog,
        [ & ]
        {
            if ( choice )
                ok->click ();
            else
                edit->click ();
        }
    );
    dialog.exec ();
}
} // namespace az
