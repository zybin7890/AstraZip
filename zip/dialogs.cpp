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
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableView>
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
    for ( auto ext : packFormats () )
    {
        if ( file.endsWith ( "." + ext, Qt::CaseInsensitive ) )
        {
            file.chop ( ext.size () + 1 );
            break;
        }
    }
    return file;
}
QString sourceBase ( const QString& path )
{
    const QFileInfo f ( path );
    if ( f.isDir () || f.completeBaseName ().isEmpty () )
        return f.fileName ();
    return f.completeBaseName ();
}
QString defaultDir ( const Options& prefs )
{
    const auto option = prefs.get ( "packDirectory" ).toString ();
    return option.isEmpty () ? QStandardPaths::writableLocation ( QStandardPaths::DesktopLocation ) : option;
}
void compact ( QWidget* w )
{
    w->setStyleSheet (
        "QPushButton{min-height:21px; padding:1px 8px; border-radius:5px;}"
        "QLineEdit,QComboBox{padding:2px 4px;min-height:19px;border-radius:5px;}"
        "QHeaderView::section{padding:1px 4px;}"
        "QCheckBox,QRadioButton{min-height:18px;spacing:3px;}"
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
    dialog.setLabelText ( folder ? "文件夹名称" : "名称" );
    dialog.setTextValue ( name );
    dialog.setOkButtonText ( folder ? "新建" : "重命名" );
    dialog.setCancelButtonText ( "取消" );
    // QInputDialog recalculates its layout when shown. Size the editor itself.
    if ( auto* input = dialog.findChild<QLineEdit*> () )
        input->setMinimumSize ( 336, 34 );
    auto* bar = dialog.findChild<QDialogButtonBox*> ();
    if ( bar )
        bar->button ( QDialogButtonBox::Ok )->setProperty ( "primary", true );
    dialog.setStyleSheet (
        QString ( "QPushButton,QLineEdit{border-radius:7px;} QLineEdit{padding:5px 9px;border-color:%1;}"
                  "QLineEdit:focus{border:1px solid %2;}" )
            .arg ( colors ().line.name (), colors ().accent.name () )
    );
    dialog.layout ()->setContentsMargins ( 18, 14, 18, 16 );
    dialog.layout ()->setSpacing ( 8 );
    if ( bar )
    {
        bar->setContentsMargins ( 0, 6, 0, 0 );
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
        "自动检测",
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
        "UTF-8"
    };
}
QList<int> codePages ()
{
    return { 0, 936, 950, 932, 949, 1252, 1251, 1253, 1254, 1255, 1256, 1257, 874, 65001 };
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
    resize ( 786, 565 );
    setMinimumSize ( 650, 462 );
    setAcceptDrops ( !convert );
    compact ( this );
    auto* layout = new QVBoxLayout ( this );
    layout->setContentsMargins ( 11, 14, 11, 9 );
    layout->setSpacing ( 9 );
    layout->addWidget ( heading ( convert ? "转换压缩格式" : "添加文件到压缩文件" ) );
    sources = new QTreeWidget;
    sources->setObjectName ( "packSources" );
    sources->setHeaderLabels ( { "名称", "大小", "文件路径" } );
    sources->setColumnWidth ( 0, 300 );
    sources->setColumnWidth ( 1, 100 );
    sources->headerItem ()->setTextAlignment ( 1, Qt::AlignRight | Qt::AlignVCenter );
    sources->setRootIsDecorated ( false );
    sources->setIconSize ( { 16, 16 } );
    sources->setSelectionMode ( QAbstractItemView::ExtendedSelection );
    sources->setUniformRowHeights ( true );
    sources->setMinimumHeight ( 90 );
    sources->header ()->setFixedHeight ( std::max ( 22, sources->header ()->fontMetrics ().height () + 4 ) );
    sources->setStyleSheet (
        "QTreeWidget#packSources{border-radius:0;border-color:" + colors ().subdued.name ()
        + ";padding:0;}"
          "QHeaderView{border:0;border-radius:0;background:transparent;}"
          "QHeaderView::section{border:0;padding:1px 4px;}"
    );
    sources->setToolTip ( "可直接拖入文件或文件夹。使用 Delete 从列表中移除已选项目。" );
    layout->addWidget ( sources, 1 );
    auto* sourceRow = new QHBoxLayout;
    sourceRow->setSpacing ( 12 );
    auto* count = new QLabel;
    count->setObjectName ( "muted" );
    auto refresh = [ this, count ]
    {
        const auto total    = sources->topLevelItemCount ();
        const auto selected = sources->selectedItems ().size ();
        count->setText (
            !total     ? QString ()
            : selected ? QString ( "已选 %1 项，共 %2 项" ).arg ( selected ).arg ( total )
                       : QString ( "共 %1 项" ).arg ( total )
        );
    };
    connect ( sources->model (), &QAbstractItemModel::rowsInserted, this, refresh );
    connect ( sources->model (), &QAbstractItemModel::rowsRemoved, this, refresh );
    connect ( sources, &QTreeWidget::itemSelectionChanged, this, refresh );
    sourceRow->addWidget ( count );
    sourceRow->addStretch ();
    auto* add = button ( "添加(&A)" );
    add->setObjectName ( "addInput" );
    auto* remove = button ( "删除(&D)" );
    for ( auto* b : { add, remove } )
    {
        b->setFixedWidth ( 100 );
        sourceRow->addWidget ( b );
        b->setVisible ( !convert );
    }
    layout->addLayout ( sourceRow );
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
    layout->addWidget ( line () );
    layout->addSpacing ( 4 );
    layout->addWidget ( heading ( "压缩文件设置" ) );
    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing ( 12 );
    grid->setVerticalSpacing ( 9 );
    grid->setColumnMinimumWidth ( 0, 120 );
    grid->setColumnMinimumWidth ( 1, 148 );
    grid->setColumnStretch ( 3, 1 );
    auto* browse = button ( "浏览(&B)..." );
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
    password = button ( "设置密码(&P)..." );
    password->setFixedWidth ( 159 );
    password->setObjectName ( "packPassword" );
    grid->addWidget ( new QLabel ( "压缩格式" ), 1, 0 );
    grid->addWidget ( format, 1, 1 );
    grid->addWidget ( password, 1, 2 );
    volumes = new ComboBox;
    volumes->setEditable ( true );
    volumes->setObjectName ( "packVolume" );
    volumes->setMaxVisibleItems ( 10 );
    volumes->addItems (
        { "不分卷", "1 MB", "10 MB", "25 MB", "100 MB", "200 MB", "500 MB", "700 MB", "1024 MB", "2048 MB", "4096 MB" }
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
    advanced->setFixedWidth ( 159 );
    grid->addWidget ( advanced, 3, 4, 1, 2, Qt::AlignRight );
    layout->addLayout ( grid );
    auto* checks   = new QWidget;
    auto* checkRow = new QHBoxLayout ( checks );
    checkRow->setContentsMargins ( 0, 3, 0, 3 );
    checkRow->setSpacing ( 32 );
    verify = new QCheckBox ( "测试压缩文件(&T)" );
    verify->setObjectName ( "packVerify" );
    verify->setChecked ( prefs.enabled ( "verify", true ) );
    discard = new QCheckBox ( "压缩后删除原始文件" );
    discard->setObjectName ( "packDiscard" );
    each = new QCheckBox ( "把每个文件/文件夹添加到独立的压缩文件" );
    each->setObjectName ( "packEach" );
    discard->setVisible ( !convert );
    each->setVisible ( !convert );
    checkRow->addWidget ( verify );
    checkRow->addWidget ( discard );
    checkRow->addWidget ( each );
    checkRow->addStretch ();
    layout->addWidget ( checks );
    layout->addWidget ( line () );
    auto* bottom = new QHBoxLayout;
    bottom->setSpacing ( 12 );
    more = new QCheckBox ( "更多选项..." );
    more->setObjectName ( "packMore" );
    bottom->addWidget ( more );
    bottom->addStretch ();
    auto* start  = button ( "开始(&S)" );
    auto* cancel = button ( "取消" );
    start->setObjectName ( "packStart" );
    start->setDefault ( true );
    for ( auto* b : { start, cancel } )
    {
        b->setFixedWidth ( 100 );
        bottom->addWidget ( b );
    }
    bottom->addSpacing ( 9 );
    layout->addLayout ( bottom );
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
            }
        }
    );
    const bool expand = prefs.enabled ( "morePack", true );
    more->setChecked ( true );
    more->setChecked ( expand );
    settings.threads      = prefs.number ( "threads" );
    settings.utf8         = prefs.enabled ( "zipUtf8", true );
    settings.preserveNtfs = prefs.enabled ( "ntfsTime", true );
    settings.skipThumbs   = prefs.enabled ( "skipThumbs" );
    settings.skipRoot     = prefs.enabled ( "skipRoot" ) && !original;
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
            settings.method.clear ();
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
                qtPath ( output->text () ),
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
            password->setText ( settings.password.isEmpty () ? "设置密码(&P)..." : "已设置密码(&P)..." );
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
    connect ( advanced, &QPushButton::clicked, this, &PackDialog::advancedSettings );
    connect ( start, &QPushButton::clicked, this, &PackDialog::accept );
    connect ( cancel, &QPushButton::clicked, this, &QDialog::reject );
    if ( original )
        addFiles ( { original->path } );
    else
        addFiles ( files );
    updateName ( false );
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
void PackDialog::updateName ( bool keepStem )
{
    const auto fmt         = format->currentData ().toString ();
    const bool canPassword = canonicalFormat ( fmt ) == "zip" || canonicalFormat ( fmt ) == "7z";
    const bool canStore    = canPassword || fmt == "tar";
    if ( !canStore && levels->currentIndex () == 0 )
        levels->setCurrentIndex ( 1 );
    if ( auto* model = qobject_cast<QStandardItemModel*> ( levels->model () ) )
        model->item ( 0 )->setEnabled ( canStore );
    levels->setToolTip (
        fmt == "zpaq"                 ? "ZPAQ 可使用 m1、m2、m3 三档。创建后不支持修改、分卷或密码。"
        : canPassword || fmt == "tar" ? ""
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
        : fmt == "exe" ? "使用标准 7-Zip 自解压窗口。接收方可在 Windows 上选择目录，无需安装解压程序。"
                       : ""
    );
    levels->setEnabled ( fmt != "tar" );
    advanced->setEnabled ( canPassword );
    if ( !canPassword )
    {
        settings.password.clear ();
        password->setText ( "设置密码(&P)..." );
        volumes->setCurrentIndex ( 0 );
    }
    QString base = withoutFormat ( qtPath ( output->text () ) );
    if ( !keepStem || base.isEmpty () )
    {
        base = QDir ( defaultDir ( options ) ).filePath ( "新建压缩" );
        if ( sources->topLevelItemCount () > 0 )
        {
            const auto      first = sources->topLevelItem ( 0 )->data ( 0, Qt::UserRole ).toString ();
            const QFileInfo f ( first );
            const auto      folder = options.get ( "packDirectory" ).toString ();
            const QDir      dir (
                !folder.isEmpty ()           ? folder
                : preferredFolder.isEmpty () ? f.absolutePath ()
                                             : preferredFolder
            );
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
void PackDialog::advancedSettings ()
{
    QDialog    dialog ( this );
    const bool zip = canonicalFormat ( format->currentData ().toString () ) == "zip";
    dialog.setWindowTitle ( zip ? "ZIP 压缩设置" : "7Z 压缩设置" );
    dialog.setMinimumWidth ( 400 );
    auto* form = new QFormLayout ( &dialog );
    form->setContentsMargins ( 16, 16, 16, 16 );
    form->setSpacing ( 10 );
    auto* method = new ComboBox;
    method->addItem ( "自动", QString{} );
    const auto choices = zip ? QStringList{ "Deflate", "Deflate64", "BZip2", "LZMA", "PPMd", "Copy" }
                             : QStringList{ "LZMA2", "LZMA", "BZip2", "PPMd", "Copy" };
    for ( const auto& item : choices )
        method->addItem ( item, item );
    method->setCurrentIndex ( std::max ( 0, method->findData ( settings.method ) ) );
    form->addRow ( "压缩方法", method );
    auto* threads = new SpinBox;
    threads->setRange ( 0, 32 );
    threads->setSpecialValueText ( "自动" );
    threads->setValue ( settings.threads );
    form->addRow ( "CPU 线程数", threads );
    form->addRow ( "加密算法", new QLabel ( "AES-256" ) );
    auto* hidden  = new QCheckBox ( "文件名加密" );
    auto* solid   = new QCheckBox ( "固实压缩" );
    auto* comment = new QPlainTextEdit ( settings.comment );
    comment->setMaximumHeight ( 95 );
    solid->setChecked ( settings.solid );
    hidden->setChecked ( settings.hideNames );
    form->addRow ( "", hidden );
    form->setRowVisible ( hidden, !zip );
    form->addRow ( "", solid );
    form->setRowVisible ( solid, !zip );
    form->addRow ( "文件说明", comment );
    form->setRowVisible ( comment, zip );
    const bool split = volumes->isEnabled () && volumes->currentText ().trimmed () != "不分卷"
                    && !volumes->currentText ().trimmed ().isEmpty ();
    comment->setEnabled ( !split || !settings.comment.isEmpty () );
    if ( split )
        comment->setPlaceholderText ( "分卷压缩不支持添加注释。" );
    auto* buttons = new QHBoxLayout;
    auto *ok = button ( "确定" ), *cancel = button ( "取消" );
    buttons->addStretch ();
    buttons->addWidget ( ok );
    buttons->addWidget ( cancel );
    form->addRow ( buttons );
    connect ( ok, &QPushButton::clicked, &dialog, &QDialog::accept );
    connect ( cancel, &QPushButton::clicked, &dialog, &QDialog::reject );
    if ( dialog.exec () != QDialog::Accepted )
        return;
    settings.method    = method->currentData ().toString ();
    settings.threads   = threads->value ();
    settings.hideNames = hidden->isChecked ();
    settings.solid     = solid->isChecked ();
    settings.comment   = comment->toPlainText ();
}

void PackDialog::accept ()
{
    if ( !sources->topLevelItemCount () )
    {
        report ( this, windowTitle (), "请添加要压缩的文件或文件夹。" );
        return;
    }
    QString path = qtPath ( output->text () );
    if ( path.isEmpty () || QFileInfo ( path ).fileName ().isEmpty () )
    {
        report ( this, windowTitle (), "请输入文件名。" );
        return;
    }
    settings.format = format->currentData ().toString ();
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
    settings.verify    = verify->isChecked ();
    settings.path      = QFileInfo ( path ).absoluteFilePath ();
    settings.volumeMiB = 0;
    auto text          = volumes->currentText ().trimmed ().toUpper ();
    if ( volumes->isEnabled () && !text.isEmpty () && text != "不分卷" )
    {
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
    options.set ( "level", levels->currentIndex () );
    options.set ( "verify", settings.verify );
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
    resize ( 598, 517 );
    setMinimumSize ( 572, 435 );
    compact ( this );
    request.selection = std::move ( selectedFiles );
    auto* layout      = new QVBoxLayout ( this );
    layout->setContentsMargins ( 10, 5, 10, 12 );
    layout->setSpacing ( 9 );
    auto* top = new QHBoxLayout;
    top->setSpacing ( 12 );
    auto* destLabel = new QLabel ( "目标路径(&D)" );
    destLabel->setFixedWidth ( 100 );
    folder = new ComboBox;
    folder->setObjectName ( "extractPath" );
    folder->setStyleSheet ( "QComboBox{min-height:18px;padding:1px 3px;border-radius:2px;}" );
    folder->setEditable ( true );
    folder->setInsertPolicy ( QComboBox::NoInsert );
    folder->setSizePolicy ( QSizePolicy::Ignored, QSizePolicy::Fixed );
    folder->addItems ( prefs.get ( "destinations" ).toStringList () );
    destLabel->setBuddy ( folder );
    top->addWidget ( destLabel );
    top->addWidget ( folder, 1 );
    layout->addLayout ( top );
    auto* browse = new QHBoxLayout;
    browse->setSpacing ( 12 );
    auto* side = new QFrame;
    side->setObjectName ( "locations" );
    side->setStyleSheet (
        "QFrame#locations{background:" + colors ().field.name () + ";border:1px solid " + colors ().line.name ()
        + ";border-radius:0;}"
          "QToolButton{border-radius:6px;padding:4px 2px;}"
          "QToolButton:focus{border:1px solid "
        + colors ().accent.name () + ";}"
    );
    auto* bar = new QVBoxLayout ( side );
    bar->setContentsMargins ( 4, 9, 4, 6 );
    bar->setSpacing ( 2 );
    side->setFixedWidth ( 100 );
    auto place = [ & ] ( Glyph g, QString title, QStandardPaths::StandardLocation location, bool computer = false )
    {
        auto* key = new QToolButton;
        key->setIcon ( icon ( g, 21, colors ().accent ) );
        key->setIconSize ( { 21, 21 } );
        key->setText ( title );
        key->setToolButtonStyle ( Qt::ToolButtonTextUnderIcon );
        key->setAutoRaise ( true );
        key->setSizePolicy ( QSizePolicy::Expanding, QSizePolicy::Expanding );
        key->setMaximumHeight ( 70 );
        key->setMinimumHeight ( 48 );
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
    paths->setStyleSheet (
        "QTreeView#extractTree{border-radius:0;border-color:" + colors ().subdued.name ()
        + ";padding:0;}"
          "QTreeView::item{min-height:19px;padding:0px;}"
          "QTreeView::item:selected{background:"
        + colors ().hover.name ()
        + ";border-radius:3px;}"
          "QTreeView::branch:selected{background:"
        + colors ().hover.name ()
        + ";}"
          "QTreeView::corner{background:transparent;}"
    );
    browse->addWidget ( paths, 1 );
    layout->addLayout ( browse, 1 );
    layout->addSpacing ( 4 );
    layout->addWidget ( line () );
    auto* choices = new QHBoxLayout;
    choices->setContentsMargins ( 0, 3, 0, 3 );
    auto* which = new QLabel ( "解压缩：" );
    which->setFixedWidth ( 100 );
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
    choices->addSpacing ( 56 );
    choices->addWidget ( selected );
    choices->addStretch ();
    choices->addWidget ( child );
    layout->addLayout ( choices );
    layout->addWidget ( line () );
    auto* lower = new QGridLayout;
    lower->setHorizontalSpacing ( 12 );
    lower->setVerticalSpacing ( 2 );
    named = new QCheckBox ( "解压到选定文件夹下与压缩包同名的文件夹(&E)" );
    named->setObjectName ( "extractNamed" );
    named->setChecked ( prefs.enabled ( "named", true ) );
    remember = new QCheckBox ( "记住设置(&R)" );
    remember->setObjectName ( "extractRemember" );
    remember->setChecked ( prefs.enabled ( "rememberExtract" ) );
    afterEnabled = new QCheckBox ( "解压成功后：" );
    afterEnabled->setObjectName ( "extractAfterEnabled" );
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
    auto *ok = button ( "确定" ), *cancel = button ( "取消" );
    ok->setObjectName ( "extractStart" );
    ok->setDefault ( true );
    for ( auto* b : { ok, cancel } )
    {
        b->setMinimumSize ( 80, 32 );
        b->setSizePolicy ( QSizePolicy::Minimum, QSizePolicy::Fixed );
    }
    lower->addWidget ( named, 0, 0, 1, 2 );
    lower->addWidget ( remember, 0, 2, 1, 2, Qt::AlignRight );
    lower->setColumnMinimumWidth ( 0, 109 );
    lower->setContentsMargins ( 0, 0, 14, 0 );
    lower->addWidget ( afterEnabled, 1, 0, Qt::AlignTop );
    lower->addWidget ( after, 1, 1, Qt::AlignTop );
    lower->setColumnStretch ( 1, 1 );
    lower->addWidget ( ok, 1, 2 );
    lower->addWidget ( cancel, 1, 3 );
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
        if ( remove && !confirm ( this, windowTitle (), "解压全部文件成功后，将原压缩文件移至回收站。", "继续" ) )
            return;
    }
    recycle             = afterEnabled->isChecked () && after->currentIndex () != 1;
    quit                = afterEnabled->isChecked () && after->currentIndex () != 0;
    request.destination = named->isChecked () ? QDir ( path ).filePath ( archive.stem () ) : path;
    if ( !selected->isChecked () )
        request.selection.clear ();
    options.set ( "rememberExtract", remember->isChecked () );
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
class MemberDigestModel final : public QAbstractTableModel
{
    const QStringList   columns{ "路径", "文件大小", "CRC32", "SHA-1", "SHA-256", "MD5" };
    QList<MemberDigest> rows;

public:
    explicit MemberDigestModel ( QList<MemberDigest> values, QObject* parent )
        : QAbstractTableModel ( parent )
        , rows ( std::move ( values ) )
    {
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
        if ( !item.isValid () || ( role != Qt::DisplayRole && role != Qt::ToolTipRole ) )
            return {};
        const auto& row = rows.at ( item.row () );
        if ( item.column () == 0 )
            return native ( row.path );
        if ( row.size < 0 )
            return QStringLiteral ( "-" );
        switch ( item.column () )
        {
        case 1:
            return row.size;
        case 2:
            return row.values.crc32;
        case 3:
            return row.values.sha1;
        case 4:
            return row.values.sha256;
        case 5:
            return row.values.md5;
        }
        return {};
    }
};
} // namespace

void showMemberDigests (
    QWidget*           parent,
    Options&           prefs,
    const Archive&     archive,
    const QStringList& paths,
    QString&           password
)
{
    if ( paths.isEmpty () )
        return;
    auto                secret = password;
    QList<MemberDigest> rows;
    if ( !runJob (
             parent,
             prefs,
             "校验和信息",
             [ & ] ( Engine& engine )
             {
                 rows = engine.memberDigests ( archive, paths, secret );
             },
             &secret,
             archive.nativeZip
         ) )
        return;
    password = std::move ( secret );
    QDialog dialog ( parent );
    dialog.setObjectName ( "memberDigestDialog" );
    dialog.setWindowTitle ( "校验和信息" );
    dialog.setWindowFlag ( Qt::WindowMinMaxButtonsHint );
    dialog.resize ( 850, 510 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 12, 12, 12, 12 );
    layout->setSpacing ( 8 );

    auto* table = new QTableView ( &dialog );
    auto* proxy = new QSortFilterProxyModel ( table );
    proxy->setSourceModel ( new MemberDigestModel ( std::move ( rows ), proxy ) );
    proxy->setFilterCaseSensitivity ( Qt::CaseInsensitive );
    proxy->setFilterKeyColumn ( -1 );
    proxy->setSortCaseSensitivity ( Qt::CaseInsensitive );
    proxy->sort ( 0 );
    table->setModel ( proxy );
    table->setObjectName ( "memberDigests" );
    table->setStyleSheet ( "QTableView::item {padding-left:2px;} QHeaderView::section {padding:1px 4px;}" );
    table->setShowGrid ( false );
    table->setWordWrap ( false );
    table->setSelectionBehavior ( QAbstractItemView::SelectRows );
    table->setSelectionMode ( QAbstractItemView::SingleSelection );
    table->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
    table->setVerticalScrollMode ( QAbstractItemView::ScrollPerPixel );
    table->horizontalHeader ()->setDefaultAlignment ( Qt::AlignLeft | Qt::AlignVCenter );
    table->horizontalHeader ()->setDefaultSectionSize ( 100 );
    table->setColumnWidth ( 0, 280 );
    table->verticalHeader ()->hide ();
    table->verticalHeader ()->setMinimumSectionSize ( 18 );
    table->verticalHeader ()->setDefaultSectionSize ( 19 );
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

    auto* options = new QGroupBox ( "选项" );
    auto* fields  = new QHBoxLayout ( options );
    fields->setContentsMargins ( 5, 3, 5, 3 );
    for ( int i = 1; i < proxy->columnCount (); ++i )
    {
        auto* field = new QCheckBox ( proxy->headerData ( i, Qt::Horizontal ).toString () );
        field->setChecked ( i != 1 );
        table->setColumnHidden ( i, !field->isChecked () );
        QObject::connect (
            field,
            &QCheckBox::toggled,
            table,
            [ table, i ] ( bool checked )
            {
                table->setColumnHidden ( i, !checked );
            }
        );
        fields->addWidget ( field, i == 1 ? 3 : 2 );
    }
    auto* find = new QLineEdit;
    find->setObjectName ( "digestFind" );
    find->setPlaceholderText ( "搜索路径或校验值" );
    find->setClearButtonEnabled ( true );
    auto* search = find->addAction ( icon ( Glyph::Find, 16 ), QLineEdit::LeadingPosition );
    search->setShortcut ( QKeySequence::Find );
    search->setToolTip ( "搜索路径或校验值" );
    fields->addSpacing ( 32 );
    fields->addWidget ( find, 3 );
    layout->addWidget ( options );
    auto* progress = new QProgressBar;
    progress->setTextVisible ( false );
    progress->setValue ( 100 );
    progress->setFixedHeight ( 22 );
    layout->addWidget ( progress );
    layout->addWidget ( table, 1 );

    auto* bottom = new QHBoxLayout;
    auto* open   = button ( "打开" );
    auto* status = new QLabel ( "操作已完成。" );
    auto* done   = button ( "确定", true );
    open->setMinimumWidth ( 88 );
    done->setMinimumWidth ( 88 );
    done->setDefault ( true );
    bottom->addWidget ( open );
    bottom->addWidget ( status, 1 );
    bottom->addWidget ( done );
    layout->addLayout ( bottom );
    QObject::connect (
        open,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            showDigest ( &dialog, prefs, {} );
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
        [ proxy, status ] ( const QString& text )
        {
            proxy->setFilterFixedString ( text );
            status->setText (
                text.isEmpty () ? QStringLiteral ( "操作已完成。" )
                                : QString ( "找到 %1 项" ).arg ( proxy->rowCount () )
            );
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
    QDialog dialog ( parent );
    dialog.setWindowTitle ( "校验和信息" );
    dialog.resize ( 640, 350 );
    dialog.setObjectName ( "digestDialog" );
    auto* layout = new QVBoxLayout ( &dialog );
    auto* form   = new QFormLayout;
    auto* path   = new QLineEdit ( native ( file ) );
    path->setReadOnly ( true );
    form->addRow ( "文件路径", path );
    form->addRow ( "文件大小", new QLabel ( formatSize ( QFileInfo ( file ).size () ) ) );
    QStringList       labels = { "CRC32", "MD5", "SHA-256", "SHA-512" };
    QStringList       values = { digest.crc32, digest.md5, digest.sha256, digest.sha512 };
    QList<QLineEdit*> results;
    for ( int i = 0; i < labels.size (); ++i )
    {
        auto* row  = new QHBoxLayout;
        auto* line = new QLineEdit ( values[ i ] );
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
    auto* compare = new QLineEdit;
    compare->setObjectName ( "digestCompare" );
    compare->setPlaceholderText ( "粘贴 CRC32、MD5、SHA-256 或 SHA-512 校验值" );
    auto* match = new QLabel;
    match->setObjectName ( "digestResult" );
    match->setMinimumWidth ( 122 );
    auto* verify = new QHBoxLayout;
    verify->addWidget ( compare, 1 );
    verify->addWidget ( match );
    form->addRow ( "对比校验值", verify );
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
                return;
            }
            for ( int i = 0; i < values.size (); ++i )
            {
                if ( !key.compare ( values.at ( i ), Qt::CaseInsensitive ) )
                {
                    match->setStyleSheet ( colors ().dark ? "color:#78dea3" : "color:#136b37" );
                    match->setText ( labels.at ( i ) + " 一致" );
                    return;
                }
            }
            match->setStyleSheet ( colors ().dark ? "color:#ffa097" : "color:#bf2920" );
            match->setText ( "校验值不一致" );
        }
    );
    layout->addLayout ( form );
    auto* bottom = new QHBoxLayout;
    auto* upper  = new QCheckBox ( "以大写显示" );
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
        [ = ] ( bool on )
        {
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
    QDialog dialog ( parent );
    dialog.setWindowTitle ( QString ( "100% " ) + ( extract ? "已解压 " : "已压缩 " ) + native ( archive ) );
    dialog.setObjectName ( "summaryDialog" );
    dialog.setSizeGripEnabled ( false );
    dialog.resize ( 558, 384 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 11, 12, 11, 9 );
    const auto time = QTime ( 0, 0 ).addMSecs ( int ( ms % 86400000 ) ).toString ( "HH:mm:ss" );
    for ( int i = 0; i < 2; ++i )
    {
        auto* top = new QHBoxLayout;
        top->addWidget ( new QLabel ( "100%" ) );
        top->addStretch ();
        top->addWidget ( new QLabel ( time + " / " + time ) );
        layout->addLayout ( top );
        auto* bar = new QProgressBar;
        bar->setTextVisible ( false );
        bar->setFixedHeight ( 30 );
        bar->setValue ( 100 );
        bar->setStyleSheet (
            "QProgressBar{background:transparent;border:0;} QProgressBar::chunk{background:#60caff;border-radius:5px;}"
        );
        layout->addWidget ( bar );
    }
    layout->addSpacing ( 24 );
    auto* messages = new QPlainTextEdit;
    messages->setReadOnly ( true );
    messages->setFocusPolicy ( Qt::NoFocus );
    messages->setStyleSheet ( "QPlainTextEdit{background:transparent;}" );
    messages->setPlainText ( log + "\n" + ( extract ? "解压操作已成功完成。" : "压缩操作已成功完成。" ) );
    layout->addWidget ( messages, 1 );
    auto* row       = new QHBoxLayout;
    auto  directory = [ & ] ( QString path, QString text )
    {
        auto* b = new QToolButton;
        b->setIcon ( icon ( Glyph::Folder, 22 ) );
        b->setToolTip ( text );
        b->setIconSize ( { 22, 22 } );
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
    directory ( QFileInfo ( archive ).absolutePath (), "打开压缩文件所在位置" );
    directory ( destination, "打开目标文件夹" );
    auto* keep = new QCheckBox ( "完成后保留窗口" );
    keep->setChecked ( true );
    row->addWidget ( keep );
    row->addStretch ();
    auto* close = button ( "关闭" );
    close->setDefault ( true );
    close->setFixedWidth ( 80 );
    row->addWidget ( close );
    row->addSpacing ( 14 );
    layout->addLayout ( row );
    QObject::connect ( close, &QPushButton::clicked, &dialog, &QDialog::accept );
    dialog.exec ();
    prefs.set ( setting, keep->isChecked () );
}
} // namespace az
