#include "dialogs.h"
#include "jobs.h"
#include "window.h"

#include <algorithm>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QStatusBar>
#include <QTreeWidget>
#include <QVBoxLayout>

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
    files->setSelectionMode ( QAbstractItemView::ExtendedSelection );
    files->header ()->setStretchLastSection ( false );
    files->header ()->setSectionResizeMode ( 0, QHeaderView::Stretch );
    files->setColumnWidth ( 1, 115 );
    files->setColumnWidth ( 2, 225 );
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
            const bool     smartSingle = prefs.enabled ( "smartSingle" ), scan = prefs.enabled ( "scanFirst" );
            const auto     conflict = policy->currentIndex () == 1 ? Conflict::Skip : Conflict::Rename;
            const int      codepage = codePages ().value ( prefs.number ( "codeIndex" ) );
            QList<Outcome> results;
            QString        secret;
            const auto     caption = operation == Check ? "批量测试" : "批量解压";
            // runJob may retry after a password prompt. Keep committed entries outside
            // that loop, so a retry cannot extract an earlier archive a second time.
            const bool complete = runJob (
                &dialog,
                prefs,
                caption,
                [ & ] ( Engine& engine )
                {
                    const auto show = engine.progress;
                    for ( int i = int ( results.size () ); i < list.size (); ++i )
                    {
                        if ( engine.cancelled () )
                            throw Error{ "操作已取消。", {}, Error::Cancelled };
                        const auto&     source = list.at ( i );
                        const QFileInfo file ( source );
                        const auto      prefix =
                            QString ( "%1 / %2   %3" ).arg ( i + 1 ).arg ( list.size () ).arg ( file.fileName () );
                        engine.progress = [ show, prefix, i, n = list.size () ] ( int percent, const QString& text )
                        {
                            show (
                                int ( ( qint64 ( i ) * 100 + std::clamp ( percent, 0, 100 ) ) / n ),
                                prefix + "   " + text
                            );
                        };
                        engine.progress ( 0, {} );
                        Outcome outcome;
                        try
                        {
                            const auto archive = engine.open (
                                source,
                                secret,
                                source.endsWith ( ".zip", Qt::CaseInsensitive ) ? codepage : 0
                            );
                            if ( operation == Check )
                            {
                                engine.test ( archive, secret );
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
                                const auto done   = engine.extract ( archive, { target, {}, conflict, scan }, secret );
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
                                throw Error{ file.fileName () + "\n" + error.message, error.detail, error.type };
                            if ( error.type != Error::General )
                                throw;
                            outcome.failed = true;
                            outcome.detail = error.message;
                            if ( !error.detail.isEmpty () )
                                outcome.detail += "\n" + error.detail;
                        }
                        results.append ( outcome );
                        secret.clear ();
                        engine.progress ( 100, outcome.detail );
                    }
                },
                &secret
            );
            int failed = 0;
            for ( int i = 0; i < list.size (); ++i )
            {
                auto*      item   = files->topLevelItem ( i );
                const auto result = results.value ( i, Outcome{ "未完成", {}, false } );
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
                                    .arg ( results.size () - failed )
                                    .arg ( failed )
                                    .arg ( list.size () - results.size () );
            note->setText (
                msg + ( operation != Check && results.size () > failed ? "双击成功的项目可打开输出目录。" : "" )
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
