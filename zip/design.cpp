#include "design.h"

#include "archive.h"

#include <cmath>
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
            const auto mark = accentInk ();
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
    if ( w->windowType () == Qt::Window || w->windowType () == Qt::Dialog )
    {
        const auto caption = RGB ( scheme.bg.red (), scheme.bg.green (), scheme.bg.blue () );
        const auto text = RGB ( scheme.text.red (), scheme.text.green (), scheme.text.blue () );
        DwmSetWindowAttribute ( reinterpret_cast<HWND> ( w->winId () ), 35, &caption, sizeof ( caption ) );
        DwmSetWindowAttribute ( reinterpret_cast<HWND> ( w->winId () ), 36, &text, sizeof ( text ) );
    }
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

// Commands share one outline weight. Document and folder types keep their identifying colours.
void drawGlyph ( QPainter& p, Glyph g, const QColor& forcedColor, bool dualTone )
{
    p.setRenderHint ( QPainter::Antialiasing, true );
    p.setRenderHint ( QPainter::SmoothPixmapTransform, true );

    const bool   dark    = scheme.dark;
    const QColor baseInk = forcedColor.isValid () ? forcedColor : scheme.text;
    p.setBrush ( Qt::NoBrush );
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
        stroke ( baseInk, 2.1 );
        QPainterPath folder;
        folder.moveTo ( 3, 24 );
        folder.lineTo ( 3, 8 );
        folder.quadTo ( 3, 5, 6, 5 );
        folder.lineTo ( 11, 5 );
        folder.lineTo ( 15, 9 );
        folder.lineTo ( 24, 9 );
        folder.quadTo ( 27, 9, 27, 12 );
        folder.moveTo ( 3, 25 );
        folder.lineTo ( 8, 14 );
        folder.lineTo ( 30, 14 );
        folder.lineTo ( 25.5, 25 );
        folder.quadTo ( 25, 26, 23, 26 );
        folder.lineTo ( 5, 26 );
        folder.quadTo ( 3, 26, 3, 24 );
        p.drawPath ( folder );
        break;
    }
    case Glyph::New:
    {
        stroke ( baseInk, 2.1 );
        QPainterPath doc;
        doc.moveTo ( 19, 4 );
        doc.lineTo ( 8, 4 );
        doc.quadTo ( 5, 4, 5, 7 );
        doc.lineTo ( 5, 25 );
        doc.quadTo ( 5, 28, 8, 28 );
        doc.lineTo ( 15, 28 );
        doc.moveTo ( 19, 4 );
        doc.lineTo ( 26, 11 );
        doc.lineTo ( 26, 14 );
        doc.moveTo ( 18, 4 );
        doc.lineTo ( 18, 10 );
        doc.quadTo ( 18, 12, 20, 12 );
        doc.lineTo ( 26, 12 );
        p.drawPath ( doc );
        line ( 23, 18, 23, 29 );
        line ( 17.5, 23.5, 28.5, 23.5 );
        break;
    }
    case Glyph::Extract:
        stroke ( baseInk, 2.2 );
        line ( 16, 3.5, 16, 19 );
        p.drawPolyline ( QPolygonF{ { 9, 12 }, {16, 19}, {23, 12} } );
        {
            QPainterPath tray;
            tray.moveTo ( 4, 18 );
            tray.lineTo ( 4, 24 );
            tray.quadTo ( 4, 27, 7, 27 );
            tray.lineTo ( 25, 27 );
            tray.quadTo ( 28, 27, 28, 24 );
            tray.lineTo ( 28, 18 );
            p.drawPath ( tray );
        }
        break;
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
        stroke ( baseInk, 2.2 );
        line ( 5, 16, 27, 16 );
        line ( 16, 5, 16, 27 );
        break;
    case Glyph::Delete:
        stroke ( baseInk, 2.0 );
        line ( 4, 9, 28, 9 );
        p.drawPolyline ( QPolygonF{ { 11, 8 }, { 12, 4 }, { 20, 4 }, { 21, 8 } } );
        p.drawPolyline ( QPolygonF{ { 7, 9 }, { 8, 26 }, { 10, 28 }, { 22, 28 }, { 24, 26 }, { 25, 9 } } );
        line ( 13, 14, 13, 23 );
        line ( 19, 14, 19, 23 );
        break;
    case Glyph::Test:
        stroke ( baseInk, 2.1 );
        p.drawEllipse ( QPointF ( 16, 16 ), 12, 12 );
        p.drawPolyline ( QPolygonF{ { 10, 16 }, { 14, 20 }, { 22, 12 } } );
        break;
    case Glyph::Scan:
    case Glyph::Shield:
    {
        stroke ( baseInk, 2.1 );
        QPainterPath shield;
        shield.moveTo ( 16, 3 );
        shield.lineTo ( 27, 7 );
        shield.cubicTo ( 27, 18, 25, 24, 16, 29 );
        shield.cubicTo ( 7, 24, 5, 18, 5, 7 );
        shield.closeSubpath ();
        p.drawPath ( shield );
        p.drawPolyline ( QPolygonF{ { 11, 15.5 }, { 14.5, 19 }, { 21, 12.5 } } );
        break;
    }
    case Glyph::Codepage:
        stroke ( baseInk, 2.0 );
        line ( 11, 4, 11, 8 );
        line ( 3, 8, 19, 8 );
        {
            QPainterPath mark;
            mark.moveTo ( 16, 8 );
            mark.quadTo ( 15, 16, 4, 21 );
            mark.moveTo ( 7, 11 );
            mark.quadTo ( 9, 16, 15, 19 );
            p.drawPath ( mark );
        }
        p.drawPolyline ( QPolygonF{ { 15, 28 }, {21.5, 13}, {28, 28} } );
        line ( 17, 23, 26, 23 );
        break;
    case Glyph::View:
        stroke ( baseInk, 2.1 );
        for ( int y : { 7, 16, 25 } )
        {
            line ( 4, y, 6, y );
            line ( 11, y, 28, y );
        }
        break;
    case Glyph::Gallery:
        stroke ( baseInk, 2.0 );
        for ( int x : { 4, 18 } )
            for ( int y : { 4, 18 } )
                rounded ( x, y, 10, 10, 2.4 );
        break;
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

    case Glyph::Resume:
        stroke ( baseInk, 2.2 );
        p.drawPolygon ( QPolygonF{ { 9, 6 }, { 25, 16 }, { 9, 26 } } );
        break;

    case Glyph::Pause:
        stroke ( forcedColor.isValid () ? baseInk : amber, 3.2 );
        line ( 11.2, 7.5, 11.2, 24.5 );
        line ( 20.8, 7.5, 20.8, 24.5 );
        break;

    case Glyph::Star:
        stroke ( baseInk, 2.0 );
        p.drawPolyline ( QPolygonF{ { 3, 14 }, { 16, 3 }, { 29, 14 } } );
        p.drawPolyline ( QPolygonF{ { 6, 12 }, { 6, 27 }, { 13, 27 }, { 13, 18 },
                                    { 19, 18 }, { 19, 27 }, { 26, 27 }, { 26, 12 } } );
        break;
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

class StartCommand final : public QAbstractButton
{
    Glyph shape;
    QString shortcut;
    bool keyboardFocus = false;

public:
    StartCommand ( QWidget* parent, Glyph glyph, const QString& title, QAction* action )
        : QAbstractButton ( parent ), shape ( glyph )
    {
        setText ( title );
        setFocusPolicy ( Qt::StrongFocus );
        setCursor ( Qt::PointingHandCursor );
        setAccessibleName ( title );
        setFixedHeight ( 46 );
        setSizePolicy ( QSizePolicy::Expanding, QSizePolicy::Fixed );
        setAttribute ( Qt::WA_Hover );
        if ( action )
        {
            auto sync = [ this, action ]
            {
                shortcut = action->shortcut ().toString ( QKeySequence::NativeText );
                setToolTip ( shortcut.isEmpty () ? text () : text () + "  " + shortcut );
                setEnabled ( action->isEnabled () );
                update ();
            };
            connect ( action, &QAction::changed, this, sync );
            sync ();
            connect ( this, &QAbstractButton::clicked, action, &QAction::trigger );
        }
        else
            setEnabled ( false );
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
        const auto& c = colors ();
        const bool focus = keyboardFocus && hasFocus ();
        const bool primary = shape == Glyph::Open;
        const bool hot = isEnabled () && ( underMouse () || focus );
        const auto ink = primary ? accentInk () : isEnabled () ? c.text : c.subdued;
        const auto fill = primary ? isDown () ? c.accent.darker ( 109 ) : hot ? c.accent.lighter ( 107 ) : c.accent
                                  : isDown () ? c.pressed : hot ? c.hover : QColor ( Qt::transparent );
        p.setPen ( Qt::NoPen );
        p.setBrush ( fill );
        p.drawRoundedRect ( QRectF ( rect () ), 8, 8 );
        if ( focus )
        {
            p.setPen ( QPen ( primary ? ink : c.accent, 1.5 ) );
            p.setBrush ( Qt::NoBrush );
            p.drawRoundedRect ( QRectF ( rect () ).adjusted ( 2, 2, -2, -2 ), 6, 6 );
        }
        if ( isDown () )
            p.translate ( 0, 1 );
        az::icon ( shape, 22, ink ).paint ( &p, 13, ( height () - 22 ) / 2, 22, 22 );
        QFont f = font ();
        f.setPixelSize ( 14 );
        f.setWeight ( primary ? QFont::DemiBold : QFont::Medium );
        p.setFont ( f );
        p.setPen ( ink );
        constexpr int start = 46;
        p.drawText ( rect ().adjusted ( start, 0, -8, 0 ), Qt::AlignVCenter | Qt::AlignLeft, text () );
        const int right = start + p.fontMetrics ().horizontalAdvance ( text () );
        f.setPixelSize ( 12 );
        f.setWeight ( QFont::Normal );
        p.setFont ( f );
        p.setPen ( primary ? ink : c.subdued );
        if ( right + p.fontMetrics ().horizontalAdvance ( shortcut ) + 24 <= width () )
            p.drawText ( rect ().adjusted ( right, 0, -14, 0 ), Qt::AlignVCenter | Qt::AlignRight, shortcut );
    }
};

// The whole window accepts drops. Keep the empty area inert.
class DropHint final : public QLabel
{
public:
    DropHint ()
    {
        setObjectName ( "startDropZone" );
        setAccessibleName ( "拖入压缩包可直接打开，拖入其他文件或文件夹可新建压缩包" );
        setSizePolicy ( QSizePolicy::Expanding, QSizePolicy::Expanding );
        setMinimumHeight ( 148 );
    }
protected:
    void paintEvent ( QPaintEvent* ) override
    {
        const auto& c = colors ();
        QPainter p ( this );
        p.setRenderHint ( QPainter::Antialiasing );
        const bool small = height () < 228;
        const int y = ( height () - ( small ? 145 : 215 ) ) / 2;
        p.save ();
        p.translate ( width () / 2., y + ( small ? 28 : 46 ) );
        if ( small )
            p.scale ( .62, .62 );
        p.setPen ( Qt::NoPen );
        p.setBrush ( c.dark ? QColor ( "#34547B" ) : QColor ( "#B4D2FA" ) );
        QPainterPath back;
        back.moveTo ( -51, 25 );
        back.lineTo ( -51, -21 );
        back.quadTo ( -51, -28, -43, -28 );
        back.lineTo ( -19, -28 );
        back.cubicTo ( -12, -28, -11, -18, -4, -18 );
        back.lineTo ( 44, -18 );
        back.quadTo ( 51, -18, 51, -11 );
        back.lineTo ( 51, 25 );
        back.closeSubpath ();
        p.drawPath ( back );
        p.save ();
        p.rotate ( 8 );
        p.setBrush ( c.dark ? QColor ( "#B8D9FF" ) : QColor ( "#EAF3FF" ) );
        p.setPen ( QPen ( c.dark ? QColor ( "#45648D" ) : QColor ( "#9CC3FA" ), 1.3 ) );
        p.drawRoundedRect ( QRectF ( -21, -45, 53, 59 ), 6, 6 );
        p.setPen ( Qt::NoPen );
        p.setBrush ( QColor ( "#5188D2" ) );
        for ( int i=0; i<7; ++i )
            p.drawRoundedRect ( QRectF ( i % 2 ? 5 : 0, -45 + 4 * i, 5, 3.8 ), .6, .6 );
        p.drawRoundedRect ( QRectF ( .5, -16, 9, 11 ), 2, 2 );
        p.restore ();
        QPainterPath front;
        front.moveTo ( -49, 33 );
        front.lineTo ( -56, -1 );
        front.quadTo ( -57, -8, -49, -8 );
        front.lineTo ( 49, -8 );
        front.quadTo ( 57, -8, 56, -1 );
        front.lineTo ( 49, 33 );
        front.quadTo ( 48, 40, 40, 40 );
        front.lineTo ( -40, 40 );
        front.quadTo ( -48, 40, -49, 33 );
        QLinearGradient face ( 0, -8, 0, 40 );
        face.setColorAt ( 0, QColor ( c.dark ? "#659FE8" : "#6DA9FD" ) );
        face.setColorAt ( 1, QColor ( c.dark ? "#4176BF" : "#3477DF" ) );
        p.setBrush ( face );
        p.drawPath ( front );
        p.setPen ( QPen ( QColor ( "#F7FAFF" ), 2.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
        p.drawLine ( QPointF ( 0, 6 ), QPointF ( 0, 25 ) );
        p.drawPolyline ( QPolygonF{ { -8, 17 }, { 0, 25 }, { 8, 17 } } );
        p.restore ();
        QFont title = font ();
        title.setPixelSize ( small ? 16 : 18 );
        title.setWeight ( QFont::DemiBold );
        p.setFont ( title );
        p.setPen ( c.text );
        const int top = y + ( small ? 63 : 110 );
        p.drawText ( QRect ( 0, top, width (), 26 ), Qt::AlignCenter, "拖放文件到这里" );
        p.setFont ( font () );
        p.setPen ( c.subdued );
        p.drawText ( QRect ( 6, top + 33, width () - 12, 46 ), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
                     width () < 334 ? "打开压缩包，或拖入文件新建压缩包" : "拖入压缩包即可打开，拖入其他文件或文件夹即可压缩" );
    }
};

class RecentRowWidget final : public QWidget
{
    QIcon fileIcon;
    QString name, directory, bytes, timestamp;
    bool available;

public:
    RecentRowWidget ( const QString& path, bool exists, qint64 size, const QDateTime& modified, QWidget* parent )
        : QWidget ( parent )
        , fileIcon ( entryIcon ( path, false, 20 ) )
        , name ( QFileInfo ( path ).fileName () )
        , directory ( QDir::toNativeSeparators ( QFileInfo ( path ).absolutePath () ) )
        , bytes ( exists ? formatSize ( size ) : QStringLiteral ( "不存在" ) )
        , timestamp ( modified.toString ( "yyyy-MM-dd HH:mm" ) )
        , available ( exists )
    {
        setAttribute ( Qt::WA_TransparentForMouseEvents );
    }

    void paintEvent ( QPaintEvent* ) override
    {
        // Reserve space for the filename first. On narrow windows the timestamp
        // and then the size can drop out; keep the missing-file warning visible.
        const auto& c = colors ();
        QPainter p ( this );
        fileIcon.paint ( &p, QRect ( 10, ( height () - 20 ) / 2, 20, 20 ) );
        p.setPen ( c.subdued );
        constexpr int left = 42;
        int end = width () - 12;
        auto detail = [ & ] ( const QString& text, int room )
        {
            if ( text.isEmpty () || end - left < room )
                return;
            const int w = fontMetrics ().horizontalAdvance ( text ) + 4;
            p.drawText ( QRect ( end - w, 0, w, height () ), Qt::AlignVCenter | Qt::AlignRight, text );
            end -= w + 20;
        };
        detail ( timestamp, 436 );
        detail ( bytes, available ? 250 : 100 );
        const int space = std::max ( 0, end - left );
        auto font = this->font ();
        font.setPixelSize ( 12 );
        p.setFont ( font );
        p.drawText ( QRect ( left, height () / 2, space, 21 ), Qt::AlignVCenter,
                     p.fontMetrics ().elidedText ( directory, Qt::ElideMiddle, space ) );
        font = this->font ();
        font.setWeight ( QFont::Medium );
        p.setFont ( font );
        p.setPen ( available ? c.text : c.subdued );
        p.drawText ( QRect ( left, height () / 2 - 21, space, 21 ), Qt::AlignVCenter,
                     p.fontMetrics ().elidedText ( name, Qt::ElideMiddle, space ) );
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

QColor accentInk ()
{
    // A user-selected accent may be very light or very dark.
    const auto linear = [] ( double s ) { return s <= .04045 ? s / 12.92 : std::pow ( ( s + .055 ) / 1.055, 2.4 ); };
    const auto& c = scheme.accent;
    const double y = .2126 * linear ( c.redF () ) + .7152 * linear ( c.greenF () ) + .0722 * linear ( c.blueF () );
    // Choose the higher contrast of black and white for the action label.
    return y >= .17913 ? QColor ( Qt::black ) : QColor ( Qt::white );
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

void drawFolderHighlight ( QPainter& p, const QRect& row, bool selected )
{
    const auto area = QRectF ( row ).adjusted ( 0, 1, 0, -1 );
    p.save ();
    p.setRenderHint ( QPainter::Antialiasing );
    p.setPen ( Qt::NoPen );
    p.setBrush ( selected ? colors ().selected : colors ().hover );
    p.drawRoundedRect ( area, 6, 6 );
    if ( selected )
    {
        p.setBrush ( colors ().accent );
        p.drawRoundedRect ( QRectF ( area.left (), area.center ().y () - 7, 3, 14 ), 1.5, 1.5 );
    }
    p.restore ();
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
    uiFont.setFamilies ( { "Segoe UI Variable Text", "Segoe UI", "Microsoft YaHei UI" } );
    uiFont.setPixelSize ( 13 );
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
        scheme = Colors{ QColor ( "#202125" ), QColor ( "#27282D" ), QColor ( "#303137" ),
                         QColor ( "#F4F5F7" ), QColor ( "#B0B5C0" ), QColor ( "#3D3F46" ),
                         QColor ( "#383A42" ), QColor ( "#91C2FF" ), QColor ( "#304664" ),
                         true, QColor ( "#41444D" ) };
    else
        scheme = Colors{ QColor ( "#F4F5F8" ), QColor ( "#FFFFFF" ), QColor ( "#FFFFFF" ),
                         QColor ( "#191D25" ), QColor ( "#596273" ), QColor ( "#DFE2E8" ),
                         QColor ( "#E8ECF2" ), QColor ( "#175FCC" ), QColor ( "#DFECFF" ),
                         false, QColor ( "#DCE2EC" ) };
    if ( QColor accent ( prefs.get ( "accent" ).toString () ); accent.isValid () )
    {
        scheme.accent = accent;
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
    pal.setColor ( QPalette::AlternateBase, dark ? QColor ( "#2A2B30" ) : QColor ( "#F9FAFC" ) );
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
        pal.setColor ( QPalette::Disabled, role, dark ? QColor ( "#838793" ) : QColor ( "#8D94A1" ) );
    qApp->setPalette ( pal );

    QPixmapCache::clear ();

    QString css = R"(
QDialog, QMainWindow { background: @bg; }
QLabel { color: @text; }
QLabel:disabled { color: @disabled; }
QMenuBar { background: @bg; padding: 1px 6px; spacing: 1px; border: none; }
QMenuBar::item { background: transparent; padding: 2px 8px; border-radius: 5px; }
QMenuBar::item:selected, QMenuBar::item:pressed { background: @hover; }
QMenu { background: @popup; color: @text; border: 1px solid @line; padding: 5px; border-radius: 9px; }
QMenu::item { padding: 6px 26px 6px 18px; border-radius: 5px; }
QMenu::item:selected { background: @hover; color: @text; }
QMenu::icon { padding-left: 5px; }
QMenu::item:disabled { color: @disabled; }
QMenu::separator { height: 1px; background: @line; margin: 4px 6px; }
QToolTip { background: @raised; color: @text; border: 1px solid @line; border-radius: 6px; padding: 5px 9px; }
QPushButton { border-radius: 6px; border: 1px solid @control; background: @raised; color: @text; min-height: 27px; padding: 2px 13px; }
QPushButton:hover { background: @hover; border-color: @lineStrong; }
QPushButton:pressed { background: @pressed; }
QPushButton:focus, QToolButton:focus { border: 1px solid @accent; }
QPushButton[primary="true"]:focus { border-color: @ink; }
QPushButton:disabled { background: @bg; border-color: @line; color: @disabled; }
QPushButton[primary="true"] { background: @accent; border: 1px solid @accent; color: @ink; font-weight: 600; }
QPushButton[primary="true"]:hover { background: @lighter; border-color: @lighter; }
QPushButton[primary="true"]:pressed { background: @darker; border-color: @darker; }
QPushButton[primary="true"]:disabled { background: @hover; border: 1px solid @line; color: @disabled; font-weight: 400; }
QToolButton { background: transparent; border: 1px solid transparent; padding: 4px 6px; border-radius: 6px; color: @text; }
QToolButton:hover { background: @hover; }
QToolButton:pressed { background: @pressed; }
QToolButton:checked { background: @selected; color: @accent; }
QToolButton:disabled { color: @disabled; }
QLineEdit, QPlainTextEdit, QTextEdit, QSpinBox, QComboBox {
    background: @field; border: 1px solid @control; border-radius: 6px; padding: 5px 9px; color: @text;
    selection-background-color: @selected; selection-color: @text;
}
QLineEdit:hover, QPlainTextEdit:hover, QTextEdit:hover, QSpinBox:hover, QComboBox:hover { border-color: @lineStrong; }
QLineEdit:focus, QPlainTextEdit:focus, QTextEdit:focus, QSpinBox:focus, QComboBox:focus { border-color: @accent; }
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
QCheckBox::indicator, QRadioButton::indicator { width: 16px; height: 16px; }
QScrollBar:vertical { background: transparent; width: 12px; border: none; margin: 4px 1px; }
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
        .replace ( "@control", dark ? "#474951" : "#D5D9E2" )
        .replace ( "@popup", dark ? "#2A2B30" : "#FFFFFF" )
        .replace ( "@raised", c.raised.name () )
        .replace ( "@alt", dark ? "#2A2B30" : "#F9FAFC" )
        .replace ( "@text", c.text.name () )
        .replace ( "@muted", c.subdued.name () )
        .replace ( "@disabled", dark ? "#838793" : "#8D94A1" )
        .replace ( "@lineStrong", dark ? "#666976" : "#A7AFBD" )
        .replace ( "@line", c.line.name () )
        .replace ( "@hover", c.hover.name () )
        .replace ( "@pressed", c.pressed.name () )
        .replace ( "@selected", c.selected.name () )
        .replace ( "@accent", c.accent.name () )
        .replace ( "@ink", accentInk ().name () )
        .replace ( "@lighter", c.accent.lighter ( 107 ).name () )
        .replace ( "@darker", c.accent.darker ( 109 ).name () )
        .replace ( "@scroll", dark ? "#63666E" : "#AFB6C1" )
        .replace ( "@track", dark ? "#41454D" : "#E1E6EF" );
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
    std::function<void ( const QString& )> openRecent,
    QAction* settingsAction
)
    : prefs ( options )
    , openFileCallback ( std::move ( openRecent ) )
{
    setObjectName ( "startPage" );
    auto* root = new QHBoxLayout ( this );
    root->setContentsMargins ( 20, 10, 12, 12 );
    root->setSpacing ( 20 );
    auto* tools = new QWidget;
    tools->setSizePolicy ( QSizePolicy::Preferred, QSizePolicy::Expanding );
    tools->setMinimumWidth ( 224 );
    tools->setMaximumWidth ( 290 );
    root->addWidget ( tools, 1 );
    auto* rail = new QVBoxLayout ( tools );
    rail->setContentsMargins ( 0, 18, 0, 6 );
    rail->setSpacing ( 4 );
    auto* brand = new QHBoxLayout;
    brand->setContentsMargins ( 9, 0, 0, 0 );
    brand->setSpacing ( 12 );
    auto* mark = new QLabel;
    mark->setFixedSize ( 42, 42 );
    const QPixmap appPix ( ":/astra/app.png" );
    const auto logo = appPix.isNull () ? icon ( Glyph::Zip, 42 ) : QIcon ( appPix );
    mark->setPixmap ( logo.pixmap ( QSize ( 42, 42 ), devicePixelRatioF () ) );
    brand->addWidget ( mark );
    auto* title = new QLabel ( "AstraZip" );
    auto brandFont = title->font ();
    brandFont.setPixelSize ( 24 );
    brandFont.setWeight ( QFont::DemiBold );
    title->setFont ( brandFont );
    brand->addWidget ( title );
    brand->addStretch ();
    rail->addLayout ( brand );
    rail->addSpacing ( 22 );
    open = new StartCommand ( this, Glyph::Open, "打开压缩包", openAction );
    create = new StartCommand ( this, Glyph::New, "新建压缩包", newAction );
    batch = new StartCommand ( this, Glyph::Extract, "批量解压", batchAction );
    open->setObjectName ( "startOpen" );
    create->setObjectName ( "startNew" );
    batch->setObjectName ( "startBatch" );
    rail->addWidget ( open );
    rail->addWidget ( create );
    rail->addWidget ( batch );
    rail->addStretch ();
    auto* footer = new QHBoxLayout;
    footer->setSpacing ( 4 );
    if ( settingsAction )
    {
        settings = new QPushButton ( "设置" );
        settings->setObjectName ( "startSettings" );
        settings->setIconSize ( QSize ( 18, 18 ) );
        settings->setToolTip ( settingsAction->shortcut ().toString () );
        settings->setCursor ( Qt::PointingHandCursor );
        connect ( settings, &QAbstractButton::clicked, settingsAction, &QAction::trigger );
        footer->addWidget ( settings );
    }

    recentCard = new QFrame;
    recentCard->setObjectName ( "startRecentCard" );
    auto* recLayout = new QVBoxLayout ( recentCard );
    recLayout->setContentsMargins ( 18, 16, 18, 14 );
    recLayout->setSpacing ( 6 );

    auto* recHead = new QHBoxLayout;
    recHead->setSpacing ( 8 );
    recentTitle = new QLabel ( "最近打开" );
    QFont rtf = recentTitle->font ();
    rtf.setPixelSize ( 17 );
    rtf.setWeight ( QFont::DemiBold );
    recentTitle->setFont ( rtf );
    recHead->addWidget ( recentTitle );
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
    recentList->setFrameShape ( QFrame::NoFrame );
    recentList->setVerticalScrollMode ( QAbstractItemView::ScrollPerPixel );
    recentList->setHorizontalScrollBarPolicy ( Qt::ScrollBarAlwaysOff );
    recentList->setContextMenuPolicy ( Qt::CustomContextMenu );
    recLayout->addWidget ( recentList );

    recentEmpty = new DropHint;
    recLayout->addWidget ( recentEmpty, 1 );
    dropTip = new QLabel ( "拖入压缩包以打开，拖入其他文件以压缩" );
    dropTip->setAlignment ( Qt::AlignCenter );
    dropTip->setObjectName ( "muted" );
    dropTip->setWordWrap ( true );
    recLayout->addWidget ( dropTip );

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
    root->addWidget ( recentCard, 2 );
    help = new QPushButton ( "帮助" );
    help->setObjectName ( "startHelp" );
    help->setIconSize ( { 18, 18 } );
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
    footer->addStretch ();
    rail->addLayout ( footer );

    // Explicit tab order: startOpen -> startNew must stay adjacent for keyboardStartPage test.
    setTabOrder ( open, create );
    setTabOrder ( create, batch );
    setTabOrder ( batch, recent );
    setTabOrder ( recent, clearRecent );
    setTabOrder ( clearRecent, recentList );
    if ( settings )
        setTabOrder ( recentList, settings );
    setTabOrder ( settings ? settings : static_cast<QWidget*> ( recentList ), help );

    applyTheme ();
    refreshRecent ();
}

void StartPage::refreshRecent ()
{
    if ( !recentCard || !recentList || !recentEmpty )
        return;
    const bool enabled = prefs && prefs->enabled ( "history", true );
    recentTitle->setVisible ( enabled );
    recent->setVisible ( enabled );
    clearRecent->setVisible ( enabled );
    recentList->clear ();
    const auto files = enabled ? prefs->recent () : QStringList{};
    for ( const auto& path : files )
    {
        const QFileInfo fi ( path );
        const bool      exists = fi.isFile ();
        auto*           item   = new QListWidgetItem ( recentList );
        item->setData ( Qt::UserRole, path );
        item->setToolTip ( QDir::toNativeSeparators ( path ) );
        item->setSizeHint ( QSize ( 0, 56 ) );
        item->setData ( Qt::AccessibleTextRole, fi.fileName () );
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
    dropTip->setVisible ( hasItems );
    if ( clearRecent )
        clearRecent->setEnabled ( hasItems );
}

void StartPage::applyTheme ()
{
    const auto& c = colors ();
    recentCard->setStyleSheet ( QString ( "QFrame#startRecentCard{background:%1;border:0;border-radius:12px;}" )
                                .arg ( c.field.name () ) );
    recentList->setStyleSheet ( QString (
        "QListWidget#startRecentList{background:transparent;border:none;outline:none;}"
        "QListWidget#startRecentList::item{border-radius:6px;margin:1px 0;}"
        "QListWidget#startRecentList::item:hover{background:%1;}"
        "QListWidget#startRecentList::item:selected{background:%2;}" )
            .arg ( c.hover.name (), c.selected.name () ) );
    recent->setIcon ( icon ( Glyph::Down, 14, c.subdued ) );
    help->setIcon ( icon ( Glyph::Info, 18, c.subdued ) );
    if ( settings )
        settings->setIcon ( icon ( Glyph::Tool, 18, c.subdued ) );
    const auto flat = QString (
        "QPushButton{background:transparent;border:1px solid transparent;color:%1;min-height:22px;padding:3px 9px;}"
        "QPushButton:hover{background:%2;color:%3;}QPushButton:pressed{background:%4;}"
        "QPushButton:focus{border-color:%5;}QPushButton:disabled{color:%6;}"
        "QPushButton#startHistory{padding:0;}" )
        .arg ( c.subdued.name (), c.hover.name (), c.text.name (), c.pressed.name (), c.accent.name (),
               palette ().color ( QPalette::Disabled, QPalette::Text ).name () );
    for ( auto* b : { help, settings, recent, static_cast<QAbstractButton*> ( clearRecent ) } )
        if ( b )
            b->setStyleSheet ( flat );
    update ();
}
} // namespace az
