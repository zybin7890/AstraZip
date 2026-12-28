#include "window.h"

#include "../updates.h"
#include "dialogs.h"
#include "jobs.h"
#include "navigator.h"

#include <algorithm>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QScreen>
#include <QShortcut>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyleOptionMenuItem>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>

namespace az
{
namespace
{
// Keep QMenu's keyboard navigation, hit testing and platform popup behaviour.
// Qt's stylesheet style left-aligns the shortcut column. Lay out the full
// labels as usual, then paint the hints against the trailing edge.
class ArchiveMenu final : public QMenu
{
    const QIcon tick     = az::icon ( Glyph::Check, 14 );
    bool        painting = false;
    void        initStyleOption ( QStyleOptionMenuItem* option, const QAction* action ) const override
    {
        QMenu::initStyleOption ( option, action );
        if ( painting )
        {
            const auto tab = option->text.indexOf ( '\t' );
            if ( tab >= 0 )
                option->text.truncate ( tab );
            option->checked = false;
        }
    }
    void paintEvent ( QPaintEvent* event ) override
    {
        {
            QScopedValueRollback guard ( painting, true );
            QMenu::paintEvent ( event );
        }
        QPainter p ( this );
        for ( auto* action : actions () )
        {
            const auto area = actionGeometry ( action );
            if ( !area.isValid () || action->isSeparator () )
                continue;
            if ( action->isChecked () )
                tick.paint ( &p, area.left () + 5, area.center ().y () - 7, 14, 14 );
            QStyleOptionMenuItem item;
            QMenu::initStyleOption ( &item, action );
            const auto tab = item.text.indexOf ( '\t' );
            if ( tab < 0 )
                continue;
            p.setFont ( item.font );
            p.setPen (
                action->isEnabled () ? colors ().text : palette ().color ( QPalette::Disabled, QPalette::Text )
            );
            p.drawText ( area.adjusted ( 0, 0, -17, 0 ), Qt::AlignRight | Qt::AlignVCenter, item.text.mid ( tab + 1 ) );
        }
    }

public:
    explicit ArchiveMenu ( QWidget* parent )
        : QMenu ( parent )
    {
        setObjectName ( "archiveContextMenu" );
        setStyleSheet ( "QMenu {padding:1px 5px;} QMenu::item {padding:4px 42px 4px 17px; border-radius:5px;}" );
    }
};

QString native ( const QString& path )
{
    return QDir::toNativeSeparators ( path );
}
QString nativeViewer ()
{
#ifdef Q_OS_WIN
    auto root = QCoreApplication::applicationDirPath ();
    for (
        const auto& file :
        { root + "/AstraView.exe", root + "/../AstraView/AstraView.exe", root + "/../View/AstraView.exe" }
    )
        if ( QFileInfo ( file ).isFile () )
            return file;
    return {};
#else
    for ( const auto* name : { "astraview", "AstraView" } )
    {
        const auto bundled = QCoreApplication::applicationDirPath () + "/" + name;
        if ( QFileInfo ( bundled ).isExecutable () )
            return bundled;
        const auto installed = QStandardPaths::findExecutable ( name );
        if ( !installed.isEmpty () )
            return installed;
    }
    return {};
#endif
}
bool pictureFile ( const QString& file )
{
    return QStringLiteral ( " png jpg jpeg webp bmp tif tiff heic avif gif ico jxl " )
        .contains ( " " + QFileInfo ( file ).suffix ().toLower () + " " );
}
bool isDocument ( const QString& file )
{
    static const QStringList types{ "pdf", "txt", "csv", "docx", "xlsx", "pptx", "md", "rtf" };
    return types.contains ( QFileInfo ( file ).suffix (), Qt::CaseInsensitive );
}
bool canOpenExternally ( const QString& file )
{
    // Never dispatch arbitrary archive members as commands. External viewing
    // is opt-in and restricted to ordinary document, picture and media formats.
    return isDocument ( file ) || pictureFile ( file )
        || QStringLiteral ( " wav mp3 flac ogg mp4 mkv avi mov " )
               .contains ( " " + QFileInfo ( file ).suffix ().toLower () + " " );
}
} // namespace

Window::Window ( const QString& file )
    : prefs ( file )
{
    setObjectName ( "astraZip" );
    applyTheme ( prefs );
    setWindowTitle ( "AstraZip" );
    setAcceptDrops ( true );
    setMinimumSize ( 612, 376 );
    resize ( 806, 565 );
    if ( prefs.enabled ( "rememberWindow", true ) )
        restoreGeometry ( prefs.get ( "geometry" ).toByteArray () );
    buildUi ();
    shortcuts ();
    start ( true );
}
bool Window::ready () const
{
    return !archive.path.isEmpty () && stack->currentWidget () == browser;
}
QString Window::outerDirectory () const
{
    return QFileInfo ( back.isEmpty () ? archive.path : back.first ().archive.path ).absolutePath ();
}
QString Window::displayPath () const
{
    QString path;
    for ( const auto& frame : back )
    {
        path += path.isEmpty () ? frame.archive.path : frame.archive.name ();
        path += '/';
        if ( !frame.folder.isEmpty () )
            path += frame.folder + '/';
    }
    return path + ( path.isEmpty () ? archive.path : archive.name () );
}

void Window::buildUi ()
{
    menuBar ()->setNativeMenuBar ( false );
#ifdef Q_OS_WIN
    menuBar ()->setFixedHeight ( std::max ( 22, menuBar ()->fontMetrics ().height () + 5 ) );
#else
    // Linux CJK fonts may need a taller line. Qt hides actions clipped by the bar.
    menuBar ()->setMinimumHeight ( 22 );
#endif
    auto* file      = menuBar ()->addMenu ( "文件(&F)" );
    auto* edit      = menuBar ()->addMenu ( "编辑(&E)" );
    auto* search    = menuBar ()->addMenu ( "查找(&I)" );
    auto* options   = menuBar ()->addMenu ( "选项(&O)" );
    auto* view      = menuBar ()->addMenu ( "视图(&V)" );
    auto* utilities = menuBar ()->addMenu ( "工具(&T)" );
    auto* help      = menuBar ()->addMenu ( "帮助(&H)" );
    auto  command   = [ & ] ( QMenu* menu, QString id, QString label, QString shortcut, auto func )
    {
        auto* action = menu->addAction ( label );
        action->setObjectName ( "act-" + id );
        commands.insert ( id, action );
        if ( !shortcut.isEmpty () )
            action->setShortcut ( QKeySequence ( shortcut ) );
        connect ( action, &QAction::triggered, this, func );
        return action;
    };
    auto toggle = [ & ] ( QMenu* menu, QString name, QString title, QString key, bool fallback )
    {
        auto* action = command (
            menu,
            name,
            title,
            key,
            [ this, name ] ( bool value )
            {
                prefs.set ( name, value );
                applyOptions ();
            }
        );
        action->setCheckable ( true );
        action->setChecked ( prefs.enabled ( name, fallback ) );
        return action;
    };
    auto* open = command (
        file,
        "open",
        "打开压缩文件(&O)",
        "Ctrl+O",
        [ this ]
        {
            openPicker ();
        }
    );
    history = file->addMenu ( "最近的文件" );
    connect ( history, &QMenu::aboutToShow, this, &Window::updateHistory );
    command (
        file,
        "close",
        "关闭压缩文件(&C)",
        "F4",
        [ this ]
        {
            closeArchive ();
        }
    );
    file->addSeparator ();
    auto* create = command (
        file,
        "new",
        "新建压缩文件(&N)",
        "Ctrl+N",
        [ this ]
        {
            pack ();
        }
    );
    command (
        file,
        "window",
        "新建程序窗口",
        "Ctrl+Shift+N",
        [ this ]
        {
            newWindow ();
        }
    );
    command (
        file,
        "saveAs",
        "另存为...",
        "Ctrl+Shift+A",
        [ this ]
        {
            pack ( {}, true );
        }
    );
    command (
        file,
        "deleteArchive",
        "删除压缩文件",
        "Ctrl+Del",
        [ this ]
        {
            trashArchive ();
        }
    );
    command (
        file,
        "containing",
        "打开压缩文件位置",
        "",
        [ this ]
        {
            openFolder ();
        }
    );
    file->addSeparator ();
    auto* test = command (
        file,
        "test",
        "测试压缩文件(&T)",
        "Ctrl+T",
        [ this ]
        {
            testArchive ();
        }
    );
    auto* scan = command (
        file,
        "scan",
        "扫描压缩包中的恶意软件",
        "Ctrl+I",
        [ this ]
        {
            scanArchive ();
        }
    );
    auto* extract = command (
        file,
        "extract",
        "解压文件(&E)",
        "Ctrl+E",
        [ this ]
        {
            extractDialog ();
        }
    );
    command (
        file,
        "batch",
        "批量解压与测试…",
        "Ctrl+Shift+E",
        [ this ]
        {
            batch ( QFileDialog::getOpenFileNames ( this, "选择压缩文件", {}, archiveFilter () ) );
        }
    );
    extractMenu = file->addMenu ( "直接解压" );
    command (
        extractMenu,
        "smart",
        "智能解压到此处",
        "Ctrl+Shift+S",
        [ this ]
        {
            runArchiveCommand ( "smart" );
        }
    );
    command (
        extractMenu,
        "here",
        "解压到此处",
        "Ctrl+Shift+C",
        [ this ]
        {
            runArchiveCommand ( "here" );
        }
    );
    command (
        extractMenu,
        "same",
        "解压到“压缩文件名”文件夹",
        "",
        [ this ]
        {
            runArchiveCommand ( "named" );
        }
    );
    extractMenu->addSeparator ();
    command (
        extractMenu,
        "desktop",
        "解压到桌面",
        "",
        [ this ]
        {
            runArchiveCommand ( "desktop" );
        }
    );
    command (
        extractMenu,
        "smartDesktop",
        "智能解压到桌面",
        "",
        [ this ]
        {
            runArchiveCommand ( "smartDesktop" );
        }
    );
    file->addSeparator ();
    command (
        file,
        "quit",
        "退出(&X)",
        "Ctrl+W",
        [ this ]
        {
            close ();
        }
    );

    command (
        edit,
        "rename",
        "重命名文件(&R)",
        "F2",
        [ this ]
        {
            rename ( false );
        }
    );
    auto* addAction = command (
        edit,
        "add",
        "添加文件(&A)",
        "Ins",
        [ this ]
        {
            add ( getInputs ( this ) );
        }
    );
    command (
        edit,
        "folder",
        "新建文件夹",
        "Ctrl+Shift+F",
        [ this ]
        {
            rename ( true );
        }
    );
    auto* remove = command (
        edit,
        "remove",
        "删除文件(&D)",
        "Del",
        [ this ]
        {
            removeFiles ();
        }
    );
    command (
        edit,
        "commentEdit",
        "压缩文件注释...",
        "",
        [ this ]
        {
            editComment ();
        }
    );
    edit->addSeparator ();
    command (
        edit,
        "preview",
        "预览 / 编辑",
        "F3",
        [ this ]
        {
            previewSelection ();
        }
    );
    command (
        edit,
        "external",
        "使用关联的程序打开",
        "",
        [ this ]
        {
            const auto list = nav->selection ();
            if ( list.size () == 1 )
                activate ( list.first (), OpenMode::External );
        }
    );
    command (
        edit,
        "select",
        "全部选择",
        "Ctrl+A",
        [ this ]
        {
            nav->selectAll ();
        }
    );
    command (
        edit,
        "copy",
        "将文件复制到剪贴板",
        "Ctrl+C",
        [ this ]
        {
            copyFiles ();
        }
    );
    command (
        edit,
        "paste",
        "从剪贴板粘贴文件",
        "Ctrl+V",
        [ this ]
        {
            const auto files = localPaths ( QApplication::clipboard ()->mimeData () );
            if ( files.isEmpty () )
                report ( this, "从剪贴板粘贴文件", "剪贴板中没有本地文件或文件夹。" );
            else
                add ( files );
        }
    );
    command (
        edit,
        "copyNames",
        "将完整路径复制到剪贴板中",
        "Ctrl+Shift+P",
        [ this ]
        {
            copyNames ();
        }
    );
    command (
        search,
        "find",
        "查找文件(&I)",
        "Ctrl+F",
        [ this ]
        {
            find ();
        }
    );

    command (
        options,
        "settings",
        "设置(&S)",
        "F5",
        [ this ]
        {
            showSettings ();
        }
    );
    command (
        options,
        "assoc",
        "文件关联...",
        "",
        [ this ]
        {
            showSettings ( 1 );
        }
    );
    command (
        options,
        "shell",
        "资源管理器自定义菜单...",
        "",
        [ this ]
        {
            showSettings ( 2 );
        }
    );
    options->addSeparator ();
    command (
        options,
        "passwords",
        "密码管理器...",
        "",
        [ this ]
        {
            showPasswords ( this );
        }
    );

    auto* goHome = command (
        view,
        "home",
        "启动画面",
        "F6",
        [ this ]
        {
            if ( !archive.path.isEmpty () )
                start ( ready () );
            else
                start ( true );
        }
    );
    goHome->setCheckable ( true );
    toggle ( view, "tree", "树形目录", "F7", true );
    toggle ( view, "comment", "压缩文件注释", "F8", false );
    toggle ( view, "imagePreview", "图像预览", "", true );
    toggle ( view, "status", "状态栏", "", true );
    auto* toolbarMenu = view->addMenu ( "工具栏" );
    auto  menuGroup   = [ & ] ( QMenu* menu, const QStringList& items, QString key, auto changed )
    {
        auto* group = new QActionGroup ( menu );
        int   i     = 0;
        for ( const auto& label : items )
        {
            auto* action = menu->addAction ( label );
            group->addAction ( action );
            action->setCheckable ( true );
            commands.insert ( key + QString::number ( i ), action );
            action->setObjectName ( "act-" + key + QString::number ( i ) );
            action->setChecked ( i == prefs.number ( key ) );
            connect (
                action,
                &QAction::triggered,
                this,
                [ changed, i ]
                {
                    changed ( i );
                }
            );
            ++i;
        }
    };
    menuGroup (
        toolbarMenu,
        { "大", "小", "隐藏" },
        "toolbar",
        [ this ] ( int i )
        {
            prefs.set ( "toolbar", i );
            applyOptions ();
        }
    );
    toolbarMenu->addSeparator ();
    command (
        toolbarMenu,
        "custom",
        "工具栏按钮设置...",
        "",
        [ this ]
        {
            customize ();
        }
    );
    displayMenu = view->addMenu ( "视图样式" );
    menuGroup (
        displayMenu,
        { "详细信息", "列表", "图标", "大图标" },
        "view",
        [ this ] ( int i )
        {
            changeView ( i );
        }
    );
    auto* columns = view->addMenu ( "列设置" );
    connect (
        columns,
        &QMenu::aboutToShow,
        this,
        [ this, columns ]
        {
            columns->clear ();
            nav->fillColumnMenu ( columns );
        }
    );
    auto* top = command (
        view,
        "top",
        "置顶",
        "",
        [ this ] ( bool checked )
        {
            toggleTop ( checked );
        }
    );
    top->setCheckable ( true );
    command (
        view,
        "theme",
        "颜色设置...",
        "",
        [ this ]
        {
            showSettings ( 5 );
        }
    );
    codeMenu = view->addMenu ( "代码页" );
    connect (
        codeMenu,
        &QMenu::aboutToShow,
        this,
        [ this ]
        {
            codeMenu->clear ();
            const auto pages = codePages ();
            const auto names = codePageNames ();
            for ( int i = 0; i < pages.size (); ++i )
            {
                auto* action = codeMenu->addAction ( names[ i ] );
                action->setCheckable ( true );
                const int cp = pages[ i ];
                action->setChecked ( archive.codepage == cp );
                connect (
                    action,
                    &QAction::triggered,
                    this,
                    [ this, cp ]
                    {
                        if ( cp != archive.codepage )
                            openFile ( archive.path, cp, password, nav->directory () );
                    }
                );
            }
        }
    );
    command (
        utilities,
        "repair",
        "修复压缩包...",
        "",
        [ this ]
        {
            repair ();
        }
    );
    command (
        utilities,
        "hash",
        "校验和信息...",
        "",
        [ this ]
        {
            showDigest ( this, prefs, ready () ? archive.path : QString{} );
        }
    );
    command (
        utilities,
        "otherHash",
        "计算其他文件校验和...",
        "",
        [ this ]
        {
            showDigest ( this, prefs, {} );
        }
    );
    command (
        help,
        "about",
        "关于 AstraZip(&A)",
        "F1",
        [ this ]
        {
            showInfo (
                this,
                "关于 AstraZip",
                "AstraZip  " + QCoreApplication::applicationVersion ()
                    + "\n\n压缩文件管理器\n"
                      "内置 ZIP、ALZ、EGG、ASAR、UUEncode 读取器，使用 libdeflate 1.27 和 7-Zip 解码。\n"
                      "使用 Qt "
                    + QString::fromLatin1 ( qVersion () )
                    + " 构建。\n\n"
                      "编解码器位置\n"
                    + native ( Engine::executable () )
            );
        }
    );
    command (
        help,
        "guide",
        "帮助页面(&G)",
        "",
        [ this ]
        {
            showGuide ( this );
        }
    );
    auto* updates = command (
        help,
        "checkForUpdates",
        "检查更新…",
        "",
        [ this ]
        {
            AstraUpdates::check ( this, prefs.enabled ( "previewUpdates" ) );
        }
    );
    updates->setObjectName ( "checkForUpdates" );
    updates->setToolTip ( "检查 GitHub 上的 AstraZip 版本，不会自动下载。" );
    command (
        help,
        "location",
        "打开 AstraZip 安装目录",
        "",
        [ this ]
        {
            showFolder ( this, QCoreApplication::applicationDirPath () );
        }
    );

    stack = new QStackedWidget;
    setCentralWidget ( stack );
    home    = new StartPage ( open, create, history, help );
    browser = new QWidget;
    browser->setObjectName ( "archivePage" );
    auto* layout = new QVBoxLayout ( browser );
    layout->setContentsMargins ( 0, 0, 0, 0 );
    layout->setSpacing ( 0 );
    tools = new Toolbar;
    tools->build (
        open,
        history,
        extract,
        extractMenu,
        create,
        addAction,
        remove,
        test,
        scan,
        displayMenu,
        codeMenu,
        goHome
    );
    layout->addWidget ( tools );
    nav = new Navigator ( prefs );
    layout->addWidget ( nav, 1 );
    stack->addWidget ( home );
    stack->addWidget ( browser );
    auto* strip = statusBar ();
    strip->setFixedHeight ( 29 );
    strip->setSizeGripEnabled ( true );
    auto tool = [ & ] ( Glyph g, QString hint, auto fn )
    {
        auto* b = new QToolButton;
        b->setIcon ( icon ( g, 16, colors ().subdued ) );
        b->setIconSize ( { 16, 16 } );
        b->setToolTip ( hint );
        b->setAccessibleName ( hint );
        b->setFixedSize ( 24, 23 );
        connect ( b, &QToolButton::clicked, this, fn );
        strip->addPermanentWidget ( b );
        return b;
    };
    detailToggle = tool (
        Glyph::View,
        "详细信息",
        [ this ]
        {
            changeView ( 0 );
        }
    );
    iconToggle = tool (
        Glyph::Gallery,
        "大图标",
        [ this ]
        {
            changeView ( 3 );
        }
    );
    detailToggle->setCheckable ( true );
    iconToggle->setCheckable ( true );
    location = tool (
        Glyph::ArchiveLocation,
        "打开压缩文件位置",
        [ this ]
        {
            openFolder ();
        }
    );
    summary = new QLabel;
    summary->setObjectName ( "archiveSummary" );
    summary->setTextFormat ( Qt::PlainText );
    auto* gap = new QWidget;
    gap->setFixedWidth ( 14 );
    strip->addPermanentWidget ( gap );
    strip->addPermanentWidget ( summary );
    connect (
        nav,
        &Navigator::activated,
        this,
        [ this ] ( QString path )
        {
            activate ( path );
        }
    );
    connect ( nav, &Navigator::selectionUpdated, this, &Window::updateState );
    connect ( nav, &Navigator::contextRequested, this, &Window::fileMenu );
    connect (
        nav,
        &Navigator::dragRequested,
        this,
        [ this ]
        {
            copyFiles ( true );
        }
    );
    connect (
        nav,
        &Navigator::modeChanged,
        this,
        [ this ] ( int mode )
        {
            detailToggle->setChecked ( mode == 0 );
            iconToggle->setChecked ( mode == 3 );
            if ( auto* item = commands.value ( "view" + QString::number ( mode ) ) )
                item->setChecked ( true );
        }
    );
    applyOptions ();
}
void Window::shortcuts ()
{
    auto key = [ & ] ( QKeySequence shortcut, auto fn )
    {
        connect ( new QShortcut ( shortcut, this ), &QShortcut::activated, this, fn );
    };
    key ( Qt::Key_Backspace, &Window::goUp );
    for ( auto k : { Qt::Key_Return, Qt::Key_Enter } )
        key (
            k,
            [ this ]
            {
                if ( ready () )
                    nav->selectCurrentFolder ();
            }
        );
    key (
        Qt::Key_Space,
        [ this ]
        {
            if ( ready () && nav->selection ().size () == 1 )
                activate ( nav->selection ().first () );
        }
    );
    key (
        Qt::Key_Escape,
        [ this ]
        {
            if ( !ready () && !archive.path.isEmpty () )
                start ( false );
            else if ( prefs.enabled ( "escape", true ) )
                close ();
        }
    );
    key (
        QKeySequence ( "Ctrl+R" ),
        [ this ]
        {
            if ( ready () )
                openFile ( archive.path, archive.codepage, password, nav->directory () );
        }
    );
}
void Window::applyOptions ()
{
    // Reuse the existing actions so their enablement and confirmation prompts stay intact.
    const bool bandizip = prefs.enabled ( "bandizipShortcuts" );
    auto bind = [ this, bandizip ] ( const QString& name, QList<QKeySequence> layout )
    {
        auto* action = commands[ name ];
        if ( !action->property ( "standardKeys" ).isValid () )
            action->setProperty ( "standardKeys", QVariant::fromValue ( action->shortcuts () ) );
        action->setShortcuts ( bandizip ? layout : action->property ( "standardKeys" ).value<QList<QKeySequence>> () );
    };
    bind ( "saveAs", {} );
    bind ( "top", { QKeySequence ( "Ctrl+Shift+A" ) } );
    bind ( "close", { QKeySequence ( "F4" ), QKeySequence ( "Ctrl+F4" ) } );
    bind ( "remove", { QKeySequence ( "Del" ), QKeySequence ( "Ctrl+D" ) } );
    bind ( "commentEdit", { QKeySequence ( "F9" ), QKeySequence ( "Ctrl+Shift+M" ) } );
    for ( int i = 0; i < 4; ++i )
        bind ( "view" + QString::number ( i ), { QKeySequence ( QString ( "Ctrl+Shift+%1" ).arg ( 4 - i ) ) } );
    for ( const auto* key : { "tree", "comment", "imagePreview", "status" } )
    {
        commands[ key ]->setChecked ( prefs.enabled ( key, QString ( key ) != "comment" ) );
    }
    if ( auto* action = commands.value ( "toolbar" + QString::number ( prefs.number ( "toolbar" ) ) ) )
        action->setChecked ( true );
    detailToggle->setIcon ( icon ( Glyph::View, 16, colors ().subdued ) );
    iconToggle->setIcon ( icon ( Glyph::Gallery, 16, colors ().subdued ) );
    location->setIcon ( icon ( Glyph::ArchiveLocation, 16, colors ().subdued ) );
    tools->setSize ( prefs.number ( "toolbar" ) == 1 );
    tools->setVisible ( prefs.number ( "toolbar" ) != 2 );
    tools->showButtons ( prefs.get ( "hidden" ).toStringList () );
    nav->applyOptions ();
    statusBar ()->setStyleSheet (
        "QStatusBar{background:" + QString ( colors ().dark ? "#353535" : "#f0f0f0" )
        + ";}"
          "QToolButton:checked{background:"
        + colors ().bg.name () + ";border:1px solid " + colors ().line.name () + ";}"
    );
    statusBar ()->setVisible ( ready () && prefs.enabled ( "status", true ) );
    updateState ();
}
void Window::start ( bool show )
{
    stack->setCurrentWidget ( show ? static_cast<QWidget*> ( home ) : browser );
    commands[ "home" ]->setChecked ( show );
    statusBar ()->setVisible ( !show && prefs.enabled ( "status", true ) );
    if ( !show )
        nav->setFocus ();
    updateState ();
}
void Window::updateState ()
{
    if ( !stack || !summary )
        return;
    const bool has      = ready ();
    const bool edit     = has && archive.editable () && back.isEmpty ();
    const auto selected = has ? nav->selection () : QStringList{};
    const bool one      = selected.size () == 1;
    const bool file =
        one && archive.index.contains ( selected.front () ) && !archive.entry ( selected.front () ).folder;
    for (
        auto* key :
        { "saveAs",
            "containing",
            "test",
            "scan",
            "extract",
            "smart",
            "here",
            "same",
            "desktop",
            "smartDesktop",
            "select",
            "find" }
    )
        commands[ key ]->setEnabled ( has );
    for ( auto* key : { "add", "folder", "paste" } )
        commands[ key ]->setEnabled ( edit );
    commands[ "close" ]->setEnabled ( !archive.path.isEmpty () );
    commands[ "deleteArchive" ]->setEnabled ( has && back.isEmpty () );
    commands[ "rename" ]->setEnabled ( edit && one );
    commands[ "remove" ]->setEnabled ( edit && !selected.isEmpty () );
    commands[ "commentEdit" ]->setEnabled ( edit && archive.format == "zip" );
    commands[ "preview" ]->setEnabled ( one );
    commands[ "external" ]->setEnabled ( file && canOpenExternally ( selected.front () ) );
    commands[ "copy" ]->setEnabled ( !selected.isEmpty () && prefs.enabled ( "clipboard", true ) );
    commands[ "copyNames" ]->setEnabled ( !selected.isEmpty () );
    extractMenu->setEnabled ( has );
    codeMenu->setEnabled ( has && ( archive.format == "zip" || archive.alzip ) );
    auto title =
        has ? ( prefs.enabled ( "titlePath", true ) ? native ( displayPath () ) : archive.name () ) + " - AstraZip"
            : QString ( "AstraZip" );
    setWindowTitle ( title );
    updateSummary ();
}
void Window::updateSummary ()
{
    if ( !ready () )
        return;
    const auto files = nav->selection ();
    QString    message;
    if ( files.isEmpty () )
    {
        message = ( archive.adaptive ? QStringLiteral ( "文件: %1, 文件夹: %2, 双层包大小: %3" )
                                     : QStringLiteral ( "文件: %1, 文件夹: %2, 压缩文件大小: %3" ) )
                      .arg ( archive.files )
                      .arg ( archive.folders )
                      .arg ( formatSize ( archive.size ) );
    }
    else
    {
        qint64 n = 0;
        for ( const auto& key : compactSelection ( files ) )
            if ( archive.index.contains ( key ) )
                n += std::max ( qint64 ( 0 ), archive.entry ( key ).size );
        message = QString ( "已选择: %1, 原始大小: %2" ).arg ( files.size () ).arg ( formatSize ( n ) );
    }
    summary->setText ( message );
    summary->setToolTip (
        "格式  " + archive.format.toUpper () + "\n原始大小  " + formatSize ( archive.unpacked )
        + ( archive.adaptive ? QStringLiteral ( "\n自动双层压缩，解压一次即可还原。" ) : QString{} )
        + ( archive.encrypted ? "\n已加密" : "" ) + "\n"
        + ( archive.zpaq                         ? "libzpaq"
            : ( archive.alzip || archive.extra ) ? "AstraZip"
            : archive.nativeZip                  ? "libdeflate"
                                                 : "7-Zip" )
    );
}
void Window::changeView ( int mode )
{
    prefs.set ( "view", mode );
    nav->setView ( mode );
}
void Window::updateHistory ()
{
    history->clear ();
    auto files = prefs.recent ();
    if ( files.isEmpty () )
        history->addAction ( "没有历史记录" )->setEnabled ( false );
    else
    {
        int i = 0;
        for ( const auto& path : files )
        {
            auto  label = fontMetrics ().elidedText ( native ( path ), Qt::ElideMiddle, 460 ).replace ( "&", "&&" );
            auto* action =
                history->addAction ( entryIcon ( path, false, 17 ), QString ( "%1   %2" ).arg ( ++i ).arg ( label ) );
            action->setToolTip ( native ( path ) );
            connect (
                action,
                &QAction::triggered,
                this,
                [ this, path ]
                {
                    openFile ( path );
                }
            );
        }
        history->addSeparator ();
        history->addAction (
            "清除历史记录",
            this,
            [ this ]
            {
                prefs.set ( "recent", QStringList{} );
                prefs.set ( "destinations", QStringList{} );
            }
        );
    }
}

void Window::closeArchive ()
{
    if ( !back.isEmpty () )
    {
        const auto member   = archive.name ();
        const auto previous = back.takeLast ();
        archive             = previous.archive;
        password            = previous.password;
        nav->display ( &archive, previous.folder );
        nav->selectPath ( previous.folder.isEmpty () ? member : previous.folder + "/" + member );
        start ( false );
    }
    else
    {
        start ( true );
        nav->display ( nullptr );
        archive = {};
        password.fill ( QChar ( 0 ) );
        password.clear ();
        updateState ();
    }
}
void Window::closeEvent ( QCloseEvent* event )
{
    if ( prefs.enabled ( "rememberWindow", true ) )
        prefs.set ( "geometry", saveGeometry () );
    prefs.sync ();
    QMainWindow::closeEvent ( event );
}
void Window::moveEvent ( QMoveEvent* event )
{
    QMainWindow::moveEvent ( event );
    if ( !isVisible () || !prefs.enabled ( "snap" ) || isMaximized () || !screen () )
        return;
    auto bounds = screen ()->availableGeometry (), frame = frameGeometry ();
    auto point = frame.topLeft ();
    if ( qAbs ( frame.left () - bounds.left () ) < 8 )
        point.setX ( bounds.left () );
    if ( qAbs ( frame.top () - bounds.top () ) < 8 )
        point.setY ( bounds.top () );
    if ( qAbs ( frame.right () - bounds.right () ) < 8 )
        point.setX ( bounds.right () - frame.width () + 1 );
    if ( qAbs ( frame.bottom () - bounds.bottom () ) < 8 )
        point.setY ( bounds.bottom () - frame.height () + 1 );
    if ( point != frame.topLeft () )
        move ( point );
}
void Window::toggleTop ( bool enabled )
{
    // Change the existing native window's stacking, preserving focus and its position.
    if ( auto* handle = windowHandle () )
        handle->setFlag ( Qt::WindowStaysOnTopHint, enabled );
    else
        setWindowFlag ( Qt::WindowStaysOnTopHint, enabled );
}
void Window::newWindow ()
{
    if ( !QProcess::startDetached ( QCoreApplication::applicationFilePath (), QStringList{} ) )
        report ( this, "新建程序窗口", "无法启动新的 AstraZip 实例。" );
}
void Window::openFolder ()
{
    if ( !archive.path.isEmpty () )
        showFolder ( this, outerDirectory () );
}
bool Window::recognized ( const QString& file ) const
{
    const auto extras = prefs.get ( "extensions" )
                            .toString ()
                            .toLower ()
                            .split ( QRegularExpression ( "[,; .]+" ), Qt::SkipEmptyParts );
    return looksLikeArchive ( file ) || extras.contains ( QFileInfo ( file ).suffix ().toLower () );
}
void Window::dragEnterEvent ( QDragEnterEvent* event )
{
    if ( !localPaths ( event->mimeData () ).isEmpty () && !event->source () )
        event->acceptProposedAction ();
}
void Window::dropEvent ( QDropEvent* event )
{
    const auto paths = localPaths ( event->mimeData () );
    if ( paths.isEmpty () || event->source () )
        return;
    event->setDropAction ( Qt::CopyAction );
    event->accept ();
    const bool compressed =
        paths.size () == 1 && QFileInfo ( paths.first () ).isFile () && recognized ( paths.first () );
    const bool multiple = isArchiveList ( paths );
    if ( !ready () )
    {
        if ( compressed )
            openFile ( paths.front () );
        else if ( multiple )
            batch ( paths );
        else
            pack ( paths );
        return;
    }
    QMenu menu ( this );
    auto* op = menu.addAction ( "打开压缩文件(&O)" );
    op->setEnabled ( compressed );
    auto* many   = multiple ? menu.addAction ( "批量解压与测试…" ) : nullptr;
    auto* create = menu.addAction ( "新建压缩文件(&N)" );
    auto* insert = menu.addAction ( "将文件添加到当前压缩包(&A)" );
    insert->setEnabled ( commands[ "add" ]->isEnabled () );
    auto* choice = menu.exec ( mapToGlobal ( event->position ().toPoint () ) );
    if ( choice && choice == many )
        batch ( paths );
    if ( choice == op )
        openFile ( paths.first () );
    if ( choice == create )
        pack ( paths );
    if ( choice == insert )
        add ( paths );
}
void Window::launch ( QStringList args )
{
    if ( args.isEmpty () )
    {
        if ( !prefs.enabled ( "showStart", true ) )
            openPicker ();
        return;
    }
    const auto option = args.front ();
    if ( option == "--pack" )
    {
        pack ( args.mid ( 1 ) );
        return;
    }
    if ( option == "--quick-zip" || option == "--quick-7z" )
    {
        quickPack ( args.mid ( 1 ), option == "--quick-zip" ? "zip" : "7z" );
        return;
    }
    if ( option == "--checksum" )
    {
        showDigest ( this, prefs, args.value ( 1 ) );
        return;
    }
    const bool smart = option == "--smart", choose = option == "--choose", browse = option == "--browse";
    if ( smart || choose || browse || option == "--named" || option == "--here" || option == "--check" )
        args.removeFirst ();
    if ( args.isEmpty () )
    {
        openPicker ();
        return;
    }
    if ( isArchiveList ( args ) )
    {
        batch ( args, option.startsWith ( "--" ) ? option : QString () );
        return;
    }
    if ( args.size () != 1 || QFileInfo ( args.first () ).isDir () )
    {
        pack ( args );
        return;
    }
    if ( !openFile ( args.first () ) )
        return;
    if ( option == "--here" || option == "--named" )
    {
        runArchiveCommand ( option.mid ( 2 ) );
        return;
    }
    if ( option == "--check" )
    {
        testArchive ();
        return;
    }
    const int action = smart ? 1 : choose ? 3 : browse ? 0 : prefs.number ( "doubleClick" );
    if ( action == 1 )
        runArchiveCommand ( "smart" );
    else if ( action == 2 )
        runArchiveCommand ( "named" );
    else if ( action == 3 )
        extractDialog ( {}, true );
}
void Window::openPicker ()
{
    const auto paths = QFileDialog::getOpenFileNames ( this, "打开压缩文件", {}, archiveFilter () );
    if ( paths.size () > 1 )
        batch ( paths );
    else if ( !paths.isEmpty () )
        openFile ( paths.front () );
}
bool Window::openFile ( const QString& path, int codepage, QString secret, QString folder, bool nested )
{
    const auto file = QFileInfo ( path ).absoluteFilePath ();
    if ( codepage < 0 )
        codepage = supportsZipCodepage ( file ) ? codePages ().value ( prefs.number ( "codeIndex" ) ) : 0;
    Archive candidate;
    if ( !runJob (
             this,
             prefs,
             "打开文件",
             [ & ] ( Engine& engine )
             {
                 candidate = engine.open ( file, secret, codepage );
             },
             &secret
         ) )
        return false;
    if ( nested )
        back.append ( Frame{ archive, nav->directory (), password } );
    else if ( file != archive.path )
        back.clear ();
    if ( back.isEmpty () )
        prefs.remember ( file );
    archive  = std::move ( candidate );
    password = std::move ( secret );
    nav->display ( &archive, folder );
    start ( false );
    return true;
}
void Window::goUp ()
{
    if ( !ready () )
        return;
    if ( nav->directory ().isEmpty () && !back.isEmpty () )
        closeArchive ();
    else
        nav->up ();
}
void Window::fileMenu ( QPoint pt )
{
    if ( !ready () )
        return;
    ArchiveMenu menu ( this );
    const auto  names    = nav->selection ();
    const bool  selected = !names.isEmpty ();
    // Keep the menu stable across files, folders, multi-select and blank space.
    // Reuse the command state without registering a second keyboard shortcut.
    auto command = [ & ] ( const QString& key, const QString& title )
    {
        auto* action = commands.value ( key );
        menu.addAction ( title, action, &QAction::trigger )->setEnabled ( action->isEnabled () );
    };
    menu.addAction (
        "解压全部文件...\tCtrl+E",
        this,
        [ this ]
        {
            extractDialog ( {}, true );
        }
    );
    menu.addAction (
            "解压选定的文件",
            this,
            [ this, names ]
            {
                extractDialog ( names );
            }
    )->setEnabled ( selected );
    command ( "here", "解压全部文件到此处" );
    menu.addAction (
            "校验和信息...",
            this,
            [ this, names ]
            {
                showMemberDigests ( this, prefs, archive, names, password );
            }
    )->setEnabled ( selected );
    menu.addSeparator ();
    menu.addAction ( "打开\tEnter", nav, &Navigator::selectCurrentFolder )->setEnabled ( selected );
    command ( "preview", "编辑\tF3" );
    menu.addAction (
            "使用 AstraZip 打开(&B)",
            this,
            [ this, names ]
            {
                activate ( names.first (), OpenMode::Internal );
            }
    )->setEnabled ( names.size () == 1 );
    menu.addSeparator ();
    command ( "add", "添加文件\tIns" );
    command ( "remove", "删除文件\tDel" );
    command ( "rename", "重命名文件" );
    menu.addAction ( commands[ "select" ] );
    menu.addAction ( "转到上一级文件夹\tBackspace", this, &Window::goUp )
        ->setEnabled ( !nav->directory ().isEmpty () || !back.isEmpty () );
    command ( "folder", "新建文件夹" );
    menu.addSeparator ();
    menu.addAction ( commands[ "copy" ] );
    menu.addAction ( commands[ "paste" ] );
    command ( "copyNames", "将完整路径复制到剪贴板中" );
    menu.addSeparator ();
    menu.addActions ( displayMenu->actions () );
    menu.exec ( pt );
}

void Window::showSettings ( int page )
{
    const bool     parallel  = prefs.enabled ( "parallel", true );
    const int      codeIndex = prefs.number ( "codeIndex" ), memory = prefs.number ( "memory", 384 );
    SettingsDialog dialog ( this, prefs, page );
    if ( dialog.exec () != QDialog::Accepted )
        return;
    applyTheme ( prefs );
    applyOptions ();
    if ( ready () && archive.format == "zip"
         && ( prefs.enabled ( "parallel", true ) != parallel || prefs.number ( "codeIndex" ) != codeIndex
              || prefs.number ( "memory", 384 ) != memory ) )
        openFile ( archive.path, -1, password, nav->directory () );
}
void Window::customize ()
{
    QDialog dialog ( this );
    dialog.setWindowTitle ( "选择工具栏按钮" );
    auto* layout = new QVBoxLayout ( &dialog );
    dialog.setObjectName ( "toolbarDialog" );
    auto* list = new QListWidget;
    list->setMinimumSize ( 260, 245 );
    layout->addWidget ( list );
    const auto hidden = prefs.get ( "hidden" ).toStringList ();
    for ( QString text : { "打开", "解压", "新建", "添加", "删除", "测试", "扫描", "查看", "代码页", "启动画面" } )
    {
        auto* item = new QListWidgetItem ( text, list );
        item->setCheckState ( hidden.contains ( text ) ? Qt::Unchecked : Qt::Checked );
    }
    auto* ok = button ( "确定" );
    layout->addWidget ( ok, 0, Qt::AlignRight );
    connect ( ok, &QPushButton::clicked, &dialog, &QDialog::accept );
    if ( dialog.exec () == QDialog::Accepted )
    {
        QStringList disabled;
        for ( int i = 0; i < list->count (); ++i )
            if ( list->item ( i )->checkState () != Qt::Checked )
                disabled << list->item ( i )->text ();
        prefs.set ( "hidden", disabled );
        tools->showButtons ( disabled );
    }
}
void Window::pack ( QStringList inputs, bool convert )
{
    PackDialog dialog ( this, prefs, inputs, convert ? &archive : nullptr, convert ? outerDirectory () : QString{} );
    if ( dialog.exec () != QDialog::Accepted )
        return;
    createPackages ( dialog.plans, convert, dialog.recycle );
}
void Window::quickPack ( const QStringList& inputs, const QString& format )
{
    if ( inputs.isEmpty () )
    {
        pack ();
        return;
    }
    Pack plan;
    plan.inputs       = inputs;
    plan.format       = format;
    plan.verify       = prefs.enabled ( "verify", true );
    plan.threads      = prefs.number ( "threads" );
    plan.utf8         = prefs.enabled ( "zipUtf8", true );
    plan.skipThumbs   = prefs.enabled ( "skipThumbs" );
    plan.skipRoot     = prefs.enabled ( "skipRoot" );
    plan.preserveNtfs = prefs.enabled ( "ntfsTime", true );
    constexpr int levels[]{ 0, 1, 5, 9 };
    plan.level = levels[ std::clamp ( prefs.number ( "level", 3 ), 0, 3 ) ];
    const QFileInfo first ( inputs.first () );
    auto            base = inputs.size () > 1 ? first.dir ().dirName ()
                         : first.isDir ()     ? first.fileName ()
                                              : first.completeBaseName ();
    if ( base.isEmpty () || !validPath ( base ) )
        base = "新建压缩";
    const auto stem = first.dir ().filePath ( base );
    plan.path       = stem + "." + format;
    for ( int i = 2; QFileInfo::exists ( plan.path ) && i < 10000; ++i )
        plan.path = stem + " (" + QString::number ( i ) + ")." + format;
    createPackages ( { plan }, false, false );
}
void Window::createPackages ( const QList<Pack>& plans, bool convert, bool recycle )
{
    if ( plans.isEmpty () )
        return;
    QString       output;
    QElapsedTimer elapsed;
    elapsed.start ();
    if ( !runJob (
             this,
             prefs,
             "正在压缩",
             [ & ] ( Engine& engine )
             {
                 for ( const auto& p : plans )
                     output = convert ? engine.convert ( archive, p, password ) : engine.create ( p );
             },
             convert ? &password : nullptr
         ) )
        return;
    if ( recycle )
    {
        for ( const auto& p : plans )
            for ( const auto& path : p.inputs )
                if ( !QFile::moveToTrash ( path ) )
                    report ( this, "已压缩", "原始文件未移至回收站，已予保留。", path );
    }
    showSummary (
        this,
        prefs,
        false,
        output,
        QFileInfo ( output ).absolutePath (),
        QString ( "已创建 %1 个压缩包。\n%2" ).arg ( plans.size () ).arg ( native ( output ) ),
        elapsed.elapsed ()
    );
    if ( openFile ( output, 0, plans.last ().password ) )
        statusBar ()->showMessage ( "压缩操作已成功完成。", 3500 );
}
bool Window::modify ( const Edit& op, QWidget* owner )
{
    if ( !ready () || !back.isEmpty () || ( op.mode != Edit::Document && !archive.editable () ) )
        return false;
    const auto folder = nav->directory ();
    auto       secret = password;
    if ( !runJob (
             owner ? owner : this,
             prefs,
             "修改压缩文件",
             [ & ] ( Engine& engine )
             {
                 engine.edit ( archive, op, {}, secret );
             },
             &secret
         ) )
        return false;
    if ( !openFile ( archive.path, archive.codepage, secret, folder ) )
        return false;
    if ( op.mode == Edit::Folder || op.mode == Edit::Rename )
        nav->selectPath ( op.target );
    return true;
}
void Window::add ( const QStringList& files )
{
    if ( files.isEmpty () )
        return;
    auto       target = nav->directory ();
    const auto prefix = target.isEmpty () ? QString{} : target + '/';
    for ( const auto& f : files )
    {
        auto key = prefix + QFileInfo ( f ).fileName ();
        if ( archive.index.contains ( key ) )
        {
            if ( archive.zipx () )
            {
                if ( files.size () != 1 || !QFileInfo ( f ).isFile ()
                     || !archive.canUpdateDocument ( archive.entry ( key ) ) )
                {
                    report ( this, "重复的文件", "请单独替换同名文档，或先改名再添加。\n" + key );
                    return;
                }
                if ( confirm ( this, "重复的文件", "压缩包中已有此文档，是否替换内容？\n" + key, "覆盖" )
                     && modify ( { Edit::Document, files, target } ) )
                    nav->selectPath ( key );
                return;
            }
            if ( !confirm ( this, "重复的文件", "压缩包中已存在同名项目，继续将替换重复的文件。\n" + key, "覆盖" ) )
                return;
            break;
        }
    }
    if ( modify ( { Edit::Add, files, target } ) )
        nav->selectPath ( prefix + QFileInfo ( files.first () ).fileName () );
}
void Window::rename ( bool folder )
{
    const auto selected = nav->selection ();
    if ( !folder && selected.size () != 1 )
        return;
    const auto base    = folder ? nav->directory () : archive.entry ( selected.first () ).parent ();
    const auto initial = folder ? QString ( "新建文件夹" ) : archive.entry ( selected.first () ).name ();
    auto       name    = initial;
    if ( !askName ( this, folder, name ) || ( !folder && name == initial ) )
        return;
    if ( !validPath ( name ) || name.contains ( '/' ) )
    {
        report ( this, "名称无效", "请输入不含路径分隔符的有效名称。" );
        return;
    }
    modify (
        { folder ? Edit::Folder : Edit::Rename,
            folder ? QStringList{} : selected,
            ( base.isEmpty () ? "" : base + "/" ) + name }
    );
}
void Window::removeFiles ( QStringList names )
{
    if ( names.isEmpty () )
        names = nav->selection ();
    names = compactSelection ( names );
    if ( names.isEmpty () )
        return;
    if ( !confirm ( this, "删除文件", QString ( "从压缩包中删除 %1 个项目及其内容？" ).arg ( names.size () ), "删除" ) )
        return;
    modify ( { Edit::Delete, names } );
}
void Window::trashArchive ()
{
    const auto path = archive.path;
    if ( !confirm ( this, "删除压缩文件", "将压缩文件移至回收站？\n" + native ( path ), "移至回收站" ) )
        return;
    if ( QFile::moveToTrash ( path ) )
        closeArchive ();
    else
        report ( this, "删除压缩文件", "无法移到回收站，已保留原文件。", path );
}
void Window::editComment ()
{
    QDialog dialog ( this );
    dialog.setWindowTitle ( "压缩文件注释" );
    dialog.resize ( 470, 275 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->addWidget ( new QLabel ( "添加/编辑文件注释 (UTF-8)" ) );
    auto* comment = new QPlainTextEdit ( archive.comment );
    layout->addWidget ( comment, 1 );
    auto* row  = new QHBoxLayout;
    auto *load = button ( "从文件加载..." ), *ok = button ( "确定" ), *cancel = button ( "取消" );
    row->addWidget ( load );
    row->addStretch ();
    row->addWidget ( ok );
    row->addWidget ( cancel );
    layout->addLayout ( row );
    connect (
        load,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            QFile f ( QFileDialog::getOpenFileName ( &dialog, "加载注释", {}, "文本文件 (*.txt)" ) );
            if ( f.fileName ().isEmpty () )
                return;
            if ( !f.open ( QIODevice::ReadOnly ) || f.size () > 65535 )
                report ( &dialog, "加载注释", "请选择不超过 65535 字节的 UTF-8 文件。" );
            else
                comment->setPlainText ( QString::fromUtf8 ( f.readAll () ) );
        }
    );
    connect ( ok, &QPushButton::clicked, &dialog, &QDialog::accept );
    connect ( cancel, &QPushButton::clicked, &dialog, &QDialog::reject );
    if ( dialog.exec () == QDialog::Accepted && modify ( { Edit::Comment, {}, comment->toPlainText () } ) )
    {
        commands[ "comment" ]->setChecked ( true );
    }
}
void Window::runArchiveCommand ( QString mode )
{
    if ( !ready () )
        return;
    const auto here    = outerDirectory ();
    const auto desktop = QStandardPaths::writableLocation ( QStandardPaths::DesktopLocation );
    const bool oneRoot =
        archive.extractTo ( true, prefs.enabled ( "smartSingle" ) ) == QFileInfo ( archive.path ).absolutePath ();
    const auto base   = ( mode == "desktop" || mode == "smartDesktop" ) ? desktop : here;
    const bool named  = mode == "named" || ( ( mode == "smart" || mode == "smartDesktop" ) && !oneRoot );
    const auto target = named ? QDir ( base ).filePath ( archive.stem () ) : base;
    extract ( { target, {} } );
}
void Window::extractDialog ( QStringList requested, bool all )
{
    if ( !ready () )
        return;
    if ( requested.isEmpty () && !all )
        requested = nav->selection ();
    ExtractDialog dialog ( this, prefs, archive, requested, back.isEmpty () ? QString{} : outerDirectory () );
    if ( dialog.exec () == QDialog::Accepted )
        extract ( dialog.request, dialog.recycle, dialog.quit );
}
void Window::extract ( Unpack options, bool recycle, bool quit )
{
    const auto policy = prefs.number ( "conflict" );
    if ( policy == 1 )
        options.conflict = Conflict::Skip;
    if ( policy == 2 && QFileInfo::exists ( options.destination )
         && !QDir ( options.destination )
             .isEmpty ( QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System ) )
    {
        QMessageBox choice ( this );
        choice.setWindowTitle ( "重复的文件" );
        choice.setText ( "目标文件夹不为空。遇到同名文件时应如何处理？" );
        auto* skip      = choice.addButton ( "跳过", QMessageBox::ActionRole );
        auto* overwrite = choice.addButton ( "覆盖", QMessageBox::DestructiveRole );
        auto* rename    = choice.addButton ( "重命名", QMessageBox::AcceptRole );
        choice.addButton ( "取消", QMessageBox::RejectRole );
        choice.setDefaultButton ( rename );
        choice.exec ();
        if ( choice.clickedButton () == skip )
            options.conflict = Conflict::Skip;
        else if ( choice.clickedButton () == overwrite )
            options.conflict = Conflict::Replace;
        else if ( choice.clickedButton () != rename )
            return;
    }
    Unpacked result;
    options.scan = prefs.enabled ( "scanFirst" );
    QElapsedTimer elapsed;
    elapsed.start ();
    if ( !runJob (
             this,
             prefs,
             "正在解压",
             [ & ] ( Engine& engine )
             {
                 result = engine.extract ( archive, options, password );
             },
             &password,
             archive.nativeZip
         ) )
        return;
    const auto message = QString ( "已解压 %1 个文件，跳过 %2 个，重命名 %3 个。" )
                             .arg ( result.written )
                             .arg ( result.skipped )
                             .arg ( result.renamed );
    statusBar ()->showMessage ( message, 6200 );
    lastFolder = options.destination;
    showSummary (
        this,
        prefs,
        true,
        archive.path,
        lastFolder,
        message + "\n" + native ( lastFolder ),
        elapsed.elapsed ()
    );
    if ( prefs.enabled ( "openFolder" ) )
        showFolder ( this, lastFolder );
    if ( recycle && !result.skipped && back.isEmpty () && archive.volumes == 1 )
    {
        const auto path = archive.path;
        if ( QFile::moveToTrash ( path ) )
            closeArchive ();
        else
            report ( this, "解压成功", "压缩文件未能移至回收站。", path );
    }
    if ( quit )
        close ();
}
void Window::testArchive ()
{
    if ( runJob (
             this,
             prefs,
             "测试压缩文件",
             [ & ] ( Engine& engine )
             {
                 engine.test ( archive, password );
             },
             &password
         ) )
        showInfo ( this, "测试压缩文件", "执行测试操作的过程中未发现错误。\n\n" + archive.name () );
}
void Window::scanArchive ()
{
    QString result;
    if ( runJob (
             this,
             prefs,
             "扫描压缩包",
             [ & ] ( Engine& engine )
             {
                 result = engine.scan ( archive, password );
             },
             &password
         ) )
        showInfo ( this, "扫描压缩包", result );
}

QStringList Window::materialize ( const QStringList& paths )
{
    if ( paths.isEmpty () )
        return {};
    auto temp = std::make_shared<QTemporaryDir> ();
    if ( !temp->isValid () )
    {
        report ( this, "提取文件", "无法创建临时文件夹。", temp->errorString () );
        return {};
    }
    const auto selection = compactSelection ( paths );
    auto       output    = temp->filePath ( "files" );
    // A cancelled extraction must not replace the enclosing archive's password.
    auto secret = password;
    if ( !runJob (
             this,
             prefs,
             "提取选定文件",
             [ & ] ( Engine& engine )
             {
                 engine.extract ( archive, { output, selection, Conflict::Skip }, secret );
             },
             &secret,
             archive.nativeZip
         ) )
        return {};
    password = std::move ( secret );
    QStringList result;
    for ( const auto& name : selection )
        result << QDir ( output ).filePath ( name );
    scratch.append ( temp );
    return result;
}
void Window::activate ( const QString& path, OpenMode mode )
{
    const bool edit     = mode == OpenMode::Edit;
    const bool external = mode == OpenMode::External;
    if ( !archive.index.contains ( path ) )
        return;
    const auto entry = archive.entry ( path );
    if ( entry.folder )
    {
        nav->changeDirectory ( path );
        return;
    }
    if ( !edit && !external && recognized ( path ) )
    {
        auto local = materialize ( { path } );
        if ( !local.isEmpty () )
            openFile ( local.first (), -1, {}, {}, true );
        return;
    }
    const int viewer = pictureFile ( path ) ? prefs.number ( "viewer" ) : 0;
    if ( external && isDocument ( path ) )
    {
        editDocument ( entry );
        return;
    }
    if ( external || ( mode == OpenMode::Normal && viewer ) )
    {
        if ( !canOpenExternally ( path ) )
        {
            report ( this, "打开文件", "请解压后在文件管理器中检查这个文件。" );
            return;
        }
        if ( prefs.enabled ( "confirmExternal", true )
             && !confirm ( this, "打开文件", "将提取这个文件到临时目录并调用外部程序。\n" + entry.name (), "打开" ) )
            return;
        auto files = materialize ( { path } );
        if ( files.isEmpty () )
            return;
        bool ok = false;
        if ( viewer == 1 && !external )
        {
            const auto player = nativeViewer ();
            if ( !player.isEmpty () )
                ok = QProcess::startDetached ( player, { files.front () } );
            if ( !ok )
            {
                report ( this, "打开文件", "未找到可运行的 AstraView。" );
                return;
            }
        }
        else if ( !QDesktopServices::openUrl ( QUrl::fromLocalFile ( files.front () ) ) )
            report ( this, "打开文件", "系统未找到可用的关联程序。" );
        return;
    }
    previewEntry ( this, entry, edit );
}

bool Window::previewEntry ( QWidget* owner, const Entry& entry, bool edit )
{
    QByteArray bytes;
    auto       secret = password;
    if ( !runJob (
             owner,
             prefs,
             "查看文件",
             [ & ] ( Engine& engine )
             {
                 bytes = engine.preview ( archive, entry.path, secret );
             },
             &secret
         ) )
        return false;
    password = std::move ( secret );
    PreviewDialog preview ( owner, entry, bytes, edit && archive.canUpdateDocument ( entry ) && back.isEmpty () );
    // Keep the live editor, including the undo stack, on an unsuccessful
    // write. The user can retry or save the modified text separately.
    while ( preview.exec () == QDialog::Accepted && preview.edited != bytes )
    {
        QTemporaryDir temp;
        if ( !temp.isValid () )
        {
            report ( owner, "编辑文件", "没有可用的临时目录。" );
            continue;
        }
        QFile output ( temp.filePath ( entry.name () ) );
        if ( !output.open ( QIODevice::WriteOnly | QIODevice::NewOnly )
             || output.write ( preview.edited ) != preview.edited.size () || !output.flush () )
        {
            report ( owner, "编辑文件", "无法写入临时文件。", output.errorString () );
            continue;
        }
        output.close ();
        if ( modify ( { Edit::Document, { output.fileName () }, entry.parent () }, owner ) )
        {
            nav->selectPath ( entry.path );
            return true;
        }
    }
    return false;
}
void Window::previewSelection ()
{
    const auto names = nav->selection ();
    if ( names.size () == 1 )
        activate ( names.first (), OpenMode::Edit );
}
void Window::copyFiles ( bool drag )
{
    if ( !ready () || ( !drag && !prefs.enabled ( "clipboard", true ) ) )
        return;
    auto       names = nav->selection ();
    const auto files = materialize ( names );
    if ( files.isEmpty () )
        return;
    auto*       data = new QMimeData;
    QList<QUrl> urls;
    for ( const auto& file : files )
        urls.append ( QUrl::fromLocalFile ( file ) );
    data->setUrls ( urls );
    if ( drag )
    {
        QDrag dragSource ( nav );
        dragSource.setMimeData ( data );
        dragSource.setPixmap (
            entryIcon ( names.first (), archive.entry ( names.first () ).folder, 32 ).pixmap ( 32, 32 )
        );
        dragSource.exec ( Qt::CopyAction );
    }
    else
    {
        QApplication::clipboard ()->setMimeData ( data );
        statusBar ()->showMessage ( "已复制文件。请在关闭程序前粘贴。", 4500 );
    }
}
void Window::copyNames ()
{
    auto names = nav->selection ();
    for ( auto& name : names )
        name = native ( displayPath () + "/" + name );
    QApplication::clipboard ()->setText ( names.join ( '\n' ) );
    statusBar ()->showMessage ( "已复制完整路径。", 2500 );
}

void Window::find ()
{
    if ( !ready () )
        return;
    // The result model retains row indices until the search window closes.
    // Committing an edit replaces the main window's archive and its index.
    const auto snapshot = archive;
    const auto result   = findEntries (
        this,
        snapshot,
        nav->directory (),
        snapshot.editable () && back.isEmpty (),
        [ this ] ( QWidget* parent, const Entry& entry )
        {
            return previewEntry ( parent, entry, true );
        }
    );
    if ( result.paths.isEmpty () )
        return;
    if ( result.operation == FindResult::Extract )
        extractDialog ( result.paths );
    else if ( result.operation == FindResult::Remove )
        removeFiles ( result.paths );
    else
        nav->selectPath ( result.paths.first () );
}

void Window::repair ()
{
    QDialog dialog ( this );
    dialog.setObjectName ( "repairDialog" );
    dialog.setWindowTitle ( "修复压缩文件" );
    dialog.setMinimumWidth ( 574 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 18, 18, 18, 14 );
    layout->setSpacing ( 14 );
    auto* heading = new QHBoxLayout;
    heading->setSpacing ( 12 );
    auto* badge = new QLabel;
    badge->setPixmap (
        icon ( Glyph::Tool, 36, colors ().accent ).pixmap ( QSize ( 36, 36 ), dialog.devicePixelRatioF () )
    );
    auto* hint = new QLabel (
        "从 ZIP 或 ZIP64 中找回通过校验的完整项目。\n仅支持未加密的单卷压缩包，压缩方法为存储或 Deflate。"
    );
    hint->setWordWrap ( true );
    heading->addWidget ( badge );
    heading->addWidget ( hint, 1 );
    layout->addLayout ( heading );

    auto* form = new QFormLayout;
    form->setVerticalSpacing ( 9 );
    form->setHorizontalSpacing ( 12 );
    form->setFieldGrowthPolicy ( QFormLayout::AllNonFixedFieldsGrow );
    auto *src = new QLineEdit ( ready () ? native ( archive.path ) : QString{} ), *dst = new QLineEdit;
    src->setObjectName ( "repairSource" );
    dst->setObjectName ( "repairTarget" );
    src->setPlaceholderText ( "选择损坏的 ZIP 文件" );
    dst->setPlaceholderText ( "指定新文件名" );
    auto *open = button ( "浏览..." ), *save = button ( "浏览..." );
    auto *top = new QHBoxLayout, *next = new QHBoxLayout;
    top->setSpacing ( 8 );
    next->setSpacing ( 8 );
    top->addWidget ( src, 1 );
    top->addWidget ( open );
    next->addWidget ( dst, 1 );
    next->addWidget ( save );
    form->addRow ( "要修复的文件", top );
    form->addRow ( "另存为", next );
    layout->addLayout ( form );

    auto* status = new QLabel;
    status->setWordWrap ( true );
    auto *start = button ( "开始修复", true ), *cancel = button ( "取消" );
    start->setObjectName ( "startRepair" );
    start->setDefault ( true );
    auto* bottom = new QHBoxLayout;
    bottom->setSpacing ( 9 );
    start->setMinimumWidth ( 91 );
    cancel->setMinimumWidth ( 76 );
    bottom->addWidget ( status, 1 );
    bottom->addWidget ( start );
    bottom->addWidget ( cancel );
    layout->addLayout ( bottom );
    auto check = [ & ]
    {
        const QFileInfo in ( QDir::fromNativeSeparators ( src->text () ) ),
            out ( QDir::fromNativeSeparators ( dst->text () ) );
        const bool conflict = out.exists () || detail::linked ( out );
        start->setEnabled ( in.isFile () && !detail::linked ( in ) && !conflict && validPath ( out.fileName () ) );
        status->setText (
            conflict                                                     ? "目标已存在，请更换文件名。"
            : !dst->text ().isEmpty () && !validPath ( out.fileName () ) ? "请输入有效的新文件名。"
                                                                         : "原文件将保留。修复后将再次测试压缩包。"
        );
        status->setStyleSheet (
            "color:" + QString ( conflict ? ( colors ().dark ? "#ffa097" : "#bf2920" ) : colors ().subdued.name () )
            + ";"
        );
    };
    auto suggest = [ & ]
    {
        const QFileInfo file ( QDir::fromNativeSeparators ( src->text () ) );
        if ( file.isFile () )
        {
            const auto base = file.dir ().filePath ( file.completeBaseName () + "-repaired" );
            QString    name = base + ".zip";
            for ( int i = 2; i <= 1000 && QFileInfo::exists ( name ); ++i )
                name = base + QString ( " (%1).zip" ).arg ( i );
            dst->setText ( native ( name ) );
        }
        check ();
    };
    suggest ();
    connect ( src, &QLineEdit::textChanged, &dialog, suggest );
    connect ( dst, &QLineEdit::textChanged, &dialog, check );
    connect (
        open,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            auto path = QFileDialog::getOpenFileName ( &dialog, "选择文件", {}, "ZIP 文件 (*.zip);;所有文件 (*)" );
            if ( !path.isEmpty () )
                src->setText ( native ( path ) );
        }
    );
    connect (
        save,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            auto path = QFileDialog::getSaveFileName (
                &dialog,
                "另存为",
                dst->text (),
                "ZIP 文件 (*.zip)",
                nullptr,
                QFileDialog::DontConfirmOverwrite
            );
            if ( !path.isEmpty () )
                dst->setText ( native ( path ) );
        }
    );
    connect ( start, &QPushButton::clicked, &dialog, &QDialog::accept );
    connect ( cancel, &QPushButton::clicked, &dialog, &QDialog::reject );
    if ( dialog.exec () != QDialog::Accepted )
        return;
    const auto   source = QDir::fromNativeSeparators ( src->text () ),
                 target = QDir::fromNativeSeparators ( dst->text () );
    RepairReport result;
    if ( runJob (
             this,
             prefs,
             "修复压缩文件",
             [ & ] ( Engine& engine )
             {
                 result = engine.repair ( source, target );
             }
         ) )
    {
        showInfo (
            this,
            "修复已完成",
            result.summary () + "\n\n已通过完整性测试，即将打开 " + QFileInfo ( target ).fileName () + "。"
        );
        openFile ( target );
    }
}
} // namespace az
