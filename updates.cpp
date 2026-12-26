#include "updates.h"

#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QUrl>
#include <QVersionNumber>

namespace AstraUpdates
{
namespace
{
struct Release
{
    QString        tag;
    QVersionNumber version;
    QStringList    suffix;
    bool           preview = false;
};

Release parseTag ( const QString& tag, bool preview )
{
    static const QRegularExpression pattern (
        R"(^v?([0-9]{1,8}\.[0-9]{1,8}\.[0-9]{1,8})(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?$)"
    );
    if ( tag.size () > 100 )
        return {};
    const auto match = pattern.match ( tag );
    if ( !match.hasMatch () )
        return {};
    const auto extra = match.captured ( 2 );
    return {
        tag,
        QVersionNumber::fromString ( match.captured ( 1 ) ),
        extra.split ( '.', Qt::SkipEmptyParts ),
        preview || !extra.isEmpty ()
    };
}

// Compare the numeric release first, then stable and pre-release identifiers.
bool newer ( const Release& a, const Release& b )
{
    if ( a.version != b.version )
        return a.version > b.version;
    if ( a.preview != b.preview )
        return !a.preview;
    const auto n = qMin ( a.suffix.size (), b.suffix.size () );
    for ( qsizetype i = 0; i < n; ++i )
    {
        if ( a.suffix[ i ] == b.suffix[ i ] )
            continue;
        bool       ai = false, bi = false;
        const auto av = a.suffix[ i ].toULongLong ( &ai );
        const auto bv = b.suffix[ i ].toULongLong ( &bi );
        if ( ai != bi )
            return bi;
        if ( ai && av != bv )
            return av > bv;
        return a.suffix[ i ] > b.suffix[ i ];
    }
    return a.suffix.size () > b.suffix.size ();
}

Release latest ( const QByteArray& json, bool includePreview )
{
    const auto doc = QJsonDocument::fromJson ( json );
    Release    result;
    for ( const auto row : doc.array () )
    {
        const auto item = row.toObject ();
        if ( item.value ( "draft" ).toBool ( true ) )
            continue;
        const auto entry =
            parseTag ( item.value ( "tag_name" ).toString (), item.value ( "prerelease" ).toBool ( true ) );
        if ( entry.version.isNull () || ( entry.preview && !includePreview ) )
            continue;
        if ( result.version.isNull () || newer ( entry, result ) )
            result = entry;
    }
    return result;
}

bool shouldCheck ( QSettings& settings, qint64 now )
{
    if ( !settings.value ( "checkUpdates", false ).toBool () )
        return false;
    const auto last = settings.value ( "lastUpdateCheck", 0 ).toLongLong ();
    return last <= 0 || last > now || now - last >= 86400;
}

void request ( QWidget* owner, bool includePreview, bool manual )
{
    const auto app = QCoreApplication::applicationName ();
    if ( app != "AstraZip" && app != "AstraView" )
        return;
    const auto current = parseTag ( QCoreApplication::applicationVersion (), false );
    if ( current.version.isNull () )
        return;
    if ( auto* open = owner->findChild<QDialog*> ( "astraUpdateDialog", Qt::FindDirectChildrenOnly ) )
    {
        if ( manual )
        {
            open->show ();
            open->raise ();
            open->activateWindow ();
        }
        return;
    }
    auto* box = new QDialog ( owner );
    box->setObjectName ( "astraUpdateDialog" );
    box->setAttribute ( Qt::WA_DeleteOnClose );
    box->setWindowTitle ( "检查更新" );
    box->setWindowFlag ( Qt::WindowContextHelpButtonHint, false );
    box->setMinimumWidth ( 406 );
    const bool dark = app == "AstraView" || owner->palette ().color ( QPalette::Window ).lightness () < 128;
    box->setStyleSheet ( QString (
        "QDialog#astraUpdateDialog{background:%1;}"
        "QDialog#astraUpdateDialog QLabel{background:transparent;color:%2;}"
        "QDialog#astraUpdateDialog QLabel#updateDetail{color:%3;}"
        "QDialog#astraUpdateDialog QPushButton{min-width:74px;min-height:30px;padding:0 12px;"
        "border-radius:6px;border:1px solid %4;background:%5;color:%2;}"
        "QDialog#astraUpdateDialog QPushButton:hover{background:%6;}"
        "QDialog#astraUpdateDialog QPushButton#viewRelease{background:#146ccd;border-color:#146ccd;color:white;}"
        "QDialog#astraUpdateDialog QPushButton#viewRelease:hover{background:#0c5caf;}"
        "QDialog#astraUpdateDialog QPushButton:focus{border-color:#438fe7;}"
        "QDialog#astraUpdateDialog QProgressBar{background:%4;border:0;border-radius:2px;}"
        "QDialog#astraUpdateDialog QProgressBar::chunk{background:#288beb;border-radius:2px;}"
    )
            .arg (
                dark ? "#202124" : "#fafafc",
                dark ? "#f6f6f6" : "#20232b",
                dark ? "#c5c8cf" : "#4d5462",
                dark ? "#494b50" : "#d3d7df",
                dark ? "#303136" : "#ffffff",
                dark ? "#3c3f44" : "#edf2fa"
            ) );
    auto* layout = new QVBoxLayout ( box );
    layout->setContentsMargins ( 24, 22, 24, 18 );
    layout->setSpacing ( 14 );
    auto* line = new QHBoxLayout;
    line->setSpacing ( 14 );
    const auto image = owner->windowIcon ();
    if ( !image.isNull () )
    {
        auto* logo = new QLabel;
        logo->setPixmap ( image.pixmap ( 44, 44 ) );
        line->addWidget ( logo );
    }
    auto* text = new QVBoxLayout;
    text->setSpacing ( 4 );
    auto* heading = new QLabel ( "正在检查更新…" );
    heading->setObjectName ( "updateStatus" );
    auto titleFont = heading->font ();
    titleFont.setBold ( true );
    titleFont.setPixelSize ( 17 );
    heading->setFont ( titleFont );
    text->addWidget ( heading );
    text->addWidget ( new QLabel ( app + "  " + current.tag ) );
    line->addLayout ( text, 1 );
    layout->addLayout ( line );
    auto* progress = new QProgressBar;
    progress->setRange ( 0, 0 );
    progress->setTextVisible ( false );
    progress->setFixedHeight ( 4 );
    layout->addWidget ( progress );
    auto* message =
        new QLabel ( includePreview ? "正在查询 GitHub 上的正式版和测试版。" : "正在查询 GitHub 上的正式版。" );
    message->setObjectName ( "updateDetail" );
    message->setWordWrap ( true );
    message->setTextFormat ( Qt::PlainText );
    layout->addWidget ( message );
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing ( 9 );
    buttons->addStretch ();
    auto* visit = new QPushButton ( "查看发布页" );
    visit->setObjectName ( "viewRelease" );
    visit->setCursor ( Qt::PointingHandCursor );
    visit->setVisible ( false );
    buttons->addWidget ( visit );
    auto* close = new QPushButton ( "取消" );
    close->setObjectName ( "dismissUpdate" );
    close->setCursor ( Qt::PointingHandCursor );
    close->setDefault ( true );
    buttons->addWidget ( close );
    layout->addLayout ( buttons );
    QObject::connect ( close, &QPushButton::clicked, box, &QDialog::reject );
    if ( manual )
        box->show ();

    auto*           manager    = new QNetworkAccessManager ( box );
    const auto      repository = "zybin7890/" + app;
    QNetworkRequest req ( QUrl ( "https://api.github.com/repos/" + repository + "/releases?per_page=30" ) );
    req.setRawHeader ( "Accept", "application/vnd.github+json" );
    req.setRawHeader ( "User-Agent", app.toLatin1 () + "/" + current.tag.toLatin1 () );
    req.setAttribute ( QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy );
    req.setTransferTimeout ( 12000 );
    auto* reply = manager->get ( req );
    QTimer::singleShot (
        16000,
        reply,
        [ reply ]
        {
            if ( reply->isRunning () )
                reply->abort ();
        }
    );
    QObject::connect (
        reply,
        &QNetworkReply::finished,
        box,
        [ = ]
        {
            const auto remote =
                reply->error () == QNetworkReply::NoError ? latest ( reply->readAll (), includePreview ) : Release{};
            manager->deleteLater ();
            const bool available = !remote.version.isNull () && newer ( remote, current );
            if ( !box->isVisible () && ( !available || !owner->isVisible () ) )
            {
                box->deleteLater ();
                return;
            }
            progress->hide ();
            close->setText ( "关闭" );
            QString url = "https://github.com/" + repository + "/releases";
            if ( remote.version.isNull () )
            {
                heading->setText ( "暂时无法确认最新版本" );
                message->setText ( "请检查网络连接，或打开 GitHub 发布页查看。" );
            }
            else
            {
                url += "/tag/" + remote.tag;
                const QString label = remote.preview ? "测试版" : "正式版";
                heading->setText ( available ? "发现新版本" : "未发现更新" );
                message->setText ( "最新" + label + " " + remote.tag + "。可在 GitHub 查看版本说明和安装包。" );
            }
            QObject::connect (
                visit,
                &QPushButton::clicked,
                box,
                [ url ]
                {
                    QDesktopServices::openUrl ( QUrl ( url ) );
                }
            );
            visit->show ();
            box->adjustSize ();
            if ( !box->isVisible () )
                box->show ();
        }
    );
}
} // namespace

void check ( QWidget* owner, bool includePreview )
{
    request ( owner, includePreview, true );
}

void onLaunch ( QWidget* owner, const QString& configFile )
{
    QTimer::singleShot (
        6000,
        owner,
        [ owner, configFile ]
        {
            QSettings  settings ( configFile, QSettings::IniFormat );
            const auto now = QDateTime::currentSecsSinceEpoch ();
            if ( !owner->isVisible () || !shouldCheck ( settings, now ) )
                return;
            settings.setValue ( "lastUpdateCheck", now );
            request ( owner, settings.value ( "previewUpdates", false ).toBool (), false );
        }
    );
}
} // namespace AstraUpdates
