#include "dialogs.h"
#include "jobs.h"
#include "window.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QStatusBar>
#include <QThread>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <thread>
#include <vector>

namespace az
{
namespace
{
enum Task
{
    Smart,
    Named,
    Here,
    Check
};
struct Outcome
{
    QString detail, directory;
    bool    failed = false;
};
} // namespace

bool Window::isArchiveList ( const QStringList& paths ) const
{
    return paths.size () > 1
        && std::all_of (
            paths.cbegin (),
            paths.cend (),
            [ this ] ( const QString& path )
            {
                return recognized ( path ) && QFileInfo ( path ).isFile ();
            }
        );
}

void Window::batch ( QStringList paths, const QString& operation )
{
    if ( paths.isEmpty () )
        return;
    QDialog dialog ( this );
    dialog.setObjectName ( "batchDialog" );
    dialog.setWindowTitle ( "批量解压与测试" );
    dialog.resize ( 680, 465 );
    dialog.setMinimumSize ( 560, 370 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 18, 16, 18, 16 );
    layout->setSpacing ( 12 );
    auto* top    = new QHBoxLayout;
    auto* title  = new QLabel;
    auto *append = button ( "添加…" ), *remove = button ( "移除" );
    append->setIcon ( icon ( Glyph::Add, 16 ) );
    remove->setIcon ( icon ( Glyph::Delete, 16 ) );
    top->addWidget ( title );
    top->addStretch ();
    top->addWidget ( append );
    top->addWidget ( remove );
    layout->addLayout ( top );
    auto* files = new QTreeWidget;
    files->setObjectName ( "batchFiles" );
    files->setHeaderLabels ( { "压缩文件", "压缩后大小", "状态" } );
    files->setRootIsDecorated ( false );
    files->setUniformRowHeights ( true );
    files->setAlternatingRowColors ( true );
    files->setIconSize ( { 18, 18 } );
    files->setSelectionMode ( QAbstractItemView::ExtendedSelection );
    files->header ()->setStretchLastSection ( false );
    files->header ()->setFixedHeight ( std::max ( 30, files->header ()->fontMetrics ().height () + 10 ) );
    files->header ()->setSectionResizeMode ( 0, QHeaderView::Stretch );
    files->setColumnWidth ( 1, 115 );
    files->setColumnWidth ( 2, 225 );
    files->setStyleSheet ( QString (
        "QTreeWidget#batchFiles{border:1px solid "
        "%1;border-radius:8px;background:%2;alternate-background-color:%3;padding:2px;}"
        "QTreeWidget#batchFiles::item{height:28px;padding:0 6px;border-radius:4px;}"
        "QHeaderView::section{background:%4;border:0;border-bottom:1px solid %1;padding:3px 8px;}"
    )
            .arg (
                colors ().line.name (),
                colors ().field.name (),
                colors ().dark ? "#1E2128" : "#F7F9FC",
                colors ().raised.name ()
            ) );
    layout->addWidget ( files, 1 );
    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy ( QFormLayout::AllNonFixedFieldsGrow );
    form->setHorizontalSpacing ( 20 );
    auto* mode = new ComboBox;
    mode->setObjectName ( "batchMode" );
    mode->addItems ( { "智能解压", "分别解压到同名文件夹", "直接解压到目标目录", "仅测试完整性" } );
    mode->setCurrentIndex (
        operation == "--check"   ? Check
        : operation == "--here"  ? Here
        : operation == "--named" ? Named
                                 : Smart
    );
    form->addRow ( "操作", mode );
    auto* row  = new QHBoxLayout;
    auto* path = new QLineEdit;
    path->setObjectName ( "batchPath" );
    path->setPlaceholderText ( "留空时，分别解压到各压缩包所在目录" );
    path->setClearButtonEnabled ( true );
    auto* browse = button ( "浏览…" );
    row->addWidget ( path, 1 );
    row->addWidget ( browse );
    form->addRow ( "输出位置", row );
    auto* policy = new ComboBox;
    policy->addItems ( { "自动重命名，保留两份", "跳过已存在的文件" } );
    policy->setCurrentIndex ( prefs.number ( "conflict" ) == 1 ? 1 : 0 );
    form->addRow ( "遇到同名", policy );
    layout->addLayout ( form );
    auto* note = new QLabel ( "分卷文件只需添加第一卷。批量解压保留原始压缩包。" );
    note->setObjectName ( "muted" );
    note->setWordWrap ( true );
    layout->addWidget ( note );
    auto* bottom  = new QHBoxLayout;
    auto* packAll = button ( "重新打包…" );
    auto *go = button ( "开始解压", true ), *close = button ( "关闭" );
    go->setObjectName ( "batchRun" );
    go->setDefault ( true );
    bottom->addWidget ( packAll );
    bottom->addStretch ();
    bottom->addWidget ( go );
    bottom->addWidget ( close );
    layout->addLayout ( bottom );
    auto inputs = [ & ]
    {
        QStringList list;
        for ( int i = 0; i < files->topLevelItemCount (); ++i )
            list.append ( files->topLevelItem ( i )->data ( 0, Qt::UserRole ).toString () );
        return list;
    };
    auto refresh = [ & ]
    {
        const bool check = mode->currentIndex () == Check;
        const int  n     = files->topLevelItemCount ();
        title->setText ( QString ( "已选 %1 个压缩文件" ).arg ( n ) );
        remove->setEnabled ( !files->selectedItems ().isEmpty () );
        go->setEnabled ( n > 0 );
        packAll->setEnabled ( n > 0 );
        path->setEnabled ( !check );
        browse->setEnabled ( !check );
        policy->setEnabled ( !check );
        go->setText ( check ? "开始测试" : "开始解压" );
    };
    auto addItems = [ & ] ( const QStringList& list )
    {
        const auto    old = inputs ();
        QSet<QString> known;
        auto          key = [] ( const QString& p )
        {
#ifdef Q_OS_WIN
            return p.toCaseFolded ();
#else
            return p;
#endif
        };
        for ( const auto& p : old )
            known.insert ( key ( p ) );
        for ( const auto& p : list )
        {
            QFileInfo  f ( p );
            const auto absolute = f.absoluteFilePath ();
            if ( !f.isFile () || known.contains ( key ( absolute ) ) )
                continue;
            known.insert ( key ( absolute ) );
            auto* item = new QTreeWidgetItem ( files, { f.fileName (), formatSize ( f.size () ), "等待处理" } );
            item->setIcon ( 0, icon ( Glyph::Zip, 18 ) );
            item->setData ( 0, Qt::UserRole, absolute );
            item->setToolTip ( 0, QDir::toNativeSeparators ( absolute ) );
            item->setTextAlignment ( 1, Qt::AlignRight | Qt::AlignVCenter );
        }
        refresh ();
    };
    addItems ( paths );
    bool repack = false;
    connect (
        append,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            addItems ( QFileDialog::getOpenFileNames ( &dialog, "选择压缩文件", {}, archiveFilter () ) );
        }
    );
    connect (
        remove,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            const auto selected = files->selectedItems ();
            qDeleteAll ( selected );
            refresh ();
        }
    );
    connect ( files, &QTreeWidget::itemSelectionChanged, &dialog, refresh );
    connect (
        files,
        &QTreeWidget::itemDoubleClicked,
        &dialog,
        [ & ] ( QTreeWidgetItem* item, int )
        {
            const auto dir = item->data ( 2, Qt::UserRole ).toString ();
            if ( !dir.isEmpty () )
                showFolder ( &dialog, dir );
        }
    );
    connect ( mode, &QComboBox::currentIndexChanged, &dialog, refresh );
    connect (
        browse,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            const auto folder = QFileDialog::getExistingDirectory ( &dialog, "选择输出位置", path->text () );
            if ( !folder.isEmpty () )
                path->setText ( QDir::toNativeSeparators ( folder ) );
        }
    );
    connect ( close, &QPushButton::clicked, &dialog, &QDialog::reject );
    connect (
        packAll,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            paths  = inputs ();
            repack = true;
            dialog.accept ();
        }
    );
    connect (
        go,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            const auto    operation = static_cast<Task> ( mode->currentIndex () );
            const QString folder =
                operation == Check ? QString () : QDir::fromNativeSeparators ( path->text ().trimmed () );
            if ( !folder.isEmpty ()
                 && ( !QDir::isAbsolutePath ( folder )
                      || ( QFileInfo::exists ( folder ) && !QFileInfo ( folder ).isDir () ) ) )
            {
                note->setText ( "请指定完整文件夹路径，或留空使用各自所在目录。" );
                path->setFocus ();
                return;
            }
            const auto list = inputs ();
            if ( list.isEmpty () )
                return;
            const bool smartSingle = prefs.enabled ( "smartSingle" ), scan = prefs.enabled ( "scanFirst" );
            const bool macNfc      = prefs.enabled ( "zipMacNfc" );
            const auto conflict    = policy->currentIndex () == 1 ? Conflict::Skip : Conflict::Rename;
            const int  codepage    = codePages ().value ( prefs.number ( "codeIndex" ) );
            const int  n           = int ( list.size () );
            const int  cores       = std::max ( 1, QThread::idealThreadCount () );
            const int  workers     = n >= 2 ? std::clamp ( std::min ( n, cores / 2 ), 2, 8 ) : 1;
            const int  userThreads = prefs.number ( "threads" );
            const int  budget      = std::max ( 1, cores / workers );
            const int  perThreads  = ( userThreads > 0 && userThreads < budget ) ? userThreads : budget;

            QList<std::optional<Outcome>> committed ( n );
            int                           retryIndex = -1;
            QString                       secret;
            const auto                    caption = operation == Check ? "批量测试" : "批量解压";
            auto                          normKey = [] ( const QString& p )
            {
                const QString clean = QDir::cleanPath ( QFileInfo ( p ).absoluteFilePath () );
#ifdef Q_OS_WIN
                return clean.toCaseFolded ();
#else
                return clean;
#endif
            };
            // runJob may retry after a password prompt. Committed results persist across
            // retries so no finished archive is extracted twice, and running workers always
            // drain cleanly before any Error::Password or Error::Cancelled propagates out.
            const bool complete = runJob (
                &dialog,
                prefs,
                caption,
                [ & ] ( Engine& engine )
                {
                    const auto baseShow      = engine.progress;
                    const auto baseCancelled = engine.cancelled;
                    const auto templateEng   = engine;

                    QList<int> pending;
                    pending.reserve ( n );
                    for ( int i = 0; i < n; ++i )
                        if ( !committed.at ( i ).has_value () )
                            pending.append ( i );
                    if ( pending.isEmpty () )
                        return;

                    // Pre-pass password supplied for the single archive that requested it.
                    QString   retrySecret;
                    const int secretTarget = retryIndex;
                    if ( secretTarget >= 0 )
                    {
                        retrySecret = secret;
                        secret.clear ();
                        retryIndex = -1;
                    }

                    std::atomic_int cursor{ 0 };
                    std::atomic_int doneCount{ 0 };
                    for ( int i = 0; i < n; ++i )
                        if ( committed.at ( i ).has_value () )
                            doneCount.fetch_add ( 1, std::memory_order_relaxed );
                    std::atomic_bool stopLaunching{ false };
                    std::vector<int> percents ( n, 0 );
                    for ( int i = 0; i < n; ++i )
                        if ( committed.at ( i ).has_value () )
                            percents[ i ] = 100;

                    std::mutex                                  stateMutex;
                    QHash<QString, std::shared_ptr<std::mutex>> targetLocks;
                    std::optional<Error>                        passwordError;
                    int                                         passwordIdx = -1;
                    std::optional<Error>                        fatalError;

                    auto reportOverall = [ & ] ( int idx, int pct, const QString& label )
                    {
                        int overall  = 0;
                        int finished = 0;
                        {
                            std::lock_guard guard ( stateMutex );
                            percents[ idx ] = std::clamp ( pct, 0, 100 );
                            qint64 sum      = 0;
                            for ( int v : percents )
                                sum += v;
                            overall  = int ( sum / std::max ( 1, n ) );
                            finished = doneCount.load ( std::memory_order_relaxed );
                        }
                        if ( baseShow )
                            baseShow ( overall, QString ( "[%1/%2] %3" ).arg ( finished ).arg ( n ).arg ( label ) );
                    };

                    auto runOne = [ & ] ( int i )
                    {
                        const auto&     source = list.at ( i );
                        const QFileInfo file ( source );
                        const QString   fileLabel  = file.fileName ();
                        const QString   itemSecret = ( i == secretTarget ) ? retrySecret : QString{};

                        Engine local    = templateEng;
                        local.threads   = workers > 1 ? perThreads : templateEng.threads;
                        local.cancelled = [ & ]
                        {
                            return ( baseCancelled && baseCancelled () )
                                || stopLaunching.load ( std::memory_order_acquire );
                        };
                        local.progress = [ &reportOverall, i, &fileLabel ] ( int percent, const QString& text )
                        {
                            reportOverall ( i, percent, text.isEmpty () ? fileLabel : fileLabel + "   " + text );
                        };

                        if ( local.cancelled () )
                        {
                            stopLaunching.store ( true, std::memory_order_release );
                            return;
                        }
                        local.progress ( 0, {} );
                        Outcome outcome;
                        try
                        {
                            const auto archive =
                                local.open ( source, itemSecret, supportsZipCodepage ( source ) ? codepage : 0 );
                            if ( operation == Check )
                            {
                                local.test ( archive, itemSecret );
                                outcome.detail = "测试通过";
                            }
                            else
                            {
                                const auto root = folder.isEmpty () ? file.absolutePath () : folder;
                                const bool makeDir =
                                    operation == Named
                                    || ( operation == Smart
                                         && archive.extractTo ( true, smartSingle ) != file.absolutePath () );
                                const auto target = makeDir ? QDir ( root ).filePath ( archive.stem () ) : root;
                                std::shared_ptr<std::mutex> targetLock;
                                {
                                    std::lock_guard guard ( stateMutex );
                                    auto&           slot = targetLocks[ normKey ( target ) ];
                                    if ( !slot )
                                        slot = std::make_shared<std::mutex> ();
                                    targetLock = slot;
                                }
                                std::lock_guard extractGuard ( *targetLock );
                                if ( local.cancelled () )
                                    throw Error{ "操作已取消。", {}, Error::Cancelled };
                                const auto done =
                                    local.extract ( archive, { target, {}, conflict, scan, macNfc }, itemSecret );
                                outcome.directory = target;
                                outcome.detail    = QString ( "已解压 %1 个" ).arg ( done.written );
                                if ( done.skipped )
                                    outcome.detail += QString ( "，跳过 %1 个" ).arg ( done.skipped );
                                if ( done.renamed )
                                    outcome.detail += QString ( "，重命名 %1 个" ).arg ( done.renamed );
                            }
                        }
                        catch ( const Error& error )
                        {
                            if ( error.type == Error::Password )
                            {
                                std::lock_guard guard ( stateMutex );
                                if ( !passwordError || i < passwordIdx )
                                {
                                    passwordIdx   = i;
                                    passwordError = Error{ fileLabel + "\n" + error.message, error.detail, error.type };
                                }
                                stopLaunching.store ( true, std::memory_order_release );
                                return;
                            }
                            if ( error.type != Error::General )
                            {
                                std::lock_guard guard ( stateMutex );
                                if ( !fatalError )
                                    fatalError = error;
                                stopLaunching.store ( true, std::memory_order_release );
                                return;
                            }
                            outcome.failed = true;
                            outcome.detail = error.message;
                            if ( !error.detail.isEmpty () )
                                outcome.detail += "\n" + error.detail;
                        }
                        {
                            std::lock_guard guard ( stateMutex );
                            committed[ i ] = outcome;
                            doneCount.fetch_add ( 1, std::memory_order_relaxed );
                        }
                        reportOverall ( i, 100, fileLabel + "   " + outcome.detail.section ( '\n', 0, 0 ) );
                    };

                    const int poolSize = std::min ( workers, int ( pending.size () ) );
                    if ( poolSize <= 1 )
                    {
                        for ( int idx : pending )
                        {
                            if ( stopLaunching.load ( std::memory_order_acquire ) )
                                break;
                            runOne ( idx );
                        }
                    }
                    else
                    {
                        std::vector<std::jthread> pool;
                        pool.reserve ( poolSize );
                        for ( int w = 0; w < poolSize; ++w )
                        {
                            pool.emplace_back (
                                [ & ]
                                {
                                    for ( ;; )
                                    {
                                        if ( stopLaunching.load ( std::memory_order_acquire ) )
                                            return;
                                        const int slot = cursor.fetch_add ( 1, std::memory_order_relaxed );
                                        if ( slot >= pending.size () )
                                            return;
                                        runOne ( pending.at ( slot ) );
                                    }
                                }
                            );
                        }
                    }

                    // Pool has drained completely before checking deferred exceptions.
                    if ( passwordError )
                    {
                        retryIndex = passwordIdx;
                        throw *passwordError;
                    }
                    if ( fatalError )
                        throw *fatalError;
                },
                &secret
            );
            int failed = 0, finishedCount = 0;
            for ( int i = 0; i < list.size (); ++i )
            {
                auto*      item   = files->topLevelItem ( i );
                const bool done   = committed.at ( i ).has_value ();
                const auto result = done ? *committed.at ( i ) : Outcome{ "未完成", {}, false };
                if ( done )
                    ++finishedCount;
                if ( result.failed )
                    ++failed;
                item->setText ( 2, result.detail.section ( '\n', 0, 0 ) );
                item->setToolTip (
                    2,
                    result.directory.isEmpty () ? result.detail
                                                : result.detail + "\n" + QDir::toNativeSeparators ( result.directory )
                );
                item->setData ( 2, Qt::UserRole, result.directory );
                item->setForeground (
                    2,
                    result.failed ? QColor ( colors ().dark ? "#ff9a8e" : "#a22c20" ) : colors ().text
                );
            }
            const QString msg = QString ( "%1    成功 %2 个，失败 %3 个，未完成 %4 个。" )
                                    .arg ( complete ? "处理结束" : "已停止" )
                                    .arg ( finishedCount - failed )
                                    .arg ( failed )
                                    .arg ( list.size () - finishedCount );
            note->setText (
                msg + ( operation != Check && finishedCount > failed ? "双击成功的项目可打开输出目录。" : "" )
            );
            statusBar ()->showMessage ( msg, 6500 );
            close->setDefault ( true );
        }
    );
    dialog.exec ();
    if ( repack )
        pack ( paths );
}
} // namespace az
