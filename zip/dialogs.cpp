#include "dialogs.h"

#include "jobs.h"

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace az
{
namespace
{
QFrame* line ()
{
    auto* f = new QFrame;
    f->setObjectName ( "line" );
    f->setFixedHeight ( 1 );
    return f;
}
QLabel* heading ( const QString& text )
{
    auto* label = new QLabel ( text );
    auto  font  = label->font ();
    font.setBold ( true );
    label->setFont ( font );
    label->setMinimumHeight ( 20 );
    return label;
}
QString native ( const QString& path )
{
    return QDir::toNativeSeparators ( path );
}
QString qtPath ( const QString& path )
{
    return QDir::fromNativeSeparators ( path.trimmed () );
}
QString withoutFormat ( QString file )
{
    // The format menu places GZ ahead of TAR.GZ. Always remove the longest
    // matching suffix, even when the displayed format order changes.
    qsizetype longest = 0;
    for ( const auto& ext : packFormats () )
        if ( ext.size () > longest && file.endsWith ( "." + ext, Qt::CaseInsensitive ) )
            longest = ext.size ();
    if ( longest )
        file.chop ( longest + 1 );
    return file;
}
QString sourceBase ( const QString& path )
{
    const QFileInfo f ( path );
    if ( f.isDir () || f.completeBaseName ().isEmpty () )
        return f.fileName ();
    return f.completeBaseName ();
}
QString packFolder ( const Options& prefs, bool split, bool encrypted )
{
    if ( encrypted )
    {
        const auto folder = prefs.get ( "packEncryptedDirectory" ).toString ();
        if ( !folder.isEmpty () )
            return folder;
    }
    if ( split )
    {
        const auto folder = prefs.get ( "packSplitDirectory" ).toString ();
        if ( !folder.isEmpty () )
            return folder;
    }
    const auto fixed = prefs.get ( "packDirectory" ).toString ();
    if ( !fixed.isEmpty () || !prefs.enabled ( "rememberPackFolder" ) )
        return fixed;
    const QFileInfo last ( prefs.get ( "lastPackFolder" ).toString () );
    // Older versions could remember the launch directory after a name-only edit.
    if ( !last.isAbsolute () || !last.isDir () || last == QFileInfo ( QCoreApplication::applicationDirPath () ) )
        return {};
    return last.absoluteFilePath ();
}
class InputList final : public QTreeWidget
{
    void paintEvent ( QPaintEvent* event ) override
    {
        QTreeWidget::paintEvent ( event );
        if ( topLevelItemCount () )
            return;
        QPainter p ( viewport () );
        auto bounds = viewport ()->rect ();
        if ( bounds.height () >= 90 )
        {
            const int y = bounds.center ().y ();
            icon ( Glyph::Open, 28, colors ().accent ).paint ( &p, QRect ( bounds.center ().x () - 14, y - 29, 28, 28 ) );
            bounds.setTop ( y + 4 );
            bounds.setHeight ( 24 );
        }
        p.setPen ( colors ().subdued );
        p.drawText ( bounds, Qt::AlignCenter, "拖入文件或文件夹，或点击“添加”" );
    }
};

void compact ( QWidget* w )
{
    w->setStyleSheet (
        "QPushButton{min-height:25px; padding:2px 11px; border-radius:6px;}"
        "QLineEdit,QComboBox{padding:3px 7px;min-height:22px;border-radius:6px;}"
        "QHeaderView::section{padding:3px 7px;}"
        "QCheckBox,QRadioButton{min-height:20px;spacing:6px;}"
    );
}
} // namespace
QStringList getInputs ( QWidget* parent )
{
    QMenu menu ( parent );
    auto* files  = menu.addAction ( icon ( Glyph::File, 16 ), "添加文件…" );
    auto* folder = menu.addAction ( icon ( Glyph::Folder, 16 ), "添加文件夹…" );
    auto* chosen = menu.exec ( QCursor::pos () );
    if ( chosen == files )
        return QFileDialog::getOpenFileNames ( parent, "选择文件" );
    if ( chosen == folder )
    {
        auto f = QFileDialog::getExistingDirectory ( parent, "选择文件夹" );
        if ( !f.isEmpty () )
            return { f };
    }
    return {};
}

bool askName ( QWidget* parent, bool folder, QString& name )
{
    QInputDialog dialog ( parent );
    dialog.setWindowTitle ( folder ? "新建文件夹" : "重命名文件" );
    dialog.setWindowFlag ( Qt::WindowContextHelpButtonHint, false );
    dialog.setLabelText ( folder ? "文件夹名称" : "新名称" );
    dialog.setTextValue ( name );
    dialog.setOkButtonText ( folder ? "新建" : "重命名" );
    dialog.setCancelButtonText ( "取消" );
    // QInputDialog recalculates its layout when shown. Size the editor itself.
    if ( auto* input = dialog.findChild<QLineEdit*> () )
        input->setMinimumSize ( 368, 34 );
    auto* bar = dialog.findChild<QDialogButtonBox*> ();
    if ( bar )
        bar->button ( QDialogButtonBox::Ok )->setProperty ( "primary", true );
    dialog.setStyleSheet ( QString (
        "QPushButton,QLineEdit{border-radius:7px;} QLineEdit{padding:5px 9px;border-color:%1;}"
        "QLineEdit:focus{border:1px solid %2;}"
    )
            .arg ( colors ().line.name (), colors ().accent.name () ) );
    dialog.layout ()->setContentsMargins ( 20, 18, 20, 18 );
    dialog.layout ()->setSpacing ( 8 );
    if ( bar )
    {
        bar->setContentsMargins ( 0, 10, 0, 0 );
        bar->layout ()->setSpacing ( 8 );
        for ( auto role : { QDialogButtonBox::Ok, QDialogButtonBox::Cancel } )
        {
            auto* action = bar->button ( role );
            auto  mark   = role == QDialogButtonBox::Ok ? Glyph::Check : Glyph::Close;
            action->setMinimumSize ( 98, 32 );
            action->setIconSize ( { 18, 18 } );
            action->ensurePolished ();
            action->setIcon ( icon ( mark, 18, action->palette ().buttonText ().color () ) );
        }
    }
    if ( dialog.exec () != QDialog::Accepted )
        return false;
    name = dialog.textValue ();
    return true;
}

QStringList codePageNames ()
{
    return {
        "默认（自动识别）",
        "简体中文 (GBK)",
        "繁体中文 (Big5)",
        "日语 (Shift-JIS)",
        "韩语",
        "西欧语言",
        "俄语",
        "希腊语",
        "土耳其语",
        "希伯来语",
        "阿拉伯语",
        "波罗的语",
        "泰语",
        "UTF-8",
        "中欧语言 (Windows-1250)",
        "希腊语 (DOS 737)"
    };
}
QList<int> codePages ()
{
    // Keep all existing preference indices stable.
    return { 0, 936, 950, 932, 949, 1252, 1251, 1253, 1254, 1255, 1256, 1257, 874, 65001, 1250, 737 };
}

PackDialog::PackDialog (
    QWidget*           parent,
    Options&           prefs,
    const QStringList& files,
    const Archive*     convert,
    const QString&     destination
)
    : QDialog ( parent )
    , options ( prefs )
    , original ( convert )
    , preferredFolder ( destination )
{
    setWindowTitle ( convert ? "另存为压缩文件" : "新建压缩文件" );
    setObjectName ( "packDialog" );
    setWindowFlag ( Qt::WindowMinMaxButtonsHint, false );
    setSizeGripEnabled ( false );
    const auto available = screen ()->availableGeometry ().size ();
    setMinimumSize ( 650, 462 );
    resize ( 786, std::min ( 565, available.height () - 32 ) );
    // Keep all three checkboxes below both columns when the advanced pane
    // would otherwise squeeze the file controls into less than their minimum.
    const bool narrow = available.width () < minimumWidth () + 328 + 32;
    setAcceptDrops ( !convert );
    compact ( this );
    auto* outer = new QVBoxLayout ( this );
    outer->setContentsMargins ( 16, 14, 16, 14 );
    outer->setSpacing ( 9 );
    auto* body = new QHBoxLayout;
    body->setSpacing ( 10 );
    outer->addLayout ( body, 1 );
    auto* layout = new QVBoxLayout;
    body->addLayout ( layout, 1 );
    layout->setContentsMargins ( 0, 0, 0, 0 );
    layout->setSpacing ( 9 );
    auto* sourceRow = new QHBoxLayout;
    sourceRow->setSpacing ( 8 );
    sourceRow->addWidget ( heading ( convert ? "转换压缩格式" : "待压缩文件" ) );
    layout->addLayout ( sourceRow );
    sources = new InputList;
    sources->setObjectName ( "packSources" );
    sources->setHeaderLabels ( { "名称", "大小", "文件路径" } );
    sources->setColumnWidth ( 0, narrow ? 180 : 300 );
    sources->setColumnWidth ( 1, narrow ? 80 : 100 );
    sources->headerItem ()->setTextAlignment ( 1, Qt::AlignRight | Qt::AlignVCenter );
    sources->setRootIsDecorated ( false );
    sources->setIconSize ( { 16, 16 } );
    sources->setSelectionMode ( QAbstractItemView::ExtendedSelection );
    sources->setUniformRowHeights ( true );
    sources->setAccessibleName ( "待压缩文件" );
    sources->setMinimumHeight ( 90 );
    sources->header ()->setFixedHeight ( std::max ( 28, sources->header ()->fontMetrics ().height () + 8 ) );
    sources->setStyleSheet ( QString (
        "QTreeWidget#packSources{border-radius:8px;border:1px solid transparent;background:%2;padding:3px;}"
        "QTreeWidget#packSources:focus{border-color:%4;}"
        "QTreeWidget#packSources::item{height:28px;padding:0 6px;}"
        "QHeaderView{border:0;background:%2;}"
        "QHeaderView::section{border:0;border-bottom:1px solid %1;background:%2;color:%3;padding:3px 8px;}"
    ).arg ( colors ().line.name (), colors ().field.name (), colors ().subdued.name (), colors ().accent.name () ) );
    sources->setToolTip ( "可直接拖入文件或文件夹。使用 Delete 从列表中移除已选项目。" );
    layout->addWidget ( sources, 1 );
    auto* count = new QLabel;
    count->setObjectName ( "muted" );
    auto refresh = [ this, count ]
    {
        const auto total    = sources->topLevelItemCount ();
        const auto selected = sources->selectedItems ().size ();
        count->setText (
            !total     ? QString ()
            : selected ? QString ( "已选 %1 / %2 项" ).arg ( selected ).arg ( total )
                       : QString ( "共 %1 项" ).arg ( total )
        );
    };
    connect ( sources->model (), &QAbstractItemModel::rowsInserted, this, refresh );
    connect ( sources->model (), &QAbstractItemModel::rowsRemoved, this, refresh );
    connect ( sources, &QTreeWidget::itemSelectionChanged, this, refresh );
    count->setSizePolicy ( QSizePolicy::Ignored, QSizePolicy::Preferred );
    sourceRow->addWidget ( count, 1 );
    auto* add = button ( "添加(&A)" );
    add->setObjectName ( "addInput" );
    auto* remove = button ( "移除(&D)" );
    add->setIcon ( icon ( Glyph::Add, 16, colors ().text ) );
    remove->setIcon ( icon ( Glyph::Delete, 16, colors ().text ) );
    for ( auto* b : { add, remove } )
    {
        b->setFixedWidth ( 94 );
        sourceRow->addWidget ( b );
        b->setVisible ( !convert );
    }
    remove->setEnabled ( false );
    connect (
        add,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            addFiles ( getInputs ( this ) );
        }
    );
    connect (
        sources,
        &QTreeWidget::itemSelectionChanged,
        this,
        [ =, this ]
        {
            remove->setEnabled ( !sources->selectedItems ().isEmpty () );
        }
    );
    connect (
        remove,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            for ( auto* row : sources->selectedItems () )
                delete row;
            if ( !customName )
                updateName ( false );
        }
    );
    if ( !convert )
    {
        auto* insert = new QShortcut ( QKeySequence ( Qt::Key_Insert ), this );
        insert->setContext ( Qt::WidgetWithChildrenShortcut );
        connect ( insert, &QShortcut::activated, add, &QPushButton::click );
        auto* erase = new QShortcut ( QKeySequence ( Qt::Key_Delete ), sources );
        erase->setContext ( Qt::WidgetWithChildrenShortcut );
        connect ( erase, &QShortcut::activated, remove, &QPushButton::click );
    }
    layout->addSpacing ( 4 );
    layout->addWidget ( heading ( "压缩设置" ) );
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing ( 12 );
    grid->setVerticalSpacing ( 9 );
    grid->setColumnMinimumWidth ( 0, narrow ? 0 : 88 );
    grid->setColumnMinimumWidth ( 1, narrow ? 148 : 204 );
    grid->setColumnStretch ( 3, 1 );
    auto* browse = button ( "浏览(&B)…" );
    browse->setFixedWidth ( 100 );
    output = new QLineEdit;
    output->setObjectName ( "packPath" );
    grid->addWidget ( new QLabel ( "文件名" ), 0, 0 );
    grid->addWidget ( output, 0, 1, 1, 4 );
    grid->addWidget ( browse, 0, 5 );
    format = new ComboBox;
    format->setObjectName ( "packFormat" );
    format->setMaxVisibleItems ( 15 );
    for ( auto ext : packFormats () )
        format->addItem ( ext == "exe" ? QStringLiteral ( "EXE  自解压 (7Z)" ) : ext.toUpper (), ext );
    format->setCurrentIndex ( std::max ( 0, format->findData ( prefs.get ( "format", "zip" ) ) ) );
    password = button ( "设置密码(&P)…" );
    password->setFixedWidth ( 150 );
    password->setIcon ( icon ( Glyph::Lock, 16, colors ().text ) );
    password->setObjectName ( "packPassword" );
    grid->addWidget ( new QLabel ( "压缩格式" ), 1, 0 );
    grid->addWidget ( format, 1, 1 );
    grid->addWidget ( password, 1, 2, 1, narrow ? 4 : 1, Qt::AlignLeft );
    volumes = new ComboBox;
    volumes->setEditable ( true );
    volumes->setObjectName ( "packVolume" );
    volumes->setMaxVisibleItems ( 10 );
    volumes->addItems (
        { "不分卷",
            "1 MB",
            "3 MB",
            "4 MB",
            "5 MB",
            "10 MB",
            "20 MB",
            "25 MB (Gmail)",
            "100 MB",
            "200 MB",
            "300 MB",
            "500 MB",
            "650 MB (CD)",
            "700 MB (CD)",
            "1 GB",
            "2 GB",
            "2000 MB",
            "4000 MB",
            "4 GB (FAT32)",
            "4.7 GB (DVD)",
            "自定义大小" }
    );
    connect (
        volumes,
        &QComboBox::activated,
        this,
        [ this ] ( int index )
        {
            if ( index == volumes->count () - 1 )
            {
                volumes->lineEdit ()->selectAll ();
                volumes->lineEdit ()->setFocus ();
            }
        }
    );
    volumes->setCurrentIndex ( 0 );
    auto* volLabel = new QLabel ( "分卷" );
    grid->addWidget ( volLabel, 2, 0 );
    grid->addWidget ( volumes, 2, 1 );
    levels = new ComboBox;
    levels->setObjectName ( "packLevel" );
    levels->addItems ( { "0   仅存储", "1   快速压缩", "2   标准压缩", "3   极限压缩" } );
    levels->setCurrentIndex ( prefs.number ( "level", 3 ) );
    auto* levelLabel = new QLabel ( "压缩级别" );
    grid->addWidget ( levelLabel, 3, 0 );
    grid->addWidget ( levels, 3, 1 );
    advanced = button ( "高级设置 »" );
    advanced->setObjectName ( "packAdvanced" );
    advanced->setFixedWidth ( 150 );
    advanced->setCheckable ( true );
    grid->addWidget ( advanced, 3, 2, 1, narrow ? 4 : 1, Qt::AlignLeft );
    layout->addLayout ( grid );
    auto* checks   = new QWidget;
    auto* checkRow = new QHBoxLayout ( checks );
    checkRow->setContentsMargins ( 0, 3, 0, 3 );
    checkRow->setSpacing ( 24 );
    verify = new QCheckBox ( "测试压缩文件(&T)" );
    verify->setObjectName ( "packVerify" );
    verify->setChecked ( prefs.enabled ( "verify", true ) );
    discard = new QCheckBox ( "压缩后删除原始文件" );
    discard->setObjectName ( "packDiscard" );
    each = new QCheckBox ( "每项单独压缩" );
    each->setObjectName ( "packEach" );
    discard->setVisible ( !convert );
    each->setVisible ( !convert );
    checkRow->addWidget ( verify );
    checkRow->addWidget ( discard );
    checkRow->addWidget ( each );
    checkRow->addStretch ();
    ( narrow ? outer : layout )->addWidget ( checks );
    outer->addWidget ( line () );
    auto* bottom = new QHBoxLayout;
    bottom->setSpacing ( 12 );
    more = new QCheckBox ( "更多选项" );
    more->setObjectName ( "packMore" );
    bottom->addWidget ( more );
    bottom->addStretch ();
    start = button ( "开始压缩(&S)", true );
    auto* cancel = button ( "取消" );
    start->setObjectName ( "packStart" );
    start->setDefault ( true );
    for ( auto* b : { start, cancel } )
    {
        b->setFixedWidth ( 100 );
        bottom->addWidget ( b );
    }
    outer->addLayout ( bottom );
    connect (
        more,
        &QCheckBox::toggled,
        this,
        [ =, this ] ( bool yes )
        {
            for ( auto* w : QList<QWidget*>{ volLabel, levelLabel, volumes, levels, advanced, checks } )
                w->setVisible ( yes );
            if ( !yes )
            {
                // A destructive or per-input action must never remain hidden.
                discard->setChecked ( false );
                each->setChecked ( false );
                advanced->setChecked ( false );
            }
            if ( advancedPane )
            {
                options.set ( "morePack", yes );
                if ( !yes )
                    options.set ( "packAdvancedVisible", false );
                setMinimumHeight ( yes ? 462 : 360 );
                this->layout ()->activate ();
                resize ( width (), height () + ( yes ? 102 : -102 ) );
            }
        }
    );
    const bool expand = prefs.enabled ( "morePack", true );
    more->setChecked ( true );
    more->setChecked ( expand );
    if ( !expand )
    {
        setMinimumHeight ( 360 );
        resize ( width (), 463 );
    }
    loadCodec ();
    settings.hideNames   = prefs.enabled ( "packHideNames", true );
    const int solidBlock = prefs.number ( "solidBlockMiB", 512 );
    settings.solid       = solidBlock != -1;
    settings.solidMiB    = std::max ( 0, solidBlock );
    if ( solidBlock < -1 || solidBlock > 4096 || ( solidBlock > 0 && ( solidBlock & ( solidBlock - 1 ) ) ) )
        settings.solidMiB = 512;
    settings.skipIncompressible = prefs.enabled ( "skipIncompressible", true );
    settings.utf8               = prefs.enabled ( "zipUtf8", true );
    settings.unicodeExtra       = prefs.enabled ( "zipUnicodeExtra" );
    settings.preserveNtfs       = prefs.enabled ( "ntfsTime", true );
    settings.skipThumbs         = prefs.enabled ( "skipThumbs" );
    settings.skipRoot           = prefs.enabled ( "skipRoot" ) && !original;
    connect (
        output,
        &QLineEdit::textEdited,
        this,
        [ this ]
        {
            customName = true;
        }
    );
    connect (
        format,
        &QComboBox::currentIndexChanged,
        this,
        [ this ]
        {
            loadCodec ();
            updateName ( customName );
        }
    );
    connect (
        browse,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            const auto ext  = format->currentData ().toString ();
            auto       file = QFileDialog::getSaveFileName (
                this,
                "选择压缩文件",
                outputPath (),
                ext.toUpper () + " 压缩文件 (*." + ext + ")",
                nullptr,
                QFileDialog::DontConfirmOverwrite
            );
            if ( !file.isEmpty () )
            {
                customName = true;
                output->setText ( native ( file ) );
            }
        }
    );
    connect (
        password,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            const bool zip    = canonicalFormat ( format->currentData ().toString () ) == "zip";
            auto       secret = promptPassword (
                this,
                true,
                zip ? "设置 ZIP 密码。支持英文、数字和半角符号，留空可清除密码。"
                    : "设置 7Z 密码。建议使用至少 8 位的密码。留空可清除密码。",
                settings.password
            );
            if ( !secret )
                return;
            settings.password = *secret;
            password->setText ( settings.password.isEmpty () ? "设置密码(&P)…" : "已设置密码(&P)…" );
            if ( !customName )
                updateName ( false );
        }
    );
    connect (
        volumes,
        &QComboBox::currentTextChanged,
        this,
        [ this ]
        {
            if ( !customName )
                updateName ( false );
        }
    );
    connect (
        discard,
        &QCheckBox::toggled,
        this,
        [ this ] ( bool checked )
        {
            if ( checked )
                verify->setChecked ( true );
            verify->setEnabled ( !checked );
        }
    );
    connect (
        each,
        &QCheckBox::toggled,
        this,
        [ this ] ( bool yes )
        {
            if ( yes )
                output->setToolTip ( "将使用此路径的父目录，压缩包按每个源文件分别命名。" );
            else
                output->setToolTip ( {} );
        }
    );
    createAdvancedPane ();
    body->addWidget ( advancedPane );
    connect ( advanced, &QPushButton::toggled, this, &PackDialog::showAdvancedPane );
    connect (
        advanced,
        &QPushButton::clicked,
        this,
        [ this ] ( bool open )
        {
            options.set ( "packAdvancedVisible", open );
        }
    );
    connect ( start, &QPushButton::clicked, this, &PackDialog::accept );
    connect ( cancel, &QPushButton::clicked, this, &QDialog::reject );
    if ( original )
        addFiles ( { original->path } );
    else
        addFiles ( files );
    updateName ( false );
    advanced->setChecked ( expand && prefs.enabled ( "packAdvancedVisible" ) );
    output->setFocus ();
    auto base = qtPath ( output->text () ).section ( '/', -1 );
    output->setSelection ( int ( output->text ().size () - base.size () ), int ( withoutFormat ( base ).size () ) );
}
void PackDialog::addFiles ( const QStringList& paths )
{
    QSet<QString> current;
    for ( int i = 0; i < sources->topLevelItemCount (); ++i )
        current.insert ( sources->topLevelItem ( i )->data ( 0, Qt::UserRole ).toString () );
    for ( const auto& path : paths )
    {
        QFileInfo f ( path );
        if ( !f.exists () || current.contains ( f.absoluteFilePath () ) )
            continue;
        auto* row = new QTreeWidgetItem (
            sources,
            { f.fileName (), f.isDir () ? QString{} : formatSize ( f.size () ), native ( f.absolutePath () ) }
        );
        row->setIcon ( 0, entryIcon ( f.fileName (), f.isDir () ) );
        row->setTextAlignment ( 1, Qt::AlignRight | Qt::AlignVCenter );
        row->setData ( 0, Qt::UserRole, f.absoluteFilePath () );
        row->setToolTip ( 0, native ( f.absoluteFilePath () ) );
        current.insert ( f.absoluteFilePath () );
    }
    if ( !customName )
        updateName ( false );
}
QString PackDialog::outputFolder () const
{
    const auto volume = volumes->currentText ().trimmed ();
    const bool split  = volumes->isEnabled () && !volume.isEmpty () && volume != "不分卷";
    const auto folder = packFolder ( options, split, !settings.password.isEmpty () );
    QString    root   = preferredFolder;
    if ( root.isEmpty () && sources->topLevelItemCount () )
        root = QFileInfo ( sources->topLevelItem ( 0 )->data ( 0, Qt::UserRole ).toString () ).absolutePath ();
    if ( root.isEmpty () )
        root = QStandardPaths::writableLocation ( QStandardPaths::DesktopLocation );
    return folder.isEmpty () ? root : QDir ( root ).absoluteFilePath ( folder );
}

QString PackDialog::outputPath () const
{
    const auto path = qtPath ( output->text () );
    // Resolve edits against the same folder as the suggestion, never the process working directory.
    return path.isEmpty () || QDir::isAbsolutePath ( path ) ? path : QDir ( outputFolder () ).absoluteFilePath ( path );
}

void PackDialog::updateName ( bool keepStem )
{
    const auto fmt         = format->currentData ().toString ();
    const bool canPassword = canonicalFormat ( fmt ) == "zip" || canonicalFormat ( fmt ) == "7z";
    const bool disc = fmt == "iso";
    const bool storageOnly = fmt == "tar" || disc;
    start->setText ( disc ? "创建映像(&S)" : fmt == "tar" ? "开始打包(&S)" : "开始压缩(&S)" );
    verify->setText ( disc ? "校验映像内容(&T)" : "测试压缩文件(&T)" );
    discard->setText ( disc ? "创建后删除原始文件" : "压缩后删除原始文件" );
    each->setText ( disc ? "每项单独创建" : "每项单独压缩" );
    const bool canStore = canPassword || storageOnly;
    if ( storageOnly && savedLevel < 0 )
    {
        savedLevel = levels->currentIndex ();
        levels->setCurrentIndex ( 0 );
    }
    else if ( !storageOnly && savedLevel >= 0 )
    {
        levels->setCurrentIndex ( savedLevel );
        savedLevel = -1;
    }
    if ( !canStore && levels->currentIndex () == 0 )
        levels->setCurrentIndex ( 1 );
    if ( auto* model = qobject_cast<QStandardItemModel*> ( levels->model () ) )
        model->item ( 0 )->setEnabled ( canStore );
    levels->setToolTip (
        fmt == "zpaq"                 ? "ZPAQ 可使用 m1、m2、m3 三档。创建后不支持修改、分卷或密码。"
        : canStore                     ? ""
                                      : "流式压缩最低使用快速压缩等级。"
    );
    const QStringList labels{ "快速压缩", "标准压缩", "极限压缩" };
    for ( int i = 1; i <= 3; ++i )
    {
        levels->setItemText ( i, ( fmt == "zpaq" ? "m" : "" ) + QString::number ( i ) + "   " + labels.at ( i - 1 ) );
    }
    password->setEnabled ( canPassword );
    volumes->setEnabled ( canPassword && fmt != "exe" );
    volumes->setToolTip (
        fmt == "zip" ? "按 .z01、.z02、.zip 分卷。请将所有分卷放在一起，打开最后的 .zip。"
                     : "按 .001、.002 分卷。请将所有分卷放在一起，打开第一卷。"
    );
    if ( fmt == "exe" )
        volumes->setCurrentIndex ( 0 );
    format->setToolTip (
        fmt == "zpaq"  ? "生成标准 ZPAQ 日志式归档。可浏览、预览、测试和解压，不能向原包追加文件。"
        : fmt == "iso" ? "创建数据光盘映像。大文件或长路径自动使用 UDF，其余使用 ISO 9660 + Joliet。"
        : fmt == "exe" ? "使用标准 7-Zip 自解压窗口。接收方可在 Windows 上选择目录，无需安装解压程序。"
                       : ""
    );
    levels->setEnabled ( !storageOnly );
    advanced->setEnabled ( canPassword || canonicalFormat ( fmt ).startsWith ( "tar" ) );
    if ( !canPassword )
    {
        settings.password.clear ();
        password->setText ( "设置密码(&P)…" );
        volumes->setCurrentIndex ( 0 );
    }
    QString base = withoutFormat ( qtPath ( output->text () ) );
    if ( !keepStem || base.isEmpty () )
    {
        const QDir dir ( outputFolder () );
        base = dir.filePath ( "新建压缩" );
        if ( sources->topLevelItemCount () > 0 )
        {
            const auto      first = sources->topLevelItem ( 0 )->data ( 0, Qt::UserRole ).toString ();
            const QFileInfo f ( first );
            base = dir.filePath (
                sources->topLevelItemCount () == 1 ? ( rawStream ( fmt ) ? f.fileName () : sourceBase ( first ) )
                                                   : f.dir ().dirName ()
            );
            if ( original )
                base += " (转换)";
        }
    }
    output->setText ( native ( base + "." + fmt ) );
}
namespace
{
QStringList methodsFor ( const QString& format )
{
    return canonicalFormat ( format ) == "zip"
             ? QStringList{ "Deflate", "XZ", "Deflate64", "BZip2", "LZMA", "PPMd", "Copy" }
             : QStringList{ "LZMA2", "LZMA", "BZip2", "PPMd", "Copy" };
}
} // namespace
void PackDialog::loadCodec ()
{
    const auto suffix           = format->currentData ().toString ();
    const auto key              = suffix == "exe" ? QStringLiteral ( "7z" ) : suffix;
    const bool supported        = key == "zip" || key == "zipx" || key == "7z";
    settings.forceZip64         = key == "zip" && options.enabled ( "forceZip64" );
    settings.threads            = std::clamp ( options.number ( "threads" ), 0, 32 );
    settings.independentThreads = false;
    settings.method.clear ();
    if ( !supported )
        return;
    const auto changed = codecChanges.constFind ( key );
    if ( changed != codecChanges.cend () )
    {
        settings.method             = changed->first;
        settings.threads            = changed->second;
        settings.independentThreads = true;
        return;
    }
    const auto method = options.get ( "packMethod-" + key ).toString ();
    if ( methodsFor ( suffix ).contains ( method ) )
        settings.method = method;
    const auto limit = options.get ( "packThreads-" + key );
    if ( limit.isValid () )
    {
        settings.threads            = std::clamp ( limit.toInt (), 0, 32 );
        settings.independentThreads = true;
    }
}
void PackDialog::createAdvancedPane ()
{
    advancedPane = new QFrame;
    advancedPane->setObjectName ( "packAdvancedPane" );
    advancedPane->setStyleSheet (
        QString ( "QFrame#packAdvancedPane{background:%1;border:0;border-radius:8px;}" )
            .arg ( colors ().field.name () )
    );
    advancedPane->setFixedWidth ( 404 );
    advancedPane->hide ();
    auto* pane = new QVBoxLayout ( advancedPane );
    pane->setContentsMargins ( 14, 14, 14, 14 );
    pane->setSpacing ( 10 );
    auto* title = heading ( {} );
    pane->addWidget ( title );
    pane->addWidget ( line () );

    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy ( QFormLayout::AllNonFixedFieldsGrow );
    form->setHorizontalSpacing ( 12 );
    form->setVerticalSpacing ( 6 );
    auto* method = new ComboBox;
    method->setObjectName ( "packMethod" );
    method->setSizeAdjustPolicy ( QComboBox::AdjustToContents );
    method->setMinimumWidth ( 176 );
    form->addRow ( "压缩方法", method );
    auto* encryption = new QLabel ( "AES-256" );
    form->addRow ( "加密算法", encryption );
    auto* solid = new ComboBox;
    solid->setObjectName ( "solidBlockMiB" );
    solid->setMinimumWidth ( 176 );
    solid->addItem ( "非固实", -1 );
    for ( int size = 1; size <= 4096; size *= 2 )
        solid->addItem ( QString::number ( size ) + " MB", size );
    solid->addItem ( "固实", 0 );
    solid->setCurrentIndex ( solid->findData ( settings.solid ? settings.solidMiB : -1 ) );
    form->addRow ( "固实数据大小", solid );
    auto* threads = new ComboBox;
    threads->setObjectName ( "packThreads" );
    threads->setMinimumWidth ( 176 );
    threads->addItem ( "自动", 0 );
    for ( int n = 1; n <= std::clamp ( QThread::idealThreadCount (), 1, 32 ); ++n )
        threads->addItem ( QString::number ( n ), n );
    form->addRow ( "CPU 线程数", threads );
    for ( auto* field : QList<QWidget*>{ method, encryption, solid, threads } )
        form->labelForField ( field )->setMinimumWidth ( 112 );
    pane->addLayout ( form );

    auto* hidden = new QCheckBox ( "文件名加密" );
    hidden->setObjectName ( "packHideNames" );
    hidden->setChecked ( settings.hideNames );
    pane->addWidget ( hidden );
    tarLinks = new QCheckBox ( "保存硬链接" );
    tarLinks->setObjectName ( "packTarHardLinks" );
    tarLinks->setChecked ( options.enabled ( "tarHardLinks" ) );
    pane->addWidget ( tarLinks );
    useComment  = new QCheckBox ( "文件说明" );
    saveComment = new QCheckBox ( "下次使用此说明" );
    useComment->setObjectName ( "packUseComment" );
    saveComment->setObjectName ( "packSaveComment" );
    useComment->setChecked ( options.enabled ( "useZipComment" ) );
    saveComment->setChecked ( options.enabled ( "rememberZipComment" ) );
    comment = new CommentControl (
        options,
        "packComment",
        saveComment->isChecked () ? options.get ( "savedZipComment" ).toString () : QString{}
    );
    comment->setMinimumHeight ( 70 );
    comment->setMaximumHeight ( 138 );
    auto* commentRow = new QHBoxLayout;
    commentRow->addWidget ( useComment );
    commentRow->addStretch ();
    commentRow->addWidget ( saveComment );
    pane->addLayout ( commentRow );
    pane->addWidget ( comment );
    pane->addStretch ();

    auto allowComment = [ this ]
    {
        const auto text  = volumes->currentText ().trimmed ();
        const bool split = volumes->isEnabled () && !text.isEmpty () && text != "不分卷";
        useComment->setEnabled ( !split || useComment->isChecked () );
        comment->setEnabled ( !split && useComment->isChecked () );
        saveComment->setEnabled ( !split && useComment->isChecked () );
        comment->setPlaceholderText ( split ? "分卷压缩不支持添加说明。" : "" );
    };
    connect ( useComment, &QCheckBox::toggled, this, allowComment );
    connect ( volumes, &QComboBox::currentTextChanged, this, allowComment );
    connect (
        hidden,
        &QCheckBox::toggled,
        this,
        [ this ] ( bool yes )
        {
            settings.hideNames = yes;
        }
    );
    connect (
        solid,
        &QComboBox::currentIndexChanged,
        this,
        [ this, solid ]
        {
            const int value   = solid->currentData ().toInt ();
            settings.solid    = value != -1;
            settings.solidMiB = std::max ( 0, value );
        }
    );
    auto changeCodec = [ this, method, threads ]
    {
        const auto suffix           = format->currentData ().toString ();
        settings.method             = method->currentData ().toString ();
        settings.threads            = threads->currentData ().toInt ();
        settings.independentThreads = true;
        codecChanges.insert (
            suffix == "exe" ? QStringLiteral ( "7z" ) : suffix,
            qMakePair ( settings.method, settings.threads )
        );
    };
    connect ( method, &QComboBox::currentIndexChanged, this, changeCodec );
    connect ( threads, &QComboBox::currentIndexChanged, this, changeCodec );

    auto displayFormat = [ =, this ]
    {
        const auto suffix = format->currentData ().toString ();
        const auto fmt    = canonicalFormat ( suffix );
        const bool zip = fmt == "zip", seven = fmt == "7z";
        title->setText ( zip ? "ZIP/ZIPX 压缩设置" : seven ? "7Z 压缩设置" : "TAR 压缩设置" );
        form->setRowVisible ( method, zip || seven );
        form->setRowVisible ( encryption, zip );
        form->setRowVisible ( solid, seven );
        form->setRowVisible ( threads, zip || seven );
        hidden->setVisible ( seven );
        tarLinks->setVisible ( fmt.startsWith ( "tar" ) );
        for ( auto* field : QList<QWidget*>{ useComment, saveComment, comment } )
            field->setVisible ( zip );
        const QSignalBlocker blockMethod ( method ), blockThreads ( threads );
        if ( zip || seven )
        {
            method->clear ();
            method->addItem ( suffix == "zipx" ? "自动（XZ）" : zip ? "自动（Deflate）" : "自动（LZMA2）", QString{} );
            for ( const auto& item : methodsFor ( suffix ) )
                method->addItem ( item, item );
            method->setCurrentIndex ( std::max ( 0, method->findData ( settings.method ) ) );
            // An explicit per-format limit may have been saved on another machine.
            if ( threads->findData ( settings.threads ) < 0 )
                threads->addItem ( QString::number ( settings.threads ), settings.threads );
            threads->setCurrentIndex ( threads->findData ( settings.threads ) );
        }
        allowComment ();
        showAdvancedPane ();
    };
    connect ( format, &QComboBox::currentIndexChanged, this, displayFormat );
    displayFormat ();
}

void PackDialog::showAdvancedPane ()
{
    const bool show = more->isChecked () && advanced->isChecked () && advanced->isEnabled ();
    advanced->setText ( show ? "« 高级设置" : "高级设置 »" );
    if ( show == !advancedPane->isHidden () )
        return;
    const auto available = screen ()->availableGeometry ();
    const int  before    = width ();
    if ( show )
    {
        // Keep the file list at its current width when there is room.
        const int room = available.width () - layout ()->minimumSize ().width () - 32;
        advancedPane->setFixedWidth ( std::clamp ( room, 328, 404 ) );
    }
    advancedPane->setVisible ( show );
    layout ()->activate ();
    if ( show )
    {
        resize (
            std::max ( before, std::min ( available.width () - 20, before + advancedPane->width () + 10 ) ),
            height ()
        );
        // A small display may have room for only part of the extra width.
        // Undo just that amount on close, preserving any manual resizing.
        addedWidth = width () - before;
    }
    else
        resize ( before - addedWidth, height () );
    if ( show && isVisible () && frameGeometry ().right () > available.right () )
        move ( std::max ( available.left (), available.right () - frameGeometry ().width () + 1 ), y () );
}

void PackDialog::accept ()
{
    if ( !sources->topLevelItemCount () )
    {
        report ( this, windowTitle (), "请添加要压缩的文件或文件夹。" );
        return;
    }
    QString path = outputPath ();
    if ( path.isEmpty () || QFileInfo ( path ).fileName ().isEmpty () )
    {
        report ( this, windowTitle (), "请输入文件名。" );
        return;
    }
    settings.format = format->currentData ().toString ();
    settings.comment =
        canonicalFormat ( settings.format ) == "zip" && useComment->isChecked () ? comment->toPlainText () : QString{};
    settings.storeHardLinks = canonicalFormat ( settings.format ).startsWith ( "tar" ) && tarLinks->isChecked ();
    if ( options.enabled ( "excludeFiles" ) )
    {
        try
        {
            settings.excludedSuffixes = Pack::parseSuffixes ( options.get ( "excludedTypes" ).toString () );
        }
        catch ( const Error& error )
        {
            report ( this, "压缩设置", error.message, error.detail );
            return;
        }
        if ( discard->isChecked () && !settings.excludedSuffixes.isEmpty () )
        {
            report ( this, windowTitle (), "已按扩展名排除文件。请取消压缩后删除，以保留未打包的源文件。" );
            return;
        }
    }
    if ( !path.endsWith ( "." + settings.format, Qt::CaseInsensitive ) )
        path += "." + settings.format;
    if ( canonicalFormat ( settings.format ) == "zip"
         && std::any_of (
             settings.password.cbegin (),
             settings.password.cend (),
             [] ( QChar c )
             {
                 return c.unicode () < 32 || c.unicode () > 126;
             }
         ) )
    {
        report ( this, windowTitle (), "ZIP 密码仅支持英文、数字和半角符号。使用中文密码请选择 7Z。" );
        return;
    }
    int mx[] = { 0, 1, 5, 9 };
    settings.level =
        settings.format == "zpaq" ? levels->currentIndex () : mx[ std::clamp ( levels->currentIndex (), 0, 3 ) ];
    settings.verify = verify->isChecked ();
    // Explicit user methods (including LZMA on existing profiles) take precedence.
    if ( settings.format == "zipx" && settings.method.isEmpty () && settings.level > 0 )
        settings.method = "XZ";
    settings.path      = QDir::cleanPath ( path );
    settings.volumeMiB = 0;
    auto text          = volumes->currentText ().trimmed ().toUpper ();
    if ( volumes->isEnabled () && !text.isEmpty () && text != "不分卷" )
    {
        // Keep the editable field in MiB. Round the decimal DVD capacity down
        // so a volume fits on a disc with 4,700,000,000 available bytes.
        if ( text == "4.7 GB (DVD)" )
            text = QString::number ( 4700000000LL / ( 1024 * 1024 ) ) + " MB";
        else if ( volumes->findText ( volumes->currentText () ) >= 0 )
            text = text.section ( " (", 0, 0 );
        const auto match = QRegularExpression ( R"(^(\d+)\s*(M|G)?I?B?$)" ).match ( text );
        qint64     n     = match.captured ( 1 ).toLongLong ();
        if ( !match.hasMatch () || n < 1 || n > 1048576 )
        {
            report ( this, windowTitle (), "请输入有效分卷大小，如 100 MB。" );
            return;
        }
        settings.volumeMiB = int ( n ) * ( match.captured ( 2 ) == "G" ? 1024 : 1 );
        if ( settings.format == "zip" && settings.volumeMiB > 4096 )
        {
            report ( this, windowTitle (), "每卷 ZIP 最大为 4 GiB 减 1 字节。" );
            return;
        }
        if ( canonicalFormat ( settings.format ) == "zip" && !settings.comment.isEmpty () )
        {
            report ( this, windowTitle (), "添加注释时请关闭分卷。" );
            return;
        }
    }
    settings.inputs.clear ();
    for ( int i = 0; i < sources->topLevelItemCount (); ++i )
        settings.inputs.append ( sources->topLevelItem ( i )->data ( 0, Qt::UserRole ).toString () );
    plans.clear ();
    if ( each->isChecked () )
    {
        auto dir = QFileInfo ( settings.path ).dir ();
        for ( const auto& input : std::as_const ( settings.inputs ) )
        {
            auto plan   = settings;
            plan.inputs = { input };
            plan.path   = dir.filePath (
                ( rawStream ( plan.format ) ? QFileInfo ( input ).fileName () : sourceBase ( input ) ) + "."
                + plan.format
            );
            plans.append ( plan );
        }
    }
    else
        plans.append ( settings );
    QSet<QString> targets;
    for ( auto& plan : plans )
    {
        if ( !original && rawStream ( plan.format )
             && ( plan.inputs.size () != 1 || !QFileInfo ( plan.inputs.first () ).isFile () ) )
        {
            report ( this, windowTitle (), "GZ、BZ2 和 XZ 仅支持单个文件。多文件请使用 TAR.GZ、TAR.BZ2 或 TAR.XZ。" );
            return;
        }
        auto key = plan.path.toCaseFolded ();
        if ( targets.contains ( key ) || settings.inputs.contains ( plan.path, Qt::CaseInsensitive ) )
        {
            report ( this, windowTitle (), "输出与源文件或其他目标重名，请更改文件名。", plan.path );
            return;
        }
        targets.insert ( key );
        if ( QFileInfo::exists ( plan.path ) )
        {
            if ( !confirm ( this, "确认覆盖", "压缩文件已存在。是否替换？\n" + native ( plan.path ), "替换" ) )
                return;
            plan.replace = true;
        }
    }
    recycle = discard->isChecked ();
    if ( recycle && !confirm ( this, "删除原始文件", "压缩成功并通过测试后，将原始文件和文件夹移至回收站。", "继续" ) )
        return;
    options.set ( "morePack", more->isChecked () );
    options.set ( "format", settings.format );
    options.set ( "level", savedLevel >= 0 ? savedLevel : levels->currentIndex () );
    options.set ( "verify", settings.verify );
    for ( auto it = codecChanges.cbegin (); it != codecChanges.cend (); ++it )
    {
        options.set ( "packMethod-" + it.key (), it->first );
        options.set ( "packThreads-" + it.key (), it->second );
    }
    if ( useComment->isChecked () != options.enabled ( "useZipComment" )
         || saveComment->isChecked () != options.enabled ( "rememberZipComment" )
         || ( saveComment->isChecked () && comment->toPlainText () != options.get ( "savedZipComment" ).toString () ) )
    {
        options.set ( "useZipComment", useComment->isChecked () );
        options.set ( "rememberZipComment", saveComment->isChecked () );
        options.set ( "savedZipComment", saveComment->isChecked () ? comment->toPlainText () : QString{} );
    }
    if ( canonicalFormat ( settings.format ).startsWith ( "tar" ) )
        options.set ( "tarHardLinks", settings.storeHardLinks );
    if ( canonicalFormat ( settings.format ) == "7z" )
    {
        options.set ( "packHideNames", settings.hideNames );
        options.set ( "solidBlockMiB", settings.solid ? settings.solidMiB : -1 );
    }
    QDialog::accept ();
}
void PackDialog::dragEnterEvent ( QDragEnterEvent* e )
{
    if ( !localPaths ( e->mimeData () ).isEmpty () )
        e->acceptProposedAction ();
}
void PackDialog::dropEvent ( QDropEvent* e )
{
    addFiles ( localPaths ( e->mimeData () ) );
    e->acceptProposedAction ();
}

namespace
{
class FolderModel final : public QFileSystemModel
{
public:
    using QFileSystemModel::QFileSystemModel;
    QVariant data ( const QModelIndex& index, int role ) const override
    {
        if ( role == Qt::DecorationRole && index.column () == 0 && index.isValid () )
            return index.parent ().isValid () ? icon ( Glyph::Folder, 16 )
                                              : icon ( Glyph::Computer, 16, colors ().accent );
        if ( role == Qt::ToolTipRole && index.isValid () )
            return native ( filePath ( index ) );
        return QFileSystemModel::data ( index, role );
    }
};
class FolderLabel final : public QStyledItemDelegate
{
    QTreeView* tree;

public:
    explicit FolderLabel ( QTreeView* view )
        : QStyledItemDelegate ( view )
        , tree ( view )
    {
    }
    void paint ( QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index ) const override
    {
        // Elide at the viewport edge, keeping the full column available for manual scrolling.
        auto       visible = option;
        const auto bounds  = tree->viewport ()->rect ();
        auto       rect    = QStyle::visualRect ( option.direction, bounds, option.rect );
        if ( rect.left () > bounds.right () )
            return;
        if ( rect.left () >= 0 && rect.right () > bounds.right () )
        {
            rect.setRight ( bounds.right () );
            visible.rect          = QStyle::visualRect ( option.direction, bounds, rect );
            visible.textElideMode = Qt::ElideMiddle;
        }
        QStyledItemDelegate::paint ( p, visible, index );
    }
};
class FolderTree final : public QTreeView
{
    void drawRow ( QPainter* painter, const QStyleOptionViewItem& opt, const QModelIndex& index ) const override
    {
        const bool selected = selectionModel ()->isSelected ( index );
        if ( selected || ( opt.state & QStyle::State_MouseOver ) )
            drawFolderHighlight ( *painter, { 0, opt.rect.y (), viewport ()->width (), opt.rect.height () }, selected );
        QTreeView::drawRow ( painter, opt, index );
    }

    enum class Follow
    {
        Selection,
        Destination,
        Manual
    };
    Follow follow = Follow::Selection;
    void   alignRow ( const QModelIndex& index )
    {
        if ( !index.isValid () )
            return;
        const auto rect = visualRect ( index );
        if ( !rect.isValid () )
            return;
        // ResizeToContents includes the longest sibling. Reveal just this row,
        // reserving up to a third of the viewport for its icon and name.
        auto*     bar    = horizontalScrollBar ();
        const int width  = viewport ()->width ();
        const int start  = QStyle::visualRect ( layoutDirection (), viewport ()->rect (), rect ).left ();
        const int extent = std::min ( sizeHintForIndex ( index ).width () + 4, width / 3 );
        bar->setValue ( bar->value () + start + extent - width );
    }
    void resizeEvent ( QResizeEvent* event ) override
    {
        QTreeView::resizeEvent ( event );
        if ( follow != Follow::Manual )
            alignRow ( currentIndex () );
    }

public:
    explicit FolderTree ( QFileSystemModel* folders )
    {
        setModel ( folders );
        setItemDelegate ( new FolderLabel ( this ) );
        // The asynchronous scan may add or sort siblings above the selection.
        // Recheck after layout, but never undo a user's scroll.
        auto keepVisible = [ this ]
        {
            if ( follow == Follow::Manual || !isVisible () || !currentIndex ().isValid () )
                return;
            const auto row = visualRect ( currentIndex () );
            if ( !row.isValid () ) // Do not reopen a collapsed parent.
                return;
            if ( follow == Follow::Destination )
                scrollTo ( currentIndex (), PositionAtBottom );
            else if ( row.top () < 0 || row.bottom () >= viewport ()->height () )
                scrollTo ( currentIndex (), PositionAtCenter );
        };
        connect ( folders, &QAbstractItemModel::layoutChanged, this, keepVisible, Qt::QueuedConnection );
        connect ( verticalScrollBar (), &QScrollBar::rangeChanged, this, keepVisible, Qt::QueuedConnection );
        connect (
            selectionModel (),
            &QItemSelectionModel::currentChanged,
            this,
            [ this ]
            {
                follow = Follow::Selection;
            }
        );
        for ( auto* bar : { horizontalScrollBar (), verticalScrollBar () } )
            connect (
                bar,
                &QScrollBar::actionTriggered,
                this,
                [ this ]
                {
                    follow = Follow::Manual;
                }
            );
    }
    void scrollTo ( const QModelIndex& index, ScrollHint hint = EnsureVisible ) override
    {
        auto edge = index;
        if ( hint == PositionAtBottom && index == currentIndex () )
        {
            follow = Follow::Destination;
            // Keep the parent chain in sight while showing the first two
            // children beneath the destination, even after a delayed sort.
            for ( int i = 0; i < 2; ++i )
            {
                const auto below = indexBelow ( edge );
                if ( !below.isValid () )
                    break;
                edge = below;
            }
        }
        QTreeView::scrollTo ( edge, hint );
        alignRow ( index );
    }
};
} // namespace
ExtractDialog::ExtractDialog (
    QWidget*       parent,
    Options&       prefs,
    const Archive& a,
    QStringList    selectedFiles,
    const QString& outerDirectory
)
    : QDialog ( parent )
    , options ( prefs )
    , archive ( a )
    , nested ( !outerDirectory.isEmpty () )
{
    setWindowTitle ( "选择解压路径" );
    setObjectName ( "extractDialog" );
    setSizeGripEnabled ( false );
    resize ( 654, 552 );
    setMinimumSize ( 572, 435 );
    compact ( this );
    request.selection = std::move ( selectedFiles );
    auto* layout      = new QVBoxLayout ( this );
    layout->setContentsMargins ( 16, 14, 16, 14 );
    layout->setSpacing ( 9 );
    auto* top = new QHBoxLayout;
    top->setSpacing ( 12 );
    auto* destLabel = new QLabel ( "目标路径(&D)" );
    destLabel->setFixedWidth ( 98 );
    folder = new ComboBox;
    folder->setObjectName ( "extractPath" );
    folder->setEditable ( true );
    folder->setInsertPolicy ( QComboBox::NoInsert );
    folder->setSizePolicy ( QSizePolicy::Ignored, QSizePolicy::Fixed );
    folder->addItems ( prefs.get ( "destinations" ).toStringList () );
    destLabel->setBuddy ( folder );
    top->addWidget ( destLabel );
    top->addWidget ( folder, 1 );
    layout->addLayout ( top );
    auto* browse = new QHBoxLayout;
    browse->setSpacing ( 10 );
    auto* side = new QFrame;
    side->setObjectName ( "locations" );
    side->setStyleSheet ( "QToolButton{border-radius:6px;padding:3px 4px;text-align:left;}" );
    auto* bar = new QVBoxLayout ( side );
    bar->setContentsMargins ( 0, 4, 0, 4 );
    bar->setSpacing ( 4 );
    side->setFixedWidth ( 100 );
    auto place = [ & ] ( Glyph g, QString title, QStandardPaths::StandardLocation location, bool computer = false )
    {
        auto* key = new QToolButton;
        key->setIcon ( icon ( g, 18, colors ().text ) );
        key->setIconSize ( { 18, 18 } );
        key->setText ( title );
        key->setToolButtonStyle ( Qt::ToolButtonTextBesideIcon );
        key->setAutoRaise ( true );
        key->setFocusPolicy ( Qt::StrongFocus );
        key->setSizePolicy ( QSizePolicy::Expanding, QSizePolicy::Fixed );
        key->setFixedHeight ( 36 );
        key->setToolTip ( computer ? "显示所有驱动器" : native ( QStandardPaths::writableLocation ( location ) ) );
        connect (
            key,
            &QToolButton::clicked,
            this,
            [ this, location, computer ]
            {
                if ( computer )
                {
                    paths->collapseAll ();
                    paths->scrollToTop ();
                    paths->setFocus ();
                }
                else
                    choosePath ( QStandardPaths::writableLocation ( location ) );
            }
        );
        bar->addWidget ( key, 1 );
    };
    place ( Glyph::Desktop, "桌面", QStandardPaths::DesktopLocation );
    place ( Glyph::Folder, "我的文档", QStandardPaths::DocumentsLocation );
    place ( Glyph::Photos, "我的图片", QStandardPaths::PicturesLocation );
    place ( Glyph::Computer, "我的电脑", QStandardPaths::HomeLocation, true );
    bar->addStretch ();
    browse->addWidget ( side );
    fs = new FolderModel ( this );
    fs->setReadOnly ( true );
    fs->setOption ( QFileSystemModel::DontUseCustomDirectoryIcons );
    fs->setOption ( QFileSystemModel::DontWatchForChanges );
    fs->setFilter ( QDir::AllDirs | QDir::NoDotAndDotDot | QDir::Drives );
    fs->setRootPath ( "" );
    paths = new FolderTree ( fs );
    paths->setObjectName ( "extractTree" );
    paths->setHeaderHidden ( true );
    for ( int i = 1; i < fs->columnCount (); ++i )
        paths->hideColumn ( i );
    paths->setIconSize ( QSize ( 16, 16 ) );
    paths->setIndentation ( 18 );
    paths->setUniformRowHeights ( true );
    paths->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
    paths->header ()->setStretchLastSection ( false );
    paths->header ()->setSectionResizeMode ( 0, QHeaderView::ResizeToContents );
    paths->setStyleSheet ( QString (
        "QTreeView#extractTree{border-radius:8px;border:1px solid transparent;background:%1;padding:5px;selection-background-color:transparent;}"
        "QTreeView#extractTree:focus{border-color:%2;}"
        "QTreeView::item{min-height:26px;padding:0px 3px;}"
        "QTreeView::item:selected,QTreeView::item:selected:!active,QTreeView::item:hover{background:transparent;color:%3;}"
        "QTreeView::branch:selected{background:transparent;}"
        "QTreeView::corner{background:transparent;}"
    ).arg ( colors ().field.name (), colors ().accent.name (), colors ().text.name () ) );
    browse->addWidget ( paths, 1 );
    layout->addLayout ( browse, 1 );
    auto* choices = new QHBoxLayout;
    choices->setContentsMargins ( 0, 3, 0, 3 );
    auto* which = new QLabel ( "解压范围" );
    which->setFixedWidth ( 98 );
    auto* all = new QRadioButton ( "全部文件(&A)" );
    all->setObjectName ( "extractAll" );
    selected = new QRadioButton ( "选定的文件(&S)" );
    selected->setObjectName ( "extractSelected" );
    selected->setEnabled ( !request.selection.isEmpty () );
    all->setChecked ( request.selection.isEmpty () );
    selected->setChecked ( !request.selection.isEmpty () );
    auto* child = button ( "新建文件夹(&N)" );
    choices->setSpacing ( 12 );
    choices->addWidget ( which );
    choices->addWidget ( all );
    choices->addSpacing ( 14 );
    choices->addWidget ( selected );
    choices->addStretch ();
    choices->addWidget ( child );
    layout->addLayout ( choices );
    layout->addWidget ( line () );
    auto* lower = new QGridLayout;
    lower->setHorizontalSpacing ( 12 );
    lower->setVerticalSpacing ( 8 );
    named = new QCheckBox ( "解压到与压缩包同名的子文件夹(&E)" );
    named->setObjectName ( "extractNamed" );
    named->setChecked ( prefs.enabled ( "named", true ) );
    remember = new QCheckBox ( "记住设置(&R)" );
    remember->setObjectName ( "extractRemember" );
    remember->setChecked ( prefs.enabled ( "rememberExtract" ) );
    afterEnabled = new QCheckBox ( "解压成功后" );
    afterEnabled->setObjectName ( "extractAfterEnabled" );
    conflict = new ComboBox;
    conflict->setObjectName ( "extractConflict" );
    conflict->addItems ( { "自动重命名", "跳过", "逐个询问" } );
    conflict->setCurrentIndex ( std::clamp ( prefs.number ( "conflict" ), 0, 2 ) );
    after = new ComboBox;
    after->setObjectName ( "extractAfter" );
    after->addItems ( { "删除压缩文件", "退出程序", "删除压缩文件并退出" } );
    after->setCurrentIndex ( std::clamp ( prefs.number ( "after", 0 ), 0, 2 ) );
    afterEnabled->setChecked ( !nested && prefs.enabled ( "afterEnabled" ) );
    after->setEnabled ( afterEnabled->isChecked () );
    connect ( afterEnabled, &QCheckBox::toggled, after, &QComboBox::setEnabled );
    auto updateActions = [ this ]
    {
        const bool canRemove = !nested && archive.volumes == 1 && !selected->isChecked ();
        if ( auto* model = qobject_cast<QStandardItemModel*> ( after->model () ) )
        {
            for ( int row : { 0, 2 } )
                model->item ( row )->setEnabled ( canRemove );
        }
        if ( !canRemove && after->currentIndex () != 1 )
        {
            afterEnabled->setChecked ( false );
            after->setCurrentIndex ( 1 );
        }
        after->setToolTip (
            canRemove ? "删除压缩文件前会请求确认。" : "选定解压、嵌套压缩包或分卷解压时保留原压缩包。"
        );
    };
    connect ( selected, &QRadioButton::toggled, this, updateActions );
    updateActions ();
    auto *ok = button ( "解压", true ), *cancel = button ( "取消" );
    ok->setObjectName ( "extractStart" );
    ok->setDefault ( true );
    for ( auto* b : { ok, cancel } )
    {
        b->setMinimumSize ( 80, 32 );
        b->setSizePolicy ( QSizePolicy::Minimum, QSizePolicy::Fixed );
    }
    lower->addWidget ( named, 0, 0, 1, 2 );
    lower->addWidget ( remember, 0, 2, 1, 2, Qt::AlignRight );
    lower->setColumnMinimumWidth ( 0, 98 );
    lower->setColumnStretch ( 1, 1 );
    lower->addWidget ( new QLabel ( "遇到同名文件" ), 1, 0 );
    lower->addWidget ( conflict, 1, 1 );
    lower->addWidget ( afterEnabled, 2, 0 );
    lower->addWidget ( after, 2, 1 );
    lower->addWidget ( ok, 2, 2 );
    lower->addWidget ( cancel, 2, 3 );
    layout->addLayout ( lower );
    connect (
        paths->selectionModel (),
        &QItemSelectionModel::currentChanged,
        this,
        [ this ] ( const QModelIndex& idx )
        {
            if ( idx.isValid () && paths->hasFocus () )
                folder->setEditText ( native ( fs->filePath ( idx ) ) );
        }
    );
    connect (
        paths,
        &QTreeView::clicked,
        this,
        [ this ] ( auto idx )
        {
            folder->setEditText ( native ( fs->filePath ( idx ) ) );
        }
    );
    connect (
        paths,
        &QTreeView::doubleClicked,
        this,
        [ this ] ( auto idx )
        {
            choosePath ( fs->filePath ( idx ) );
        }
    );
    connect (
        folder,
        &QComboBox::textActivated,
        this,
        [ this ] ( auto text )
        {
            choosePath ( qtPath ( text ) );
        }
    );
    connect (
        child,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            auto name = archive.stem ();
            if ( !askName ( this, true, name ) || name.isEmpty () )
                return;
            if ( !validPath ( name ) || name.contains ( '/' ) )
            {
                report ( this, "新建文件夹", "名称无效。" );
                return;
            }
            const auto base = qtPath ( folder->currentText () );
            if ( base.isEmpty () || !QDir::isAbsolutePath ( base ) )
            {
                report ( this, windowTitle (), "请选择完整的目标路径。" );
                return;
            }
            const auto path = QDir ( base ).filePath ( name );
            try
            {
                detail::ensureDirectory ( path );
            }
            catch ( const Error& e )
            {
                report ( this, windowTitle (), e.message, e.detail );
                return;
            }
            fs->setRootPath ( path );
            choosePath ( path );
            named->setChecked ( false );
        }
    );
    connect ( ok, &QPushButton::clicked, this, &ExtractDialog::accept );
    connect ( cancel, &QPushButton::clicked, this, &QDialog::reject );
    choosePath (
        prefs.enabled ( "rememberExtract" ) && !folder->currentText ().isEmpty () ? qtPath ( folder->currentText () )
        : nested                                                                  ? outerDirectory
                                                                                  : QFileInfo ( a.path ).absolutePath ()
    );
    folder->setFocus ();
    QTimer::singleShot (
        0,
        this,
        [ this ]
        {
            folder->lineEdit ()->setCursorPosition ( 0 );
            folder->lineEdit ()->deselect ();
        }
    );
}
void ExtractDialog::choosePath ( const QString& path )
{
    folder->setEditText ( native ( path ) );
    if ( !QFileInfo ( path ).isDir () )
        return;
    auto node = fs->index ( path );
    for ( auto p = node.parent (); p.isValid (); p = p.parent () )
        paths->expand ( p );
    paths->setCurrentIndex ( node );
    paths->expand ( node );
    // Arm the destination before returning to the event loop. FolderTree
    // handles subsequent layouts only while the user has not scrolled.
    if ( node.isValid () )
        paths->scrollTo ( node, QAbstractItemView::PositionAtBottom );
}
void ExtractDialog::accept ()
{
    auto path = qtPath ( folder->currentText () );
    if ( path.isEmpty () || !QDir::isAbsolutePath ( path ) )
    {
        report ( this, windowTitle (), "请选择完整的目标路径。" );
        return;
    }
    if ( afterEnabled->isChecked () )
    {
        const bool remove = after->currentIndex () != 1;
        if ( remove && ( nested || selected->isChecked () || archive.volumes > 1 ) )
        {
            report ( this, windowTitle (), "选定解压、嵌套压缩文件或分卷文件不能在解压后自动删除。" );
            return;
        }
        const auto message = options.enabled ( "useTrashWhenDelete", true )
                               ? "解压全部文件成功后，将原压缩文件移至回收站。"
                               : "解压全部文件成功后，将再次询问是否永久删除原压缩文件。永久删除无法撤销。";
        if ( remove && !confirm ( this, windowTitle (), message, "继续" ) )
            return;
    }
    recycle             = afterEnabled->isChecked () && after->currentIndex () != 1;
    quit                = afterEnabled->isChecked () && after->currentIndex () != 0;
    request.destination = named->isChecked () ? QDir ( path ).filePath ( archive.stem () ) : path;
    if ( !selected->isChecked () )
        request.selection.clear ();
    options.set ( "rememberExtract", remember->isChecked () );
    conflictPolicy = conflict->currentIndex ();
    if ( remember->isChecked () )
        options.set ( "conflict", conflictPolicy );
    options.set ( "named", remember->isChecked () ? named->isChecked () : true );
    if ( !nested && !selected->isChecked () && archive.volumes == 1 )
    {
        options.set ( "afterEnabled", remember->isChecked () && afterEnabled->isChecked () );
        options.set ( "after", after->currentIndex () );
    }
    else if ( !remember->isChecked () )
        options.set ( "afterEnabled", false );
    if ( options.enabled ( "history", true ) )
    {
        auto list = options.get ( "destinations" ).toStringList ();
        list.removeAll ( native ( path ) );
        list.prepend ( native ( path ) );
        options.set ( "destinations", list.mid ( 0, 10 ) );
    }
    QDialog::accept ();
}

PreviewDialog::PreviewDialog ( QWidget* parent, const Entry& item, const QByteArray& data, bool edit )
    : QDialog ( parent )
    , text ( nullptr )
    , picture ( nullptr )
{
    setWindowTitle ( item.name () + " - 预览" );
    setObjectName ( "previewDialog" );
    setMinimumSize ( 500, 320 );
    resize ( 740, 510 );
    compact ( this );
    auto* layout = new QVBoxLayout ( this );
    layout->setContentsMargins ( 9, 8, 9, 10 );
    auto* tools       = new QHBoxLayout;
    auto* description = new QLabel;
    description->setTextFormat ( Qt::PlainText );
    tools->addWidget ( description, 1 );
    layout->addLayout ( tools );
    auto tool = [ & ] ( Glyph glyph, QString name, auto action )
    {
        auto* key = new QToolButton;
        key->setIcon ( icon ( glyph, 18 ) );
        key->setToolTip ( name );
        key->setAccessibleName ( name );
        key->setAutoRaise ( true );
        tools->addWidget ( key );
        connect ( key, &QToolButton::clicked, this, action );
    };
    QBuffer buffer;
    buffer.setData ( data );
    buffer.open ( QIODevice::ReadOnly );
    QImageReader reader ( &buffer );
    reader.setAutoTransform ( true );
    const auto sz = reader.size ();
    if ( sz.isValid () && qint64 ( sz.width () ) * sz.height () < 65000000 )
        image = reader.read ();
    if ( !image.isNull () )
    {
        auto* scroll = new QScrollArea;
        scroll->setAlignment ( Qt::AlignCenter );
        picture = new QLabel;
        picture->setAlignment ( Qt::AlignCenter );
        scroll->setWidget ( picture );
        layout->addWidget ( scroll, 1 );
        description->setText ( QString ( "%1 × %2    %3" )
                .arg ( image.width () )
                .arg ( image.height () )
                .arg ( formatSize ( data.size () ) ) );
        auto adjust = [ this ] ( double factor )
        {
            fit   = false;
            scale = std::clamp ( scale * factor, .02, 12. );
            display ();
        };
        tool (
            Glyph::Add,
            "放大",
            [ adjust ]
            {
                adjust ( 1.2 );
            }
        );
        tool (
            Glyph::Delete,
            "缩小",
            [ adjust ]
            {
                adjust ( 1. / 1.2 );
            }
        );
        tool (
            Glyph::Maximize,
            "适应窗口 / 实际大小",
            [ this ]
            {
                fit   = !fit;
                scale = 1.;
                display ();
            }
        );
        tool (
            Glyph::Rotate,
            "向右旋转",
            [ this ]
            {
                image = image.transformed ( QTransform ().rotate ( 90 ) );
                display ();
            }
        );
        tool (
            Glyph::Copy,
            "复制图像",
            [ this ]
            {
                QApplication::clipboard ()->setImage ( image );
            }
        );
        QTimer::singleShot ( 0, this, &PreviewDialog::display );
    }
    else
    {
        text = new QPlainTextEdit;
        text->setObjectName ( "previewText" );
        layout->addWidget ( text, 1 );
        const bool utf8    = data.isValidUtf8 () && !data.contains ( '\0' );
        const bool canEdit = edit && utf8 && data.size () <= 4 * 1024 * 1024;
        const bool clipped = data.size () > 4 * 1024 * 1024;
        if ( canEdit )
        {
            setWindowTitle ( item.name () + " - 编辑" );
            source = data;
        }
        if ( utf8 )
        {
            original = QString::fromUtf8 ( data.left ( 4 * 1024 * 1024 ) );
            text->setPlainText ( original );
            description->setText ( "UTF-8    " + formatSize ( data.size () ) + ( clipped ? "    仅显示前 4 MB" : "" ) );
        }
        else
        {
            QString dump;
            for ( int i = 0; i < std::min<qsizetype> ( 65536, data.size () ); i += 16 )
            {
                const auto block = data.mid ( i, 16 );
                dump += QString::asprintf ( "%08X  ", unsigned ( i ) )
                      + QString::fromLatin1 ( block.toHex ( ' ' ) ).leftJustified ( 49 );
                for ( uchar ch : block )
                    dump += ( ch >= 32 && ch < 127 ) ? QChar ( ch ) : QChar ( '.' );
                dump += '\n';
            }
            text->setPlainText ( dump );
            description->setText (
                "十六进制    " + formatSize ( data.size () ) + ( data.size () > 65536 ? "    仅显示前 64 KB" : "" )
            );
            text->setFont ( QFont ( "Consolas", 10 ) );
            text->setLineWrapMode ( QPlainTextEdit::NoWrap );
        }
        text->setReadOnly ( !canEdit );
        tool (
            Glyph::Copy,
            "复制文本",
            [ this ]
            {
                if ( text->textCursor ().hasSelection () )
                    text->copy ();
                else
                    QApplication::clipboard ()->setText ( text->toPlainText () );
            }
        );
    }
    auto* bottom = new QHBoxLayout;
    auto* name   = new QLabel;
    name->setTextFormat ( Qt::PlainText );
    name->setText ( name->fontMetrics ().elidedText ( item.path, Qt::ElideMiddle, 300 ) );
    name->setToolTip ( item.path );
    bottom->addWidget ( name, 1 );
    auto* save = button ( "另存为..." );
    bottom->addWidget ( save );
    connect (
        save,
        &QPushButton::clicked,
        this,
        [ this, data, item ]
        {
            const auto file = QFileDialog::getSaveFileName ( this, "另存为", item.name () );
            if ( file.isEmpty () )
                return;
            const QByteArray output = text && !text->isReadOnly () ? textData () : data;
            QSaveFile        out ( file );
            if ( !out.open ( QIODevice::WriteOnly ) || out.write ( output ) != output.size () || !out.commit () )
                report ( this, "另存为", "无法保存文件。", out.errorString () );
        }
    );
    if ( text && !text->isReadOnly () )
    {
        auto* commit = button ( "保存到压缩包", true );
        commit->setObjectName ( "previewCommit" );
        bottom->addWidget ( commit );
        connect ( commit, &QPushButton::clicked, this, &PreviewDialog::accept );
        connect ( new QShortcut ( QKeySequence::Save, this ), &QShortcut::activated, this, &PreviewDialog::accept );
    }
    auto* close = button ( "关闭" );
    bottom->addWidget ( close );
    connect ( close, &QPushButton::clicked, this, &PreviewDialog::reject );
    layout->addLayout ( bottom );
}
QByteArray PreviewDialog::textData () const
{
    if ( !text->document ()->isModified () )
        return source;
    QString content = text->toPlainText ();
    if ( original.contains ( "\r\n" ) )
        content.replace ( "\n", "\r\n" );
    else if ( original.contains ( '\r' ) && !original.contains ( '\n' ) )
        content.replace ( '\n', '\r' );
    QByteArray result = content.toUtf8 ();
    if ( source.startsWith ( "\xef\xbb\xbf" ) )
        result.prepend ( "\xef\xbb\xbf" );
    return result;
}
void PreviewDialog::accept ()
{
    if ( !text || text->isReadOnly () )
        return;
    edited = textData ();
    QDialog::accept ();
}
void PreviewDialog::reject ()
{
    if ( text && !text->isReadOnly () && text->document ()->isModified () && textData () != source
         && !confirm ( this, "放弃修改", "文件内容已更改，确定放弃修改吗？", "放弃修改" ) )
        return;
    QDialog::reject ();
}
void PreviewDialog::display ()
{
    if ( !picture || image.isNull () )
        return;
    auto bounds = picture->parentWidget ()->size () - QSize ( 4, 4 );
    if ( fit )
        scale = std::min (
            { 1., double ( bounds.width () ) / image.width (), double ( bounds.height () ) / image.height () }
        );
    scale     = std::min ( scale, 8192. / std::max ( image.width (), image.height () ) );
    auto size = image.size () * scale;
    if ( size.isEmpty () )
        return;
    picture->setPixmap ( QPixmap::fromImage ( image.scaled ( size, Qt::KeepAspectRatio, Qt::SmoothTransformation ) ) );
    picture->resize ( size );
}
void PreviewDialog::resizeEvent ( QResizeEvent* e )
{
    QDialog::resizeEvent ( e );
    display ();
}
void PreviewDialog::wheelEvent ( QWheelEvent* e )
{
    if ( !picture )
    {
        QDialog::wheelEvent ( e );
        return;
    }
    fit   = false;
    scale = std::clamp ( scale * ( e->angleDelta ().y () > 0 ? 1.2 : .833333 ), .02, 12. );
    display ();
    e->accept ();
}

namespace
{
class DigestListDialog final : public QDialog
{
public:
    using QDialog::QDialog;
    std::function<bool ( const QStringList& )> load;

protected:
    void dragEnterEvent ( QDragEnterEvent* event ) override
    {
        if ( load && !localPaths ( event->mimeData () ).isEmpty () )
            event->acceptProposedAction ();
    }
    void dropEvent ( QDropEvent* event ) override
    {
        if ( load && load ( localPaths ( event->mimeData () ) ) )
            event->acceptProposedAction ();
    }
};

class MemberDigestModel final : public QAbstractTableModel
{
    const QStringList   columns{ "路径", "文件大小", "CRC32", "SHA-1", "SHA-256", "MD5" };
    QList<MemberDigest> rows;
    bool                uppercase = false;

public:
    explicit MemberDigestModel ( QList<MemberDigest> values, QObject* parent )
        : QAbstractTableModel ( parent )
        , rows ( std::move ( values ) )
    {
    }
    void replace ( QList<MemberDigest> files )
    {
        beginResetModel ();
        rows = std::move ( files );
        endResetModel ();
    }
    void showArchive ( const MemberDigest& file, bool show )
    {
        if ( show )
        {
            beginInsertRows ( {}, 0, 0 );
            rows.prepend ( file );
            endInsertRows ();
        }
        else
        {
            beginRemoveRows ( {}, 0, 0 );
            rows.removeFirst ();
            endRemoveRows ();
        }
    }
    void setUppercase ( bool enabled )
    {
        if ( uppercase == enabled )
            return;
        uppercase = enabled;
        if ( !rows.isEmpty () )
            emit dataChanged ( index ( 0, 2 ), index ( rowCount () - 1, columnCount () - 1 ) );
    }
    int rowCount ( const QModelIndex& parent = {} ) const override
    {
        return parent.isValid () ? 0 : int ( rows.size () );
    }
    int columnCount ( const QModelIndex& parent = {} ) const override
    {
        return parent.isValid () ? 0 : int ( columns.size () );
    }
    QVariant headerData ( int col, Qt::Orientation orientation, int role ) const override
    {
        if ( orientation == Qt::Horizontal && role == Qt::DisplayRole )
            return columns.value ( col );
        return {};
    }
    QVariant data ( const QModelIndex& item, int role ) const override
    {
        if ( !item.isValid () )
            return {};
        const auto& row = rows.at ( item.row () );
        if ( role == Qt::TextAlignmentRole && item.column () == 1 )
            return int ( Qt::AlignRight | Qt::AlignVCenter );
        if ( role == Qt::FontRole && item.column () >= 1 )
        {
            QFont f ( item.column () >= 2 ? QStringLiteral ( "Consolas" ) : QString{} );
            f.setFeature ( QFont::Tag ( "tnum" ), 1 );
            return f;
        }
        if ( role != Qt::DisplayRole && role != Qt::ToolTipRole )
            return {};
        if ( item.column () == 0 )
            return native ( row.path );
        if ( row.size < 0 )
            return QStringLiteral ( "-" );
        const auto show = [ this ] ( const QString& value )
        {
            return uppercase ? value.toUpper () : value.toLower ();
        };
        switch ( item.column () )
        {
        case 1:
            return row.size;
        case 2:
            return show ( row.values.crc32 );
        case 3:
            return show ( row.values.sha1 );
        case 4:
            return show ( row.values.sha256 );
        case 5:
            return show ( row.values.md5 );
        }
        return {};
    }
};
} // namespace

static void showDigestTable (
    QWidget*            parent,
    Options&            prefs,
    QList<MemberDigest> rows,
    bool                local,
    const Archive*      archive = nullptr
);

void showMemberDigests (
    QWidget*           parent,
    Options&           prefs,
    const Archive&     archive,
    const QStringList& paths,
    QString&           password,
    bool               all
)
{
    if ( !all && paths.isEmpty () )
        return;
    auto                secret = password;
    QList<MemberDigest> rows;
    if ( !runJob (
             parent,
             prefs,
             "校验和信息",
             [ & ] ( Engine& engine )
             {
                 rows = engine.memberDigests ( archive, paths, secret, all );
             },
             &secret,
             archive.nativeZip
         ) )
        return;
    password = std::move ( secret );
    showDigestTable ( parent, prefs, std::move ( rows ), false, all ? &archive : nullptr );
}

void showFileDigests ( QWidget* parent, Options& prefs, const QStringList& files )
{
    QList<MemberDigest> rows;
    if ( !files.isEmpty ()
         && !runJob (
             parent,
             prefs,
             "校验和信息",
             [ & ] ( Engine& engine )
             {
                 rows = engine.fileDigests ( files );
             }
         ) )
        return;
    showDigestTable ( parent, prefs, std::move ( rows ), true );
}

static void showDigestTable (
    QWidget*            parent,
    Options&            prefs,
    QList<MemberDigest> rows,
    bool                local,
    const Archive*      archive
)
{
    DigestListDialog dialog ( parent );
    dialog.setObjectName ( local ? "fileDigestDialog" : "memberDigestDialog" );
    dialog.setAcceptDrops ( local );
    dialog.setWindowTitle ( "校验和信息" );
    dialog.setWindowFlag ( Qt::WindowMinMaxButtonsHint );
    const auto& c = colors ();
    dialog.resize ( 900, 540 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 16, 14, 16, 14 );
    layout->setSpacing ( 10 );

    auto* table       = new QTableView ( &dialog );
    auto* proxy       = new QSortFilterProxyModel ( table );
    auto* digestModel = new MemberDigestModel ( std::move ( rows ), proxy );
    digestModel->setUppercase ( prefs.enabled ( "digestUppercase" ) );
    proxy->setSourceModel ( digestModel );
    proxy->setFilterCaseSensitivity ( Qt::CaseInsensitive );
    proxy->setFilterKeyColumn ( -1 );
    proxy->setSortCaseSensitivity ( Qt::CaseInsensitive );
    if ( !archive )
        proxy->sort ( 0 );
    table->setModel ( proxy );
    table->setObjectName ( local ? "fileDigests" : "memberDigests" );
    table->setTextElideMode ( Qt::ElideMiddle );
    table->setAlternatingRowColors ( true );
    table->horizontalHeader ()->setStretchLastSection ( true );
    table->setStyleSheet ( QString (
        "QTableView{border:1px solid %1;border-radius:8px;background:%2;alternate-background-color:%3;}"
        "QTableView::item{padding:0 8px;border:none;}"
        "QHeaderView::section{background:%4;border:0;border-bottom:1px solid %1;padding:4px 8px;}"
    )
            .arg ( c.line.name (), c.field.name (), c.dark ? "#1E2128" : "#F7F9FC", c.raised.name () ) );
    table->setShowGrid ( false );
    table->setWordWrap ( false );
    table->setSelectionBehavior ( QAbstractItemView::SelectRows );
    table->setSelectionMode ( QAbstractItemView::SingleSelection );
    table->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
    table->setVerticalScrollMode ( QAbstractItemView::ScrollPerPixel );
    table->horizontalHeader ()->setDefaultAlignment ( Qt::AlignLeft | Qt::AlignVCenter );
    table->horizontalHeader ()->setFixedHeight (
        std::max ( 30, table->horizontalHeader ()->fontMetrics ().height () + 10 )
    );
    table->horizontalHeader ()->setDefaultSectionSize ( 112 );
    table->setColumnWidth ( 0, 290 );
    table->verticalHeader ()->hide ();
    table->verticalHeader ()->setMinimumSectionSize ( 26 );
    table->verticalHeader ()->setDefaultSectionSize ( 28 );
    table->setContextMenuPolicy ( Qt::ActionsContextMenu );
    auto* copy = table->addAction (
        "复制当前单元格",
        QKeySequence::Copy,
        table,
        [ table ]
        {
            if ( table->currentIndex ().isValid () )
                QApplication::clipboard ()->setText ( table->currentIndex ().data ().toString () );
        }
    );
    copy->setShortcutContext ( Qt::WidgetShortcut );

    auto* options = new QFrame;
    options->setObjectName ( "digestOptionsCard" );
    options->setStyleSheet (
        QString ( "QFrame#digestOptionsCard{background:%1;border:1px solid %2;border-radius:8px;}" )
            .arg ( c.raised.name (), c.line.name () )
    );
    auto* lines = new QVBoxLayout ( options );
    lines->setContentsMargins ( 14, 10, 14, 10 );
    lines->setSpacing ( 6 );
    auto* fields = new QHBoxLayout;
    fields->setSpacing ( 12 );
    lines->addLayout ( fields );
    for ( int i = 1; i < proxy->columnCount (); ++i )
    {
        auto*      field = new QCheckBox ( proxy->headerData ( i, Qt::Horizontal ).toString () );
        const auto key   = i == 1 ? QStringLiteral ( "digestShowSize" ) : "digest-" + field->text ();
        field->setObjectName ( key );
        field->setStyleSheet ( "background:transparent;" );
        field->setChecked ( prefs.enabled ( key, i != 1 ) );
        table->setColumnHidden ( i, !field->isChecked () );
        QObject::connect (
            field,
            &QCheckBox::toggled,
            table,
            [ table, i, &prefs, key ] ( bool checked )
            {
                table->setColumnHidden ( i, !checked );
                prefs.set ( key, checked );
            }
        );
        fields->addWidget ( field );
    }
    fields->addStretch ( 1 );
    auto* find = new QLineEdit;
    find->setObjectName ( "digestFind" );
    find->setPlaceholderText ( "筛选路径或校验值..." );
    find->setClearButtonEnabled ( true );
    find->setMinimumWidth ( 230 );
    auto* search = find->addAction ( icon ( Glyph::Find, 15, c.subdued ), QLineEdit::LeadingPosition );
    search->setShortcut ( QKeySequence::Find );
    search->setToolTip ( "搜索路径或校验值" );
    fields->addWidget ( find );
    layout->addWidget ( options );

    // Sleek 4px Fluent progress bar + crisp status chip
    auto* progressRow = new QHBoxLayout;
    progressRow->setSpacing ( 10 );
    auto* progress = new QProgressBar;
    progress->setTextVisible ( false );
    progress->setValue ( !local || digestModel->rowCount () ? 100 : 0 );
    progress->setFixedHeight ( 4 );
    progress->setStyleSheet ( QString (
        "QProgressBar{background:%1;border:none;border-radius:2px;}"
        "QProgressBar::chunk{background:%2;border-radius:2px;}"
    )
            .arg ( c.dark ? "#2A2F3A" : "#E2E8F0", c.accent.name () ) );
    progressRow->addWidget ( progress, 1 );
    const auto statusText = [ digestModel, local ]
    {
        return !local || digestModel->rowCount () ? QStringLiteral ( "已完成 · %1 项" ).arg ( digestModel->rowCount () )
                                                  : QStringLiteral ( "拖入文件或点击“打开”选择一个或多个文件。" );
    };
    auto* status = new QLabel ( statusText () );
    status->setObjectName ( "digestStatus" );
    const bool readyState = !local || digestModel->rowCount () > 0;
    status->setStyleSheet (
        QString ( "QLabel#digestStatus{background:%1;color:%2;border-radius:5px;padding:2px 9px;font-weight:600;}" )
            .arg (
                readyState ? ( c.dark ? "#163326" : "#DCFCE7" ) : c.hover.name (),
                readyState ? ( c.dark ? "#4ADE80" : "#15803D" ) : c.subdued.name ()
            )
    );
    progressRow->addWidget ( status );
    layout->addLayout ( progressRow );
    layout->addWidget ( table, 1 );

    auto* bottom = new QHBoxLayout;
    bottom->setSpacing ( 10 );
    auto* open  = button ( "打开…" );
    auto* upper = new QCheckBox ( "以大写显示" );
    upper->setObjectName ( "digestUppercase" );
    upper->setChecked ( prefs.enabled ( "digestUppercase" ) );
    QObject::connect (
        upper,
        &QCheckBox::toggled,
        digestModel,
        [ digestModel, &prefs ] ( bool state )
        {
            prefs.set ( "digestUppercase", state );
            digestModel->setUppercase ( state );
        }
    );
    auto* done = button ( "确定", true );
    open->setMinimumWidth ( 88 );
    done->setMinimumWidth ( 88 );
    done->setDefault ( true );
    bottom->addWidget ( open );
    bottom->addWidget ( upper );
    bottom->addStretch ();
    bottom->addWidget ( done );
    layout->addLayout ( bottom );
    // The Tools command always lists stored entries. This switch adds a row for
    // the archive on disk. It does not re-extract members or change selections.
    std::optional<MemberDigest> current;
    if ( archive )
    {
        auto* include = new QCheckBox ( "当前压缩文件的校验和信息" );
        include->setObjectName ( "checksumArchiveFiles" );
        lines->addWidget ( include, 0, Qt::AlignLeft );
        const auto change = [ &, include ] ( bool show )
        {
            if ( !show && !current )
                return;
            if ( show && !current
                 && !runJob (
                     dialog.isVisible () ? &dialog : parent,
                     prefs,
                     "校验和信息",
                     [ & ] ( Engine& engine )
                     {
                         const QFileInfo file ( archive->path );
                         if ( file.lastModified () != archive->modified || file.size () != archive->size )
                             throw Error{ "压缩文件已更改，请重新打开。", archive->path };
                         current = engine.fileDigests ( { archive->path } ).constFirst ();
                     }
                 ) )
            {
                include->setChecked ( false );
                return;
            }
            digestModel->showArchive ( *current, show );
            prefs.set ( "checksumArchiveFiles", show );
            if ( !find->text ().isEmpty () )
                status->setText ( QString ( "找到 %1 项" ).arg ( proxy->rowCount () ) );
        };
        QObject::connect ( include, &QCheckBox::clicked, &dialog, change );
        if ( prefs.enabled ( "checksumArchiveFiles" ) )
        {
            include->setChecked ( true );
            change ( true );
        }
    }
    if ( local )
    {
        dialog.load = [ & ] ( const QStringList& files )
        {
            QList<MemberDigest> fresh;
            if ( files.isEmpty ()
                 || !runJob (
                     &dialog,
                     prefs,
                     "校验和信息",
                     [ & ] ( Engine& engine )
                     {
                         fresh = engine.fileDigests ( files );
                     }
                 ) )
                return false;
            digestModel->replace ( std::move ( fresh ) );
            progress->setValue ( 100 );
            find->clear ();
            status->setText ( statusText () );
            const bool ok = digestModel->rowCount () > 0;
            status->setStyleSheet ( QString (
                "QLabel#digestStatus{background:%1;color:%2;border-radius:5px;padding:2px 9px;font-weight:600;}"
            )
                    .arg (
                        ok ? ( colors ().dark ? "#163326" : "#DCFCE7" ) : colors ().hover.name (),
                        ok ? ( colors ().dark ? "#4ADE80" : "#15803D" ) : colors ().subdued.name ()
                    ) );
            return true;
        };
        QObject::connect (
            table,
            &QTableView::doubleClicked,
            &dialog,
            [ & ] ( const QModelIndex& index )
            {
                if ( index.isValid () )
                    showDigest ( &dialog, prefs, index.siblingAtColumn ( 0 ).data ().toString () );
            }
        );
    }
    QObject::connect (
        open,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            const auto files = QFileDialog::getOpenFileNames ( &dialog, "选择文件" );
            if ( files.isEmpty () )
                return;
            if ( local )
                dialog.load ( files );
            else
                showFileDigests ( &dialog, prefs, files );
        }
    );
    QObject::connect ( done, &QPushButton::clicked, &dialog, &QDialog::accept );
    QObject::connect (
        search,
        &QAction::triggered,
        find,
        [ find ]
        {
            find->setFocus ();
            find->selectAll ();
        }
    );
    QObject::connect (
        find,
        &QLineEdit::textChanged,
        proxy,
        [ proxy, status, statusText ] ( const QString& text )
        {
            proxy->setFilterFixedString ( text );
            status->setText ( text.isEmpty () ? statusText () : QString ( "找到 %1 项" ).arg ( proxy->rowCount () ) );
        }
    );
    find->setFocus ();
    dialog.exec ();
}

void showDigest ( QWidget* parent, Options& prefs, QString file )
{
    if ( file.isEmpty () )
        file = QFileDialog::getOpenFileName ( parent, "选择文件" );
    if ( file.isEmpty () )
        return;
    Digest digest;
    if ( !runJob (
             parent,
             prefs,
             "校验和信息",
             [ & ] ( Engine& engine )
             {
                 digest = engine.hash ( file );
             }
         ) )
        return;
    const auto& c = colors ();
    QDialog     dialog ( parent );
    dialog.setWindowTitle ( "校验和信息" );
    dialog.resize ( 680, 380 );
    dialog.setObjectName ( "digestDialog" );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 18, 16, 18, 16 );
    layout->setSpacing ( 12 );

    auto* card = new QFrame;
    card->setObjectName ( "digestCard" );
    card->setStyleSheet ( QString ( "QFrame#digestCard{background:%1;border:1px solid %2;border-radius:8px;}" )
            .arg ( c.raised.name (), c.line.name () ) );
    auto* form = new QFormLayout ( card );
    form->setContentsMargins ( 14, 12, 14, 12 );
    form->setHorizontalSpacing ( 12 );
    form->setVerticalSpacing ( 9 );

    auto* path = new QLineEdit ( native ( file ) );
    path->setReadOnly ( true );
    form->addRow ( "文件路径", path );
    auto* sizeLabel = new QLabel ( formatSize ( QFileInfo ( file ).size () ) );
    sizeLabel->setObjectName ( "digestSizeLabel" );
    sizeLabel->setStyleSheet ( "border:none;background:transparent;" );
    form->addRow ( "文件大小", sizeLabel );
    form->setRowVisible ( sizeLabel, prefs.enabled ( "digestShowSize" ) );
    QStringList       labels = { "CRC32", "MD5", "SHA-256", "SHA-512" };
    QStringList       values = { digest.crc32, digest.md5, digest.sha256, digest.sha512 };
    QList<QLineEdit*> results;
    for ( int i = 0; i < labels.size (); ++i )
    {
        auto* row = new QHBoxLayout;
        row->setSpacing ( 8 );
        auto* line =
            new QLineEdit ( prefs.enabled ( "digestUppercase" ) ? values[ i ].toUpper () : values[ i ].toLower () );
        line->setFont ( QFont ( "Consolas", 9 ) );
        results << line;
        line->setObjectName ( "digest-" + labels.at ( i ) );
        line->setReadOnly ( true );
        line->setCursorPosition ( 0 );
        auto* copy = button ( "复制" );
        QObject::connect (
            copy,
            &QPushButton::clicked,
            &dialog,
            [ line ]
            {
                QApplication::clipboard ()->setText ( line->text () );
            }
        );
        row->addWidget ( line, 1 );
        row->addWidget ( copy );
        form->addRow ( labels.at ( i ), row );
    }
    layout->addWidget ( card );

    auto* compareCard = new QFrame;
    compareCard->setObjectName ( "digestCompareCard" );
    compareCard->setStyleSheet (
        QString ( "QFrame#digestCompareCard{background:%1;border:1px solid %2;border-radius:8px;}" )
            .arg ( c.raised.name (), c.line.name () )
    );
    auto* compare = new QLineEdit;
    compare->setObjectName ( "digestCompare" );
    compare->setPlaceholderText ( "粘贴 CRC32、MD5、SHA-256 或 SHA-512 校验值" );
    auto* match = new QLabel;
    match->setObjectName ( "digestResult" );
    match->setMinimumWidth ( 124 );
    match->setAlignment ( Qt::AlignCenter );
    match->setStyleSheet ( "border:none;background:transparent;" );
    auto* verify = new QHBoxLayout ( compareCard );
    verify->setContentsMargins ( 14, 10, 14, 10 );
    verify->setSpacing ( 10 );
    auto* cmpLabel = new QLabel ( "对比校验值" );
    cmpLabel->setStyleSheet ( "border:none;background:transparent;" );
    verify->addWidget ( cmpLabel );
    verify->addWidget ( compare, 1 );
    verify->addWidget ( match );
    layout->addWidget ( compareCard );
    QObject::connect (
        compare,
        &QLineEdit::textChanged,
        &dialog,
        [ match, values, labels ] ( const QString& input )
        {
            const auto key = input.trimmed ();
            if ( key.isEmpty () )
            {
                match->clear ();
                match->setStyleSheet ( "border:none;background:transparent;" );
                return;
            }
            for ( int i = 0; i < values.size (); ++i )
            {
                if ( !key.compare ( values.at ( i ), Qt::CaseInsensitive ) )
                {
                    match->setStyleSheet ( QString (
                        "border:none;background:%1;color:%2;border-radius:5px;padding:3px 9px;font-weight:600;"
                    )
                            .arg ( colors ().dark ? "#163326" : "#DCFCE7", colors ().dark ? "#4ADE80" : "#15803D" ) );
                    match->setText ( labels.at ( i ) + " 一致" );
                    return;
                }
            }
            match->setStyleSheet (
                QString ( "border:none;background:%1;color:%2;border-radius:5px;padding:3px 9px;font-weight:600;" )
                    .arg ( colors ().dark ? "#3D1E20" : "#FEE2E2", colors ().dark ? "#FCA5A5" : "#B91C1C" )
            );
            match->setText ( "校验值不一致" );
        }
    );
    auto* bottom = new QHBoxLayout;
    auto* upper  = new QCheckBox ( "以大写显示" );
    upper->setObjectName ( "digestUppercase" );
    upper->setChecked ( prefs.enabled ( "digestUppercase" ) );
    auto* size = new QCheckBox ( "文件大小" );
    size->setObjectName ( "digestShowSize" );
    size->setChecked ( prefs.enabled ( "digestShowSize" ) );
    QObject::connect (
        size,
        &QCheckBox::toggled,
        &dialog,
        [ form, sizeLabel, &prefs ] ( bool enabled )
        {
            form->setRowVisible ( sizeLabel, enabled );
            prefs.set ( "digestShowSize", enabled );
        }
    );
    bottom->addWidget ( size );
    auto *all = button ( "复制全部" ), *close = button ( "关闭" );
    bottom->addWidget ( upper );
    bottom->addStretch ();
    bottom->addWidget ( all );
    bottom->addWidget ( close );
    layout->addLayout ( bottom );
    QObject::connect (
        upper,
        &QCheckBox::toggled,
        &dialog,
        [ =, &prefs ] ( bool on )
        {
            prefs.set ( "digestUppercase", on );
            for ( int i = 0; i < results.size (); ++i )
            {
                results[ i ]->setText ( on ? values[ i ].toUpper () : values[ i ].toLower () );
                results[ i ]->setCursorPosition ( 0 );
            }
        }
    );
    QObject::connect (
        all,
        &QPushButton::clicked,
        &dialog,
        [ = ]
        {
            auto output = path->text () + '\n';
            for ( int i = 0; i < results.size (); ++i )
                output += labels.at ( i ) + "  " + results[ i ]->text () + '\n';
            QApplication::clipboard ()->setText ( output );
        }
    );
    QObject::connect ( close, &QPushButton::clicked, &dialog, &QDialog::accept );
    dialog.exec ();
}

void showInfo ( QWidget* parent, const QString& title, const QString& content )
{
    QDialog dialog ( parent );
    dialog.setWindowTitle ( title );
    auto* layout = new QVBoxLayout ( &dialog );
    auto* text   = new QLabel ( content );
    text->setTextFormat ( Qt::PlainText );
    text->setTextInteractionFlags ( Qt::TextSelectableByMouse );
    text->setWordWrap ( true );
    text->setMinimumWidth ( 350 );
    text->setMaximumWidth ( 530 );
    layout->setContentsMargins ( 19, 19, 19, 14 );
    layout->setSpacing ( 18 );
    layout->addWidget ( text );
    auto* ok = button ( "确定" );
    ok->setDefault ( true );
    ok->setMinimumWidth ( 85 );
    QObject::connect ( ok, &QPushButton::clicked, &dialog, &QDialog::accept );
    layout->addWidget ( ok, 0, Qt::AlignRight );
    dialog.exec ();
}
void showAbout ( QWidget* parent )
{
    QDialog dialog ( parent );
    dialog.setWindowTitle ( "关于 AstraZip" );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 22, 20, 22, 16 );
    layout->setSpacing ( 16 );
    layout->setSizeConstraint ( QLayout::SetFixedSize );

    auto* brand = new QHBoxLayout;
    auto* logo  = new QLabel;
    logo->setPixmap ( QIcon ( ":/astra/app.png" ).pixmap ( QSize ( 42, 42 ), dialog.devicePixelRatioF () ) );
    auto* name = heading ( "AstraZip" );
    auto  font = name->font ();
    font.setPointSizeF ( std::max ( 15.0, font.pointSizeF () * 1.45 ) );
    name->setFont ( font );
    brand->setSpacing ( 12 );
    brand->addWidget ( logo );
    brand->addWidget ( name );
    brand->addWidget ( new QLabel ( QCoreApplication::applicationVersion () ) );
    brand->addStretch ();
    layout->addLayout ( brand );
    layout->addWidget ( line () );

    auto* features = new QFormLayout;
    features->setLabelAlignment ( Qt::AlignLeft | Qt::AlignVCenter );
    features->setHorizontalSpacing ( 18 );
    features->setVerticalSpacing ( 10 );
    features->addRow ( heading ( "ZIP / ZIP64" ), new QLabel ( "内置读写引擎，使用 libdeflate" ) );
    features->addRow ( heading ( "7z" ), new QLabel ( "内置 LZMA2 编码器，基于 7-Zip SDK" ) );
    features->addRow ( heading ( "其他格式" ), new QLabel ( "内置 ALZ、EGG、ASAR 等格式的读取器" ) );
    layout->addLayout ( features );
    auto* details = new QWidget;
    auto* codecs  = new QVBoxLayout ( details );
    codecs->setContentsMargins ( 0, 0, 0, 0 );
    codecs->addWidget ( new QLabel ( QStringLiteral ( "Qt %1　libdeflate 1.27　LZMA SDK 26.06" ).arg ( qVersion () ) ) );
    codecs->addWidget ( new QLabel ( "部分解码、加密和分卷任务会调用 7-Zip。" ) );
    auto* path = new QLineEdit ( native ( Engine::executable () ) );
    path->setAccessibleName ( "7-Zip 命令行程序位置" );
    path->setPlaceholderText ( "未找到 7-Zip 命令行程序" );
    path->setReadOnly ( true );
    path->setToolTip ( path->text () );
    codecs->addWidget ( path );
    details->hide ();
    layout->addWidget ( details );

    auto* actions = new QHBoxLayout;
    auto* more    = button ( "组件详情" );
    auto* ok      = button ( "确定", true );
    ok->setDefault ( true );
    ok->setMinimumWidth ( 85 );
    more->setCheckable ( true );
    QObject::connect (
        more,
        &QPushButton::toggled,
        &dialog,
        [ more, details ] ( bool expanded )
        {
            more->setText ( expanded ? "收起详情" : "组件详情" );
            details->setVisible ( expanded );
        }
    );
    QObject::connect ( ok, &QPushButton::clicked, &dialog, &QDialog::accept );
    actions->addWidget ( more );
    actions->addStretch ();
    actions->addWidget ( ok );
    layout->addLayout ( actions );
    dialog.exec ();
}
void showGuide ( QWidget* parent )
{
    showInfo (
        parent,
        "帮助页面",
        "Ctrl+O 打开压缩文件，Ctrl+N 新建，Ctrl+E 选择解压路径。\n"
        "Ctrl+Shift+S 智能解压，Ctrl+Shift+C 解压到此处。\n"
        "Ctrl+F 查找，Ctrl+T 测试，F2 重命名，F3 查看或编辑。\n"
        "F4 关闭当前文件，F5 设置，F6 启动画面，F7 目录树，F8 注释。\n\n"
        "双击文件夹进入，双击文件预览。将文件拖入窗口可新建或添加到当前压缩包。"
        " ZIP、7Z、TAR 和 ZIPX 可编辑。加密 ZIPX 保存前须验证原密码，分卷 ZIPX 请将所有卷放在一起。"
    );
}

void showSummary (
    QWidget*       parent,
    Options&       prefs,
    bool           extract,
    const QString& archive,
    const QString& destination,
    const QString& log,
    qint64         ms
)
{
    const auto setting = extract ? "stayExtract" : "stayPack";
    if ( !prefs.enabled ( setting ) )
        return;
    const auto& c = colors ();
    QDialog     dialog ( parent );
    dialog.setWindowTitle ( QString ( "100% " ) + ( extract ? "已解压 " : "已压缩 " ) + native ( archive ) );
    dialog.setObjectName ( "summaryDialog" );
    dialog.setSizeGripEnabled ( false );
    dialog.resize ( 548, 262 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 18, 16, 18, 14 );
    layout->setSpacing ( 12 );

    const auto time = QTime ( 0, 0 ).addMSecs ( int ( ms % 86400000 ) ).toString ( "HH:mm:ss" );
    auto* top = new QHBoxLayout;
    top->setSpacing ( 8 );
    auto* okIcon = new QLabel;
    const QColor success ( c.dark ? "#75DBAD" : "#087A50" );
    okIcon->setPixmap ( icon ( Glyph::Check, 22, success ).pixmap ( QSize ( 22, 22 ), dialog.devicePixelRatioF () ) );
    auto* doneTitle = new QLabel ( extract ? "解压完成" : "压缩完成" );
    QFont dtf = doneTitle->font ();
    dtf.setWeight ( QFont::DemiBold );
    dtf.setPixelSize ( 17 );
    doneTitle->setFont ( dtf );
    auto* elapsed = new QLabel ( QString ( "用时 %1" ).arg ( time ) );
    elapsed->setObjectName ( "muted" );
    top->addWidget ( okIcon );
    top->addWidget ( doneTitle, 1 );
    top->addWidget ( elapsed );
    layout->addLayout ( top );
    auto* bar = new QProgressBar;
    bar->setTextVisible ( false );
    bar->setFixedHeight ( 6 );
    bar->setValue ( 100 );
    bar->setStyleSheet ( QString ( "QProgressBar::chunk{background:%1;border-radius:3px;}" ).arg ( success.name () ) );
    layout->addWidget ( bar );

    auto* messages = new QPlainTextEdit;
    messages->setReadOnly ( true );
    messages->setFocusPolicy ( Qt::NoFocus );
    messages->setStyleSheet ( "QPlainTextEdit{border:none;border-radius:8px;padding:8px;}" );
    messages->setPlainText ( log.isEmpty () ? native ( archive ) : log );
    layout->addWidget ( messages, 1 );

    auto* row = new QHBoxLayout;
    row->setSpacing ( 8 );
    auto directory = [ & ] ( const QString& path, const QString& text, const QString& label, Glyph glyph )
    {
        auto* b = new QToolButton;
        b->setIcon ( icon ( glyph, 18, c.text ) );
        b->setToolTip ( text );
        b->setText ( label );
        b->setAccessibleName ( text );
        b->setIconSize ( { 18, 18 } );
        b->setToolButtonStyle ( Qt::ToolButtonTextBesideIcon );
        row->addWidget ( b );
        QObject::connect (
            b,
            &QToolButton::clicked,
            &dialog,
            [ path, &dialog ]
            {
                showFolder ( &dialog, path );
            }
        );
    };
    directory ( QFileInfo ( archive ).absolutePath (), "打开压缩文件所在位置", "压缩包位置", Glyph::Zip );
    directory ( destination, "打开目标文件夹", "目标文件夹", Glyph::Open );
    auto* keep = new QCheckBox ( "完成后保留窗口" );
    keep->setChecked ( true );
    row->addWidget ( keep );
    row->addStretch ();
    auto* close = button ( "关闭", true );
    close->setDefault ( true );
    close->setMinimumWidth ( 84 );
    row->addWidget ( close );
    layout->addLayout ( row );
    QObject::connect ( close, &QPushButton::clicked, &dialog, &QDialog::accept );
    dialog.exec ();
    prefs.set ( setting, keep->isChecked () );
}
} // namespace az
