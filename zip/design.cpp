#include "design.h"

#include "archive.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLibraryInfo>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPixmapCache>
#include <QPlainTextEdit>
#include <QProxyStyle>
#include <QPushButton>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTextEdit>
#include <QTranslator>
#include <QVBoxLayout>
#include <QWindow>
#ifdef Q_OS_WIN
// clang-format off
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
// clang-format on
#endif

namespace az
{
namespace
{
#ifdef Q_OS_WIN
// The shell receives only a dummy name and an extension. Never inspect,
// extract or launch an archive member to look up its registered type.
struct WindowsFileType
{
    QString label;
    QIcon   icon;
    bool    iconRequested = false;
};
WindowsFileType* windowsType ( const QString& name, bool needIcon )
{
    const QString ext = QFileInfo ( name ).suffix ().toLower ();
    if ( ext.isEmpty () || ext.size () > 16 )
        return nullptr;
    for ( const QChar c : ext )
        if ( !c.isLetterOrNumber () && c != '_' && c != '-' && c != '+' )
            return nullptr;
    static QHash<QString, WindowsFileType> types;
    auto                                   it     = types.find ( ext );
    const QString                          path   = "file." + ext;
    auto                                   lookup = [ & ] ( SHFILEINFOW& info, UINT flags )
    {
        return SHGetFileInfoW (
            reinterpret_cast<LPCWSTR> ( path.utf16 () ),
            FILE_ATTRIBUTE_NORMAL,
            &info,
            sizeof ( info ),
            SHGFI_USEFILEATTRIBUTES | flags
        );
    };
    if ( it == types.end () )
    {
        // Keep sorting predictable even for archives with thousands of unique suffixes.
        if ( types.size () >= 256 )
            return nullptr;
        if ( types.isEmpty () )
            qAddPostRoutine (
                []
                {
                    types.clear ();
                }
            );
        SHFILEINFOW     info{};
        WindowsFileType type;
        if ( lookup ( info, SHGFI_TYPENAME ) )
            type.label = QString::fromWCharArray ( info.szTypeName );
        it = types.insert ( ext, std::move ( type ) );
    }
    if ( needIcon && !it->iconRequested )
    {
        it->iconRequested = true;
        for ( UINT size : { UINT ( SHGFI_SMALLICON ), UINT ( SHGFI_LARGEICON ) } )
        {
            SHFILEINFOW info{};
            if ( lookup ( info, SHGFI_ICON | size ) && info.hIcon )
            {
                const auto image = QImage::fromHICON ( info.hIcon );
                DestroyIcon ( info.hIcon );
                if ( !image.isNull () )
                    it->icon.addPixmap ( QPixmap::fromImage ( image ) );
            }
        }
    }
    return &it.value ();
}
#endif

Colors scheme;

QColor tinted ( const QColor& c, int alpha )
{
    QColor out = c;
    out.setAlpha ( alpha );
    return out;
}

class FluentStyle final : public QProxyStyle
{
public:
    FluentStyle ()
        : QProxyStyle ( QStyleFactory::create ( "Fusion" ) )
    {
    }
    int styleHint (
        StyleHint           hint,
        const QStyleOption* option,
        const QWidget*      widget,
        QStyleHintReturn*   data
    ) const override
    {
        if ( hint == SH_UnderlineShortcut || hint == SH_ComboBox_Popup )
            return 0;
        return QProxyStyle::styleHint ( hint, option, widget, data );
    }
    QIcon standardIcon ( StandardPixmap value, const QStyleOption* option, const QWidget* widget ) const override
    {
        switch ( value )
        {
        case SP_DialogOkButton:
        case SP_DialogApplyButton:
        case SP_DialogYesButton:
            return az::icon ( Glyph::Check, 18 );
        case SP_DialogCancelButton:
        case SP_DialogCloseButton:
        case SP_DialogNoButton:
        case SP_DialogAbortButton:
            return az::icon ( Glyph::Close, 18 );
        default:
            return QProxyStyle::standardIcon ( value, option, widget );
        }
    }
    int pixelMetric ( PixelMetric metric, const QStyleOption* option, const QWidget* widget ) const override
    {
        if ( metric == PM_FocusFrameHMargin && widget )
        {
            if ( widget->objectName () == "fileTable" )
                return 0;
            if ( widget->objectName () == "folderTree" )
                return 2;
        }
        return QProxyStyle::pixelMetric ( metric, option, widget );
    }
    void drawPrimitive (
        PrimitiveElement    element,
        const QStyleOption* opt,
        QPainter*           p,
        const QWidget*      widget = nullptr
    ) const override
    {
        const bool enabled = opt->state & State_Enabled;
        const bool on      = opt->state & State_On;
        const bool hover   = opt->state & State_MouseOver;
        QColor     accent  = scheme.accent;
        if ( hover )
            accent = accent.lighter ( 110 );
        QColor edge = scheme.dark ? QColor ( "#6B7280" ) : QColor ( "#8B95A7" );
        if ( hover && !on )
            edge = scheme.dark ? QColor ( "#94A3B8" ) : QColor ( "#4B5563" );
        if ( !enabled )
        {
            edge   = scheme.line;
            accent = scheme.line;
        }
        if ( element == PE_IndicatorCheckBox || element == PE_IndicatorRadioButton )
        {
            p->save ();
            p->setRenderHint ( QPainter::Antialiasing );
            QRectF box = QRectF ( opt->rect ).adjusted ( 0.75, 0.75, -0.75, -0.75 );
            p->setPen ( QPen ( on ? accent : edge, 1.2 ) );
            p->setBrush ( on ? accent : hover ? scheme.hover : scheme.field );
            const auto mark = accent.lightness () > 155 ? QColor ( "#0F172A" ) : QColor ( "#FFFFFF" );
            if ( element == PE_IndicatorCheckBox )
            {
                p->drawRoundedRect ( box, 4.0, 4.0 );
                if ( on )
                {
                    p->setPen ( QPen ( mark, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
                    p->setBrush ( Qt::NoBrush );
                    p->translate ( box.topLeft () );
                    p->scale ( box.width () / 14., box.height () / 14. );
                    p->drawPolyline ( QPolygonF{ { 3.1, 7.2 }, { 5.9, 10.0 }, { 11.1, 4.3 } } );
                }
            }
            else
            {
                p->drawEllipse ( box );
                if ( on )
                {
                    p->setPen ( Qt::NoPen );
                    p->setBrush ( mark );
                    p->drawEllipse ( box.center (), 3.0, 3.0 );
                }
            }
            p->restore ();
            return;
        }
        if ( element == PE_IndicatorBranch )
        {
            if ( !( opt->state & State_Children ) )
                return;
            p->save ();
            p->setRenderHint ( QPainter::Antialiasing );
            const QColor ink =
                ( opt->state & State_Selected ) ? scheme.text : ( enabled ? scheme.subdued : scheme.line );
            p->setPen ( QPen ( ink, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
            p->setBrush ( Qt::NoBrush );
            p->translate ( QRectF ( opt->rect ).center () );
            if ( !( opt->state & State_Open ) )
                p->rotate ( -90 );
            const qreal s = std::clamp ( opt->rect.width () / 12.0, 0.75, 1.1 );
            p->scale ( s, s );
            p->drawPolyline ( QPolygonF{ { -3.5, -1.7 }, { 0, 1.9 }, { 3.5, -1.7 } } );
            p->restore ();
            return;
        }
        if ( element == PE_IndicatorArrowDown || element == PE_IndicatorArrowUp || element == PE_IndicatorArrowRight
             || element == PE_IndicatorArrowLeft )
        {
            p->save ();
            p->setRenderHint ( QPainter::Antialiasing );
            p->setPen (
                QPen ( enabled ? scheme.subdued : scheme.line, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin )
            );
            p->setBrush ( Qt::NoBrush );
            p->translate ( QRectF ( opt->rect ).center () );
            if ( element == PE_IndicatorArrowUp )
                p->rotate ( 180 );
            if ( element == PE_IndicatorArrowLeft )
                p->rotate ( 90 );
            if ( element == PE_IndicatorArrowRight )
                p->rotate ( -90 );
            const auto size = std::min ( 1., opt->rect.width () / 10. );
            p->scale ( size, size );
            p->drawPolyline ( QPolygonF{ { -3.4, -1.6 }, { 0, 1.9 }, { 3.4, -1.6 } } );
            p->restore ();
            return;
        }
        QProxyStyle::drawPrimitive ( element, opt, p, widget );
    }
};

void frameTheme ( QWidget* w )
{
#ifdef Q_OS_WIN
    if ( !w->isWindow () || !w->windowHandle () || QGuiApplication::platformName () != "windows" )
        return;
    const BOOL dark = scheme.dark;
    DwmSetWindowAttribute ( reinterpret_cast<HWND> ( w->winId () ), 20, &dark, sizeof ( dark ) );
    const DWORD corner = qobject_cast<QMenu*> ( w ) ? 3 : 2;
    DwmSetWindowAttribute ( reinterpret_cast<HWND> ( w->winId () ), 33, &corner, sizeof ( corner ) );
#else
    Q_UNUSED ( w )
#endif
}

class StyleFilter final : public QObject
{
public:
    using QObject::QObject;
    bool eventFilter ( QObject* obj, QEvent* event ) override
    {
        if ( event->type () == QEvent::Polish && obj->isWidgetType () )
        {
            auto* w = static_cast<QWidget*> ( obj );
            if ( qobject_cast<QMenu*> ( w ) || w->inherits ( "QComboBoxPrivateContainer" ) )
                w->setAttribute ( Qt::WA_TranslucentBackground );
        }
        if ( event->type () == QEvent::Show && obj->isWidgetType () )
            frameTheme ( static_cast<QWidget*> ( obj ) );
        return false;
    }
};

// Crisp dual-tone layered Win11 Fluent icon renderer on a 32x32 logical grid.
// Fine 1.4-1.6px outlines + subtle translucent tinted fills for immediate visual clarity.
void drawGlyph ( QPainter& p, Glyph g, const QColor& forcedColor, bool dualTone )
{
    p.setRenderHint ( QPainter::Antialiasing, true );
    p.setRenderHint ( QPainter::SmoothPixmapTransform, true );

    const bool   dark    = scheme.dark;
    const QColor baseInk = forcedColor.isValid () ? forcedColor : scheme.text;
    const QColor blue    = dualTone ? QColor ( dark ? "#60A5FA" : "#2563EB" ) : baseInk;
    const QColor cyan    = dualTone ? QColor ( dark ? "#38BDF8" : "#0284C7" ) : baseInk;
    const QColor amber   = dualTone ? QColor ( dark ? "#FBBF24" : "#D97706" ) : baseInk;
    const QColor emerald = dualTone ? QColor ( dark ? "#34D399" : "#059669" ) : baseInk;
    const QColor crimson = dualTone ? QColor ( dark ? "#F87171" : "#DC2626" ) : baseInk;
    const QColor violet  = dualTone ? QColor ( dark ? "#A78BFA" : "#7C3AED" ) : baseInk;
    const QColor rose    = dualTone ? QColor ( dark ? "#FB7185" : "#E11D48" ) : baseInk;
    const QColor teal    = dualTone ? QColor ( dark ? "#2DD4BF" : "#0D9488" ) : baseInk;
    const QColor slate   = dualTone ? QColor ( dark ? "#CBD5E1" : "#475569" ) : baseInk;
    const QColor softInk = dualTone ? ( dark ? QColor ( "#E2E8F0" ) : QColor ( "#334155" ) ) : baseInk;

    const auto fillAlpha = dark ? 58 : 42;
    const auto rounded   = [ & ] ( qreal x, qreal y, qreal w, qreal h, qreal r )
    {
        p.drawRoundedRect ( QRectF ( x, y, w, h ), r, r );
    };
    const auto line = [ & ] ( qreal x, qreal y, qreal x2, qreal y2 )
    {
        p.drawLine ( QPointF ( x, y ), QPointF ( x2, y2 ) );
    };
    const auto stroke = [ & ] ( const QColor& c, qreal width = 1.65 )
    {
        p.setPen ( QPen ( c, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
    };

    switch ( g )
    {
    case Glyph::Folder:
    case Glyph::ArchiveLocation:
    {
        // One uninterrupted silhouette, including at tree and menu sizes.
        QPainterPath back;
        back.moveTo ( 2, 8 );
        back.quadTo ( 2, 5, 5, 5 );
        back.lineTo ( 11, 5 );
        back.cubicTo ( 13.5, 5, 14, 8, 16.5, 8 );
        back.lineTo ( 27, 8 );
        back.quadTo ( 30, 8, 30, 11 );
        back.lineTo ( 30, 23 );
        back.quadTo ( 30, 26.5, 26.5, 26.5 );
        back.lineTo ( 5.5, 26.5 );
        back.quadTo ( 2, 26.5, 2, 23 );
        back.closeSubpath ();

        p.setPen ( Qt::NoPen );
        p.setBrush ( dualTone ? QColor ( dark ? "#E99730" : "#C77A18" ) : tinted ( baseInk, 145 ) );
        p.drawPath ( back );

        p.setBrush ( dualTone ? QColor ( "#FFF4D6" ) : scheme.field );
        rounded ( 4, 10, 24, 10, 1.5 );

        QPainterPath face;
        face.moveTo ( 2, 14.5 );
        face.quadTo ( 2, 12.5, 4, 12.5 );
        face.lineTo ( 28, 12.5 );
        face.quadTo ( 30, 12.5, 30, 14.5 );
        face.lineTo ( 30, 23.5 );
        face.quadTo ( 30, 27, 26.5, 27 );
        face.lineTo ( 5.5, 27 );
        face.quadTo ( 2, 27, 2, 23.5 );
        face.closeSubpath ();
        QLinearGradient frontGrad ( 6, 12.5, 12, 28 );
        frontGrad.setColorAt ( 0, dualTone ? QColor ( dark ? "#FFDE8B" : "#FFDA77" ) : baseInk );
        frontGrad.setColorAt ( 1, dualTone ? QColor ( dark ? "#F7B54B" : "#F4AE36" ) : tinted ( baseInk, 185 ) );
        p.setBrush ( frontGrad );
        if ( dualTone && !dark )
            p.setPen ( QPen ( QColor ( 154, 87, 10, 155 ), 0.65 ) );
        p.drawPath ( face );

        if ( g == Glyph::ArchiveLocation )
        {
            p.setBrush ( dualTone ? QColor ( "#2563EB" ) : baseInk );
            p.setPen ( QPen ( dualTone ? QColor ( "#FFFFFF" ) : baseInk, 1.2 ) );
            rounded ( 16.5, 15.0, 13.5, 14.2, 3.0 );
            p.setPen ( Qt::NoPen );
            p.setBrush ( Qt::white );
            for ( int i = 0; i < 3; ++i )
                rounded ( i % 2 ? 20.6 : 23.2, 16.5 + i * 2.1, 2.7, 1.9, 0.45 );
            rounded ( 21.0, 23.4, 4.8, 4.2, 1.4 );
        }
        break;
    }

    case Glyph::Open:
    {
        // Dual-tone open archive folder + crisp sapphire outward arrow
        QPainterPath back;
        back.moveTo ( 3.0, 8.5 );
        back.quadTo ( 3.0, 6.0, 5.5, 6.0 );
        back.lineTo ( 11.4, 6.0 );
        back.lineTo ( 14.6, 9.2 );
        back.lineTo ( 26.2, 9.2 );
        back.quadTo ( 28.8, 9.2, 28.8, 11.8 );
        back.lineTo ( 28.8, 22.8 );
        back.quadTo ( 28.8, 25.6, 26.0, 25.6 );
        back.lineTo ( 5.8, 25.6 );
        back.quadTo ( 3.0, 25.6, 3.0, 22.8 );
        back.closeSubpath ();

        p.setBrush ( tinted ( amber, dualTone ? 72 : 45 ) );
        stroke ( amber, 1.5 );
        p.drawPath ( back );

        // Open tilted front flap
        QPainterPath flap;
        flap.moveTo ( 3.4, 24.4 );
        flap.lineTo ( 6.8, 14.5 );
        flap.quadTo ( 7.4, 12.8, 9.2, 12.8 );
        flap.lineTo ( 27.6, 12.8 );
        flap.quadTo ( 29.2, 12.8, 28.6, 14.5 );
        flap.lineTo ( 25.8, 24.4 );
        flap.quadTo ( 25.3, 26.0, 23.5, 26.0 );
        flap.lineTo ( 5.2, 26.0 );
        flap.quadTo ( 3.2, 26.0, 3.4, 24.4 );
        flap.closeSubpath ();
        p.setBrush ( tinted ( amber, dualTone ? 115 : 65 ) );
        stroke ( amber, 1.5 );
        p.drawPath ( flap );

        // Up-right sapphire open arrow badge
        p.setBrush ( dualTone ? QColor ( dark ? "#1E293B" : "#FFFFFF" ) : Qt::transparent );
        p.setPen ( Qt::NoPen );
        p.drawEllipse ( QPointF ( 22.5, 19.5 ), 6.8, 6.8 );
        p.setBrush ( tinted ( blue, 48 ) );
        stroke ( blue, 1.65 );
        p.drawEllipse ( QPointF ( 22.5, 19.5 ), 6.0, 6.0 );
        line ( 19.8, 21.8, 24.8, 17.2 );
        p.drawPolyline ( QPolygonF{ { 21.2, 17.0 }, { 25.0, 17.0 }, { 25.0, 20.8 } } );
        break;
    }

    case Glyph::New:
    {
        // Archive box + emerald plus badge
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.55 );
        rounded ( 3.5, 5.0, 22.0, 21.5, 4.0 );

        // Zipper teeth inside
        p.setPen ( Qt::NoPen );
        p.setBrush ( tinted ( cyan, 185 ) );
        for ( int i = 0; i < 4; ++i )
            rounded ( ( i % 2 ) ? 11.4 : 14.3, 6.4 + i * 3.0, 3.0, 2.2, 0.5 );
        p.setBrush ( tinted ( blue, 42 ) );
        stroke ( blue, 1.4 );
        rounded ( 11.6, 18.6, 5.8, 5.0, 1.5 );

        // Crisp emerald + badge
        p.setBrush ( dualTone ? ( dark ? QColor ( "#0F172A" ) : QColor ( "#FFFFFF" ) ) : Qt::transparent );
        p.setPen ( Qt::NoPen );
        p.drawEllipse ( QPointF ( 24.0, 23.0 ), 6.8, 6.8 );
        p.setBrush ( tinted ( emerald, 64 ) );
        stroke ( emerald, 1.65 );
        p.drawEllipse ( QPointF ( 24.0, 23.0 ), 5.8, 5.8 );
        stroke ( emerald, 1.8 );
        line ( 24.0, 20.3, 24.0, 25.7 );
        line ( 21.3, 23.0, 26.7, 23.0 );
        break;
    }

    case Glyph::Extract:
    {
        // Open archive tray + bold sapphire/cyan downward extraction arrow
        p.setBrush ( tinted ( cyan, fillAlpha ) );
        stroke ( cyan, 1.55 );
        QPainterPath tray;
        tray.moveTo ( 4.5, 16.5 );
        tray.lineTo ( 4.5, 24.0 );
        tray.quadTo ( 4.5, 27.0, 7.5, 27.0 );
        tray.lineTo ( 24.5, 27.0 );
        tray.quadTo ( 27.5, 27.0, 27.5, 24.0 );
        tray.lineTo ( 27.5, 16.5 );
        tray.lineTo ( 22.8, 16.5 );
        tray.lineTo ( 20.2, 20.5 );
        tray.lineTo ( 11.8, 20.5 );
        tray.lineTo ( 9.2, 16.5 );
        tray.closeSubpath ();
        p.drawPath ( tray );

        // Back rim accent
        p.setBrush ( tinted ( blue, 38 ) );
        stroke ( blue, 1.35 );
        p.drawPolyline ( QPolygonF{ { 4.8, 16.5 }, { 8.0, 9.0 }, { 12.2, 9.0 } } );
        p.drawPolyline ( QPolygonF{ { 27.2, 16.5 }, { 24.0, 9.0 }, { 19.8, 9.0 } } );

        // Crisp downward arrow
        stroke ( blue, 2.0 );
        line ( 16.0, 3.8, 16.0, 17.5 );
        p.drawPolyline ( QPolygonF{ { 11.2, 13.0 }, { 16.0, 17.8 }, { 20.8, 13.0 } } );
        break;
    }

    case Glyph::Zip:
    {
        // Dual-tone crisp archive package icon
        p.setBrush ( tinted ( blue, dualTone ? 70 : 48 ) );
        stroke ( blue, 1.55 );
        rounded ( 4.5, 3.5, 23.0, 25.0, 4.2 );

        // Subtle left-to-right sheen
        if ( dualTone )
        {
            p.setPen ( Qt::NoPen );
            p.setBrush ( tinted ( cyan, 48 ) );
            rounded ( 6.0, 5.0, 20.0, 9.0, 2.8 );
        }

        // Zipper teeth
        p.setPen ( Qt::NoPen );
        p.setBrush ( dualTone ? ( dark ? QColor ( "#E0F2FE" ) : QColor ( "#1D4ED8" ) ) : baseInk );
        for ( int i = 0; i < 4; ++i )
            rounded ( ( i % 2 ) ? 12.7 : 16.0, 5.2 + i * 3.1, 3.3, 2.2, 0.55 );

        // Slider pull-tab
        p.setBrush ( dualTone ? ( dark ? QColor ( "#DBEAFE" ) : QColor ( "#2563EB" ) ) : baseInk );
        stroke ( dualTone ? QColor ( dark ? "#60A5FA" : "#1E40AF" ) : baseInk, 1.0 );
        rounded ( 12.6, 18.4, 6.8, 6.4, 2.0 );
        p.setPen ( Qt::NoPen );
        p.setBrush ( dualTone ? ( dark ? QColor ( "#1E3A8A" ) : QColor ( "#FFFFFF" ) ) : scheme.field );
        rounded ( 14.5, 21.0, 3.0, 2.0, 0.7 );
        break;
    }

    case Glyph::Add:
    {
        // Document + emerald/sapphire plus circle
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.55 );
        rounded ( 4.5, 4.5, 23.0, 23.0, 6.0 );
        stroke ( blue, 2.0 );
        line ( 16.0, 10.2, 16.0, 21.8 );
        line ( 10.2, 16.0, 21.8, 16.0 );
        break;
    }

    case Glyph::Delete:
    {
        // Refined crimson trash can
        p.setBrush ( tinted ( crimson, fillAlpha ) );
        stroke ( crimson, 1.55 );
        QPainterPath bin;
        bin.moveTo ( 7.8, 9.2 );
        bin.lineTo ( 24.2, 9.2 );
        bin.lineTo ( 22.8, 25.0 );
        bin.quadTo ( 22.6, 27.2, 20.4, 27.2 );
        bin.lineTo ( 11.6, 27.2 );
        bin.quadTo ( 9.4, 27.2, 9.2, 25.0 );
        bin.closeSubpath ();
        p.drawPath ( bin );

        line ( 5.0, 9.0, 27.0, 9.0 );
        p.setBrush ( Qt::NoBrush );
        rounded ( 12.0, 4.6, 8.0, 4.4, 1.8 );
        stroke ( crimson, 1.45 );
        line ( 13.0, 13.6, 13.4, 22.8 );
        line ( 19.0, 13.6, 18.6, 22.8 );
        break;
    }

    case Glyph::Test:
    {
        // Emerald checklist/verification sheet
        p.setBrush ( tinted ( emerald, fillAlpha ) );
        stroke ( emerald, 1.55 );
        rounded ( 5.5, 3.8, 21.0, 24.4, 4.0 );
        stroke ( emerald, 1.9 );
        p.drawPolyline ( QPolygonF{ { 10.2, 15.8 }, { 14.4, 20.0 }, { 22.0, 11.4 } } );
        stroke ( emerald, 1.4 );
        line ( 10.2, 23.6, 21.8, 23.6 );
        break;
    }

    case Glyph::Scan:
    case Glyph::Shield:
    {
        // Dual-tone emerald security shield
        QPainterPath shield;
        shield.moveTo ( 16.0, 3.2 );
        shield.lineTo ( 26.8, 7.2 );
        shield.lineTo ( 26.2, 16.4 );
        shield.quadTo ( 25.3, 23.6, 16.0, 28.8 );
        shield.quadTo ( 6.7, 23.6, 5.8, 16.4 );
        shield.lineTo ( 5.2, 7.2 );
        shield.closeSubpath ();
        p.setBrush ( tinted ( emerald, g == Glyph::Shield ? 110 : fillAlpha ) );
        stroke ( emerald, 1.6 );
        p.drawPath ( shield );
        if ( g == Glyph::Scan )
        {
            stroke ( emerald, 1.9 );
            p.drawPolyline ( QPolygonF{ { 11.0, 15.8 }, { 14.8, 19.6 }, { 21.5, 11.8 } } );
        }
        break;
    }

    case Glyph::Codepage:
    {
        // Refined sapphire globe + crisp meridian arcs
        p.setBrush ( tinted ( cyan, fillAlpha ) );
        stroke ( cyan, 1.55 );
        p.drawEllipse ( QPointF ( 16.0, 16.0 ), 11.5, 11.5 );
        p.setBrush ( Qt::NoBrush );
        p.drawEllipse ( QPointF ( 16.0, 16.0 ), 5.3, 11.5 );
        line ( 5.2, 12.2, 26.8, 12.2 );
        line ( 5.2, 19.8, 26.8, 19.8 );
        // Small language pill badge
        p.setBrush ( dualTone ? QColor ( dark ? "#0F172A" : "#FFFFFF" ) : Qt::transparent );
        p.setPen ( Qt::NoPen );
        rounded ( 16.0, 17.5, 13.5, 11.0, 3.0 );
        p.setBrush ( tinted ( blue, 65 ) );
        stroke ( blue, 1.3 );
        rounded ( 17.0, 18.4, 11.5, 9.2, 2.5 );
        QFont f ( "Segoe UI", 8, QFont::Bold );
        f.setPixelSize ( 8 );
        p.setFont ( f );
        p.setPen ( blue );
        p.drawText ( QRectF ( 17.0, 18.2, 11.5, 9.2 ), Qt::AlignCenter, "文" );
        break;
    }

    case Glyph::View:
    {
        // Clean dual-tone details table icon
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( softInk, 1.45 );
        rounded ( 3.8, 5.2, 24.4, 21.6, 3.8 );
        p.setPen ( Qt::NoPen );
        p.setBrush ( tinted ( blue, 95 ) );
        rounded ( 4.6, 6.0, 22.8, 5.4, 2.4 );
        stroke ( softInk, 1.45 );
        line ( 4.5, 12.0, 27.5, 12.0 );
        stroke ( blue, 1.6 );
        line ( 8.5, 17.0, 23.5, 17.0 );
        stroke ( softInk, 1.4 );
        line ( 8.5, 22.0, 20.0, 22.0 );
        break;
    }

    case Glyph::Gallery:
    {
        // Layered 2x2 thumbnail grid
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.5 );
        rounded ( 4.5, 4.5, 10.2, 10.2, 2.6 );
        p.setBrush ( tinted ( cyan, fillAlpha ) );
        stroke ( cyan, 1.5 );
        rounded ( 17.3, 4.5, 10.2, 10.2, 2.6 );
        p.setBrush ( tinted ( teal, fillAlpha ) );
        stroke ( teal, 1.5 );
        rounded ( 4.5, 17.3, 10.2, 10.2, 2.6 );
        p.setBrush ( tinted ( violet, fillAlpha ) );
        stroke ( violet, 1.5 );
        rounded ( 17.3, 17.3, 10.2, 10.2, 2.6 );
        break;
    }

    case Glyph::Picture:
    case Glyph::Photos:
    {
        p.setBrush ( tinted ( teal, dualTone ? 75 : 48 ) );
        stroke ( teal, 1.5 );
        rounded ( 3.8, 5.2, 24.4, 21.6, 4.0 );
        p.setPen ( Qt::NoPen );
        p.setBrush ( dualTone ? QColor ( "#FBBF24" ) : baseInk );
        p.drawEllipse ( QPointF ( 21.6, 11.4 ), 2.6, 2.6 );
        p.setBrush ( tinted ( teal, 150 ) );
        QPainterPath mtn;
        mtn.moveTo ( 5.5, 24.8 );
        mtn.lineTo ( 12.2, 14.8 );
        mtn.lineTo ( 17.5, 20.8 );
        mtn.lineTo ( 21.2, 16.8 );
        mtn.lineTo ( 26.5, 24.8 );
        mtn.closeSubpath ();
        p.drawPath ( mtn );
        break;
    }

    case Glyph::Video:
    {
        p.setBrush ( tinted ( violet, dualTone ? 70 : 48 ) );
        stroke ( violet, 1.5 );
        rounded ( 4.0, 5.5, 24.0, 21.0, 4.2 );
        p.setBrush ( violet );
        p.setPen ( Qt::NoPen );
        p.drawPolygon ( QPolygonF{ { 13.0, 11.2 }, { 21.8, 16.0 }, { 13.0, 20.8 } } );
        break;
    }

    case Glyph::Music:
    {
        p.setBrush ( tinted ( rose, dualTone ? 66 : 48 ) );
        stroke ( rose, 1.5 );
        rounded ( 4.5, 4.5, 23.0, 23.0, 5.0 );
        stroke ( rose, 1.75 );
        line ( 14.5, 20.5, 14.5, 10.6 );
        line ( 21.5, 18.8, 21.5, 9.2 );
        line ( 14.5, 10.6, 21.5, 9.2 );
        p.setBrush ( rose );
        p.setPen ( Qt::NoPen );
        p.drawEllipse ( QPointF ( 12.3, 21.0 ), 2.7, 2.1 );
        p.drawEllipse ( QPointF ( 19.3, 19.3 ), 2.7, 2.1 );
        break;
    }

    case Glyph::Text:
    case Glyph::File:
    {
        QPainterPath page;
        page.moveTo ( 8.0, 3.5 );
        page.lineTo ( 19.2, 3.5 );
        page.lineTo ( 25.5, 9.8 );
        page.lineTo ( 25.5, 26.5 );
        page.quadTo ( 25.5, 28.5, 23.5, 28.5 );
        page.lineTo ( 8.5, 28.5 );
        page.quadTo ( 6.5, 28.5, 6.5, 26.5 );
        page.lineTo ( 6.5, 5.5 );
        page.quadTo ( 6.5, 3.5, 8.5, 3.5 );
        const QColor c = g == Glyph::Text ? blue : slate;
        p.setBrush ( tinted ( c, dualTone ? 54 : 38 ) );
        stroke ( c, 1.45 );
        p.drawPath ( page );
        p.setBrush ( tinted ( c, 85 ) );
        p.drawPolygon ( QPolygonF{ { 19.0, 3.7 }, { 25.3, 10.0 }, { 19.0, 10.0 } } );
        if ( g == Glyph::Text )
        {
            stroke ( c, 1.5 );
            line ( 10.5, 14.8, 21.5, 14.8 );
            line ( 10.5, 19.0, 21.5, 19.0 );
            line ( 10.5, 23.2, 17.2, 23.2 );
        }
        break;
    }

    case Glyph::Documents:
    {
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.5 );
        rounded ( 5.5, 9.0, 16.5, 19.0, 2.8 );
        p.setBrush ( tinted ( cyan, 32 ) );
        p.drawPolyline (
            QPolygonF{ { 10.5, 9.0 }, { 10.5, 4.0 }, { 20.5, 4.0 }, { 26.0, 9.5 }, { 26.0, 23.0 }, { 22.0, 23.0 } }
        );
        line ( 9.5, 15.2, 18.0, 15.2 );
        line ( 9.5, 19.8, 15.5, 19.8 );
        break;
    }

    case Glyph::Panel:
    {
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.5 );
        rounded ( 3.5, 5.0, 25.0, 22.0, 3.8 );
        p.setBrush ( tinted ( cyan, 65 ) );
        rounded ( 3.5, 5.0, 25.0, 6.2, 2.6 );
        line ( 11.8, 11.2, 11.8, 27.0 );
        break;
    }

    case Glyph::Desktop:
    case Glyph::Computer:
    {
        const bool desktop = g == Glyph::Desktop;
        p.setBrush ( tinted ( cyan, fillAlpha ) );
        stroke ( blue, 1.55 );
        rounded ( 3.2, desktop ? 5.0 : 5.0, 25.6, desktop ? 21.8 : 17.8, 3.2 );
        if ( !desktop )
        {
            line ( 16.0, 22.8, 16.0, 26.8 );
            line ( 10.0, 26.8, 22.0, 26.8 );
        }
        else
        {
            p.setPen ( Qt::NoPen );
            p.setBrush ( tinted ( blue, 90 ) );
            rounded ( 4.2, 22.8, 23.6, 3.0, 1.2 );
            p.setBrush ( dualTone ? QColor ( "#FFFFFF" ) : baseInk );
            for ( int i = 0; i < 3; ++i )
                rounded ( 6.5, 8.0 + i * 4.5, 2.6, 2.6, 0.7 );
        }
        break;
    }

    case Glyph::Close:
    case Glyph::Stop:
        stroke ( forcedColor.isValid () ? baseInk : crimson, 2.1 );
        line ( 8.5, 8.5, 23.5, 23.5 );
        line ( 8.5, 23.5, 23.5, 8.5 );
        break;

    case Glyph::Up:
        stroke ( baseInk, 1.9 );
        line ( 16.0, 6.2, 16.0, 26.0 );
        p.drawPolyline ( QPolygonF{ { 8.0, 14.0 }, { 16.0, 6.0 }, { 24.0, 14.0 } } );
        break;

    case Glyph::Back:
        stroke ( baseInk, 1.9 );
        line ( 6.4, 16.0, 25.8, 16.0 );
        p.drawPolyline ( QPolygonF{ { 14.0, 8.2 }, { 6.2, 16.0 }, { 14.0, 23.8 } } );
        break;

    case Glyph::Next:
        stroke ( baseInk, 1.9 );
        line ( 6.2, 16.0, 25.6, 16.0 );
        p.drawPolyline ( QPolygonF{ { 18.0, 8.2 }, { 25.8, 16.0 }, { 18.0, 23.8 } } );
        break;

    case Glyph::Down:
        stroke ( baseInk, 2.1 );
        p.drawPolyline ( QPolygonF{ { 8.5, 12.2 }, { 16.0, 19.8 }, { 23.5, 12.2 } } );
        break;

    case Glyph::Arrow:
        stroke ( baseInk, 1.9 );
        p.drawPolyline ( QPolygonF{ { 12.2, 8.0 }, { 20.2, 16.0 }, { 12.2, 24.0 } } );
        break;

    case Glyph::Info:
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.6 );
        p.drawEllipse ( QPointF ( 16.0, 16.0 ), 12.0, 12.0 );
        stroke ( blue, 1.9 );
        line ( 16.0, 14.5, 16.0, 22.0 );
        p.setBrush ( blue );
        p.setPen ( Qt::NoPen );
        p.drawEllipse ( QPointF ( 16.0, 10.2 ), 1.35, 1.35 );
        break;

    case Glyph::Lock:
        p.setBrush ( tinted ( amber, fillAlpha ) );
        stroke ( amber, 1.6 );
        rounded ( 6.5, 14.0, 19.0, 14.0, 3.4 );
        p.setBrush ( Qt::NoBrush );
        p.drawArc ( QRectF ( 10.2, 4.5, 11.6, 17.5 ), 0, 180 * 16 );
        stroke ( amber, 1.9 );
        line ( 16.0, 19.4, 16.0, 22.8 );
        break;

    case Glyph::Find:
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( forcedColor.isValid () ? baseInk : blue, 1.75 );
        p.drawEllipse ( QPointF ( 13.5, 13.5 ), 8.2, 8.2 );
        line ( 19.6, 19.6, 27.2, 27.2 );
        break;

    case Glyph::Globe:
        p.setBrush ( tinted ( cyan, fillAlpha ) );
        stroke ( cyan, 1.55 );
        p.drawEllipse ( QPointF ( 16.0, 16.0 ), 12.0, 12.0 );
        p.setBrush ( Qt::NoBrush );
        p.drawEllipse ( QPointF ( 16.0, 16.0 ), 5.4, 12.0 );
        line ( 4.6, 12.0, 27.4, 12.0 );
        line ( 4.6, 20.0, 27.4, 20.0 );
        break;

    case Glyph::Sliders:
        stroke ( blue, 1.6 );
        for ( int i = 0; i < 3; ++i )
        {
            const qreal x = ( i == 1 ) ? 21.0 : 11.0;
            const qreal y = 7.5 + i * 8.5;
            p.setPen ( QPen ( softInk, 1.55, Qt::SolidLine, Qt::RoundCap ) );
            line ( 4.0, y, x - 3.2, y );
            line ( x + 3.2, y, 28.0, y );
            p.setBrush ( tinted ( blue, 95 ) );
            stroke ( blue, 1.6 );
            p.drawEllipse ( QPointF ( x, y ), 2.9, 2.9 );
        }
        break;

    case Glyph::Copy:
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( baseInk, 1.5 );
        rounded ( 10.5, 10.5, 16.5, 16.5, 3.0 );
        p.setBrush ( scheme.dark ? QColor ( "#1B1E24" ) : QColor ( "#FFFFFF" ) );
        rounded ( 5.0, 5.0, 16.5, 16.5, 3.0 );
        break;

    case Glyph::Save:
        p.setBrush ( tinted ( blue, fillAlpha ) );
        stroke ( blue, 1.55 );
        rounded ( 4.5, 4.5, 23.0, 23.0, 3.8 );
        p.setBrush ( tinted ( cyan, 80 ) );
        rounded ( 10.0, 4.5, 12.0, 8.2, 1.6 );
        p.setBrush ( tinted ( blue, 40 ) );
        rounded ( 9.2, 17.5, 13.6, 10.0, 1.8 );
        break;

    case Glyph::Check:
        stroke ( forcedColor.isValid () ? baseInk : emerald, 2.3 );
        p.drawPolyline ( QPolygonF{ { 5.8, 16.2 }, { 12.8, 23.2 }, { 26.2, 9.2 } } );
        break;

    case Glyph::Pause:
        stroke ( forcedColor.isValid () ? baseInk : amber, 3.2 );
        line ( 11.2, 7.5, 11.2, 24.5 );
        line ( 20.8, 7.5, 20.8, 24.5 );
        break;

    case Glyph::Star:
    {
        // Home icon (keeps Glyph::Star slot for toolbar Home button)
        QPainterPath house;
        house.moveTo ( 16.0, 4.8 );
        house.lineTo ( 27.2, 14.2 );
        house.lineTo ( 25.0, 14.2 );
        house.lineTo ( 25.0, 25.2 );
        house.quadTo ( 25.0, 27.0, 23.2, 27.0 );
        house.lineTo ( 8.8, 27.0 );
        house.quadTo ( 7.0, 27.0, 7.0, 25.2 );
        house.lineTo ( 7.0, 14.2 );
        house.lineTo ( 4.8, 14.2 );
        house.closeSubpath ();
        p.setBrush ( tinted ( amber, fillAlpha ) );
        stroke ( amber, 1.55 );
        p.drawPath ( house );
        p.setBrush ( tinted ( amber, 90 ) );
        rounded ( 13.0, 18.0, 6.0, 9.0, 1.4 );
        break;
    }

    case Glyph::Maximize:
        stroke ( baseInk, 1.7 );
        rounded ( 5.5, 5.5, 21.0, 21.0, 2.5 );
        break;

    case Glyph::Rotate:
        stroke ( baseInk, 1.75 );
        p.setBrush ( Qt::NoBrush );
        p.drawArc ( QRectF ( 5.5, 5.5, 21.0, 21.0 ), 80 * 16, 280 * 16 );
        p.drawPolyline ( QPolygonF{ { 16.5, 2.5 }, { 21.5, 6.5 }, { 16.5, 10.5 } } );
        break;

    case Glyph::Tool:
    {
        // Sleek gear icon
        p.save ();
        p.translate ( 16.0, 16.0 );
        QPainterPath gear;
        gear.addEllipse ( QPointF ( 0, 0 ), 9.2, 9.2 );
        p.setBrush ( tinted ( slate, fillAlpha ) );
        stroke ( slate, 1.5 );
        p.drawPath ( gear );
        for ( int i = 0; i < 8; ++i )
        {
            p.save ();
            p.rotate ( i * 45.0 );
            p.setBrush ( tinted ( slate, 110 ) );
            rounded ( -2.2, -13.0, 4.4, 4.4, 1.1 );
            p.restore ();
        }
        p.setBrush ( scheme.dark ? QColor ( "#181A1F" ) : QColor ( "#FFFFFF" ) );
        stroke ( slate, 1.5 );
        p.drawEllipse ( QPointF ( 0, 0 ), 3.8, 3.8 );
        p.restore ();
        break;
    }
    }
}

class ActionCard final : public QAbstractButton
{
    Glyph   shape;
    QString subtitle;
    QString badge;
    QColor  accentColor;
    bool    keyboardFocus = false;

public:
    ActionCard (
        QWidget*       parent,
        Glyph          g,
        const QString& title,
        const QString& sub,
        const QString& shortcut,
        const QColor&  accent
    )
        : QAbstractButton ( parent )
        , shape ( g )
        , subtitle ( sub )
        , badge ( shortcut )
        , accentColor ( accent )
    {
        setText ( title );
        setFocusPolicy ( Qt::StrongFocus );
        setCursor ( Qt::PointingHandCursor );
        setAccessibleName ( title );
        setFixedHeight ( 112 );
        setSizePolicy ( QSizePolicy::Expanding, QSizePolicy::Fixed );
        setAttribute ( Qt::WA_Hover );
    }

protected:
    bool event ( QEvent* event ) override
    {
        if ( event->type () == QEvent::ShortcutOverride || event->type () == QEvent::KeyPress )
        {
            auto*      key   = static_cast<QKeyEvent*> ( event );
            const bool enter = key->key () == Qt::Key_Return || key->key () == Qt::Key_Enter;
            if ( ( enter || key->key () == Qt::Key_Space ) && !( key->modifiers () & ~Qt::KeypadModifier ) )
            {
                if ( event->type () == QEvent::ShortcutOverride )
                {
                    event->accept ();
                    return true;
                }
                if ( enter )
                {
                    if ( !key->isAutoRepeat () )
                        click ();
                    return true;
                }
            }
        }
        return QAbstractButton::event ( event );
    }
    void focusInEvent ( QFocusEvent* e ) override
    {
        if ( e->reason () != Qt::ActiveWindowFocusReason && e->reason () != Qt::PopupFocusReason )
            keyboardFocus = e->reason () == Qt::TabFocusReason || e->reason () == Qt::BacktabFocusReason;
        QAbstractButton::focusInEvent ( e );
        update ();
    }
    void focusOutEvent ( QFocusEvent* e ) override
    {
        QAbstractButton::focusOutEvent ( e );
        update ();
    }
    void paintEvent ( QPaintEvent* ) override
    {
        QPainter p ( this );
        p.setRenderHint ( QPainter::Antialiasing, true );
        const bool   dark   = colors ().dark;
        const bool   focus  = keyboardFocus && hasFocus ();
        const bool   hover  = underMouse () || focus;
        const bool   active = isDown ();
        const QRectF r      = QRectF ( rect () ).adjusted ( 0.8, 0.8, -0.8, -0.8 );

        // Card fill
        QColor fill = active ? colors ().pressed : hover ? colors ().hover : colors ().raised;
        if ( hover && !active )
        {
            // Subtle accent hover wash
            fill = dark ? QColor ( "#252933" ) : QColor ( "#F8FAFF" );
        }
        p.setBrush ( fill );
        QColor border = focus ? colors ().accent
                      : hover ? tinted ( accentColor.isValid () ? accentColor : colors ().accent, dark ? 185 : 165 )
                              : colors ().line;
        p.setPen ( QPen ( border, focus ? 1.5 : hover ? 1.25 : 1.0 ) );
        p.drawRoundedRect ( r, 9.0, 9.0 );

        // Subtle top glow line on hover
        if ( hover && !active )
        {
            QLinearGradient glow ( r.left () + 16, r.top (), r.right () - 16, r.top () );
            const QColor    g = accentColor.isValid () ? accentColor : colors ().accent;
            glow.setColorAt ( 0.0, QColor ( g.red (), g.green (), g.blue (), 0 ) );
            glow.setColorAt ( 0.5, QColor ( g.red (), g.green (), g.blue (), dark ? 110 : 80 ) );
            glow.setColorAt ( 1.0, QColor ( g.red (), g.green (), g.blue (), 0 ) );
            p.setPen ( QPen ( QBrush ( glow ), 1.6 ) );
            p.drawLine ( QPointF ( r.left () + 16, r.top () + 1.2 ), QPointF ( r.right () - 16, r.top () + 1.2 ) );
        }

        if ( active )
            p.translate ( 0, 1 );

        // Icon halo pill
        const QRectF iconBox ( 18, 18, 42, 42 );
        p.setPen ( Qt::NoPen );
        const QColor halo = accentColor.isValid () ? accentColor : colors ().accent;
        p.setBrush ( tinted ( halo, dark ? ( hover ? 46 : 30 ) : ( hover ? 34 : 22 ) ) );
        p.drawRoundedRect ( iconBox, 10.0, 10.0 );
        az::icon ( shape, 28 ).paint ( &p, iconBox.adjusted ( 7, 7, -7, -7 ).toRect () );

        // Shortcut pill at top-right
        if ( !badge.isEmpty () )
        {
            QFont bf = p.font ();
            bf.setPointSizeF ( 7.8 );
            bf.setWeight ( QFont::Medium );
            p.setFont ( bf );
            const QFontMetrics fm ( bf );
            const int          bw = fm.horizontalAdvance ( badge ) + 12;
            const QRectF       br ( width () - bw - 14, 16, bw, 20 );
            p.setBrush ( dark ? QColor ( "#181A1F" ) : QColor ( "#F1F5F9" ) );
            p.setPen ( QPen ( colors ().line, 0.9 ) );
            p.drawRoundedRect ( br, 5.0, 5.0 );
            p.setPen ( colors ().subdued );
            p.drawText ( br, Qt::AlignCenter, badge );
        }

        // Title
        QFont tf = p.font ();
        tf.setPointSizeF ( 10.5 );
        tf.setWeight ( QFont::DemiBold );
        p.setFont ( tf );
        p.setPen ( colors ().text );
        p.drawText ( QRectF ( 18, 66, width () - 32, 22 ), Qt::AlignLeft | Qt::AlignVCenter, text () );

        // Subtitle
        QFont sf = p.font ();
        sf.setPointSizeF ( 8.5 );
        sf.setWeight ( QFont::Normal );
        p.setFont ( sf );
        p.setPen ( colors ().subdued );
        p.drawText ( QRectF ( 18, 86, width () - 32, 18 ), Qt::AlignLeft | Qt::AlignVCenter, subtitle );
    }
};

class RecentRowWidget final : public QWidget
{
public:
    RecentRowWidget (
        const QString&   path,
        bool             exists,
        qint64           size,
        const QDateTime& modified,
        QWidget*         parent = nullptr
    )
        : QWidget ( parent )
    {
        setAttribute ( Qt::WA_TransparentForMouseEvents );
        auto* row = new QHBoxLayout ( this );
        row->setContentsMargins ( 10, 6, 12, 6 );
        row->setSpacing ( 10 );

        auto* ico = new QLabel;
        ico->setFixedSize ( 22, 22 );
        ico->setPixmap ( entryIcon ( path, false, 20 ).pixmap ( QSize ( 20, 20 ), devicePixelRatioF () ) );
        row->addWidget ( ico );

        auto* textCol = new QVBoxLayout;
        textCol->setContentsMargins ( 0, 0, 0, 0 );
        textCol->setSpacing ( 1 );
        const QFileInfo fi ( path );
        auto*           nameLabel = new QLabel ( fi.fileName () );
        QFont           nf        = nameLabel->font ();
        nf.setWeight ( QFont::Medium );
        nameLabel->setFont ( nf );
        if ( !exists )
            nameLabel->setStyleSheet ( "color:" + colors ().subdued.name () + ";" );
        auto* dirLabel = new QLabel ( QDir::toNativeSeparators ( fi.absolutePath () ) );
        dirLabel->setObjectName ( "muted" );
        QFont df = dirLabel->font ();
        df.setPointSizeF ( std::max ( 7.5, df.pointSizeF () - 0.8 ) );
        dirLabel->setFont ( df );
        textCol->addWidget ( nameLabel );
        textCol->addWidget ( dirLabel );
        row->addLayout ( textCol, 1 );

        auto* sizeLabel = new QLabel ( exists ? formatSize ( size ) : QStringLiteral ( "不存在" ) );
        sizeLabel->setObjectName ( "muted" );
        sizeLabel->setAlignment ( Qt::AlignRight | Qt::AlignVCenter );
        sizeLabel->setMinimumWidth ( 72 );
        row->addWidget ( sizeLabel );

        if ( exists && modified.isValid () )
        {
            auto* timeLabel = new QLabel ( modified.toString ( "yyyy-MM-dd HH:mm" ) );
            timeLabel->setObjectName ( "muted" );
            timeLabel->setAlignment ( Qt::AlignRight | Qt::AlignVCenter );
            timeLabel->setMinimumWidth ( 112 );
            row->addWidget ( timeLabel );
        }
        else
        {
            auto* spacer = new QLabel;
            spacer->setMinimumWidth ( 112 );
            row->addWidget ( spacer );
        }
    }
};
} // namespace

Options::Options ( const QString& file )
    : ini ( file.isEmpty () ? defaultPath () : file, QSettings::IniFormat )
{
}
QString Options::defaultPath ()
{
#ifdef Q_OS_WIN
    const QString local = QCoreApplication::applicationDirPath () + "/Data/AstraZip.ini";
    if ( QFileInfo::exists ( local ) || QSettings ( local, QSettings::IniFormat ).isWritable () )
        return local;
#endif
    return QStandardPaths::writableLocation ( QStandardPaths::AppConfigLocation ) + "/AstraZip.ini";
}

CommentControl::CommentControl ( const Options& prefs, const QString& name, const QString& text, bool readOnly )
    : name ( name )
    , readOnly ( readOnly )
{
    auto* row = new QVBoxLayout ( this );
    row->setContentsMargins ( 0, 0, 0, 0 );
    applyOptions ( prefs );
    setPlainText ( text );
}
void CommentControl::applyOptions ( const Options& prefs )
{
    const bool simple = prefs.enabled ( "disableRichEdit" );
    if ( simple ? plain != nullptr : rich != nullptr )
        return;
    const auto text = plain || rich ? toPlainText () : QString{};
    delete plain;
    delete rich;
    plain      = nullptr;
    rich       = nullptr;
    auto setup = [ this, &text ] ( auto* editor )
    {
        editor->setObjectName ( name );
        editor->setReadOnly ( readOnly );
        editor->setPlaceholderText ( hint );
        editor->setPlainText ( text );
        layout ()->addWidget ( editor );
        setFocusProxy ( editor );
    };
    if ( simple )
    {
        plain = new QPlainTextEdit;
        setup ( plain );
    }
    else
    {
        rich = new QTextEdit;
        rich->setAcceptRichText ( false );
        setup ( rich );
    }
}
void CommentControl::setPlaceholderText ( const QString& text )
{
    hint = text;
    if ( plain )
        plain->setPlaceholderText ( text );
    else
        rich->setPlaceholderText ( text );
}
void CommentControl::setPlainText ( const QString& text )
{
    if ( plain )
        plain->setPlainText ( text );
    else
        rich->setPlainText ( text );
}
QString CommentControl::toPlainText () const
{
    return plain ? plain->toPlainText () : rich->toPlainText ();
}

QString Options::temporaryRoot () const
{
    if ( !enabled ( "customTemp" ) )
        return {};
    const auto path = QDir::fromNativeSeparators ( get ( "temporaryRoot" ).toString ().trimmed () );
    return QDir::isAbsolutePath ( path ) ? QDir::cleanPath ( path ) : QString{};
}
QStringList Options::recent () const
{
    return enabled ( "history", true ) ? ini.value ( "recent" ).toStringList () : QStringList{};
}
void Options::remember ( const QString& path )
{
    if ( !enabled ( "history", true ) )
        return;
    auto list = recent ();
    list.removeAll ( path );
    list.prepend ( path );
    ini.setValue ( "recent", list.mid ( 0, 16 ) );
}
void Options::reset ()
{
    ini.clear ();
}
const Colors& colors ()
{
    return scheme;
}

void ComboBox::paintEvent ( QPaintEvent* event )
{
    QComboBox::paintEvent ( event );
    QPainter p ( this );
    p.setRenderHint ( QPainter::Antialiasing );
    p.setPen ( QPen ( isEnabled () ? scheme.subdued : scheme.line, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
    p.translate ( width () - 13.5, height () / 2. );
    p.drawPolyline ( QPolygonF{ { -3.6, -1.7 }, { 0, 1.9 }, { 3.6, -1.7 } } );
}
void SpinBox::paintEvent ( QPaintEvent* event )
{
    QSpinBox::paintEvent ( event );
    QPainter p ( this );
    p.setRenderHint ( QPainter::Antialiasing );
    p.setPen ( QPen ( isEnabled () ? scheme.subdued : scheme.line, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
    p.translate ( width () - 12., height () / 2. );
    p.drawPolyline ( QPolygonF{ { -2.8, -3.2 }, { 0, -6.2 }, { 2.8, -3.2 } } );
    p.drawPolyline ( QPolygonF{ { -2.8, 3.2 }, { 0, 6.2 }, { 2.8, 3.2 } } );
}

void installStyle ()
{
    auto* language = new QTranslator ( qApp );
    for (
        const auto& path :
        { QCoreApplication::applicationDirPath () + "/translations",
            QLibraryInfo::path ( QLibraryInfo::TranslationsPath ) }
    )
    {
        if ( language->load ( "qtbase_zh_CN", path ) )
        {
            qApp->installTranslator ( language );
            break;
        }
    }
    qApp->setStyle ( new FluentStyle );
#ifdef Q_OS_WIN
    if ( qApp->platformName () == "offscreen" )
    {
        const QString winFonts = qEnvironmentVariable ( "WINDIR", "C:\\Windows" ) + "/Fonts";
        QFontDatabase::addApplicationFont ( winFonts + "/segoeui.ttf" );
        QFontDatabase::addApplicationFont ( winFonts + "/msyh.ttc" );
        QFontDatabase::addApplicationFont ( winFonts + "/msyhbd.ttc" );
    }
    QFont uiFont ( "Microsoft YaHei UI", 9 );
    uiFont.setFamilies ( { "Segoe UI", "Microsoft YaHei UI" } );
    qApp->setFont ( uiFont );
#else
    auto font = qApp->font ();
    font.setPixelSize ( 13 );
    qApp->setFont ( font );
#endif
    qApp->installEventFilter ( new StyleFilter ( qApp ) );
}

void applyTheme ( const Options& prefs )
{
    const int mode = prefs.number ( "theme", 2 );
    bool      dark = mode == 2;
    if ( mode == 0 )
    {
#ifdef Q_OS_WIN
        dark = !QSettings (
            "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            QSettings::NativeFormat
        )
                    .value ( "AppsUseLightTheme", 0 )
                    .toBool ();
#else
        dark = qApp->style ()->standardPalette ().color ( QPalette::Window ).lightness () < 128;
#endif
    }
    if ( dark )
    {
        scheme = Colors{
            QColor ( "#181A1F" ), // bg: window base
            QColor ( "#1B1E24" ), // field: list/tree surface
            QColor ( "#20232A" ), // raised: cards/bars
            QColor ( "#EEF1F6" ), // text
            QColor ( "#9BA3B4" ), // subdued
            QColor ( "#323742" ), // line: subtle 1px border
            QColor ( "#272B34" ), // hover
            QColor ( "#3B82F6" ), // accent: crisp Win11 blue
            QColor ( "#1E3A5F" ), // selected
            true,
            QColor ( "#2F3440" ) // pressed
        };
    }
    else
    {
        scheme = Colors{
            QColor ( "#F3F5F9" ), // bg
            QColor ( "#FFFFFF" ), // field
            QColor ( "#FFFFFF" ), // raised
            QColor ( "#1B2028" ), // text
            QColor ( "#5F6A7D" ), // subdued
            QColor ( "#DCE2EC" ), // line
            QColor ( "#EAEFF6" ), // hover
            QColor ( "#2563EB" ), // accent
            QColor ( "#DCEBFF" ), // selected
            false,
            QColor ( "#DFE6F1" ) // pressed
        };
    }
    if ( QColor accent ( prefs.get ( "accent" ).toString () ); accent.isValid () )
    {
        scheme.accent = accent;
        QColor sel    = accent;
        sel.setAlpha ( dark ? 72 : 48 );
        scheme.selected = dark ? QColor (
                                     ( scheme.field.red () * ( 255 - 72 ) + accent.red () * 72 ) / 255,
                                     ( scheme.field.green () * ( 255 - 72 ) + accent.green () * 72 ) / 255,
                                     ( scheme.field.blue () * ( 255 - 72 ) + accent.blue () * 72 ) / 255
                                 )
                               : QColor (
                                     ( scheme.field.red () * ( 255 - 48 ) + accent.red () * 48 ) / 255,
                                     ( scheme.field.green () * ( 255 - 48 ) + accent.green () * 48 ) / 255,
                                     ( scheme.field.blue () * ( 255 - 48 ) + accent.blue () * 48 ) / 255
                                 );
    }
    const auto& c   = scheme;
    auto        pal = qApp->palette ();
    pal.setColor ( QPalette::Window, c.bg );
    pal.setColor ( QPalette::WindowText, c.text );
    pal.setColor ( QPalette::Base, c.field );
    pal.setColor ( QPalette::AlternateBase, dark ? QColor ( "#1E2128" ) : QColor ( "#F7F9FC" ) );
    pal.setColor ( QPalette::Button, c.raised );
    pal.setColor ( QPalette::Text, c.text );
    pal.setColor ( QPalette::ButtonText, c.text );
    pal.setColor ( QPalette::PlaceholderText, c.subdued );
    pal.setColor ( QPalette::Highlight, c.selected );
    pal.setColor ( QPalette::HighlightedText, c.text );
    pal.setColor ( QPalette::Link, c.accent );
    pal.setColor ( QPalette::ToolTipBase, c.raised );
    pal.setColor ( QPalette::ToolTipText, c.text );
    for ( auto role : { QPalette::Text, QPalette::ButtonText, QPalette::WindowText } )
        pal.setColor ( QPalette::Disabled, role, dark ? QColor ( "#5E6575" ) : QColor ( "#9CA3AF" ) );
    qApp->setPalette ( pal );

    QPixmapCache::clear ();

    QString css = R"(
QDialog { background: @bg; }
QMenuBar { background: @bg; padding: 1px 4px; spacing: 2px; border-bottom: 1px solid @line; }
QMenuBar::item { background: transparent; padding: 2px 8px; border-radius: 5px; }
QMenuBar::item:selected, QMenuBar::item:pressed { background: @hover; }
QMenu { background: @raised; border: 1px solid @line; padding: 5px; border-radius: 8px; }
QMenu::item { padding: 5px 44px 5px 24px; border-radius: 5px; }
QMenu::item:selected { background: @hover; }
QMenu::item:disabled { color: @disabled; }
QMenu::separator { height: 1px; background: @line; margin: 4px 6px; }
QToolTip { background: @raised; color: @text; border: 1px solid @line; border-radius: 6px; padding: 5px 9px; }
QPushButton { border-radius: 6px; border: 1px solid @line; background: @raised; color: @text; min-height: 27px; padding: 2px 13px; }
QPushButton:hover { background: @hover; border-color: @lineStrong; }
QPushButton:pressed { background: @pressed; }
QPushButton:focus { border: 1px solid @accent; }
QPushButton:disabled { background: @bg; border-color: @line; color: @disabled; }
QPushButton[primary="true"] { background: @accent; border: 1px solid @accent; color: @ink; font-weight: 600; }
QPushButton[primary="true"]:hover { background: @lighter; border-color: @lighter; }
QPushButton[primary="true"]:pressed { background: @darker; border-color: @darker; }
QPushButton[primary="true"]:disabled { background: @hover; border: 1px solid @line; color: @disabled; font-weight: 400; }
QToolButton { background: transparent; border: 1px solid transparent; padding: 4px 6px; border-radius: 6px; color: @text; }
QToolButton:hover { background: @hover; }
QToolButton:pressed { background: @pressed; }
QToolButton:checked { background: @selected; border: 1px solid @accentSoft; }
QToolButton:disabled { color: @disabled; }
QLineEdit, QPlainTextEdit, QTextEdit, QSpinBox, QComboBox {
    background: @field; border: 1px solid @line; border-radius: 6px; padding: 4px 8px; color: @text;
    selection-background-color: @selected; selection-color: @text;
}
QLineEdit:hover, QPlainTextEdit:hover, QTextEdit:hover, QSpinBox:hover, QComboBox:hover { border-color: @lineStrong; }
QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus, QSpinBox:focus, QComboBox:focus { border: 1px solid @accent; }
QLineEdit:disabled, QSpinBox:disabled, QComboBox:disabled { background: @bg; color: @disabled; border-color: @line; }
QSpinBox { padding-right: 24px; }
QSpinBox::up-button, QSpinBox::down-button { width: 20px; border: 0; background: transparent; border-radius: 4px; }
QSpinBox::up-button:hover, QSpinBox::down-button:hover { background: @hover; }
QSpinBox::up-arrow, QSpinBox::down-arrow, QComboBox::down-arrow { image: none; width: 0; height: 0; }
QComboBox::drop-down { border: 0; width: 24px; padding-right: 2px; }
QComboBox QAbstractItemView {
    border: 1px solid @line; border-radius: 8px; padding: 4px; background: @raised; outline: none;
}
QComboBox QAbstractItemView::item { padding: 5px 8px; border-radius: 5px; }
QComboBox QAbstractItemView::item:selected { background: @hover; color: @text; }
QAbstractItemView {
    outline: none; border: 1px solid @line; border-radius: 6px; background: @field;
    alternate-background-color: @alt; selection-background-color: @selected; selection-color: @text;
}
QAbstractItemView::item:hover:!selected { background: @hover; }
QHeaderView { background: @raised; border: none; }
QHeaderView::section {
    background: @raised; color: @muted; border: none; border-bottom: 1px solid @line;
    padding: 5px 8px; font-weight: 600;
}
QHeaderView::section:hover { background: @hover; color: @text; }
QSplitter::handle { background: @line; }
QGroupBox {
    background: @raised; border: 1px solid @line; border-radius: 8px; margin-top: 10px; padding: 12px 10px 8px;
}
QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 6px; color: @text; font-weight: 600; }
QCheckBox, QRadioButton { spacing: 8px; min-height: 22px; color: @text; }
QCheckBox:disabled, QRadioButton:disabled { color: @disabled; }
QCheckBox::indicator, QRadioButton::indicator { width: 15px; height: 15px; }
QScrollBar:vertical { background: transparent; width: 10px; border: none; margin: 2px 1px; }
QScrollBar:horizontal { background: transparent; height: 10px; border: none; margin: 1px 2px; }
QScrollBar::handle:vertical { background: @scroll; border-radius: 3px; min-height: 28px; margin: 0 2px; }
QScrollBar::handle:horizontal { background: @scroll; border-radius: 3px; min-width: 28px; margin: 2px 0; }
QScrollBar::handle:vertical:hover { background: @muted; margin: 0 1px; border-radius: 4px; }
QScrollBar::handle:horizontal:hover { background: @muted; margin: 1px 0; border-radius: 4px; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; background: transparent; border: none; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QAbstractScrollArea::corner { background: @field; }
QStatusBar { background: @raised; border-top: 1px solid @line; }
QStatusBar::item { border: none; }
QProgressBar { background: @track; border: none; border-radius: 3px; text-align: center; }
QProgressBar::chunk { background: @accent; border-radius: 3px; }
QLabel#muted { color: @muted; }
QLabel#link { color: @accent; }
QFrame#line { background: @line; border: none; }
QFrame#card { background: @raised; border: 1px solid @line; border-radius: 8px; }
QLabel#chip {
    background: @hover; border: 1px solid @line; border-radius: 5px;
    padding: 1px 7px; color: @muted;
}
)";
    css.replace ( "@bg", c.bg.name () )
        .replace ( "@field", c.field.name () )
        .replace ( "@raised", c.raised.name () )
        .replace ( "@alt", dark ? "#1E2128" : "#F7F9FC" )
        .replace ( "@text", c.text.name () )
        .replace ( "@muted", c.subdued.name () )
        .replace ( "@disabled", dark ? "#5E6575" : "#9CA3AF" )
        .replace ( "@lineStrong", dark ? "#454C5C" : "#B8C2D4" )
        .replace ( "@line", c.line.name () )
        .replace ( "@hover", c.hover.name () )
        .replace ( "@pressed", c.pressed.name () )
        .replace ( "@selected", c.selected.name () )
        .replace ( "@accentSoft", tinted ( c.accent, dark ? 115 : 95 ).name ( QColor::HexArgb ) )
        .replace ( "@accent", c.accent.name () )
        .replace ( "@ink", c.accent.lightness () > 160 ? "#0F172A" : "#FFFFFF" )
        .replace ( "@lighter", c.accent.lighter ( 112 ).name () )
        .replace ( "@darker", c.accent.darker ( 112 ).name () )
        .replace ( "@scroll", dark ? "#434A59" : "#C1CBD9" )
        .replace ( "@track", dark ? "#2A2F3A" : "#E2E8F0" );
    qApp->setStyleSheet ( css );
    for ( auto* top : QApplication::topLevelWidgets () )
    {
        if ( auto* sp = qobject_cast<StartPage*> ( top ) )
            sp->applyTheme ();
        else
            for ( auto* child : top->findChildren<StartPage*> () )
                child->applyTheme ();
        frameTheme ( top );
    }
}

QIcon icon ( Glyph glyph, int size, QColor color )
{
    const bool dualTone = !color.isValid ();
    const auto key      = QString ( "AZ2-%1-%2-%3-%4-%5" )
                              .arg ( int ( glyph ) )
                              .arg ( size )
                              .arg ( scheme.dark ? 1 : 0 )
                              .arg ( dualTone ? 1 : 0 )
                              .arg ( dualTone ? scheme.accent.rgba () : color.rgba () );
    QPixmap    pix;
    QPixmap    disPix;
    if ( !QPixmapCache::find ( key, &pix ) )
    {
        // Supersample at 2x for crisp razor-sharp edges at 100%/125%/150%/200% DPI.
        constexpr int dpr = 2;
        pix               = QPixmap ( size * dpr, size * dpr );
        pix.fill ( Qt::transparent );
        QPainter p ( &pix );
        p.setRenderHint ( QPainter::Antialiasing, true );
        p.scale ( ( size * dpr ) / 32.0, ( size * dpr ) / 32.0 );
        drawGlyph ( p, glyph, color, dualTone );
        p.end ();
        pix.setDevicePixelRatio ( dpr );
        QPixmapCache::insert ( key, pix );
    }
    QIcon out;
    out.addPixmap ( pix, QIcon::Normal );
    const QString disKey = key + "-D";
    if ( !QPixmapCache::find ( disKey, &disPix ) )
    {
        disPix = QPixmap ( pix.size () );
        disPix.fill ( Qt::transparent );
        disPix.setDevicePixelRatio ( pix.devicePixelRatio () );
        QPainter p ( &disPix );
        p.setOpacity ( 0.36 );
        p.drawPixmap ( 0, 0, pix );
        p.end ();
        QPixmapCache::insert ( disKey, disPix );
    }
    out.addPixmap ( disPix, QIcon::Disabled );
    return out;
}

static Glyph typeGlyph ( const QString& name, bool folder )
{
    if ( folder )
        return Glyph::Folder;
    const auto ext   = name.section ( '.', -1 ).toLower ();
    const auto token = " " + ext + " ";
    if ( QStringLiteral ( " jpg jpeg bmp gif png webp heic heif avif tif tiff ico svg " ).contains ( token ) )
        return Glyph::Picture;
    if ( QStringLiteral ( " avi mp4 webm mkv mov m4v " ).contains ( token ) )
        return Glyph::Video;
    if ( QStringLiteral ( " mp3 aac ogg flac m4a wav " ).contains ( token ) )
        return Glyph::Music;
    if ( QStringLiteral ( " txt md ini json xml yaml h cpp c log css csv html " ).contains ( token ) )
        return Glyph::Text;
    return looksLikeArchive ( name ) ? Glyph::Zip : Glyph::File;
}

QIcon entryIcon ( const QString& name, bool folder, int size )
{
#ifdef Q_OS_WIN
    if ( !folder )
    {
        if ( const auto* type = windowsType ( name, true ); type && !type->icon.isNull () )
            return type->icon;
    }
#endif
    return icon ( typeGlyph ( name, folder ), size );
}

QString fileType ( const QString& name, bool folder )
{
    if ( folder )
        return "文件夹";
#ifdef Q_OS_WIN
    if ( const auto* type = windowsType ( name, false ); type && !type->label.isEmpty () )
        return type->label;
#endif
    auto ext = QFileInfo ( name ).suffix ().toUpper ();
    if ( ext.isEmpty () )
        return "文件";
    switch ( typeGlyph ( name, folder ) )
    {
    case Glyph::Picture:
        return ext + " 图像";
    case Glyph::Music:
        return ext + " 音频";
    case Glyph::Video:
        return ext + " 视频";
    case Glyph::Zip:
        return ext + " 压缩文件";
    case Glyph::Text:
        if ( ext == "TXT" )
            return "文本文档";
        break;
    default:
        break;
    }
    return ext + " 文件";
}

QPushButton* button ( const QString& text, bool primary )
{
    auto* b = new QPushButton ( text );
    if ( primary )
    {
        b->setProperty ( "primary", true );
        b->setObjectName ( "primary" );
    }
    b->setAutoDefault ( false );
    return b;
}

void showFolder ( QWidget* parent, const QString& folder )
{
    if ( !QFileInfo ( folder ).isDir () || !QDesktopServices::openUrl ( QUrl::fromLocalFile ( folder ) ) )
        report ( parent, "打开文件夹", "无法打开该目录。", QDir::toNativeSeparators ( folder ) );
}

void report ( QWidget* parent, const QString& title, const QString& message, const QString& details )
{
    QMessageBox box ( QMessageBox::Warning, title, message, QMessageBox::NoButton, parent );
    box.setTextFormat ( Qt::PlainText );
    if ( !details.isEmpty () )
        box.setDetailedText ( details );
    box.addButton ( "确定", QMessageBox::AcceptRole );
    box.exec ();
}

bool confirm ( QWidget* parent, const QString& title, const QString& message, const QString& action )
{
    QMessageBox box ( QMessageBox::Question, title, message, QMessageBox::NoButton, parent );
    box.setTextFormat ( Qt::PlainText );
    auto* ok     = box.addButton ( action, QMessageBox::AcceptRole );
    auto* cancel = box.addButton ( "取消", QMessageBox::RejectRole );
    box.setDefaultButton ( cancel );
    box.exec ();
    return box.clickedButton () == ok;
}

QStringList localPaths ( const QMimeData* data )
{
    QStringList files;
    if ( data )
        for ( const auto& url : data->urls () )
            if ( url.isLocalFile () )
                files << url.toLocalFile ();
    return files;
}

StartPage::StartPage (
    QAction*                               openAction,
    QAction*                               newAction,
    QMenu*                                 history,
    QMenu*                                 helpMenu,
    QAction*                               batchAction,
    Options*                               options,
    std::function<void ( const QString& )> openRecent
)
    : prefs ( options )
    , openFileCallback ( std::move ( openRecent ) )
{
    setAttribute ( Qt::WA_Hover );
    setAttribute ( Qt::WA_OpaquePaintEvent );
    setObjectName ( "startPage" );

    auto* root = new QVBoxLayout ( this );
    root->setContentsMargins ( 32, 24, 32, 16 );
    root->setSpacing ( 0 );

    auto* centerWrap = new QWidget;
    centerWrap->setMaximumWidth ( 760 );
    centerWrap->setSizePolicy ( QSizePolicy::Expanding, QSizePolicy::Preferred );
    auto* col = new QVBoxLayout ( centerWrap );
    col->setContentsMargins ( 0, 0, 0, 0 );
    col->setSpacing ( 18 );

    // 1. Compact Brand Header
    auto* brandRow = new QHBoxLayout;
    brandRow->setSpacing ( 14 );
    auto* logo = new QLabel;
    logo->setFixedSize ( 46, 46 );
    const QPixmap appPix ( ":/astra/app.png" );
    if ( !appPix.isNull () )
        logo->setPixmap ( appPix.scaled ( 46, 46, Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
    else
        logo->setPixmap ( icon ( Glyph::Zip, 40 ).pixmap ( QSize ( 40, 40 ), devicePixelRatioF () ) );
    brandRow->addWidget ( logo );

    auto* brandText = new QVBoxLayout;
    brandText->setSpacing ( 2 );
    auto* titleRow = new QHBoxLayout;
    titleRow->setSpacing ( 8 );
    auto* title = new QLabel ( "AstraZip" );
    QFont tf    = title->font ();
    tf.setPointSizeF ( 17.5 );
    tf.setWeight ( QFont::Bold );
    title->setFont ( tf );
    auto* ver = new QLabel ( "v2.0" );
    ver->setObjectName ( "startVersionBadge" );
    QFont vf = ver->font ();
    vf.setPointSizeF ( 7.8 );
    vf.setWeight ( QFont::DemiBold );
    ver->setFont ( vf );
    titleRow->addWidget ( title );
    titleRow->addWidget ( ver, 0, Qt::AlignVCenter );
    titleRow->addStretch ();
    auto* hint = new QLabel ( "高速原生压缩与解压管理器 · 支持 ZIP / 7Z / TAR / RAR / ZIPX" );
    hint->setObjectName ( "muted" );
    brandText->addLayout ( titleRow );
    brandText->addWidget ( hint );
    brandRow->addLayout ( brandText, 1 );
    col->addLayout ( brandRow );

    // 2. Three Crisp Layered Action Cards
    auto* cardsRow = new QHBoxLayout;
    cardsRow->setSpacing ( 14 );
    open = new ActionCard ( this, Glyph::Open, "打开压缩文件", "浏览、解压或编辑内容", "Ctrl+O", QColor ( "#F5B82E" ) );
    create =
        new ActionCard ( this, Glyph::New, "新建压缩文件", "标准单层 ZIP / 7Z / TAR", "Ctrl+N", QColor ( "#3B82F6" ) );
    batch =
        new ActionCard ( this, Glyph::Extract, "批量解压", "一次处理多个压缩包", "Ctrl+Shift+E", QColor ( "#0EA5E9" ) );
    open->setObjectName ( "startOpen" );
    create->setObjectName ( "startNew" );
    batch->setObjectName ( "startBatch" );
    open->setToolTip ( "打开压缩文件  Ctrl+O" );
    create->setToolTip ( "新建压缩文件  Ctrl+N" );
    batch->setToolTip ( "批量解压与测试  Ctrl+Shift+E" );
    cardsRow->addWidget ( open, 1 );
    cardsRow->addWidget ( create, 1 );
    cardsRow->addWidget ( batch, 1 );
    col->addLayout ( cardsRow );

    connect ( open, &QAbstractButton::clicked, openAction, &QAction::trigger );
    connect ( create, &QAbstractButton::clicked, newAction, &QAction::trigger );
    if ( batchAction )
        connect ( batch, &QAbstractButton::clicked, batchAction, &QAction::trigger );
    else
        batch->setEnabled ( false );

    // 3. Recent Archives Card
    recentCard = new QFrame;
    recentCard->setObjectName ( "startRecentCard" );
    auto* recLayout = new QVBoxLayout ( recentCard );
    recLayout->setContentsMargins ( 12, 10, 12, 10 );
    recLayout->setSpacing ( 6 );

    auto* recHead = new QHBoxLayout;
    recHead->setSpacing ( 8 );
    auto* recTitle = new QLabel ( "最近打开的压缩文件" );
    QFont rtf      = recTitle->font ();
    rtf.setPointSizeF ( 9.6 );
    rtf.setWeight ( QFont::DemiBold );
    recTitle->setFont ( rtf );
    recHead->addWidget ( recTitle );
    recHead->addStretch ();

    clearRecent = new QPushButton ( "清除记录" );
    clearRecent->setObjectName ( "startClearRecent" );
    clearRecent->setCursor ( Qt::PointingHandCursor );
    clearRecent->setFlat ( true );
    connect (
        clearRecent,
        &QPushButton::clicked,
        this,
        [ this ]
        {
            if ( !prefs )
                return;
            prefs->set ( "recent", QStringList{} );
            prefs->sync ();
            refreshRecent ();
        }
    );
    recHead->addWidget ( clearRecent );

    recent = new QPushButton;
    recent->setObjectName ( "startHistory" );
    recent->setIcon ( icon ( Glyph::Down, 14, colors ().subdued ) );
    recent->setIconSize ( { 14, 14 } );
    recent->setFixedSize ( 26, 24 );
    recent->setToolTip ( "最近的文件菜单" );
    recent->setAccessibleName ( "最近的文件" );
    recent->setCursor ( Qt::PointingHandCursor );
    connect (
        recent,
        &QAbstractButton::clicked,
        this,
        [ this, history ]
        {
            if ( history )
                history->popup ( recent->mapToGlobal ( QPoint{ 0, recent->height () + 2 } ) );
        }
    );
    recHead->addWidget ( recent );
    recLayout->addLayout ( recHead );

    recentList = new QListWidget;
    recentList->setObjectName ( "startRecentList" );
    recentList->setMinimumHeight ( 120 );
    recentList->setMaximumHeight ( 220 );
    recentList->setFrameShape ( QFrame::NoFrame );
    recentList->setVerticalScrollMode ( QAbstractItemView::ScrollPerPixel );
    recentList->setHorizontalScrollBarPolicy ( Qt::ScrollBarAlwaysOff );
    recentList->setContextMenuPolicy ( Qt::CustomContextMenu );
    recLayout->addWidget ( recentList );

    recentEmpty = new QLabel ( "暂无最近打开的文件，打开压缩包后会在此显示" );
    recentEmpty->setObjectName ( "muted" );
    recentEmpty->setAlignment ( Qt::AlignCenter );
    recentEmpty->setMinimumHeight ( 74 );
    recLayout->addWidget ( recentEmpty );

    connect (
        recentList,
        &QListWidget::itemClicked,
        this,
        [ this ] ( QListWidgetItem* item )
        {
            if ( item && openFileCallback )
                openFileCallback ( item->data ( Qt::UserRole ).toString () );
        }
    );
    connect (
        recentList,
        &QListWidget::itemActivated,
        this,
        [ this ] ( QListWidgetItem* item )
        {
            if ( item && openFileCallback )
                openFileCallback ( item->data ( Qt::UserRole ).toString () );
        }
    );
    connect (
        recentList,
        &QListWidget::customContextMenuRequested,
        this,
        [ this ] ( QPoint pt )
        {
            auto* item = recentList->itemAt ( pt );
            QMenu menu ( this );
            if ( item )
            {
                const QString path = item->data ( Qt::UserRole ).toString ();
                menu.addAction (
                    icon ( Glyph::Open, 16 ),
                    "打开压缩文件",
                    this,
                    [ this, path ]
                    {
                        if ( openFileCallback )
                            openFileCallback ( path );
                    }
                );
                menu.addAction (
                    icon ( Glyph::Folder, 16 ),
                    "打开所在文件夹",
                    this,
                    [ this, path ]
                    {
                        showFolder ( this, QFileInfo ( path ).absolutePath () );
                    }
                );
                menu.addSeparator ();
                menu.addAction (
                    icon ( Glyph::Delete, 16 ),
                    "从列表中移除",
                    this,
                    [ this, path ]
                    {
                        if ( !prefs )
                            return;
                        auto list = prefs->recent ();
                        list.removeAll ( path );
                        prefs->set ( "recent", list );
                        prefs->sync ();
                        refreshRecent ();
                    }
                );
                menu.addSeparator ();
            }
            auto* clearAct = menu.addAction (
                "清除全部历史记录",
                this,
                [ this ]
                {
                    if ( !prefs )
                        return;
                    prefs->set ( "recent", QStringList{} );
                    prefs->sync ();
                    refreshRecent ();
                }
            );
            clearAct->setEnabled ( recentList->count () > 0 );
            menu.exec ( recentList->viewport ()->mapToGlobal ( pt ) );
        }
    );
    col->addWidget ( recentCard );

    // 4. Refined Drag-and-Drop Cue Zone
    auto* dropZone = new QFrame;
    dropZone->setObjectName ( "startDropZone" );
    auto* dropRow = new QHBoxLayout ( dropZone );
    dropRow->setContentsMargins ( 16, 10, 16, 10 );
    dropRow->setSpacing ( 10 );
    dropRow->addStretch ();
    auto* dropIcon = new QLabel;
    dropIcon->setPixmap ( icon ( Glyph::Zip, 18 ).pixmap ( QSize ( 18, 18 ), devicePixelRatioF () ) );
    auto* dropText = new QLabel ( "拖放压缩文件至此直接打开 · 拖放文件或文件夹以新建压缩包" );
    dropText->setObjectName ( "muted" );
    dropRow->addWidget ( dropIcon );
    dropRow->addWidget ( dropText );
    dropRow->addStretch ();
    col->addWidget ( dropZone );

    root->addStretch ( 1 );
    auto* hCenter = new QHBoxLayout;
    hCenter->addStretch ();
    hCenter->addWidget ( centerWrap, 1 );
    hCenter->addStretch ();
    root->addLayout ( hCenter );
    root->addStretch ( 2 );

    // Footer with subtle Help pill
    auto* footer = new QHBoxLayout;
    auto* tip    = new QLabel ( "快捷键：F5 设置 · F1 关于 · Ctrl+F 查找" );
    tip->setObjectName ( "muted" );
    QFont tipF = tip->font ();
    tipF.setPointSizeF ( 8.0 );
    tip->setFont ( tipF );
    footer->addWidget ( tip );
    footer->addStretch ();

    help = new QPushButton ( " 帮助页面" );
    help->setObjectName ( "startHelp" );
    help->setIcon ( icon ( Glyph::Info, 16 ) );
    help->setIconSize ( { 16, 16 } );
    help->setCursor ( Qt::PointingHandCursor );
    connect (
        help,
        &QAbstractButton::clicked,
        this,
        [ this, helpMenu ]
        {
            if ( helpMenu )
                helpMenu->popup (
                    help->mapToGlobal ( QPoint{ 0, 0 } ) - QPoint ( 0, helpMenu->sizeHint ().height () + 4 )
                );
        }
    );
    footer->addWidget ( help );
    root->addLayout ( footer );

    // Explicit tab order: startOpen -> startNew must stay adjacent for keyboardStartPage test.
    setTabOrder ( open, create );
    setTabOrder ( create, batch );
    setTabOrder ( batch, recent );
    setTabOrder ( recent, recentList );
    setTabOrder ( recentList, help );

    applyTheme ();
    refreshRecent ();
}

void StartPage::refreshRecent ()
{
    if ( !recentCard || !recentList || !recentEmpty )
        return;
    const bool enabled = prefs && prefs->enabled ( "history", true );
    recentCard->setVisible ( enabled );
    if ( !enabled )
        return;

    recentList->clear ();
    const QStringList files = prefs->recent ();
    for ( const auto& path : files )
    {
        const QFileInfo fi ( path );
        const bool      exists = fi.isFile ();
        auto*           item   = new QListWidgetItem ( recentList );
        item->setData ( Qt::UserRole, path );
        item->setToolTip ( QDir::toNativeSeparators ( path ) );
        item->setSizeHint ( QSize ( 0, 44 ) );
        auto* rowWidget = new RecentRowWidget (
            path,
            exists,
            exists ? fi.size () : 0,
            exists ? fi.lastModified () : QDateTime{},
            recentList
        );
        recentList->setItemWidget ( item, rowWidget );
    }
    const bool hasItems = recentList->count () > 0;
    recentList->setVisible ( hasItems );
    recentEmpty->setVisible ( !hasItems );
    if ( clearRecent )
        clearRecent->setEnabled ( hasItems );
}

void StartPage::applyTheme ()
{
    const auto&   c       = colors ();
    const QString badgeBg = c.dark ? "#1E3A5F" : "#DBEAFE";
    const QString badgeFg = c.dark ? "#60A5FA" : "#1D4ED8";
    const QString badgeBd = c.dark ? "#2E5485" : "#BFDBFE";
    if ( auto* ver = findChild<QLabel*> ( "startVersionBadge" ) )
        ver->setStyleSheet ( QString (
            "QLabel#startVersionBadge{background:%1;color:%2;border:1px solid %3;border-radius:5px;padding:1px 7px;}"
        )
                .arg ( badgeBg, badgeFg, badgeBd ) );
    if ( recentCard )
        recentCard->setStyleSheet (
            QString ( "QFrame#startRecentCard{background:%1;border:1px solid %2;border-radius:10px;}" )
                .arg ( c.raised.name (), c.line.name () )
        );
    if ( recentList )
        recentList->setStyleSheet ( QString (
            "QListWidget#startRecentList{background:transparent;border:0;outline:none;}"
            "QListWidget#startRecentList::item{border-radius:6px;margin:1px 0;}"
            "QListWidget#startRecentList::item:hover{background:%1;}"
            "QListWidget#startRecentList::item:selected{background:%2;}"
        )
                .arg ( c.hover.name (), c.selected.name () ) );
    if ( clearRecent )
        clearRecent->setStyleSheet ( QString (
            "QPushButton#startClearRecent{background:transparent;border:0;color:%1;min-height:22px;padding:1px "
            "6px;border-radius:4px;}"
            "QPushButton#startClearRecent:hover{background:%2;color:%3;}"
            "QPushButton#startClearRecent:disabled{color:%4;}"
        )
                .arg ( c.subdued.name (), c.hover.name (), c.text.name (), c.dark ? "#4E5566" : "#B0B8C7" ) );
    if ( recent )
    {
        recent->setIcon ( icon ( Glyph::Down, 13, c.subdued ) );
        recent->setStyleSheet ( QString (
            "QPushButton#startHistory{background:transparent;border:0;min-height:22px;padding:0;border-radius:5px;}"
            "QPushButton#startHistory:hover{background:%1;}"
        )
                .arg ( c.hover.name () ) );
    }
    if ( auto* dropZone = findChild<QFrame*> ( "startDropZone" ) )
        dropZone->setStyleSheet (
            QString ( "QFrame#startDropZone{background:%1;border:1px dashed %2;border-radius:8px;}" )
                .arg ( c.dark ? "rgba(32,35,42,150)" : "rgba(255,255,255,165)", c.line.name () )
        );
    if ( help )
    {
        help->setIcon ( icon ( Glyph::Info, 15 ) );
        help->setStyleSheet ( QString (
            "QPushButton#startHelp{background:%1;border:1px solid %2;border-radius:6px;padding:3px "
            "10px;min-height:26px;}"
            "QPushButton#startHelp:hover{background:%3;}"
        )
                .arg ( c.raised.name (), c.line.name (), c.hover.name () ) );
    }
    update ();
}

void StartPage::paintEvent ( QPaintEvent* )
{
    QPainter p ( this );
    p.setRenderHint ( QPainter::Antialiasing, true );
    if ( scheme.dark )
    {
        QLinearGradient fill ( 0, 0, width () * 0.4, height () );
        fill.setColorAt ( 0.0, QColor ( "#1B1E25" ) );
        fill.setColorAt ( 0.5, QColor ( "#181A1F" ) );
        fill.setColorAt ( 1.0, QColor ( "#14161B" ) );
        p.fillRect ( rect (), fill );

        // Subtle ambient sapphire glow behind the top header
        QRadialGradient ambient ( width () * 0.5, height () * 0.14, std::max ( 320.0, width () * 0.46 ) );
        ambient.setColorAt ( 0.0, QColor ( 59, 130, 246, 30 ) );
        ambient.setColorAt ( 1.0, QColor ( 59, 130, 246, 0 ) );
        p.fillRect ( rect (), ambient );
    }
    else
    {
        QLinearGradient fill ( 0, 0, width () * 0.3, height () );
        fill.setColorAt ( 0.0, QColor ( "#F7F9FD" ) );
        fill.setColorAt ( 1.0, QColor ( "#EEF2F8" ) );
        p.fillRect ( rect (), fill );

        QRadialGradient ambient ( width () * 0.5, height () * 0.12, std::max ( 320.0, width () * 0.48 ) );
        ambient.setColorAt ( 0.0, QColor ( 37, 99, 235, 22 ) );
        ambient.setColorAt ( 1.0, QColor ( 37, 99, 235, 0 ) );
        p.fillRect ( rect (), ambient );
    }
    if ( rect ().contains ( glowCenter ) )
    {
        QRadialGradient glow ( glowCenter, glowRadius );
        const QColor    a = scheme.accent;
        glow.setColorAt ( 0.0, QColor ( a.red (), a.green (), a.blue (), scheme.dark ? 28 : 18 ) );
        glow.setColorAt ( 1.0, QColor ( a.red (), a.green (), a.blue (), 0 ) );
        p.fillRect ( rect (), glow );
    }
}

bool StartPage::event ( QEvent* event )
{
    if ( event->type () == QEvent::HoverMove || event->type () == QEvent::HoverEnter
         || event->type () == QEvent::HoverLeave )
    {
        const QPoint next = event->type () == QEvent::HoverLeave
                              ? QPoint ( -1, -1 )
                              : static_cast<QHoverEvent*> ( event )->position ().toPoint ();
        if ( next != glowCenter )
        {
            for ( const auto& pt : { glowCenter, next } )
                if ( rect ().contains ( pt ) )
                    update ( QRect ( pt, pt ).adjusted ( -glowRadius, -glowRadius, glowRadius, glowRadius ) );
            glowCenter = next;
        }
    }
    return QWidget::event ( event );
}

} // namespace az
