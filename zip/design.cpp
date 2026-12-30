#include "design.h"

#include "archive.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QFileInfo>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QLibraryInfo>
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
#include <QTranslator>
#include <QTextEdit>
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
        // Fusion applies this margin on both sides of an item's icon and before its label.
        if ( metric == PM_FocusFrameHMargin && widget )
        {
            if ( widget->objectName () == "fileTable" )
                return 0;
            if ( widget->objectName () == "folderTree" )
                return 1;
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
            accent = accent.lighter ( 108 );
        QColor edge = scheme.dark ? QColor ( "#a6a6a6" ) : QColor ( "#777777" );
        if ( !enabled )
        {
            edge   = scheme.line;
            accent = scheme.line;
        }
        if ( element == PE_IndicatorCheckBox || element == PE_IndicatorRadioButton )
        {
            p->save ();
            p->setRenderHint ( QPainter::Antialiasing );
            QRectF box = QRectF ( opt->rect ).adjusted ( .65, .65, -.65, -.65 );
            p->setPen ( QPen ( on ? accent : edge, 1.1 ) );
            p->setBrush ( on ? accent : hover ? scheme.hover : scheme.bg );
            auto mark = accent.lightness () > 145 ? QColor ( "#162434" ) : QColor ( "#ffffff" );
            if ( element == PE_IndicatorCheckBox )
            {
                p->drawRoundedRect ( box, 3.2, 3.2 );
                if ( on )
                {
                    p->setPen ( QPen ( mark, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
                    p->setBrush ( Qt::NoBrush );
                    p->translate ( box.topLeft () );
                    p->scale ( box.width () / 14., box.height () / 14. );
                    p->drawPolyline ( QPolygonF{ { 3, 7.2 }, { 6, 10 }, { 11.2, 4.2 } } );
                }
            }
            else
            {
                p->drawEllipse ( box );
                if ( on )
                {
                    p->setPen ( Qt::NoPen );
                    p->setBrush ( mark );
                    p->drawEllipse ( box.center (), 3, 3 );
                }
            }
            p->restore ();
            return;
        }
        if ( element == PE_IndicatorBranch && !( opt->state & State_Children ) )
            return;
        if ( element == PE_IndicatorArrowDown || element == PE_IndicatorArrowUp || element == PE_IndicatorArrowRight
             || element == PE_IndicatorArrowLeft || element == PE_IndicatorBranch )
        {
            p->save ();
            p->setRenderHint ( QPainter::Antialiasing );
            p->setPen (
                QPen ( enabled ? scheme.subdued : scheme.line, 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin )
            );
            p->setBrush ( Qt::NoBrush );
            p->translate ( QRectF ( opt->rect ).center () );
            if ( element == PE_IndicatorArrowUp )
                p->rotate ( 180 );
            if ( element == PE_IndicatorArrowLeft )
                p->rotate ( 90 );
            if ( element == PE_IndicatorArrowRight
                 || ( element == PE_IndicatorBranch && !( opt->state & State_Open ) ) )
                p->rotate ( -90 );
            const auto size = std::min ( 1., opt->rect.width () / 10. );
            p->scale ( size, size );
            p->drawPolyline ( QPolygonF{ { -3.5, -1.7 }, { 0, 1.8 }, { 3.5, -1.7 } } );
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
void drawGlyph ( QPainter& p, Glyph g, const QColor& ink )
{
    p.setRenderHint ( QPainter::Antialiasing );
    const auto rounded = [ & ] ( qreal x, qreal y, qreal w, qreal h, qreal r )
    {
        p.drawRoundedRect ( QRectF ( x, y, w, h ), r, r );
    };
    const auto line = [ & ] ( qreal x, qreal y, qreal x2, qreal y2 )
    {
        p.drawLine ( QPointF ( x, y ), QPointF ( x2, y2 ) );
    };
    const auto pen = [ & ] ( qreal width = 2.0 )
    {
        p.setPen ( QPen ( ink, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
        p.setBrush ( Qt::NoBrush );
    };
    pen ();
    switch ( g )
    {
    case Glyph::Open:
    case Glyph::New:
    case Glyph::Extract:
    case Glyph::Zip:
    {
        p.setPen ( Qt::NoPen );
        p.setBrush ( ink );
        rounded ( 23, 4, 8, 24, 3 );
        p.setCompositionMode ( QPainter::CompositionMode_Clear );
        rounded ( 0, 0, 28, 32, 4 );
        p.setCompositionMode ( QPainter::CompositionMode_SourceOver );
        rounded ( 0, 1, 26, 30, 3 );
        p.setCompositionMode ( QPainter::CompositionMode_Clear );
        if ( g == Glyph::New || g == Glyph::Zip )
        {
            rounded ( 10.5, 4, 5, 8, 2.5 );
            p.setCompositionMode ( QPainter::CompositionMode_SourceOver );
            rounded ( 12, 5.5, 2, 3.7, 1 );
            p.setCompositionMode ( QPainter::CompositionMode_Clear );
            for ( int i = 0; i < 6; ++i )
                rounded ( i % 2 ? 10 : 13, 13 + i * 2, 3.1, 2, .35 );
        }
        else
        {
            pen ( 2.2 );
            if ( g == Glyph::Open )
            {
                line ( 8.5, 16, 17.5, 16 );
                line ( 14.5, 13, 17.5, 16 );
                line ( 14.5, 19, 17.5, 16 );
            }
            else
            {
                line ( 13, 10.5, 13, 20 );
                line ( 9, 16, 13, 20 );
                line ( 17, 16, 13, 20 );
            }
        }
        p.setCompositionMode ( QPainter::CompositionMode_SourceOver );
        break;
    }
    case Glyph::Folder:
    case Glyph::ArchiveLocation:
    {
        p.setPen ( Qt::NoPen );
        p.setBrush ( QColor ( "#eda834" ) );
        rounded ( 1.5, 5, 15, 12, 2.4 );
        rounded ( 1.5, 8, 29, 19, 2.5 );
        p.setBrush ( QColor ( "#ffe7a1" ) );
        rounded ( 3.2, 9.5, 25.5, 12, 1.5 );
        QLinearGradient front ( 0, 11, 0, 27 );
        front.setColorAt ( 0, QColor ( "#ffd762" ) );
        front.setColorAt ( 1, QColor ( "#f5bc37" ) );
        p.setBrush ( front );
        rounded ( 1.5, 11.5, 29, 16, 2.5 );
        if ( g == Glyph::ArchiveLocation )
        {
            p.setBrush ( QColor ( "#397ec7" ) );
            rounded ( 15, 14, 16, 17, 3 );
            p.setBrush ( Qt::white );
            for ( int i = 0; i < 4; ++i )
                rounded ( i % 2 ? 20 : 23, 15 + i * 2, 3, 2, .3 );
            rounded ( 20.5, 24, 5, 5, 1.5 );
        }
        break;
    }
    case Glyph::Gallery:
        p.setPen ( Qt::NoPen );
        p.setBrush ( ink );
        rounded ( 3, 5, 26, 22, 3 );
        p.setCompositionMode ( QPainter::CompositionMode_Clear );
        p.drawEllipse ( QPointF ( 21, 11 ), 2.5, 2.5 );
        p.drawPolygon ( QPolygonF{ { 5, 24 }, { 12, 14 }, { 17, 20 }, { 20, 17 }, { 27, 24 } } );
        break;
    case Glyph::File:
    case Glyph::Picture:
    case Glyph::Video:
    case Glyph::Music:
    case Glyph::Text:
    {
        QPainterPath page;
        page.moveTo ( 7, 2 );
        page.lineTo ( 19, 2 );
        page.lineTo ( 27, 10 );
        page.lineTo ( 27, 28 );
        page.quadTo ( 27, 30, 25, 30 );
        page.lineTo ( 7, 30 );
        page.quadTo ( 5, 30, 5, 28 );
        page.lineTo ( 5, 4 );
        page.quadTo ( 5, 2, 7, 2 );
        p.setPen ( Qt::NoPen );
        p.setBrush ( ink );
        p.drawPath ( page );
        p.setBrush ( QColor ( 255, 255, 255, 145 ) );
        p.drawPolygon ( QPolygonF{ { 19, 2 }, { 27, 10 }, { 19, 10 } } );
        p.setPen ( QPen ( QColor ( "#ffffff" ), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
        if ( g == Glyph::Picture )
        {
            p.drawPolyline ( QPolygonF{ { 9, 23 }, { 14, 17 }, { 17, 20 }, { 20, 18 }, { 23, 22 } } );
            p.drawEllipse ( QPointF ( 19, 14 ), 1.3, 1.3 );
        }
        else if ( g == Glyph::Music )
        {
            p.drawEllipse ( QPointF ( 13, 22 ), 3, 2.2 );
            line ( 16, 22, 16, 12 );
            line ( 16, 12, 21, 14 );
        }
        else if ( g == Glyph::Video )
        {
            p.setBrush ( Qt::white );
            p.drawPolygon ( QPolygonF{ { 13, 13 }, { 21, 18 }, { 13, 23 } } );
        }
        else
        {
            line ( 10, 14, 22, 14 );
            line ( 10, 18, 22, 18 );
            line ( 10, 22, 18, 22 );
        }
        break;
    }
    case Glyph::Add:
        rounded ( 4, 4, 24, 24, 4 );
        line ( 16, 10, 16, 22 );
        line ( 10, 16, 22, 16 );
        break;
    case Glyph::Delete:
        line ( 5, 8, 27, 8 );
        rounded ( 12, 4, 8, 4, 1.5 );
        p.drawPolyline ( QPolygonF{ { 8, 8 }, { 9, 28 }, { 23, 28 }, { 24, 8 } } );
        line ( 13, 13, 13, 23 );
        line ( 19, 13, 19, 23 );
        break;
    case Glyph::Test:
        rounded ( 6, 3, 20, 26, 3 );
        line ( 10, 16, 15, 21 );
        line ( 15, 21, 22, 12 );
        break;
    case Glyph::Scan:
    {
        QPainterPath shield;
        shield.moveTo ( 16, 2 );
        shield.lineTo ( 28, 7 );
        shield.lineTo ( 27, 17 );
        shield.quadTo ( 26, 24, 16, 30 );
        shield.quadTo ( 6, 24, 5, 17 );
        shield.lineTo ( 4, 7 );
        shield.closeSubpath ();
        p.drawPath ( shield );
        line ( 10, 15, 15, 20 );
        line ( 15, 20, 22, 11 );
        break;
    }
    case Glyph::Codepage:
    {
        p.setFont ( QFont ( "Segoe UI", 13, QFont::Bold ) );
        p.drawText ( QRectF ( 0, 0, 19, 22 ), Qt::AlignCenter, "A" );
        line ( 15, 13, 29, 13 );
        line ( 22, 10, 22, 13 );
        QPainterPath f;
        f.moveTo ( 26, 13 );
        f.quadTo ( 25, 22, 14, 28 );
        f.moveTo ( 18, 17 );
        f.quadTo ( 20, 24, 30, 28 );
        p.drawPath ( f );
        break;
    }
    case Glyph::View:
        for ( int i = 0; i < 3; ++i )
        {
            rounded ( 3, 5 + 8 * i, 4, 4, 1 );
            line ( 11, 7 + 8 * i, 28, 7 + 8 * i );
        }
        break;
    case Glyph::Close:
    case Glyph::Stop:
        pen ( 2.6 );
        line ( 7, 7, 25, 25 );
        line ( 7, 25, 25, 7 );
        break;
    case Glyph::Up:
        line ( 16, 4, 16, 28 );
        line ( 6, 14, 16, 4 );
        line ( 26, 14, 16, 4 );
        break;
    case Glyph::Back:
        line ( 5, 16, 26, 16 );
        line ( 5, 16, 14, 7 );
        line ( 5, 16, 14, 25 );
        break;
    case Glyph::Next:
        line ( 27, 16, 6, 16 );
        line ( 27, 16, 18, 7 );
        line ( 27, 16, 18, 25 );
        break;
    case Glyph::Down:
        pen ( 2.9 );
        line ( 7, 12, 16, 20 );
        line ( 16, 20, 25, 12 );
        break;
    case Glyph::Arrow:
        line ( 11, 6, 21, 16 );
        line ( 21, 16, 11, 26 );
        break;
    case Glyph::Info:
        p.drawEllipse ( QPointF ( 16, 16 ), 13, 13 );
        line ( 16, 14, 16, 23 );
        line ( 16, 9, 16, 9.6 );
        break;
    case Glyph::Lock:
        rounded ( 6, 13, 20, 15, 3 );
        p.drawArc ( QRectF ( 10, 3, 12, 19 ), 0, 180 * 16 );
        line ( 16, 19, 16, 22 );
        break;
    case Glyph::Find:
        p.drawEllipse ( QPointF ( 13, 13 ), 9, 9 );
        line ( 20, 20, 28, 28 );
        break;
    case Glyph::Desktop:
    case Glyph::Computer:
    {
        const bool desktop = g == Glyph::Desktop;
        p.setPen ( Qt::NoPen );
        p.setBrush ( QColor ( "#8499a9" ) );
        if ( !desktop )
        {
            rounded ( 13, 22, 6, 5, 1 );
            rounded ( 8, 27, 16, 2, 1 );
        }
        p.setBrush ( QColor ( "#405568" ) );
        rounded ( 1, desktop ? 3 : 4, 30, desktop ? 26 : 20, 2.5 );
        QLinearGradient glass ( 0, 5, 25, 26 );
        glass.setColorAt ( 0, QColor ( desktop ? "#46e6e3" : "#34d6eb" ) );
        glass.setColorAt ( 1, QColor ( desktop ? "#0e66cd" : "#1371ab" ) );
        p.setBrush ( glass );
        rounded ( 2, desktop ? 4 : 5, 28, desktop ? 24 : 17, 1.8 );
        if ( desktop )
        {
            p.setBrush ( QColor ( 255, 255, 255, 215 ) );
            for ( int i = 0; i < 3; ++i )
                rounded ( 4, 6 + i * 6, 3, 3, .6 );
            p.setBrush ( QColor ( 8, 56, 131, 160 ) );
            rounded ( 2, 25, 28, 3, .9 );
        }
        break;
    }
    case Glyph::Documents:
        p.setPen ( Qt::NoPen );
        p.setBrush ( ink );
        rounded ( 4, 10, 17, 19, 2 );
        p.drawPolygon ( QPolygonF{ { 10, 3 }, { 21, 3 }, { 28, 10 }, { 28, 23 }, { 23, 23 }, { 23, 8 }, { 10, 8 } } );
        p.setCompositionMode ( QPainter::CompositionMode_Clear );
        rounded ( 8, 15, 9, 2, 1 );
        rounded ( 8, 20, 7, 2, 1 );
        break;
    case Glyph::Panel:
        p.setPen ( Qt::NoPen );
        p.setBrush ( ink );
        rounded ( 2, 4, 28, 6, 2 );
        rounded ( 2, 12, 8, 16, 1.5 );
        rounded ( 12, 12, 18, 16, 1.5 );
        break;
    case Glyph::Shield:
    {
        QPainterPath shield;
        shield.moveTo ( 16, 2 );
        shield.lineTo ( 29, 7 );
        shield.lineTo ( 28, 17 );
        shield.quadTo ( 27, 24, 16, 30 );
        shield.quadTo ( 5, 24, 4, 17 );
        shield.lineTo ( 3, 7 );
        shield.closeSubpath ();
        p.fillPath ( shield, ink );
        break;
    }
    case Glyph::Photos:
    {
        p.setPen ( Qt::NoPen );
        QLinearGradient sky ( 0, 3, 0, 29 );
        sky.setColorAt ( 0, QColor ( "#4cc3ff" ) );
        sky.setColorAt ( 1, QColor ( "#2368cb" ) );
        p.setBrush ( sky );
        rounded ( 2, 3, 28, 26, 3 );
        p.setBrush ( QColor ( "#fdf2bb" ) );
        p.drawEllipse ( QPointF ( 21, 10 ), 3.3, 3.3 );
        p.setBrush ( QColor ( "#abcff8" ) );
        p.drawPolygon ( QPolygonF{ { 5, 25 }, { 12, 15 }, { 21, 25 } } );
        p.setBrush ( QColor ( "#ffffff" ) );
        p.drawPolygon ( QPolygonF{ { 10, 25 }, { 19, 14 }, { 27, 25 } } );
        break;
    }
    case Glyph::Globe:
        p.drawEllipse ( QPointF ( 16, 16 ), 13, 13 );
        p.drawEllipse ( QPointF ( 16, 16 ), 6, 13 );
        line ( 5, 11, 27, 11 );
        line ( 5, 21, 27, 21 );
        break;
    case Glyph::Sliders:
        for ( int i = 0; i < 3; ++i )
        {
            const int x = i == 1 ? 21 : 10, y = 7 + i * 9;
            line ( 3, y, x - 3, y );
            p.drawEllipse ( QPointF ( x, y ), 2.8, 2.8 );
            line ( x + 3, y, 29, y );
        }
        break;
    case Glyph::Copy:
        rounded ( 10, 10, 18, 18, 2 );
        rounded ( 4, 4, 18, 18, 2 );
        break;
    case Glyph::Save:
        rounded ( 4, 4, 24, 24, 3 );
        rounded ( 10, 4, 12, 9, 1 );
        rounded ( 9, 18, 14, 10, 1 );
        break;
    case Glyph::Check:
        pen ( 2.6 );
        p.drawPolyline ( QPolygonF{ { 5, 16 }, { 12.5, 23.5 }, { 27, 8.5 } } );
        break;
    case Glyph::Pause:
        pen ( 4 );
        line ( 11, 7, 11, 25 );
        line ( 21, 7, 21, 25 );
        break;
    case Glyph::Star:
        p.drawPolygon (
            QPolygonF{
                { 16, 3 },
                { 20, 12 },
                { 29, 13 },
                { 22, 20 },
                { 24, 29 },
                { 16, 24 },
                { 8, 29 },
                { 10, 20 },
                { 3, 13 },
                { 12, 12 }
            }
        );
        break;
    case Glyph::Maximize:
        rounded ( 4, 4, 24, 24, 1 );
        break;
    case Glyph::Rotate:
        p.drawArc ( QRectF ( 5, 5, 22, 22 ), 80 * 16, 285 * 16 );
        line ( 16, 1, 21, 6 );
        line ( 21, 6, 16, 11 );
        break;
    case Glyph::Tool:
        p.setPen ( Qt::NoPen );
        p.setBrush ( ink );
        p.drawEllipse ( QPointF ( 16, 16 ), 12, 12 );
        p.save ();
        p.translate ( 16, 16 );
        for ( int i = 0; i < 8; ++i )
        {
            rounded ( -3, -15, 6, 6, 1.5 );
            p.rotate ( 45 );
        }
        p.restore ();
        p.setCompositionMode ( QPainter::CompositionMode_Clear );
        p.drawEllipse ( QPointF ( 16, 16 ), 5, 5 );
        break;
    }
}

class Tile final : public QAbstractButton
{
    Glyph shape;
    bool  keyboardFocus = false;

public:
    Tile ( QWidget* parent, Glyph g, const QString& name )
        : QAbstractButton ( parent )
        , shape ( g )
    {
        setText ( name );
        setFocusPolicy ( Qt::StrongFocus );
        setCursor ( Qt::PointingHandCursor );
        setAccessibleName ( name );
    }

protected:
    bool event ( QEvent* event ) override
    {
        // The archive's Return and Space shortcuts must not consume a focused tile's keys.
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
    }
    void paintEvent ( QPaintEvent* ) override
    {
        QPainter p ( this );
        p.setRenderHint ( QPainter::Antialiasing );
        const bool      dark   = colors ().dark;
        const bool      small  = shape == Glyph::Info || shape == Glyph::Down;
        const bool      focus  = keyboardFocus && hasFocus ();
        const bool      hover  = underMouse () || focus;
        const bool      active = isDown ();
        const int       radius = small ? 10 : 14;
        QColor          bg     = dark ? QColor (
                                            246,
                                            248,
                                            255,
                                            active  ? 18
                                            : hover ? 38
                                                    : 23
                                        )
                                      : QColor (
                                            255,
                                            255,
                                            255,
                                            active  ? 120
                                            : hover ? 255
                                                    : 210
                                        );
        QLinearGradient edge ( 0, 0, width (), height () );
        edge.setColorAt ( 0, QColor ( 255, 255, 255, dark ? 28 : 200 ) );
        edge.setColorAt ( 1, QColor ( 255, 255, 255, 4 ) );
        if ( shape != Glyph::Down || hover )
        {
            p.setBrush ( bg );
            p.setPen ( focus ? QPen ( colors ().accent, 1.1 ) : QPen ( QBrush ( edge ), 1 ) );
            p.drawRoundedRect (
                QRectF ( .6, .6, width () - 1.2, height () - 1.2 + ( shape == Glyph::Info ? 11 : 0 ) ),
                radius,
                radius
            );
        }
        const auto color = dark ? QColor ( "#d5d6d9" ) : QColor ( "#373d48" );
        p.setPen ( dark ? QColor ( "#fafafa" ) : QColor ( "#202329" ) );
        if ( active )
            p.translate ( 0, 1 );
        if ( shape == Glyph::Info )
        {
            az::icon ( Glyph::Info, 17, color ).paint ( &p, 7, 7, 17, 17 );
            p.drawText ( QRect ( 26, 0, 53, 30 ), Qt::AlignCenter, "帮助页面" );
            az::icon ( Glyph::Down, 12, colors ().subdued ).paint ( &p, 84, 9, 12, 12 );
        }
        else if ( shape == Glyph::Down )
        {
            az::icon ( shape, 15, color ).paint ( &p, ( width () - 15 ) / 2, ( height () - 15 ) / 2, 15, 15 );
        }
        else
        {
            az::icon ( shape, 32, color ).paint ( &p, ( width () - 32 ) / 2, 27, 32, 32 );
            p.drawText ( QRect ( 0, 62, width (), 24 ), Qt::AlignCenter, text () );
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
    : name ( name ), readOnly ( readOnly )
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
    plain = nullptr;
    rich = nullptr;
    auto setup = [this, &text] ( auto* editor ) {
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
        // A ZIP comment has no markup. Never interpret it as HTML or insert
        // rich clipboard objects whose contents cannot be saved in the file.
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
    p.setPen ( QPen ( isEnabled () ? scheme.text : scheme.line, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
    p.translate ( width () - 13., height () / 2. );
    p.drawPolyline ( QPolygonF{ { -3.7, -1.8 }, { 0, 1.9 }, { 3.7, -1.8 } } );
}
void SpinBox::paintEvent ( QPaintEvent* event )
{
    QSpinBox::paintEvent ( event );
    QPainter p ( this );
    p.setRenderHint ( QPainter::Antialiasing );
    p.setPen ( QPen ( isEnabled () ? scheme.text : scheme.line, 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
    p.translate ( width () - 12., height () / 2. );
    p.drawPolyline ( QPolygonF{ { -3, -3.5 }, { 0, -6.5 }, { 3, -3.5 } } );
    p.drawPolyline ( QPolygonF{ { -3, 3.5 }, { 0, 6.5 }, { 3, 3.5 } } );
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
    qApp->setFont ( QFont ( "Microsoft YaHei UI", 9 ) );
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
    scheme =
        dark
            ? Colors{ "#202020", "#191919", "#2d2d2d", "#f0f0f0", "#b8b8b8", "#414141", "#353535", "#70b8ff", "#23496e", true }
            : Colors{
                  "#f5f5f5",
                  "#ffffff",
                  "#ffffff",
                  "#202020",
                  "#5e5e5e",
                  "#d9d9d9",
                  "#e8e8e8",
                  "#116dcc",
                  "#d5e9ff",
                  false
              };
    if ( QColor accent ( prefs.get ( "accent" ).toString () ); accent.isValid () )
        scheme.accent = accent;
    const auto& c   = scheme;
    auto        pal = qApp->palette ();
    pal.setColor ( QPalette::Window, c.bg );
    pal.setColor ( QPalette::WindowText, c.text );
    pal.setColor ( QPalette::Base, c.field );
    pal.setColor ( QPalette::AlternateBase, c.raised );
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
        pal.setColor ( QPalette::Disabled, role, dark ? QColor ( "#737373" ) : QColor ( "#aaa" ) );
    qApp->setPalette ( pal );
    QString css = R"(
QMenuBar {background:@bg; padding:0; spacing:0px;}
QMenuBar::item {background:transparent; padding:2px 7px; min-height:18px;}
QMenuBar::item:selected, QMenuBar::item:pressed {background:@hover;}
QMenu {background:@raised; border:1px solid @line; padding:5px; border-radius:9px;}
QMenu::item {padding:5px 48px 5px 24px; border-radius:4px;}
QMenu::item:selected {background:@hover;}
QMenu::separator {height:1px; background:@line; margin:4px 3px;}
QToolTip {background:@raised; color:@text; border:1px solid @line; padding:4px 8px;}
QPushButton {border-radius:5px; border:1px solid @line; background:@raised; min-height:25px; padding:1px 12px;}
QPushButton:hover,QToolButton:hover {background:@hover;}
QPushButton:focus {border:1px solid @accent;}
QPushButton:pressed,QToolButton:pressed,QToolButton:checked {background:@selected;}
QPushButton[primary="true"] {background:@accent; border:1px solid @accent; color:@ink;}
QPushButton[primary="true"]:hover {background:@lighter;}
QPushButton[primary="true"]:pressed {background:@darker;}
QPushButton[primary="true"]:disabled {background:@raised; border:1px solid @line; color:@muted;}
QToolButton {background:transparent; border:0; padding:4px 5px; border-radius:4px;}
QLineEdit, QPlainTextEdit, QTextEdit, QSpinBox, QComboBox {background:@raised; border:1px solid @line; border-bottom-color:@muted; border-radius:5px; padding:4px 6px;}
QLineEdit:focus,QPlainTextEdit:focus,QTextEdit:focus,QSpinBox:focus,QComboBox:focus {border-bottom:2px solid @accent;}
QSpinBox {padding-right:22px;}
QSpinBox::up-button,QSpinBox::down-button {width:19px; border:0; background:transparent; border-radius:3px;}
QSpinBox::up-button:hover,QSpinBox::down-button:hover {background:@hover;}
QSpinBox::up-arrow,QSpinBox::down-arrow,QComboBox::down-arrow {image:none; width:0; height:0;}
QComboBox::drop-down {border:0px; width:22px; padding-right:2px;}
QComboBox QAbstractItemView {border-radius:7px; padding:0 3px; background:@raised;}
QComboBox QAbstractItemView::item {padding:5px; border-radius:4px;}
QAbstractItemView {outline:none; border:1px solid @line; border-radius:5px; background:@field; selection-background-color:@selected; selection-color:@text;}
QAbstractItemView::item:hover:!selected {background:@hover;}
QHeaderView::section {background:@bg; border:none; border-bottom:1px solid @line; border-right:1px solid @line; padding:4px 7px;}
QHeaderView::section:hover {background:@hover;}
QSplitter::handle {background:@line;}
QGroupBox {border:1px solid @line; border-radius:4px; margin-top:9px; padding:8px 6px 4px;}
QGroupBox::title {subcontrol-origin:margin; left:9px; padding:0px 4px;}
QCheckBox,QRadioButton {spacing:6px; min-height:20px;}
QCheckBox::indicator,QRadioButton::indicator {width:14px; height:14px;}
QScrollBar:vertical {background:@field; width:12px; border:none; margin:2px 0;}
QScrollBar:horizontal {background:@field; height:12px; border:none; margin:0 2px;}
QComboBox QScrollBar:vertical {background:transparent; margin:4px 0;}
QScrollBar::handle:vertical {background:#88898c; border-radius:2px; min-height:25px; margin:0 4px;}
QScrollBar::handle:horizontal {background:#88898c; border-radius:2px; min-width:25px; margin:4px 0;}
QScrollBar::handle:vertical:hover {background:@muted; border-radius:3px; margin:0 3px;}
QScrollBar::handle:horizontal:hover {background:@muted; border-radius:3px; margin:3px 0;}
QScrollBar::add-line,QScrollBar::sub-line {width:0; height:0; background:transparent; border:none;}
QScrollBar::add-page,QScrollBar::sub-page {background:transparent;}
QAbstractScrollArea::corner {background:@field;}
QStatusBar {background:@bg; border-top:1px solid @line;}
QStatusBar::item {border:none;}
QProgressBar {background:@field; border:1px solid @line; border-radius:3px; text-align:center;}
QProgressBar::chunk {background:@accent; border-radius:2px;}
QLabel#muted {color:@muted;}
QLabel#link {color:@accent;}
QFrame#line {background:@line;}
)";
    css.replace ( "@bg", c.bg.name () )
        .replace ( "@field", c.field.name () )
        .replace ( "@raised", c.raised.name () )
        .replace ( "@text", c.text.name () )
        .replace ( "@muted", c.subdued.name () )
        .replace ( "@line", c.line.name () )
        .replace ( "@hover", c.hover.name () )
        .replace ( "@selected", c.selected.name () )
        .replace ( "@accent", c.accent.name () )
        .replace ( "@ink", c.accent.lightness () > 150 ? "#101217" : "#ffffff" )
        .replace ( "@lighter", c.accent.lighter ( 110 ).name () )
        .replace ( "@darker", c.accent.darker ( 112 ).name () );
    qApp->setStyleSheet ( css );
    for ( auto* top : QApplication::topLevelWidgets () )
        frameTheme ( top );
}

QIcon icon ( Glyph glyph, int size, QColor color )
{
    if ( !color.isValid () )
        color = scheme.text;
    const auto key = QString ( "AZ-%1-%2-%3" ).arg ( int ( glyph ) ).arg ( size ).arg ( color.rgba () );
    QPixmap    pix;
    if ( !QPixmapCache::find ( key, &pix ) )
    {
        pix = QPixmap ( size * 2, size * 2 );
        pix.fill ( Qt::transparent );
        QPainter p ( &pix );
        p.scale ( size / 16., size / 16. );
        drawGlyph ( p, glyph, color );
        p.end ();
        pix.setDevicePixelRatio ( 2 );
        QPixmapCache::insert ( key, pix );
    }
    return QIcon ( pix );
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
    auto   g = typeGlyph ( name, folder );
    QColor color ( "#a9b6c9" );
    if ( g == Glyph::Zip )
        color = "#258aff";
    if ( g == Glyph::Picture )
        color = "#30b489";
    if ( g == Glyph::Video )
        color = "#b294f0";
    if ( g == Glyph::Music )
        color = "#e86a90";
    if ( g == Glyph::Text )
        color = "#6197dd";
    return icon ( g, size, color );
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

StartPage::StartPage ( QAction* openAction, QAction* newAction, QMenu* history, QMenu* helpMenu )
{
    setAttribute ( Qt::WA_Hover );
    setAttribute ( Qt::WA_OpaquePaintEvent );
    setObjectName ( "startPage" );
    open   = new Tile ( this, Glyph::Open, "打开压缩文件" );
    create = new Tile ( this, Glyph::New, "新建压缩文件" );
    recent = new Tile ( this, Glyph::Down, "最近的文件" );
    help   = new Tile ( this, Glyph::Info, "帮助页面" );
    open->setObjectName ( "startOpen" );
    create->setObjectName ( "startNew" );
    recent->setObjectName ( "startHistory" );
    help->setObjectName ( "startHelp" );
    open->setToolTip ( "打开压缩文件  Ctrl+O" );
    create->setToolTip ( "新建压缩文件  Ctrl+N" );
    recent->setToolTip ( "最近的文件" );
    connect ( open, &QAbstractButton::clicked, openAction, &QAction::trigger );
    connect ( create, &QAbstractButton::clicked, newAction, &QAction::trigger );
    connect (
        recent,
        &QAbstractButton::clicked,
        this,
        [ =, this ]
        {
            history->popup ( recent->mapToGlobal ( QPoint{ 0, recent->height () } ) );
        }
    );
    connect (
        help,
        &QAbstractButton::clicked,
        this,
        [ =, this ]
        {
            helpMenu->popup ( help->mapToGlobal ( QPoint{ 0, 0 } ) - QPoint ( 0, helpMenu->sizeHint ().height () ) );
        }
    );
}
void StartPage::resizeEvent ( QResizeEvent* )
{
    const int x = width () / 2, y = height () / 2 - 74;
    open->setGeometry ( x - 160, y, 152, 110 );
    create->setGeometry ( x + 8, y, 152, 110 );
    recent->setGeometry ( x - 108, y + 111, 48, 28 );
    help->setGeometry ( x - 52, height () - 31, 104, 31 );
}
void StartPage::paintEvent ( QPaintEvent* )
{
    QPainter        p ( this );
    QLinearGradient fill ( 0, 0, width () * .3, height () );
    if ( scheme.dark )
    {
        fill.setColorAt ( 0, QColor ( "#272b35" ) );
        fill.setColorAt ( .28, QColor ( "#252a35" ) );
        fill.setColorAt ( .65, QColor ( "#1b1e26" ) );
        fill.setColorAt ( 1, QColor ( "#171a21" ) );
    }
    else
    {
        fill.setColorAt ( 0, QColor ( "#eff3fd" ) );
        fill.setColorAt ( 1, QColor ( "#d9e6fa" ) );
    }
    p.fillRect ( rect (), fill );
    QRadialGradient shadow ( width () * .48, height () * .67, width () * .55 );
    shadow.setColorAt ( 0, scheme.dark ? QColor ( 0, 0, 5, 90 ) : QColor ( 255, 255, 255, 130 ) );
    shadow.setColorAt ( 1, Qt::transparent );
    p.fillRect ( rect (), shadow );
    if ( rect ().contains ( glowCenter ) )
    {
        QRadialGradient glow ( glowCenter, glowRadius );
        glow.setColorAt ( 0, QColor ( 0, 119, 247, 68 ) );
        glow.setColorAt ( 1, QColor ( 0, 119, 247, 0 ) );
        p.fillRect ( rect (), glow );
    }
}
bool StartPage::event ( QEvent* event )
{
    if ( event->type () == QEvent::HoverMove || event->type () == QEvent::HoverEnter
         || event->type () == QEvent::HoverLeave )
    {
        // Hover events also propagate across the buttons. Invalidate only the two
        // glow footprints, using local coordinates even on compositors without a global cursor.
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
