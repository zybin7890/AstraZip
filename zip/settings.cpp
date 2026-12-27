#include "dialogs.h"
#include "jobs.h"
#ifdef ASTRA_ZIP_THUMBNAILS
#include "../shell/thumbnail/integration.h"
#endif

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFontDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#ifdef ASTRA_HAS_SHELL
#include "astra_shell.h"
#endif

namespace az
{
SettingsDialog::SettingsDialog ( QWidget* parent, Options& options, int initialPage )
    : QDialog ( parent )
    , prefs ( options )
{
    setWindowTitle ( "设置" );
    setObjectName ( "settingsDialog" );
    resize ( 743, 429 );
    setMinimumSize ( 695, 404 );
    auto* layout = new QHBoxLayout ( this );
    layout->setContentsMargins ( 4, 4, 6, 7 );
    layout->setSpacing ( 12 );
    auto* nav = new QVBoxLayout;
    nav->setSpacing ( 3 );
    auto* menu = new QListWidget;
    menu->setObjectName ( "settingsNav" );
    menu->setFixedWidth ( 145 );
    menu->setSpacing ( 1 );
    menu->setStyleSheet (
        "QListWidget{border:0;background:transparent;}"
        "QListWidget::item{height:32px;padding-left:2px;border-radius:5px;}"
        "QListWidget::item:hover:!selected{background:"
        + colors ().raised.name ()
        + ";}"
          "QListWidget::item:selected{background:"
        + colors ().hover.name () + ";color:" + colors ().text.name () + ";}"
    );
    menu->setIconSize ( { 18, 18 } );
    const QStringList  captions{ "常规", "文件关联", "上下文菜单", "解压", "压缩", "查看", "安全", "高级" };
    const QList<Glyph> symbols{
        Glyph::Tool,
        Glyph::Documents,
        Glyph::Find,
        Glyph::Extract,
        Glyph::Zip,
        Glyph::Panel,
        Glyph::Shield,
        Glyph::Sliders
    };
    for ( int i = 0; i < captions.size (); ++i )
    {
        auto glyph = icon ( symbols.at ( i ), 18, colors ().subdued );
        glyph.addPixmap ( glyph.pixmap ( { 18, 18 }, 2. ), QIcon::Selected );
        new QListWidgetItem ( glyph, captions.at ( i ), menu );
    }
    auto* language = new QHBoxLayout;
    language->setContentsMargins ( 6, 6, 4, 7 );
    auto* globe = new QLabel;
    globe->setPixmap ( icon ( Glyph::Globe, 18, colors ().subdued ).pixmap ( QSize ( 18, 18 ), devicePixelRatioF () ) );
    auto* locale = new QLabel ( "简体中文" );
    locale->setObjectName ( "muted" );
    language->addWidget ( globe );
    language->addWidget ( new QLabel ( "语言" ) );
    language->addStretch ();
    language->addWidget ( locale );
    auto *reset = button ( "重置" ), *ok = button ( "确定" );
    ok->setObjectName ( "settingsOk" );
    ok->setDefault ( true );
    for ( auto* b : { reset, ok } )
        b->setStyleSheet ( "QPushButton{min-height:27px;}" );
    nav->addWidget ( menu, 1 );
    nav->addLayout ( language );
    nav->addWidget ( reset );
    nav->addWidget ( ok );
    layout->addLayout ( nav );
    pages = new QStackedWidget;
    pages->setObjectName ( "settingsPages" );
    layout->addWidget ( pages, 1 );
    initialize ();
    connect ( menu, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex );
    connect ( ok, &QPushButton::clicked, this, &SettingsDialog::accept );
    connect (
        reset,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            if ( !confirm ( this, "重置设置", "重置应用选项并清除最近打开的文件记录？", "重置" ) )
                return;
            prefs.reset ();
            if ( !prefs.sync () )
                report ( this, "设置", "无法保存重置后的设置。", prefs.path () );
            QDialog::accept ();
        }
    );
    menu->setCurrentRow ( std::clamp ( initialPage, 0, 7 ) );
}

void SettingsDialog::initialize ()
{
    QVBoxLayout* layout = nullptr;
    auto         page   = [ & ] ( QString title )
    {
        auto* scroll = new QScrollArea;
        scroll->setFrameShape ( QFrame::NoFrame );
        scroll->setWidgetResizable ( true );
        scroll->setHorizontalScrollBarPolicy ( Qt::ScrollBarAlwaysOff );
        auto* content = new QWidget;
        scroll->setWidget ( content );
        pages->addWidget ( scroll );
        layout = new QVBoxLayout ( content );
        layout->setAlignment ( Qt::AlignTop );
        layout->setSpacing ( 1 );
        layout->setContentsMargins ( 2, 7, 32, 10 );
        auto* header = new QLabel ( title );
        auto  font   = header->font ();
        font.setBold ( true );
        header->setFont ( font );
        layout->addWidget ( header );
        layout->addSpacing ( 12 );
        auto* rule = new QFrame;
        rule->setObjectName ( "line" );
        rule->setFixedHeight ( 1 );
        rule->setStyleSheet ( "QFrame#line{background:" + QString ( colors ().dark ? "#626262" : "#c3c3c3" ) + ";}" );
        auto* divider = new QHBoxLayout;
        divider->setContentsMargins ( 0, 0, 12, 0 );
        divider->addWidget ( rule );
        layout->addLayout ( divider );
        layout->addSpacing ( 8 );
    };
    auto check = [ & ] ( QString key, QString title, bool defaultValue = false )
    {
        auto* box = new QCheckBox ( title );
        box->setObjectName ( "opt-" + key );
        box->setChecked ( prefs.enabled ( key, defaultValue ) );
        box->setStyleSheet ( "QCheckBox{min-height:18px;padding-left:8px;spacing:3px;}" );
        layout->addWidget ( box );
        changes.append (
            [ this, box, key ]
            {
                prefs.set ( key, box->isChecked () );
            }
        );
        return box;
    };
    auto description = [ & ] ( QString text )
    {
        auto* label = new QLabel ( text );
        label->setWordWrap ( true );
        label->setObjectName ( "muted" );
        label->setContentsMargins ( 8, 5, 12, 8 );
        layout->addWidget ( label );
    };
    auto control = [ & ] ( QString title, QWidget* widget, QWidget* action = nullptr )
    {
        auto* line = new QHBoxLayout;
        line->setContentsMargins ( 8, 3, 0, 3 );
        auto* label = new QLabel ( title );
        label->setMinimumWidth ( 142 );
        label->setBuddy ( widget );
        line->addWidget ( label );
        line->addWidget ( widget, action ? 1 : 0 );
        if ( action )
            line->addWidget ( action );
        else
            line->addStretch ();
        layout->addLayout ( line );
    };
    auto combo = [ & ] ( QString key, QString title, QStringList items, int fallback )
    {
        auto* box = new ComboBox;
        box->addItems ( items );
        box->setMinimumWidth ( 176 );
        box->setCurrentIndex ( prefs.number ( key, fallback ) );
        box->setObjectName ( "opt-" + key );
        control ( title, box );
        changes.append (
            [ this, box, key ]
            {
                prefs.set ( key, box->currentIndex () );
            }
        );
        return box;
    };
    auto section = [ & ] ( QString title, int extraSpacing = 0 )
    {
        layout->addSpacing ( 18 + extraSpacing );
        auto* label = new QLabel ( title );
        label->setContentsMargins ( 8, 0, 0, 7 + extraSpacing );
        layout->addWidget ( label );
    };
    page ( "常规设置" );
    check ( "escape", "使用 Esc 键退出", true );
    check ( "testEdit", "始终在添加/删除/重命名文件时检查文件", true );
    check ( "snap", "贴靠窗口" );
    check ( "dots", "在压缩文件中显示 [..] 文件夹", true );
    check ( "grid", "显示网格线" );
    check ( "fullRow", "整行选择", true );
    check ( "oneClick", "单击打开项目" );
    check ( "bandizipShortcuts", "使用 Bandizip 快捷键" )
        ->setToolTip ( "Ctrl+Shift+A 置顶，Ctrl+Shift+1 至 4 切换视图，F9 编辑注释。另存为可从文件菜单打开。" );
    section ( "更新设置", 3 );
    check ( "checkUpdates", "发现最新版本时通知我" )
        ->setToolTip ( "启用后，启动时每天最多检查一次 AstraZip 的 GitHub 发布页。仅通知，不会自动下载。" );
    layout->addSpacing ( 10 );
    check ( "previewUpdates", "包含测试版本" )
        ->setToolTip ( "检查更新时也查找预发布版本。关闭自动通知后，仍可在“帮助”菜单手动检查。" );
    page ( "扩展名关联" );
#ifdef Q_OS_WIN
    description ( "在 Windows 的默认应用设置中选择需要关联的格式。在“上下文菜单”页可启用套件的文件管理器集成。" );
    auto* defaults = button ( "更改" );
    control ( "默认应用", defaults );
    connect (
        defaults,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            if ( !QDesktopServices::openUrl ( QUrl ( "ms-settings:defaultapps" ) ) )
                report ( this, "默认应用", "请在 Windows 设置中打开“应用 → 默认应用”。" );
        }
    );
#else
    description ( "可在文件管理器的“打开方式”中按文件类型设置 AstraZip 为默认应用。" );
#endif
#ifdef ASTRA_ZIP_THUMBNAILS
    section ( "资源管理器缩略图" );
    description ( "在资源管理器中显示压缩包内的图片封面。仅对当前用户生效，不更改默认打开方式。" );
    struct CoverOption
    {
        AstraThumbnail::Format format;
        QString                name;
        QCheckBox*             box;
        AstraThumbnail::State  initial;
    };
    QList<CoverOption> covers;
    for ( auto format : { AstraThumbnail::Format::Zip, AstraThumbnail::Format::Cbz } )
    {
        using AstraThumbnail::State;
        const QString name    = format == AstraThumbnail::Format::Zip ? "ZIP" : "CBZ";
        const auto    initial = AstraThumbnail::state ( format );
        auto*         box     = new QCheckBox ( "显示 " + name + " 封面" );
        box->setObjectName ( "opt-thumbnail-" + name.toLower () );
        box->setChecked ( initial == State::Owned );
        box->setEnabled ( initial == State::Owned || initial == State::Off );
        control ( "." + name.toLower (), box );
        if ( initial == State::Conflict )
            description ( name + " 缩略图已由其他程序或安装目录管理，无法替换。" );
        if ( initial == State::Unavailable )
            description ( name + " 缩略图组件不可用，请检查安装文件。" );
        covers.append ( { format, name, box, initial } );
    }
    changes.append (
        [ this, covers ]
        {
            using namespace AstraThumbnail;
            QStringList messages;
            for ( const auto& item : covers )
            {
                const bool enable = item.box->isChecked ();
                if ( !item.box->isEnabled () || enable == ( item.initial == State::Owned ) )
                    continue;
                const auto result = AstraThumbnail::setEnabled ( item.format, enable );
                if ( result == Result::Conflict )
                    messages << item.name + " 缩略图注册已更改，未覆盖其他程序的设置。";
                else if ( result == Result::Failed )
                    messages << item.name + " 封面设置未能完成，请检查安装文件和注册表权限。";
                else
                    messages << item.name + ( enable ? " 封面已启用。" : " 封面已关闭。" );
            }
            if ( !messages.isEmpty () )
                showInfo ( this, "资源管理器缩略图", messages.join ( '\n' ) );
        }
    );
#endif
    page ( "上下文菜单" );
#ifdef ASTRA_HAS_SHELL
    description ( "启用后，可在当前用户的文件管理器中使用 Astra 套件的打开、压缩和解压命令。" );
    auto* shell = new QCheckBox ( "启用 Astra 套件集成" );
    shell->setObjectName ( "opt-shell" );
    shell->setChecked ( AstraShell::enabled () );
    control ( "上下文菜单", shell );
    const bool old = shell->isChecked ();
    changes.append (
        [ this, shell, old ]
        {
            if ( shell->isChecked () == old )
                return;
            QString message;
            if ( !AstraShell::setEnabled ( shell->isChecked (), &message ) )
                report ( this, "上下文菜单", "未能更新文件管理器集成。", message );
        }
    );
#else
    description ( "文件管理器可通过“打开方式”调用 AstraZip，也可使用命令行 --smart 或 --pack。" );
#endif
    section ( "双击动作" );
    combo (
        "doubleClick",
        "打开压缩文件时",
        { "在 AstraZip 中浏览", "智能解压到此处", "解压到同名文件夹", "显示解压路径选择" },
        0
    );
    page ( "解压设置" );
    check ( "enterRoot", "如果压缩文件中只有一个根文件夹，则直接显示文件夹中的文件" );
    check ( "openFolder", "解压后打开文件夹" );
    check ( "stayExtract", "解压后不要关闭进度窗口" );
    check ( "smartSingle", "智能解压时，如仅有单个文件，将其解压到一个新文件夹" );
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    check ( "parallel", "启用 ZIP 并行解压和 7Z 本地解压加速", true );
#else
    check ( "parallel", "对支持的 ZIP 文件使用并行解压", true );
#endif
    auto* memory = new SpinBox;
    memory->setObjectName ( "opt-memory" );
    memory->setRange ( 32, 384 );
    memory->setSingleStep ( 32 );
    memory->setSuffix ( " MB" );
    memory->setValue ( std::clamp ( prefs.number ( "memory", 384 ), 32, 384 ) );
    control ( "并行解压缓冲区上限", memory );
    changes.append (
        [ this, memory ]
        {
            prefs.set ( "memory", memory->value () );
        }
    );
    auto* threads = new SpinBox;
    threads->setObjectName ( "opt-threads" );
    threads->setRange ( 0, 32 );
    threads->setSpecialValueText ( "自动" );
    threads->setValue ( prefs.number ( "threads" ) );
    control ( "CPU 线程数", threads );
    changes.append (
        [ this, threads ]
        {
            prefs.set ( "threads", threads->value () );
        }
    );
    combo ( "codeIndex", "默认代码页", codePageNames (), 0 );
    combo ( "conflict", "遇到同名文件时", { "自动重命名", "跳过", "询问是否覆盖" }, 0 );
    description ( "大文件、旧编码、加密或特殊格式将交给 7-Zip 处理。解压时在同一磁盘暂存，校验成功后再移到目标位置。" );
    page ( "压缩设置" );
    check ( "skipRoot", "只压缩单个文件夹时不要创建根文件夹" );
    check ( "zipUtf8", "在 ZIP 文件中使用 Unicode 文件名 (UTF-8)", true );
    check ( "skipThumbs", "压缩时排除 Thumbs.db 文件" );
    check ( "ntfsTime", "创建 ZIP 文件时保存 NTFS 时间戳信息", true );
    check ( "stayPack", "压缩完成后不要关闭进度窗口" );
    check ( "verify", "压缩后测试压缩文件", true );
    auto* format = new ComboBox;
    format->setMinimumWidth ( 176 );
    format->setObjectName ( "opt-format" );
    for ( const auto& suffix : packFormats () )
        format->addItem ( suffix == "exe" ? QStringLiteral ( "EXE  自解压 (7Z)" ) : suffix.toUpper (), suffix );
    format->setCurrentIndex ( std::max ( 0, format->findData ( prefs.get ( "format", "zip" ) ) ) );
    control ( "默认压缩格式", format );
    changes.append (
        [ this, format ]
        {
            prefs.set ( "format", format->currentData ().toString () );
        }
    );
    combo ( "level", "压缩级别", { "0   仅存储", "1   快速压缩", "2   标准压缩", "3   极限压缩" }, 3 );
    check ( "morePack", "新建压缩文件时显示更多选项", true );
    auto* path = new QLineEdit ( QDir::toNativeSeparators ( prefs.get ( "packDirectory" ).toString () ) );
    path->setObjectName ( "opt-packDirectory" );
    path->setClearButtonEnabled ( true );
    path->setPlaceholderText ( "优先使用源文件夹" );
    auto* browse = button ( "浏览..." );
    control ( "默认保存文件夹", path, browse );
    connect (
        browse,
        &QPushButton::clicked,
        this,
        [ this, path ]
        {
            auto dir = QFileDialog::getExistingDirectory ( this, "选择目标文件夹", path->text () );
            if ( !dir.isEmpty () )
                path->setText ( QDir::toNativeSeparators ( dir ) );
        }
    );
    changes.append (
        [ this, path ]
        {
            prefs.set ( "packDirectory", QDir::fromNativeSeparators ( path->text ().trimmed () ) );
        }
    );
    page ( "查看器设置" );
    check ( "imagePreview", "未解压时预览图像", true );
    check ( "folderSize", "显示文件夹的压缩/原始大小" );
    check ( "autoThumbs", "图片较多的文件夹自动切换为缩略图视图" );
    auto fontChoice = [ & ] ( QString key, QString option, QString label )
    {
        auto* enable = check ( option, label );
        auto* choose = button ( "字体设置..." );
        choose->setProperty ( "fontName", prefs.get ( key, font ().toString () ) );
        choose->setEnabled ( enable->isChecked () );
        connect ( enable, &QCheckBox::toggled, choose, &QPushButton::setEnabled );
        connect (
            choose,
            &QPushButton::clicked,
            this,
            [ this, choose ]
            {
                QFont seed;
                seed.fromString ( choose->property ( "fontName" ).toString () );
                bool       ok = false;
                const auto f  = QFontDialog::getFont ( &ok, seed, this, "设置字体" );
                if ( ok )
                    choose->setProperty ( "fontName", f.toString () );
            }
        );
        control ( "", choose );
        changes.append (
            [ this, choose, key ]
            {
                prefs.set ( key, choose->property ( "fontName" ) );
            }
        );
    };
    fontChoice ( "fileFont", "fontCustom", "设置文件列表的字体" );
    fontChoice ( "treeFont", "treeFontCustom", "设置目录树的字体" );
    auto* mode = combo ( "theme", "深色模式", { "跟随系统", "浅色", "深色" }, 2 );
    Q_UNUSED ( mode )
    auto* tone = button ( "选择颜色..." );
    tone->setProperty ( "color", prefs.get ( "accent" ) );
    control ( "主题颜色", tone );
    connect (
        tone,
        &QPushButton::clicked,
        this,
        [ this, tone ]
        {
            QColor c = QColorDialog::getColor ( colors ().accent, this, "选择主题颜色" );
            if ( c.isValid () )
            {
                tone->setProperty ( "color", c.name () );
                tone->setText ( c.name () );
            }
        }
    );
    changes.append (
        [ this, tone ]
        {
            prefs.set ( "accent", tone->property ( "color" ) );
        }
    );
    combo ( "viewer", "图像查看器", { "使用内部图像查看器", "使用 AstraView", "使用系统关联程序" }, 0 );
    page ( "安全设置" );
#ifdef Q_OS_WIN
    check ( "copyZone", "解压下载的压缩包时，保留 Zone.Identifier 区域标记", true );
    check ( "scanFirst", "解压到目标文件夹前使用 Windows AMSI 扫描文件" );
#else
    check ( "scanFirst", "解压到目标文件夹前使用 ClamAV 扫描文件" );
#endif
    check ( "confirmExternal", "使用外部程序查看图片或媒体前询问（打开文档始终询问）", true );
    description ( "不会自动执行归档内的程序。带有越界路径、符号链接、重复名称或目录冲突的归档会被拒绝。" );
    page ( "高级设置" );
    auto* history = check ( "history", "显示最近文件历史记录", true );
    changes.append (
        [ this, history ]
        {
            if ( !history->isChecked () )
            {
                prefs.set ( "recent", QStringList{} );
                prefs.set ( "destinations", QStringList{} );
            }
        }
    );
    check ( "expandTree", "自动展开文件夹树" );
    check ( "clipboard", "允许将解压后的文件复制到剪贴板", true );
    auto* extensions = new QLineEdit ( prefs.get ( "extensions" ).toString () );
    extensions->setPlaceholderText ( "例如 cbt;pak" );
    extensions->setMinimumWidth ( 205 );
    control ( "其他压缩文件扩展名", extensions );
    changes.append (
        [ this, extensions ]
        {
            prefs.set ( "extensions", extensions->text () );
        }
    );
    auto* save = button ( "导出 AstraZip 设置" );
    control ( "导出设置", save );
    connect (
        save,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            const auto file = QFileDialog::getSaveFileName ( this, "导出设置", "AstraZip.ini", "INI 文件 (*.ini)" );
            if ( file.isEmpty () )
                return;
            prefs.sync ();
            QSettings from ( prefs.path (), QSettings::IniFormat );
            QSettings to ( file, QSettings::IniFormat );
            for ( const auto& key : from.allKeys () )
                if ( key != "recent" && key != "destinations" )
                    to.setValue ( key, from.value ( key ) );
            to.sync ();
            if ( to.status () != QSettings::NoError )
                report ( this, "导出设置", "未能写入文件。" );
        }
    );
    section ( "启动设置" );
    check ( "showStart", "启动时显示“开始画面”", true );
    check ( "rememberWindow", "记住窗口大小和位置", true );
    check ( "titlePath", "在标题栏显示完整路径", true );
}
void SettingsDialog::accept ()
{
    auto*         path  = findChild<QLineEdit*> ( "opt-packDirectory" );
    const QString value = QDir::fromNativeSeparators ( path->text ().trimmed () );
    if ( !value.isEmpty () && ( !QDir::isAbsolutePath ( value ) || QFileInfo ( value ).isFile () ) )
    {
        findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 4 );
        report ( this, "压缩设置", "请输入完整的保存文件夹路径，或留空使用源文件夹。" );
        path->setFocus ();
        path->selectAll ();
        return;
    }
    for ( const auto& commit : std::as_const ( changes ) )
        commit ();
    if ( !prefs.sync () )
        report ( this, "设置", "本次修改只在当前会话生效，无法写入设置文件。", prefs.path () );
    QDialog::accept ();
}
} // namespace az
