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
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace az
{
namespace
{
struct ShellInvokeResult
{
    bool    ok = false;
    QString summary;
    QString detail;
};

ShellInvokeResult invokeShellFlag ( const QString& flag )
{
    const QString exe = QCoreApplication::applicationFilePath ();
    QProcess      proc;
    proc.start ( exe, { flag } );
    if ( !proc.waitForStarted ( 3000 ) )
        return { false, QStringLiteral ( "无法启动 AstraZip 执行注册操作。" ), exe + " " + flag };
    if ( !proc.waitForFinished ( 8000 ) )
    {
        proc.kill ();
        proc.waitForFinished ( 1000 );
        return { false, QStringLiteral ( "注册命令超时，当前构建可能尚未支持该参数。" ), exe + " " + flag };
    }
    const QString out      = QString::fromUtf8 ( proc.readAllStandardOutput () ).trimmed ();
    const QString err      = QString::fromUtf8 ( proc.readAllStandardError () ).trimmed ();
    const QString combined = QStringList{ out, err }.filter ( QRegularExpression ( "\\S" ) ).join ( '\n' );
    if ( proc.exitStatus () == QProcess::NormalExit && proc.exitCode () == 0 )
        return {
            true,
            combined.isEmpty () ? QStringLiteral ( "已完成操作（" ) + flag + QStringLiteral ( "）。" ) : combined,
            {}
        };
    return {
        false,
        QStringLiteral ( "当前版本尚未完成或拒绝该参数（%1，退出码 %2）。" ).arg ( flag ).arg ( proc.exitCode () ),
        combined.isEmpty () ? QStringLiteral ( "待合并 shell CLI 入口后将自动生效。" ) : combined
    };
}
} // namespace

SettingsDialog::SettingsDialog ( QWidget* parent, Options& options, int initialPage )
    : QDialog ( parent )
    , prefs ( options )
{
    setWindowTitle ( "设置" );
    setObjectName ( "settingsDialog" );
    resize ( 824, 620 );
    setMinimumSize ( 720, 460 );

    const auto& c      = colors ();
    auto*       layout = new QHBoxLayout ( this );
    layout->setContentsMargins ( 0, 0, 0, 0 );
    layout->setSpacing ( 0 );

    // Left Navigation Rail
    auto* rail = new QFrame;
    rail->setObjectName ( "settingsRail" );
    rail->setFixedWidth ( 178 );
    rail->setStyleSheet ( QString ( "QFrame#settingsRail{background:%1;border-right:1px solid %2;}" )
            .arg ( c.raised.name (), c.line.name () ) );
    auto* nav = new QVBoxLayout ( rail );
    nav->setContentsMargins ( 10, 14, 10, 12 );
    nav->setSpacing ( 6 );

    auto* navTitle = new QLabel ( "设置" );
    QFont ntf      = navTitle->font ();
    ntf.setPointSizeF ( 12.0 );
    ntf.setWeight ( QFont::Bold );
    navTitle->setFont ( ntf );
    navTitle->setContentsMargins ( 8, 2, 0, 8 );
    nav->addWidget ( navTitle );

    auto* menu = new QListWidget;
    menu->setObjectName ( "settingsNav" );
    menu->setSpacing ( 2 );
    menu->setIconSize ( { 18, 18 } );
    menu->setStyleSheet ( QString (
        "QListWidget#settingsNav{border:0;background:transparent;outline:none;}"
        "QListWidget#settingsNav::item{height:34px;padding:0 10px;border-radius:6px;color:%1;}"
        "QListWidget#settingsNav::item:hover:!selected{background:%2;color:%3;}"
        "QListWidget#settingsNav::item:selected{background:%4;color:%3;font-weight:600;}"
    )
            .arg ( c.subdued.name (), c.hover.name (), c.text.name (), c.selected.name () ) );
    const QStringList  captions{ "常规", "文件关联", "上下文菜单", "解压", "压缩", "查看", "安全", "高级" };
    const QList<Glyph> symbols{
        Glyph::Tool,
        Glyph::Documents,
        Glyph::View,
        Glyph::Extract,
        Glyph::Zip,
        Glyph::Panel,
        Glyph::Shield,
        Glyph::Sliders
    };
    for ( int i = 0; i < captions.size (); ++i )
        new QListWidgetItem ( icon ( symbols.at ( i ), 18 ), captions.at ( i ), menu );
    nav->addWidget ( menu, 1 );

    auto* language = new QHBoxLayout;
    language->setContentsMargins ( 8, 8, 6, 4 );
    language->setSpacing ( 6 );
    auto* globe = new QLabel;
    globe->setPixmap ( icon ( Glyph::Globe, 16, c.subdued ).pixmap ( QSize ( 16, 16 ), devicePixelRatioF () ) );
    auto* locale = new QLabel ( "简体中文" );
    locale->setObjectName ( "muted" );
    language->addWidget ( globe );
    language->addWidget ( new QLabel ( "语言" ) );
    language->addStretch ();
    language->addWidget ( locale );
    nav->addLayout ( language );

    auto* reset = button ( "重置设置" );
    nav->addWidget ( reset );
    layout->addWidget ( rail );

    // Right content area + footer
    auto* right = new QVBoxLayout;
    right->setContentsMargins ( 0, 0, 0, 0 );
    right->setSpacing ( 0 );
    pages = new QStackedWidget;
    pages->setObjectName ( "settingsPages" );
    right->addWidget ( pages, 1 );

    auto* footer = new QFrame;
    footer->setObjectName ( "settingsFooter" );
    footer->setStyleSheet ( QString ( "QFrame#settingsFooter{background:%1;border-top:1px solid %2;}" )
            .arg ( c.raised.name (), c.line.name () ) );
    auto* footRow = new QHBoxLayout ( footer );
    footRow->setContentsMargins ( 20, 10, 20, 10 );
    footRow->setSpacing ( 10 );
    auto* footHint = new QLabel ( "修改将在点击“确定”后生效" );
    footHint->setObjectName ( "muted" );
    auto* cancel = button ( "取消" );
    auto* ok     = button ( "确定", true );
    ok->setObjectName ( "settingsOk" );
    ok->setDefault ( true );
    ok->setMinimumWidth ( 92 );
    cancel->setMinimumWidth ( 80 );
    footRow->addWidget ( footHint );
    footRow->addStretch ();
    footRow->addWidget ( cancel );
    footRow->addWidget ( ok );
    right->addWidget ( footer );
    layout->addLayout ( right, 1 );

    initialize ();
    connect ( menu, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex );
    connect ( ok, &QPushButton::clicked, this, &SettingsDialog::accept );
    connect ( cancel, &QPushButton::clicked, this, &QDialog::reject );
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
    const auto&  c          = colors ();
    QVBoxLayout* pageLayout = nullptr;
    QVBoxLayout* cardLayout = nullptr;

    auto page = [ & ] ( QString title, QString subtitle = {} )
    {
        auto* scroll = new QScrollArea;
        scroll->setFrameShape ( QFrame::NoFrame );
        scroll->setWidgetResizable ( true );
        scroll->setHorizontalScrollBarPolicy ( Qt::ScrollBarAlwaysOff );
        scroll->setStyleSheet ( QString ( "QScrollArea{background:%1;border:none;}" ).arg ( c.bg.name () ) );
        auto* content = new QWidget;
        content->setObjectName ( "settingsContent" );
        content->setStyleSheet ( QString ( "QWidget#settingsContent{background:%1;}" ).arg ( c.bg.name () ) );
        scroll->setWidget ( content );
        pages->addWidget ( scroll );

        pageLayout = new QVBoxLayout ( content );
        pageLayout->setAlignment ( Qt::AlignTop );
        pageLayout->setSpacing ( 12 );
        pageLayout->setContentsMargins ( 22, 18, 22, 20 );

        auto* header = new QLabel ( title );
        QFont hf     = header->font ();
        hf.setPointSizeF ( 13.5 );
        hf.setWeight ( QFont::Bold );
        header->setFont ( hf );
        pageLayout->addWidget ( header );

        if ( !subtitle.isEmpty () )
        {
            auto* sub = new QLabel ( subtitle );
            sub->setObjectName ( "muted" );
            sub->setWordWrap ( true );
            pageLayout->addWidget ( sub );
        }
        pageLayout->addSpacing ( 2 );
        cardLayout = pageLayout;
    };

    auto card = [ & ] ( const QString& title = {}, const QString& hint = {} )
    {
        auto* frame = new QFrame;
        frame->setObjectName ( "settingsCard" );
        frame->setStyleSheet ( QString ( "QFrame#settingsCard{background:%1;border:1px solid %2;border-radius:8px;}" )
                .arg ( c.raised.name (), c.line.name () ) );
        auto* inner = new QVBoxLayout ( frame );
        inner->setContentsMargins ( 16, 12, 16, 14 );
        inner->setSpacing ( 9 );
        if ( !title.isEmpty () )
        {
            auto* label = new QLabel ( title );
            QFont f     = label->font ();
            f.setPointSizeF ( 9.6 );
            f.setWeight ( QFont::DemiBold );
            label->setFont ( f );
            label->setStyleSheet ( "background:transparent;" );
            inner->addWidget ( label );
        }
        if ( !hint.isEmpty () )
        {
            auto* sub = new QLabel ( hint );
            sub->setObjectName ( "muted" );
            sub->setWordWrap ( true );
            sub->setStyleSheet ( "background:transparent;" );
            inner->addWidget ( sub );
        }
        pageLayout->addWidget ( frame );
        cardLayout = inner;
        return inner;
    };

    auto check = [ & ] ( QString key, QString title, bool defaultValue = false )
    {
        auto* box = new QCheckBox ( title );
        box->setObjectName ( "opt-" + key );
        box->setChecked ( prefs.enabled ( key, defaultValue ) );
        box->setStyleSheet ( "QCheckBox{min-height:22px;spacing:8px;background:transparent;}" );
        cardLayout->addWidget ( box );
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
        label->setStyleSheet ( "background:transparent;" );
        cardLayout->addWidget ( label );
        return label;
    };

    auto control = [ & ] ( QString title, QWidget* widget, QWidget* action = nullptr )
    {
        auto* line = new QHBoxLayout;
        line->setSpacing ( 10 );
        line->setContentsMargins ( 0, 2, 0, 2 );
        auto* label = new QLabel ( title );
        label->setMinimumWidth ( 160 );
        label->setStyleSheet ( "background:transparent;" );
        label->setBuddy ( widget );
        line->addWidget ( label );
        line->addWidget ( widget, action ? 1 : 0 );
        if ( action )
            line->addWidget ( action );
        else
            line->addStretch ();
        cardLayout->addLayout ( line );
    };

    auto combo = [ & ] ( QString key, QString title, QStringList items, int fallback )
    {
        auto* box = new ComboBox;
        box->addItems ( items );
        box->setMinimumWidth ( 210 );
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

    // ── Page 0: General ──────────────────────────────────────────────────────
    page ( "常规设置", "窗口行为、文件浏览交互及自动更新选项" );
    card ( "窗口与编辑" );
    check ( "escape", "使用 Esc 键退出", true );
    check ( "testEdit", "始终在添加/删除/重命名文件时检查文件", true );
    check ( "snap", "贴靠窗口" );
    check ( "bandizipShortcuts", "使用 Bandizip 快捷键" )
        ->setToolTip ( "Ctrl+Shift+A 置顶，Ctrl+Shift+1 至 4 切换视图，F9 编辑注释。另存为可从文件菜单打开。" );

    card ( "文件列表交互" );
    check ( "dots", "在压缩文件中显示 [..] 文件夹", true );
    check ( "grid", "显示网格线" );
    check ( "fullRow", "整行选择", true );
    check ( "oneClick", "单击打开项目" );

    card ( "更新设置" );
    check ( "checkUpdates", "发现最新版本时通知我" )
        ->setToolTip ( "启用后，启动时每天最多检查一次 AstraZip 的 GitHub 发布页。仅通知，不会自动下载。" );
    check ( "previewUpdates", "包含测试版本" )
        ->setToolTip ( "检查更新时也查找预发布版本。关闭自动通知后，仍可在“帮助”菜单手动检查。" );

    // ── Page 1: File Associations ────────────────────────────────────────────
    page ( "文件关联", "便携模式下默认不写入注册表；可按需为当前用户（HKCU）启用或取消关联。" );
    card (
        "当前用户文件关联 (HKCU)",
        "通过调用 AstraZip --register-assoc / --unregister-assoc 安全管理当前用户的关联，不影响其他程序。"
    );
#ifdef Q_OS_WIN
    auto* assocStatus = new QLabel ( "未在此会话更改关联状态。" );
    assocStatus->setObjectName ( "assocStatus" );
    assocStatus->setWordWrap ( true );
    assocStatus->setStyleSheet (
        QString ( "QLabel#assocStatus{background:%1;border:1px solid %2;border-radius:6px;padding:8px 10px;color:%3;}" )
            .arg ( c.field.name (), c.line.name (), c.subdued.name () )
    );
    auto* assocBtns = new QHBoxLayout;
    assocBtns->setSpacing ( 10 );
    auto* regAssoc   = button ( "注册当前用户文件关联", true );
    auto* unregAssoc = button ( "取消文件关联" );
    regAssoc->setObjectName ( "btnRegisterAssoc" );
    unregAssoc->setObjectName ( "btnUnregisterAssoc" );
    auto* defaults = button ( "打开 Windows 默认应用" );
    assocBtns->addWidget ( regAssoc );
    assocBtns->addWidget ( unregAssoc );
    assocBtns->addStretch ();
    assocBtns->addWidget ( defaults );
    cardLayout->addLayout ( assocBtns );
    cardLayout->addWidget ( assocStatus );
    auto runAssoc = [ this, assocStatus ] ( const QString& flag )
    {
        const auto& col = colors ();
        const auto  res = invokeShellFlag ( flag );
        assocStatus->setText ( res.detail.isEmpty () ? res.summary : res.summary + "\n" + res.detail );
        assocStatus->setStyleSheet ( QString (
            "QLabel#assocStatus{background:%1;border:1px solid %2;border-radius:6px;padding:8px 10px;color:%3;}"
        )
                .arg (
                    col.field.name (),
                    res.ok ? QString ( "#22C55E" ) : QString ( "#F59E0B" ),
                    res.ok ? ( col.dark ? "#86EFAC" : "#15803D" ) : ( col.dark ? "#FCD34D" : "#B45309" )
                ) );
    };
    connect (
        regAssoc,
        &QPushButton::clicked,
        this,
        [ runAssoc ]
        {
            runAssoc ( "--register-assoc" );
        }
    );
    connect (
        unregAssoc,
        &QPushButton::clicked,
        this,
        [ runAssoc ]
        {
            runAssoc ( "--unregister-assoc" );
        }
    );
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
    card ( "资源管理器缩略图", "在资源管理器中显示压缩包内的图片封面。仅对当前用户生效，不更改默认打开方式。" );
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
        box->setStyleSheet ( "background:transparent;" );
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

    // ── Page 2: Context Menu ─────────────────────────────────────────────────
    page ( "上下文菜单", "管理当前用户资源管理器右键菜单及双击压缩包的默认动作" );
    card (
        "当前用户右键菜单 (HKCU)",
        "通过调用 AstraZip --register-shell / --unregister-shell 管理右键菜单，默认便携模式不写入注册表。"
    );
#ifdef Q_OS_WIN
    auto* shellStatus = new QLabel ( "未在此会话更改右键菜单状态。" );
    shellStatus->setObjectName ( "shellStatus" );
    shellStatus->setWordWrap ( true );
    shellStatus->setStyleSheet (
        QString ( "QLabel#shellStatus{background:%1;border:1px solid %2;border-radius:6px;padding:8px 10px;color:%3;}" )
            .arg ( c.field.name (), c.line.name (), c.subdued.name () )
    );
    auto* shellBtns = new QHBoxLayout;
    shellBtns->setSpacing ( 10 );
    auto* regShell   = button ( "注册右键菜单", true );
    auto* unregShell = button ( "卸载右键菜单" );
    regShell->setObjectName ( "btnRegisterShell" );
    unregShell->setObjectName ( "btnUnregisterShell" );
    shellBtns->addWidget ( regShell );
    shellBtns->addWidget ( unregShell );
    shellBtns->addStretch ();
    cardLayout->addLayout ( shellBtns );
    cardLayout->addWidget ( shellStatus );
    auto runShell = [ this, shellStatus ] ( const QString& flag )
    {
        const auto& col = colors ();
        const auto  res = invokeShellFlag ( flag );
        shellStatus->setText ( res.detail.isEmpty () ? res.summary : res.summary + "\n" + res.detail );
        shellStatus->setStyleSheet ( QString (
            "QLabel#shellStatus{background:%1;border:1px solid %2;border-radius:6px;padding:8px 10px;color:%3;}"
        )
                .arg (
                    col.field.name (),
                    res.ok ? QString ( "#22C55E" ) : QString ( "#F59E0B" ),
                    res.ok ? ( col.dark ? "#86EFAC" : "#15803D" ) : ( col.dark ? "#FCD34D" : "#B45309" )
                ) );
    };
    connect (
        regShell,
        &QPushButton::clicked,
        this,
        [ runShell ]
        {
            runShell ( "--register-shell" );
        }
    );
    connect (
        unregShell,
        &QPushButton::clicked,
        this,
        [ runShell ]
        {
            runShell ( "--unregister-shell" );
        }
    );
#else
    description ( "文件管理器可通过“打开方式”调用 AstraZip，也可使用命令行 --smart 或 --pack。" );
#endif
    card ( "双击动作" );
    combo (
        "doubleClick",
        "打开压缩文件时",
        { "在 AstraZip 中浏览", "智能解压到此处", "解压到同名文件夹", "显示解压路径选择" },
        0
    );
    check ( "offerRecycleAfterSmartOpen", "双击解压完成后询问是否将原压缩包移至回收站" );

    // ── Page 3: Extraction ───────────────────────────────────────────────────
    page ( "解压设置", "配置智能解压、字符编码、并行性能及冲突处理策略" );
    card ( "解压行为" );
    check ( "enterRoot", "如果压缩文件中只有一个根文件夹，则直接显示文件夹中的文件" );
    check ( "openFolder", "解压后打开文件夹" );
    check ( "stayExtract", "解压后不要关闭进度窗口" );
    auto* combine  = check ( "combineTar", "一次性解压 TGZ、TBZ 文件", true );
    auto* largeTar = check ( "combineLargeTar", "对超过 128 MiB 的 TGZ、TBZ 文件也生效", true );
    largeTar->setStyleSheet ( "QCheckBox{min-height:22px;padding-left:24px;spacing:8px;background:transparent;}" );
    largeTar->setEnabled ( combine->isChecked () );
    connect ( combine, &QCheckBox::toggled, largeTar, &QCheckBox::setEnabled );
    check ( "smartSingle", "智能解压时，如仅有单个文件，将其解压到一个新文件夹" );
    check ( "zipUnixUtf8", "自动识别 Unix ZIP 中未标记的 UTF-8 文件名" );
    check ( "zipMacNfc", "解压 Mac ZIP 时将分解字符合并为 NFC 文件名" );
#ifdef Q_OS_WIN
    check ( "fastDrag", "快速拖放 ZIP 中的文件（合计 16 MiB 起，按住 Shift 使用兼容模式）", true );
#endif

    card ( "性能与资源" );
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
    memory->setMinimumWidth ( 140 );
    memory->setValue ( std::clamp ( prefs.number ( "memory", 384 ), 32, 384 ) );
    control ( "并行解压缓冲区上限", memory );
    changes.append (
        [ this, memory ]
        {
            prefs.set ( "memory", memory->value () );
        }
    );
    auto* dictionary = new SpinBox;
    dictionary->setObjectName ( "opt-maxDictionaryGiB" );
    dictionary->setRange ( 1, 64 );
    dictionary->setSuffix ( " GiB" );
    dictionary->setMinimumWidth ( 140 );
    dictionary->setValue ( prefs.number ( "maxDictionaryGiB", 12 ) );
    dictionary->setToolTip ( "限制 RAR5、7Z 和 XZ 等格式声明的解压字典大小。" );
    control ( "解压字典上限", dictionary );
    changes.append (
        [ this, dictionary ]
        {
            prefs.set ( "maxDictionaryGiB", dictionary->value () );
        }
    );
    auto* threads = new SpinBox;
    threads->setObjectName ( "opt-threads" );
    threads->setRange ( 0, 32 );
    threads->setSpecialValueText ( "自动" );
    threads->setMinimumWidth ( 140 );
    threads->setValue ( prefs.number ( "threads" ) );
    control ( "CPU 线程数", threads );
    changes.append (
        [ this, threads ]
        {
            prefs.set ( "threads", threads->value () );
        }
    );

    card ( "编码与冲突" );
    combo ( "codeIndex", "默认代码页", codePageNames (), 0 );
    combo ( "conflict", "遇到同名文件时", { "自动重命名", "跳过", "逐个询问" }, 0 );
    description ( "解压时在同一磁盘暂存，校验成功后再移到目标位置。" );

    // ── Page 4: Compression ──────────────────────────────────────────────────
    page ( "压缩设置", "配置默认压缩格式、级别、过滤规则与保存路径" );
    card ( "默认格式与级别" );
    auto* format = new ComboBox;
    format->setMinimumWidth ( 210 );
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
    check ( "verify", "压缩后测试压缩文件", true );
    check ( "stayPack", "压缩完成后不要关闭进度窗口" );
    check ( "morePack", "新建压缩文件时显示更多选项", true );
    check ( "rememberPackFolder", "未指定默认保存文件夹时，记住上次新建压缩包的位置" );

    card ( "兼容性与压缩选项" );
    check ( "skipRoot", "只压缩单个文件夹时不要创建根文件夹" );
    check ( "zipUtf8", "在 ZIP 文件中使用 Unicode 文件名 (UTF-8)", true );
#ifdef Q_OS_WIN
    check ( "tarUtf8", "在 TAR 文件中使用 UTF-8 文件名", true );
    check ( "sharedSources", "允许压缩其他程序正在使用且允许读取的文件", true );
#endif
    check ( "zipUnicodeExtra", "为 ZIP 中的非 ASCII 文件名写入 Unicode 路径扩展字段" );
    check ( "skipIncompressible", "高速压缩 ZIP 时，直接存储难以压缩的文件", true );
    check ( "forceZip64", "原生 ZIP 即使未达到容量限制也使用 ZIP64" );
#ifdef Q_OS_WIN
    check ( "utf8Comment", "使用 UTF-8 保存 ZIP 注释（关闭时优先使用系统编码）" );
#endif
    check ( "ntfsTime", "创建 ZIP 文件时保存 NTFS 时间戳信息", true );

    card ( "文件排除" );
    check ( "skipThumbs", "压缩时排除 Thumbs.db 文件" );
    auto* exclude  = check ( "excludeFiles", "压缩时按扩展名排除文件" );
    auto* patterns = new QLineEdit ( prefs.get ( "excludedTypes" ).toString () );
    patterns->setObjectName ( "opt-excludedTypes" );
    patterns->setPlaceholderText ( "*.tmp; *.bak; *.tar.gz" );
    patterns->setEnabled ( exclude->isChecked () );
    connect ( exclude, &QCheckBox::toggled, patterns, &QLineEdit::setEnabled );
    control ( "排除的扩展名", patterns );
    changes.append (
        [ this, patterns ]
        {
            prefs.set ( "excludedTypes", patterns->text ().trimmed () );
        }
    );

    card ( "默认保存文件夹", "同时加密和分卷时，优先使用加密文件夹。手动指定的保存位置始终优先。" );
    auto destination = [ & ] ( QString key, QString label, QString hint )
    {
        auto* path = new QLineEdit ( QDir::toNativeSeparators ( prefs.get ( key ).toString () ) );
        path->setObjectName ( "opt-" + key );
        path->setClearButtonEnabled ( true );
        path->setPlaceholderText ( hint );
        auto* browse = button ( "浏览..." );
        control ( label, path, browse );
        connect (
            browse,
            &QPushButton::clicked,
            this,
            [ this, path, label ]
            {
                const auto dir = QFileDialog::getExistingDirectory ( this, label, path->text () );
                if ( !dir.isEmpty () )
                    path->setText ( QDir::toNativeSeparators ( dir ) );
            }
        );
        changes.append (
            [ this, key, path ]
            {
                const auto value = QDir::fromNativeSeparators ( path->text ().trimmed () );
                if ( prefs.get ( key ).toString () != value )
                    prefs.set ( key, value );
            }
        );
    };
    destination ( "packDirectory", "默认保存文件夹", "优先使用源文件夹" );
    destination ( "packSplitDirectory", "分卷保存文件夹", "留空时使用默认位置" );
    destination ( "packEncryptedDirectory", "加密保存文件夹", "留空时使用默认位置" );

    // ── Page 5: View & Appearance ────────────────────────────────────────────
    page ( "查看与外观", "自定义主题、强调色、预览方式与字体" );
    card ( "主题与色彩" );
    combo ( "theme", "外观主题", { "跟随系统", "浅色", "深色" }, 2 );
    auto* tone =
        button ( prefs.get ( "accent" ).toString ().isEmpty () ? "默认强调色..." : prefs.get ( "accent" ).toString () );
    tone->setProperty ( "color", prefs.get ( "accent" ) );
    tone->setMinimumWidth ( 140 );
    control ( "主题强调色", tone );
    connect (
        tone,
        &QPushButton::clicked,
        this,
        [ this, tone ]
        {
            QColor col = QColorDialog::getColor ( colors ().accent, this, "选择主题颜色" );
            if ( col.isValid () )
            {
                tone->setProperty ( "color", col.name () );
                tone->setText ( col.name () );
            }
        }
    );
    changes.append (
        [ this, tone ]
        {
            prefs.set ( "accent", tone->property ( "color" ) );
        }
    );

    card ( "预览与视图" );
    check ( "imagePreview", "未解压时预览图像", true );
    check ( "folderSize", "显示文件夹的压缩/原始大小" );
    check ( "autoThumbs", "图片较多的文件夹自动切换为缩略图视图" );
    combo ( "viewer", "图像查看器", { "使用内部图像查看器", "使用 AstraView", "使用系统关联程序" }, 0 );

    card ( "自定义字体" );
    auto fontChoice = [ & ] ( QString key, QString option, QString label )
    {
        auto* row = new QHBoxLayout;
        row->setSpacing ( 10 );
        auto* enable = new QCheckBox ( label );
        enable->setObjectName ( "opt-" + option );
        enable->setChecked ( prefs.enabled ( option, false ) );
        enable->setStyleSheet ( "background:transparent;" );
        changes.append (
            [ this, enable, option ]
            {
                prefs.set ( option, enable->isChecked () );
            }
        );
        auto* choose = button ( "选择字体..." );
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
        row->addWidget ( enable, 1 );
        row->addWidget ( choose );
        cardLayout->addLayout ( row );
        changes.append (
            [ this, choose, key ]
            {
                prefs.set ( key, choose->property ( "fontName" ) );
            }
        );
    };
    fontChoice ( "fileFont", "fontCustom", "设置文件列表的字体" );
    fontChoice ( "treeFont", "treeFontCustom", "设置目录树的字体" );
    fontChoice ( "commentFont", "commentFontCustom", "设置注释面板的字体" );

    // ── Page 6: Security ─────────────────────────────────────────────────────
    page ( "安全设置", "解压安全检查与外部程序启动确认" );
    card ( "防护选项", "不会自动执行归档内的程序。带有越界路径、符号链接、重复名称或目录冲突的归档会被拒绝。" );
#ifdef Q_OS_WIN
    check ( "copyZone", "解压下载的压缩包时，保留 Zone.Identifier 区域标记", true );
    check ( "scanFirst", "解压到目标文件夹前使用 Windows AMSI 扫描文件" );
#else
    check ( "scanFirst", "解压到目标文件夹前使用 ClamAV 扫描文件" );
#endif
    check ( "confirmExternal", "使用外部程序查看图片或媒体前询问（打开文档始终询问）", true );

    // ── Page 7: Advanced ─────────────────────────────────────────────────────
    page ( "高级设置", "临时目录、系统选项、启动行为与自定义扩展名" );
    card ( "临时目录与系统" );
    auto* useTemp   = check ( "customTemp", "使用自定义临时文件夹" );
    auto* temporary = new QLineEdit ( QDir::toNativeSeparators ( prefs.get ( "temporaryRoot" ).toString () ) );
    temporary->setObjectName ( "opt-temporaryRoot" );
    temporary->setPlaceholderText ( "系统临时文件夹" );
    auto* selectTemp = button ( "浏览..." );
    control ( "临时文件夹", temporary, selectTemp );
    for ( QWidget* widget : { static_cast<QWidget*> ( temporary ), static_cast<QWidget*> ( selectTemp ) } )
    {
        widget->setEnabled ( useTemp->isChecked () );
        connect ( useTemp, &QCheckBox::toggled, widget, &QWidget::setEnabled );
    }
    connect (
        selectTemp,
        &QPushButton::clicked,
        this,
        [ this, temporary ]
        {
            const auto folder = QFileDialog::getExistingDirectory ( this, "临时文件夹", temporary->text () );
            if ( !folder.isEmpty () )
                temporary->setText ( QDir::toNativeSeparators ( folder ) );
        }
    );
    changes.append (
        [ this, temporary ]
        {
            prefs.set ( "temporaryRoot", QDir::fromNativeSeparators ( temporary->text ().trimmed () ) );
        }
    );
    description ( "用于临时副本和解码缓存。解压暂存和回滚文件仍放在目标磁盘上。" );
#ifdef Q_OS_WIN
    check ( "deleteTempOnExit", "退出子进程时删除未修改的临时文件" );
    check ( "longPaths", "允许解压到超过 260 个字符的文件路径", true );
    check ( "shareDelete", "允许在资源管理器中删除已打开的压缩文件" );
    check ( "lowProcessPriority", "压缩和解压时使用低优先级" );
    check ( "preallocate", "为解压的大文件预分配磁盘空间（本地 ZIP 和 7-Zip 解码，64 MiB 起）", true );
#endif
    check ( "useTrashWhenDelete", "删除压缩文件时移至回收站", true );
    description ( "适用于手动删除和解压后删除。修改单卷压缩包内的文件时，将旧版本作为 .old 文件回收。" );

    card ( "界面与历史" );
    check ( "checksumArchiveFiles", "计算包内文件校验和时，同时显示当前压缩文件的校验和" );
    check ( "modalProgress", "操作期间阻止切换到其他 AstraZip 窗口" );
    check ( "disableRichEdit", "不使用富文本控件（压缩文件注释）" );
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

    card ( "附加压缩文件扩展名" );
    auto* extensions = new QLineEdit ( prefs.get ( "extensions" ).toString () );
    auto* custom =
        check ( "customExtensions", "将以下文件类型识别为压缩文件", !extensions->text ().trimmed ().isEmpty () );
    extensions->setObjectName ( "opt-extensions" );
    extensions->setEnabled ( custom->isChecked () );
    connect ( custom, &QCheckBox::toggled, extensions, &QLineEdit::setEnabled );
    extensions->setPlaceholderText ( "例如 *.cbt; *.ear; pak" );
    extensions->setMinimumWidth ( 220 );
    control ( "其他压缩文件扩展名", extensions );
    changes.append (
        [ this, extensions ]
        {
            prefs.set ( "extensions", extensions->text () );
        }
    );

    card ( "启动与配置导出" );
    check ( "showStart", "启动时显示“开始画面”", true );
    check ( "rememberWindow", "记住窗口大小和位置", true );
    check ( "titlePath", "在标题栏显示完整路径", true );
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
                if ( key != "recent" && key != "destinations" && key != "savedZipComment" && key != "temporaryRoot"
                     && key != "packSplitDirectory" && key != "packEncryptedDirectory" )
                    to.setValue ( key, from.value ( key ) );
            to.sync ();
            if ( to.status () != QSettings::NoError )
                report ( this, "导出设置", "未能写入文件。" );
        }
    );
}

void SettingsDialog::accept ()
{
    auto* temporary = findChild<QLineEdit*> ( "opt-temporaryRoot" );
    if ( temporary->isEnabled () )
    {
        const QFileInfo folder ( QDir::fromNativeSeparators ( temporary->text ().trimmed () ) );
        if ( !folder.isAbsolute () || !folder.isDir () || !folder.isWritable () )
        {
            findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 7 );
            report ( this, "高级设置", "请选择一个已有、可写的临时文件夹。" );
            temporary->setFocus ();
            return;
        }
    }
    auto* extensions = findChild<QLineEdit*> ( "opt-extensions" );
    if ( extensions->isEnabled () )
    {
        try
        {
            if ( Pack::parseSuffixes ( extensions->text () ).isEmpty () )
                throw Error{ "请至少填写一个附加扩展名。" };
        }
        catch ( const Error& error )
        {
            findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 7 );
            report ( this, "高级设置", error.message, error.detail );
            extensions->setFocus ();
            return;
        }
    }
    auto* patterns = findChild<QLineEdit*> ( "opt-excludedTypes" );
    if ( patterns->isEnabled () )
    {
        try
        {
            if ( Pack::parseSuffixes ( patterns->text () ).isEmpty () )
                throw Error{ "启用按扩展名排除时，请至少指定一个扩展名。" };
        }
        catch ( const Error& error )
        {
            findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 4 );
            report ( this, "压缩设置", error.message, error.detail );
            patterns->setFocus ();
            return;
        }
    }
    for ( const auto* key : { "opt-packDirectory", "opt-packSplitDirectory", "opt-packEncryptedDirectory" } )
    {
        auto*      path  = findChild<QLineEdit*> ( key );
        const auto value = QDir::fromNativeSeparators ( path->text ().trimmed () );
        if ( value.isEmpty () || ( QDir::isAbsolutePath ( value ) && !QFileInfo ( value ).isFile () ) )
            continue;
        findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 4 );
        report ( this, "压缩设置", "请输入完整的保存文件夹路径，或将该项留空。" );
        path->setFocus ();
        path->selectAll ();
        return;
    }
    auto* trash = findChild<QCheckBox*> ( "opt-useTrashWhenDelete" );
    if ( !trash->isChecked () && prefs.enabled ( "useTrashWhenDelete", true )
         && !confirm (
             this,
             "关闭回收站保护",
             "关闭后，删除压缩文件和解压后删除都将永久删除原包。修改包内文件时也不再保留旧版本。\n"
             "每次操作前仍会询问，永久删除后无法撤销。",
             "关闭保护"
         ) )
    {
        trash->setChecked ( true );
        return;
    }
    for ( const auto& commit : std::as_const ( changes ) )
        commit ();
    if ( !prefs.sync () )
        report ( this, "设置", "本次修改只在当前会话生效，无法写入设置文件。", prefs.path () );
    QDialog::accept ();
}
} // namespace az
