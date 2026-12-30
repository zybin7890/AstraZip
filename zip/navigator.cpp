#include "navigator.h"

#include "zip_index.h"

#include <algorithm>
#include <QAbstractButton>
#include <QAction>
#include <QBuffer>
#include <QCollator>
#include <QContextMenuEvent>
#include <QFileInfo>
#include <QHeaderView>
#include <QImageReader>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QStyleOptionHeader>
#include <QTableView>
#include <QtConcurrentRun>
#include <QTextLayout>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <type_traits>

namespace az
{
namespace
{
QString grouped ( qint64 number )
{
    return number >= 0 ? QLocale ( QLocale::English ).toString ( number ) : QString{};
}
bool isPicture ( const QString& name )
{
    return QStringLiteral ( " jpg jpeg png webp bmp gif avif tiff tif ico " )
        .contains ( " " + name.section ( '.', -1 ).toLower () + " " );
}
// Keep native hit testing, section movement, keyboard sorting and header menus.
// Paint a crisp trailing chevron on the active sorted column without colliding with text.
class ArchiveHeader final : public QHeaderView
{
public:
    explicit ArchiveHeader ( QWidget* parent )
        : QHeaderView ( Qt::Horizontal, parent )
    {
    }

protected:
    void initStyleOptionForIndex ( QStyleOptionHeader* opt, int index ) const override
    {
        QHeaderView::initStyleOptionForIndex ( opt, index );
        opt->sortIndicator = QStyleOptionHeader::None;
    }
    void paintSection ( QPainter* p, const QRect& area, int index ) const override
    {
        const bool sorted = isSortIndicatorShown () && index == sortIndicatorSection ();
        p->save ();
        QStyleOptionHeader opt;
        initStyleOptionForIndex ( &opt, index );
        opt.rect = area;
        style ()->drawControl ( QStyle::CE_HeaderSection, &opt, p, this );
        // Draw text manually with clean trailing clearance when sort chevron is visible.
        QRect textRect = area.adjusted ( 10, 0, sorted ? -22 : -10, 0 );
        QFont f        = font ();
        f.setWeight ( sorted ? QFont::DemiBold : QFont::Medium );
        p->setFont ( f );
        p->setPen ( sorted ? colors ().text : colors ().subdued );
        const QString label = opt.text;
        const auto    align = Qt::Alignment ( opt.textAlignment );
        const QString elided =
            p->fontMetrics ().elidedText ( label, Qt::ElideRight, std::max ( 0, textRect.width () ) );
        p->drawText ( textRect, align | Qt::AlignVCenter, elided );
        // Subtle vertical column hairline
        p->setPen ( colors ().dark ? QColor ( 255, 255, 255, 14 ) : QColor ( 0, 0, 0, 16 ) );
        p->drawLine ( area.right (), area.top () + 6, area.right (), area.bottom () - 6 );
        p->restore ();

        if ( !sorted )
            return;
        p->save ();
        p->setRenderHint ( QPainter::Antialiasing, true );
        p->setPen ( QPen ( colors ().accent, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
        p->translate ( area.right () - 12.0, area.center ().y () + 0.5 );
        const qreal dy = sortIndicatorOrder () == Qt::AscendingOrder ? 1.8 : -1.8;
        p->drawPolyline ( QPolygonF{ { -3.5, dy }, { 0, -dy }, { 3.5, dy } } );
        p->restore ();
    }
};
template <class Base>
class FileView final : public Base
{
    std::function<void ()> send;

    void targetRow ( const QPoint& point )
    {
        auto*      selection = this->selectionModel ();
        const auto hit       = this->indexAt ( point );
        // A blank area and the synthetic ".." row aren't archive members.
        if ( !hit.data ( Qt::UserRole ).isValid () )
        {
            selection->clearSelection ();
            return;
        }
        const auto row = hit.siblingAtColumn ( 0 );
        if ( selection->isSelected ( row ) )
            selection->setCurrentIndex ( row, QItemSelectionModel::NoUpdate );
        else
            selection->setCurrentIndex ( row, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows );
    }
    void keyboardMenu ()
    {
        auto*      viewport = this->viewport ();
        const auto row      = this->currentIndex ().siblingAtColumn ( 0 );
        if ( row.isValid () )
            this->scrollTo ( row );
        const auto rect  = this->visualRect ( row ).intersected ( viewport->rect () );
        const auto point = rect.isEmpty () ? QPoint ( 8, 8 ) : rect.bottomLeft () + QPoint ( 12, 1 );
        emit this->customContextMenuRequested ( point );
    }

public:
    explicit FileView ( std::function<void ()> start )
        : send ( std::move ( start ) )
    {
    }
    void startDrag ( Qt::DropActions ) override
    {
        send ();
    }

protected:
    void mousePressEvent ( QMouseEvent* event ) override
    {
        if ( event->button () != Qt::RightButton )
            return Base::mousePressEvent ( event );
        this->setFocus ( Qt::MouseFocusReason );
        targetRow ( event->pos () );
        event->accept ();
    }
    void mouseReleaseEvent ( QMouseEvent* event ) override
    {
        // Do not let a context click activate files in single-click mode.
        if ( event->button () != Qt::RightButton )
            return Base::mouseReleaseEvent ( event );
        event->accept ();
    }
    void contextMenuEvent ( QContextMenuEvent* event ) override
    {
        if ( event->reason () == QContextMenuEvent::Keyboard )
            keyboardMenu ();
        else
            emit this->customContextMenuRequested ( event->pos () );
        event->accept ();
    }
    void paintEvent ( QPaintEvent* event ) override
    {
        Base::paintEvent ( event );
        if constexpr ( std::is_same_v<Base, QTableView> )
        {
            if ( this->showGrid () )
                return;
            // The faint dividers follow reordered and scrolled columns into empty space.
            const auto* header = this->horizontalHeader ();
            QPainter    p ( this->viewport () );
            p.setPen ( colors ().dark ? QColor ( 255, 255, 255, 5 ) : QColor ( 0, 0, 0, 11 ) );
            for ( int i = 0; i < header->count (); ++i )
            {
                if ( header->isSectionHidden ( i ) )
                    continue;
                const int x = header->sectionViewportPosition ( i ) + header->sectionSize ( i ) - 1;
                p.drawLine ( x, 0, x, this->viewport ()->height () );
            }
        }
    }
    QModelIndex moveCursor ( typename Base::CursorAction action, Qt::KeyboardModifiers modifiers ) override
    {
        // Files are addressed by row. A table's native Home/End changes only the column.
        if ( this->model () && ( action == Base::MoveHome || action == Base::MoveEnd ) )
            return this->model ()->index ( action == Base::MoveHome ? 0 : this->model ()->rowCount () - 1, 0 );
        return Base::moveCursor ( action, modifiers );
    }
    void keyPressEvent ( QKeyEvent* event ) override
    {
        if ( event->key () == Qt::Key_Menu
             || ( event->key () == Qt::Key_F10 && event->modifiers () == Qt::ShiftModifier ) )
        {
            event->accept ();
            if ( !event->isAutoRepeat () )
                keyboardMenu ();
            return;
        }
        const auto before = this->currentIndex ();
        Base::keyPressEvent ( event );
        // On focus Qt gives the first item a cursor without selecting it. A move
        // that stays on that item must still make it the active file for F3.
        if ( !before.isValid () || before != this->currentIndex () || ( event->modifiers () & ~Qt::KeypadModifier ) )
            return;
        switch ( event->key () )
        {
        case Qt::Key_Home:
        case Qt::Key_End:
        case Qt::Key_Up:
        case Qt::Key_Down:
        case Qt::Key_PageUp:
        case Qt::Key_PageDown:
            // Reset the range anchor too, so a following Shift+End starts here.
            this->selectionModel ()->clearCurrentIndex ();
            this->setCurrentIndex ( before );
            event->accept ();
            break;
        }
    }
};
// Shell icons for associated applications are often only 16 or 32 px.
// Draw the file type at the requested size. Keep native icons in Details.
void paintDocument ( QPainter& p, const QRect& area, const QString& file )
{
    QString suffix = QFileInfo ( file ).suffix ().toUpper ();
    if ( suffix.size () > 4
         || !std::all_of (
             suffix.cbegin (),
             suffix.cend (),
             [] ( QChar ch )
             {
                 return ch.unicode () < 128 && ch.isLetterOrNumber ();
             }
         ) )
        suffix.clear ();

    QColor ink ( "#49627F" );
    if ( looksLikeArchive ( file ) )
        ink = QColor ( "#2C60BD" );
    else if ( suffix == "PDF" )
        ink = QColor ( "#BF4048" );
    else if ( suffix.startsWith ( "XLS" ) || suffix == "CSV" )
        ink = QColor ( "#18725A" );
    else if ( suffix.startsWith ( "DOC" ) || suffix == "RTF" )
        ink = QColor ( "#3264AF" );
    else if ( isPicture ( file ) )
        ink = QColor ( "#6E53AF" );

    p.save ();
    p.translate ( area.topLeft () );
    p.scale ( area.width () / 44., area.height () / 44. );
    QPainterPath sheet;
    sheet.moveTo ( 11, 2 );
    sheet.lineTo ( 26, 2 );
    sheet.lineTo ( 37, 13 );
    sheet.lineTo ( 37, 38 );
    sheet.quadTo ( 37, 42, 33, 42 );
    sheet.lineTo ( 11, 42 );
    sheet.quadTo ( 7, 42, 7, 38 );
    sheet.lineTo ( 7, 6 );
    sheet.quadTo ( 7, 2, 11, 2 );
    sheet.closeSubpath ();
    p.setBrush ( QColor ( "#EFF3F9" ) );
    p.setPen ( colors ().dark ? QPen ( Qt::NoPen ) : QPen ( QColor ( "#899BB1" ), 1 ) );
    p.drawPath ( sheet );
    p.setPen ( Qt::NoPen );
    p.setBrush ( QColor ( "#B7C6DA" ) );
    p.drawPolygon ( QPolygonF{ { 26, 2 }, { 26, 13 }, { 37, 13 } } );
    p.drawRoundedRect ( QRectF ( 12, 12, 10, 2 ), 1, 1 );
    p.drawRoundedRect ( QRectF ( 12, 17, 19, 2 ), 1, 1 );
    if ( !suffix.isEmpty () )
    {
        const QRectF badge ( 3, 23, suffix.size () > 3 ? 33 : 28, 15 );
        p.setBrush ( ink );
        p.drawRoundedRect ( badge, 3, 3 );
        QFont font = p.font ();
        font.setPixelSize ( suffix.size () > 3 ? 9 : 10 );
        font.setWeight ( QFont::Bold );
        p.setFont ( font );
        p.setPen ( Qt::white );
        p.drawText ( badge, Qt::AlignCenter, suffix );
    }
    p.restore ();
}

// A uniform grid must not derive its label width from whichever entry was
// measured first. Keep the full name in the model for search and accessibility.
class FileIconDelegate final : public QStyledItemDelegate
{
    QListView*     view;
    const Listing& files;

public:
    FileIconDelegate ( QListView* list, const Listing& model )
        : QStyledItemDelegate ( list )
        , view ( list )
        , files ( model )
    {
    }
    QSize sizeHint ( const QStyleOptionViewItem&, const QModelIndex& ) const override
    {
        return view->gridSize ();
    }
    void paint ( QPainter* painter, const QStyleOptionViewItem& opt, const QModelIndex& index ) const override
    {
        if ( view->viewMode () == QListView::ListMode )
            return QStyledItemDelegate::paint ( painter, opt, index );

        const auto& c        = colors ();
        const bool  selected = opt.state & QStyle::State_Selected;
        const bool  focused =
            ( opt.state & QStyle::State_HasFocus ) && ( selected || ( opt.state & QStyle::State_KeyboardFocusChange ) );
        const bool hovered = opt.state & QStyle::State_MouseOver;
        const auto cell    = opt.rect.adjusted ( 2, 2, -2, -2 );
        painter->save ();
        painter->setClipRect ( opt.rect, Qt::IntersectClip );
        painter->setRenderHint ( QPainter::Antialiasing );
        if ( selected || focused || hovered )
        {
            const QColor edge = c.dark ? QColor ( "#88B8F9" ) : QColor ( "#255FAF" );
            painter->setPen ( focused ? QPen ( edge, 1.35 ) : QPen ( Qt::NoPen ) );
            painter->setBrush ( selected ? c.selected : hovered ? c.hover : Qt::transparent );
            painter->drawRoundedRect ( QRectF ( cell ).adjusted ( 1, 1, -1, -1 ), 7, 7 );
        }

        const auto* item  = files.entry ( index.row () );
        const auto  thumb = item ? files.thumbnail ( *item ) : QIcon ();
        const int   slot  = view->iconSize ().height ();
        const int   side  = thumb.isNull () ? std::min ( slot, 88 ) : slot;
        const QRect art ( cell.x () + ( cell.width () - side ) / 2, cell.top () + 4 + ( slot - side ) / 2, side, side );
        if ( !thumb.isNull () )
            thumb.paint ( painter, art );
        else if ( !item || item->folder )
            icon ( item ? Glyph::Folder : Glyph::Up, side ).paint ( painter, art );
        else
            paintDocument ( *painter, art, item->name () );
        if ( item && item->encrypted )
        {
            const QRect lock ( art.right () - 13, art.bottom () - 15, 18, 18 );
            painter->setPen ( Qt::NoPen );
            painter->setBrush ( c.field );
            painter->drawEllipse ( lock );
            icon ( Glyph::Lock, 16, c.text ).paint ( painter, lock );
        }

        if ( selected )
        {
            painter->save ();
            painter->translate ( cell.right () - 12, cell.top () + 12 );
            painter->setPen ( Qt::NoPen );
            painter->setBrush ( c.dark ? QColor ( "#81B7FF" ) : QColor ( "#245FC0" ) );
            painter->drawEllipse ( QPointF (), 6.5, 6.5 );
            painter->setPen ( QPen ( c.field, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
            painter->drawPolyline ( QPolygonF{ { -3, 0 }, { -1, 2 }, { 3, -2 } } );
            painter->restore ();
        }
        const QFontMetrics fm ( opt.font );
        QRect              line ( cell.x () + 6, cell.top () + slot + 7, cell.width () - 12, fm.height () );
        const QString      name = index.data ( Qt::DisplayRole ).toString ();
        painter->setFont ( opt.font );
        painter->setPen ( c.text );
        constexpr auto flags = Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine;
        const int      width = fm.horizontalAdvance ( name );
        if ( width <= line.width () )
            painter->drawText ( line, flags, name );
        else
        {
            // QTextLayout splits at real glyph boundaries, even for surrogate
            // pairs. Leave the extension visible when the second line overflows.
            QTextLayout text ( name, opt.font );
            QTextOption wrap;
            wrap.setWrapMode ( QTextOption::WrapAtWordBoundaryOrAnywhere );
            text.setTextOption ( wrap );
            text.beginLayout ();
            auto first = text.createLine ();
            first.setLineWidth ( line.width () );
            int split = first.textLength ();
            if ( width < line.width () * 1.5 )
            {
                // Balance short overflow instead of orphaning one character.
                first.setLineWidth ( width * .56 );
                if ( fm.horizontalAdvance ( name.mid ( first.textLength () ).trimmed () ) <= line.width () )
                    split = first.textLength ();
            }
            text.endLayout ();
            painter->drawText ( line, flags, name.left ( split ).trimmed () );
            line.translate ( 0, fm.height () );
            painter->drawText (
                line,
                flags,
                fm.elidedText ( name.mid ( split ).trimmed (), Qt::ElideMiddle, line.width () )
            );
        }
        painter->restore ();
    }
};

class PreviewLabel final : public QLabel
{
    QImage original;
    void   fit ()
    {
        if ( original.isNull () || width () < 1 || height () < 1 )
            return;
        const auto dpr = devicePixelRatioF ();
        auto       pixmap =
            QPixmap::fromImage ( original.scaled ( size () * dpr, Qt::KeepAspectRatio, Qt::SmoothTransformation ) );
        pixmap.setDevicePixelRatio ( dpr );
        setPixmap ( pixmap );
    }
    void resizeEvent ( QResizeEvent* event ) override
    {
        QLabel::resizeEvent ( event );
        fit ();
    }

public:
    void display ( QImage data )
    {
        original = std::move ( data );
        fit ();
    }
};

QVariant sortField ( const Entry& e, int col )
{
    switch ( col )
    {
    case 0:
        return e.name ();
    case 1:
        return e.packed;
    case 2:
        return e.size;
    case 3:
        return e.folder ? QString{} : fileType ( e.name (), false );
    case 4:
        return e.modified;
    case 5:
        return e.method;
    case 6:
        return e.encrypted ? ( e.method.startsWith ( "AES" ) ? e.method.section ( ' ', 0, 0 ) : QString ( "加密" ) )
                           : QString{};
    case 7:
        return e.crc;
    case 8:
        return e.attributes;
    case 9:
        return e.comment;
    case 10:
        return e.path;
    case 11:
    {
        const auto name = e.name ();
        const auto dot  = name.lastIndexOf ( '.' );
        return !e.folder && dot > 0 ? name.mid ( dot + 1 ) : QString{};
    }
    case 12:
    {
        QStringList flags;
        if ( e.zipMetadata & AZ_META_ZIP64 )
            flags << "ZIP64";
        if ( e.zipMetadata & AZ_META_UTF8 )
            flags << "UTF-8";
        if ( e.zipMetadata & AZ_META_UNICODE_PATH )
            flags << "Unicode 路径";
        if ( e.zipMetadata & AZ_META_NTFS )
            flags << "NTFS";
        if ( e.zipMetadata & AZ_META_UNIX_TIME )
            flags << "Unix 时间";
        return flags.join ( " · " );
    }
    }
    return {};
}
} // namespace

Listing::Listing ( QObject* parent )
    : QAbstractTableModel ( parent )
{
}
QStringList Listing::columns ()
{
    return {
        "名称",
        "压缩后大小",
        "原始大小",
        "类型",
        "修改日期",
        "压缩方法",
        "加密算法",
        "CRC 校验",
        "属性",
        "注释",
        "路径",
        "扩展名",
        "附加信息"
    };
}
void Listing::showFolder ( const Archive* a, const QString& path, const Options& prefs )
{
    archive    = a;
    fullPaths  = false;
    folderSize = prefs.enabled ( "folderSize" );
    thumbnails.clear ();
    allRows.clear ();
    if ( a )
    {
        allRows = a->children.value ( path );
        if ( !path.isEmpty () && prefs.enabled ( "dots", true ) )
            allRows.prepend ( -1 );
    }
    rebuildFilter ();
}
void Listing::showMatches ( const Archive* a, QList<int> matches )
{
    archive    = a;
    allRows    = std::move ( matches );
    folderSize = fullPaths = true;
    thumbnails.clear ();
    rebuildFilter ();
}
void Listing::setFilter ( const QString& text )
{
    const QString trimmed = text.trimmed ();
    if ( filterText == trimmed )
        return;
    filterText = trimmed;
    rebuildFilter ();
}
void Listing::rebuildFilter ()
{
    beginResetModel ();
    rows.clear ();
    if ( !archive || filterText.isEmpty () )
    {
        rows = allRows;
    }
    else
    {
        QList<QRegularExpression> masks;
        const bool                isGlob = filterText.contains ( '*' ) || filterText.contains ( '?' );
        if ( isGlob )
        {
            for ( const auto& part : filterText.split ( ';', Qt::SkipEmptyParts ) )
            {
                auto expr = QRegularExpression::escape ( part.trimmed () );
                expr.replace ( "\\*", ".*" ).replace ( "\\?", "." );
                QRegularExpression re (
                    QRegularExpression::anchoredPattern ( expr ),
                    QRegularExpression::CaseInsensitiveOption
                );
                if ( re.isValid () )
                    masks.append ( std::move ( re ) );
            }
        }
        for ( int id : std::as_const ( allRows ) )
        {
            if ( id < 0 )
            {
                rows.append ( id );
                continue;
            }
            const QString name = archive->entries.at ( id ).name ();
            bool          hit  = false;
            if ( isGlob )
            {
                hit = std::any_of (
                    masks.cbegin (),
                    masks.cend (),
                    [ & ] ( const auto& re )
                    {
                        return re.match ( name ).hasMatch ();
                    }
                );
            }
            else
                hit = name.contains ( filterText, Qt::CaseInsensitive );
            if ( hit )
                rows.append ( id );
        }
    }
    endResetModel ();
    if ( !fullPaths )
        sort ( column, order );
}
void Listing::applyOptions ( const QString& path, const Options& prefs )
{
    const bool wantParent = archive && !path.isEmpty () && prefs.enabled ( "dots", true );
    const bool hasAll     = !allRows.isEmpty () && allRows.first () < 0;
    if ( wantParent && !hasAll )
        allRows.prepend ( -1 );
    else if ( !wantParent && hasAll )
        allRows.removeFirst ();

    const bool hasParent = !rows.isEmpty () && rows.first () < 0;
    if ( wantParent && !hasParent )
    {
        beginInsertRows ( {}, 0, 0 );
        rows.prepend ( -1 );
        endInsertRows ();
    }
    else if ( !wantParent && hasParent )
    {
        beginRemoveRows ( {}, 0, 0 );
        rows.removeFirst ();
        endRemoveRows ();
    }
    const bool showSize = prefs.enabled ( "folderSize" );
    if ( folderSize != showSize )
    {
        folderSize = showSize;
        if ( rowCount () )
            emit dataChanged ( index ( 0, 1 ), index ( rowCount () - 1, 2 ), { Qt::DisplayRole } );
    }
}
int Listing::rowCount ( const QModelIndex& idx ) const
{
    return idx.isValid () ? 0 : int ( rows.size () );
}
int Listing::columnCount ( const QModelIndex& idx ) const
{
    return idx.isValid () ? 0 : fullPaths ? 5 : 13;
}
QVariant Listing::headerData ( int col, Qt::Orientation orient, int role ) const
{
    if ( orient == Qt::Horizontal && col == 1 && archive && archive->adaptive )
    {
        if ( role == Qt::DisplayRole )
            return QStringLiteral ( "内层大小" );
        if ( role == Qt::ToolTipRole )
            return QStringLiteral ( "各文件在内层 ZIP 中的压缩大小，二次压缩后的整包大小见状态栏。" );
    }
    if ( orient == Qt::Horizontal && role == Qt::DisplayRole )
        return fullPaths && col == 0 ? QStringLiteral ( "路径" ) : columns ().value ( col );
    if ( orient == Qt::Horizontal && role == Qt::TextAlignmentRole )
        return int ( ( col == 1 || col == 2 ? Qt::AlignRight : Qt::AlignLeft ) | Qt::AlignVCenter );
    return {};
}
const Entry* Listing::entry ( int row ) const
{
    if ( !archive || row < 0 || row >= rows.size () || rows.at ( row ) < 0
         || rows.at ( row ) >= archive->entries.size () )
        return nullptr;
    return &archive->entries.at ( rows.at ( row ) );
}
QVariant Listing::data ( const QModelIndex& idx, int role ) const
{
    if ( !idx.isValid () )
        return {};
    const int   col = idx.column ();
    const auto* e   = entry ( idx.row () );
    if ( !e )
    {
        if ( col == 0 && role == Qt::DisplayRole )
            return QStringLiteral ( ".." );
        if ( col == 0 && role == Qt::DecorationRole )
            return icon ( Glyph::Up, 18 );
        return {};
    }
    if ( role == Qt::DisplayRole )
    {
        if ( fullPaths && col == 0 )
            return QDir::toNativeSeparators ( e->path );
        if ( fullPaths && col == 3 && e->folder )
            return QStringLiteral ( "文件夹" );
#ifdef Q_OS_WIN
        if ( col == 4 && !e->modified.isEmpty () )
        {
            const auto dt = QDateTime::fromString ( e->modified, QStringLiteral ( "yyyy-MM-dd HH:mm:ss" ) );
            if ( dt.isValid () )
                return QLocale::system ().toString ( dt.date (), QLocale::ShortFormat ) + " "
                     + dt.time ().toString ( QStringLiteral ( "H:mm:ss" ) );
        }
#endif
        if ( col == 1 || col == 2 )
            return e->folder && !folderSize ? QString{} : grouped ( col == 1 ? e->packed : e->size );
        return sortField ( *e, col );
    }
    if ( role == Qt::UserRole )
        return e->path;
    if ( role == Qt::ToolTipRole )
        return ( fullPaths ? QDir::toNativeSeparators ( e->path ) : e->path ) + "\n" + formatSize ( e->size )
             + ( e->encrypted ? "    已加密" : "" );
    if ( col == 0 && role == Qt::DecorationRole )
    {
        auto found = thumbnails.find ( e->path );
        if ( found != thumbnails.end () )
            return *found;
        return entryIcon ( e->path, e->folder, 64 );
    }
    if ( role == Qt::TextAlignmentRole && ( col == 1 || col == 2 ) )
        return int ( Qt::AlignRight | Qt::AlignVCenter );
    if ( role == Qt::FontRole && ( col == 1 || col == 2 ) )
    {
        QFont f;
        f.setFeature ( QFont::Tag ( "tnum" ), 1 );
        return f;
    }
    if ( role == Qt::ForegroundRole && e->encrypted )
        return colors ().accent;
    return {};
}
void Listing::sort ( int col, Qt::SortOrder sortOrder )
{
    if ( col < 0 || col >= columnCount () )
        return;
    column = col;
    order  = sortOrder;
    if ( !archive )
        return;
    QCollator collator;
    collator.setNumericMode ( true );
    collator.setCaseSensitivity ( Qt::CaseInsensitive );
    emit                   layoutAboutToBeChanged ( {}, QAbstractItemModel::VerticalSortHint );
    const auto             old = persistentIndexList ();
    QList<QPair<int, int>> keep;
    for ( const auto& x : old )
        keep.append ( { rows.at ( x.row () ), x.column () } );
    std::stable_sort (
        rows.begin (),
        rows.end (),
        [ & ] ( int left, int right )
        {
            if ( left < 0 || right < 0 )
                return left < right;
            const auto& a = archive->entries.at ( left );
            const auto& b = archive->entries.at ( right );
            if ( a.folder != b.folder )
                return a.folder;
            int cmp = 0;
            if ( col == 1 || col == 2 )
            {
                auto av = col == 1 ? a.packed : a.size, bv = col == 1 ? b.packed : b.size;
                cmp = av < bv ? -1 : av > bv ? 1 : 0;
            }
            else if ( col > 0 )
                cmp = collator.compare ( sortField ( a, col ).toString (), sortField ( b, col ).toString () );
            if ( !cmp )
                cmp = fullPaths ? collator.compare ( a.path, b.path ) : collator.compare ( a.name (), b.name () );
            return sortOrder == Qt::AscendingOrder ? cmp < 0 : cmp > 0;
        }
    );
    if ( !old.isEmpty () )
    {
        QHash<int, int> byId;
        for ( int i = 0; i < rows.size (); ++i )
            byId.insert ( rows.at ( i ), i );
        QModelIndexList next;
        for ( auto [ id, c ] : std::as_const ( keep ) )
            next.append ( index ( byId.value ( id ), c ) );
        changePersistentIndexList ( old, next );
    }
    emit layoutChanged ( {}, QAbstractItemModel::VerticalSortHint );
}
void Listing::setThumb ( int row, const QImage& thumb )
{
    if ( !entry ( row ) || thumb.isNull () )
        return;
    thumbnails.insert ( entry ( row )->path, QIcon ( QPixmap::fromImage ( thumb ) ) );
    emit dataChanged ( index ( row, 0 ), index ( row, 0 ), { Qt::DecorationRole } );
}
Navigator::Navigator ( Options& settings )
    : prefs ( settings )
{
    setObjectName ( "navigator" );
    auto* layout = new QVBoxLayout ( this );
    layout->setContentsMargins ( 0, 0, 0, 0 );
    layout->setSpacing ( 0 );
    split = new QSplitter ( Qt::Horizontal );
    split->setObjectName ( "mainSplit" );
    split->setChildrenCollapsible ( false );
    split->setHandleWidth ( 3 );
    layout->addWidget ( split, 1 );
    sidebar = new QSplitter ( Qt::Vertical );
    sidebar->setObjectName ( "previewSplit" );
    sidebar->setChildrenCollapsible ( false );
    sidebar->setHandleWidth ( 2 );
    tree = new QTreeWidget;
    tree->setObjectName ( "folderTree" );
    tree->setHeaderHidden ( true );
    tree->setRootIsDecorated ( false );
    tree->setIndentation ( 16 );
    tree->setIconSize ( { 16, 16 } );
    tree->setUniformRowHeights ( true );
    tree->setMinimumWidth ( 110 );
    tree->setSelectionMode ( QAbstractItemView::SingleSelection );
    tree->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
    tree->setVerticalScrollMode ( QAbstractItemView::ScrollPerPixel );
    tree->setRootIsDecorated ( true );
    tree->setAnimated ( true );
    image = new PreviewLabel;
    image->setMinimumHeight ( 32 );
    image->setObjectName ( "sidebarPreview" );
    image->setSizePolicy ( QSizePolicy::Ignored, QSizePolicy::Ignored );
    image->setAlignment ( Qt::AlignCenter );
    image->setVisible ( false );
    sidebar->addWidget ( tree );
    sidebar->addWidget ( image );
    sidebar->setStretchFactor ( 0, 1 );
    sidebar->setStretchFactor ( 1, 0 );
    split->addWidget ( sidebar );
    auto* main = new QSplitter ( Qt::Vertical );
    main->setObjectName ( "commentSplit" );
    main->setChildrenCollapsible ( false );
    main->setHandleWidth ( 2 );
    pages = new QStackedWidget;
    main->addWidget ( pages );
    comment = new CommentControl ( prefs, "archiveComment", {}, true );
    comment->setPlaceholderText ( "压缩文件没有注释" );
    main->addWidget ( comment );
    main->setStretchFactor ( 0, 1 );
    main->setStretchFactor ( 1, 0 );
    main->setSizes ( { 390, std::clamp ( prefs.number ( "commentHeight", 100 ), 48, 4096 ) } );
    connect (
        main,
        &QSplitter::splitterMoved,
        this,
        [ this ]
        {
            if ( comment->isVisible () )
                prefs.set ( "commentHeight", comment->height () );
        }
    );
    connect (
        sidebar,
        &QSplitter::splitterMoved,
        this,
        [ this ]
        {
            if ( image->isVisible () )
                prefs.set ( "previewHeight", image->height () );
        }
    );
    split->addWidget ( main );
    split->setStretchFactor ( 0, 0 );
    split->setStretchFactor ( 1, 1 );
    split->setSizes ( { prefs.number ( "treeWidth", 197 ), 605 } );
    listing = new Listing ( this );
    table   = new FileView<QTableView> (
        [ this ]
        {
            emit dragRequested ();
        }
    );
    icons = new FileView<QListView> (
        [ this ]
        {
            emit dragRequested ();
        }
    );
    table->setObjectName ( "fileTable" );
    table->setHorizontalHeader ( new ArchiveHeader ( table ) );
    icons->setObjectName ( "fileIcons" );
    pages->addWidget ( table );
    pages->addWidget ( icons );
    icons->setResizeMode ( QListView::Adjust );
    icons->setItemDelegate ( new FileIconDelegate ( icons, *listing ) );
    icons->setMouseTracking ( true );
    icons->setMovement ( QListView::Static );
    icons->setUniformItemSizes ( true );
    icons->setWrapping ( true );
    icons->setWordWrap ( true );
    table->setIconSize ( { 18, 18 } );
    table->setWordWrap ( false );
    table->setAlternatingRowColors ( true );
    table->setTabKeyNavigation ( false );
    table->setSelectionBehavior ( QAbstractItemView::SelectRows );
    table->verticalHeader ()->hide ();
    table->verticalHeader ()->setMinimumSectionSize ( 24 );
    table->verticalHeader ()->setDefaultSectionSize ( 28 );
    icons->setStyleSheet ( "QListView{border:none;border-radius:0;padding:6px;}" );
    for ( auto* v : { static_cast<QAbstractItemView*> ( table ), static_cast<QAbstractItemView*> ( icons ) } )
    {
        v->setModel ( listing );
        v->setEditTriggers ( QAbstractItemView::NoEditTriggers );
        v->setSelectionMode ( QAbstractItemView::ExtendedSelection );
        v->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
        v->setVerticalScrollMode ( QAbstractItemView::ScrollPerPixel );
        v->setDragEnabled ( true );
        v->setDragDropMode ( QAbstractItemView::DragOnly );
        connect (
            v,
            &QAbstractItemView::customContextMenuRequested,
            this,
            [ this, v ] ( QPoint pt )
            {
                emit contextRequested ( v->viewport ()->mapToGlobal ( pt ) );
            }
        );
        connect (
            v,
            &QAbstractItemView::doubleClicked,
            this,
            [ this ] ( auto idx )
            {
                if ( !prefs.enabled ( "oneClick" ) )
                    activateRow ( idx );
            }
        );
        connect (
            v,
            &QAbstractItemView::clicked,
            this,
            [ this ] ( auto idx )
            {
                if ( prefs.enabled ( "oneClick" ) && QGuiApplication::keyboardModifiers () == Qt::NoModifier )
                    activateRow ( idx );
            }
        );
    }
    icons->setSelectionModel ( table->selectionModel () );
    auto* header = table->horizontalHeader ();
    header->setSectionsClickable ( true );
    header->setSectionsMovable ( true );
    header->setSortIndicatorShown ( true );
    header->setMinimumSectionSize ( 48 );
    header->setDefaultAlignment ( Qt::AlignLeft | Qt::AlignVCenter );
    header->setContextMenuPolicy ( Qt::CustomContextMenu );
    connect (
        header,
        &QHeaderView::customContextMenuRequested,
        this,
        [ this, header ] ( QPoint p )
        {
            QMenu menu ( this );
            fillColumnMenu ( &menu );
            menu.exec ( header->mapToGlobal ( p ) );
        }
    );
    table->setSortingEnabled ( true );
    table->sortByColumn (
        std::clamp ( prefs.number ( "sortColumn" ), 0, header->count () - 1 ),
        prefs.enabled ( "sortDescending" ) ? Qt::DescendingOrder : Qt::AscendingOrder
    );
    connect (
        header,
        &QHeaderView::sortIndicatorChanged,
        this,
        [ this ] ( int col, Qt::SortOrder order )
        {
            if ( col >= 0 )
            {
                prefs.set ( "sortColumn", col );
                prefs.set ( "sortDescending", order == Qt::DescendingOrder );
            }
        }
    );
    connect (
        header,
        &QHeaderView::sectionResized,
        this,
        [ this ] ( int i, int, int width )
        {
            if ( !applyingColumns && width > 0 && table->isVisible () )
                prefs.set ( "width" + QString::number ( i ), width );
        }
    );
    connect (
        header,
        &QHeaderView::sectionMoved,
        this,
        [ this, header ]
        {
            if ( applyingColumns )
                return;
            QVariantList order;
            for ( int i = 0; i < header->count (); ++i )
                order.append ( header->logicalIndex ( i ) );
            prefs.set ( "columnOrder", order );
        }
    );
    connect (
        split,
        &QSplitter::splitterMoved,
        this,
        [ this ] ( int x, int )
        {
            prefs.set ( "treeWidth", x );
        }
    );
    connect (
        tree,
        &QTreeWidget::currentItemChanged,
        this,
        [ this ] ( QTreeWidgetItem* node )
        {
            if ( node )
                changeDirectory ( node->data ( 0, Qt::UserRole ).toString () );
        }
    );
    connect (
        table->selectionModel (),
        &QItemSelectionModel::selectionChanged,
        this,
        [ this ]
        {
            emit selectionUpdated ();
            idle.start ( 125 );
        }
    );
    idle.setSingleShot ( true );
    connect ( &idle, &QTimer::timeout, this, &Navigator::updatePreview );
    connect (
        &watcher,
        &QFutureWatcher<QImage>::finished,
        this,
        [ this ]
        {
            auto      result = watcher.result ();
            const int row    = watcher.property ( "row" ).toInt ();
            if ( a && watcher.property ( "generation" ).toInt () == previewGeneration )
            {
                if ( row < 0 && prefs.enabled ( "imagePreview", true ) && selection ().value ( 0 ) == pending
                     && !result.isNull () )
                {
                    const auto height = std::clamp ( prefs.number ( "previewHeight", 100 ), 32, 4096 );
                    static_cast<PreviewLabel*> ( image )->display ( std::move ( result ) );
                    image->show ();
                    sidebar->setSizes (
                        { std::max ( 32, sidebar->height () - sidebar->handleWidth () - height ), height }
                    );
                }
                else if ( row >= 0 && listing->entry ( row ) && listing->entry ( row )->path == pending )
                {
                    listing->setThumb ( row, result );
                }
            }
            pending.clear ();
            if ( idle.isActive () )
                return;
            QTimer::singleShot ( 1, this, &Navigator::nextThumb );
        }
    );
    applyOptions ();
}

void Navigator::applyColumns ( bool reset )
{
    QScopedValueRollback guard ( applyingColumns, true );
    auto*                header = table->horizontalHeader ();
    // Store logical IDs rather than a Qt header snapshot that could also change sorting.
    if ( reset )
        prefs.set ( "columnOrder", QVariantList{} );
    const auto    order = prefs.get ( "columnOrder" ).toList ();
    constexpr int widths[]{ 300, 100, 100, 118, 151, 110, 100, 98, 60, 150, 270, 100, 100 };
    for ( int i = 0; i < header->count (); ++i )
    {
        bool      ok      = false;
        const int logical = order.value ( i ).toInt ( &ok );
        const int from    = header->visualIndex ( ok && logical >= 0 && logical < header->count () ? logical : i );
        if ( from > i )
            header->moveSection ( from, i );
        const auto widthKey = "width" + QString::number ( i ), visibleKey = "column" + QString::number ( i );
        const int  width = i < int ( std::size ( widths ) ) ? widths[ i ] : 100;
        if ( reset )
        {
            prefs.set ( widthKey, width );
            if ( i )
                prefs.set ( visibleKey, i <= 4 );
        }
        table->setColumnWidth ( i, prefs.number ( widthKey, width ) );
        if ( i )
            table->setColumnHidden ( i, !prefs.enabled ( visibleKey, i <= 4 ) );
    }
    if ( reset )
        table->horizontalScrollBar ()->setValue ( 0 );
}
void Navigator::applyOptions ()
{
    sidebar->setVisible ( prefs.enabled ( "tree", true ) );
    comment->applyOptions ( prefs );
    comment->setVisible ( prefs.enabled ( "comment" ) );
    const auto& c = colors ();
    tree->setStyleSheet ( QString (
        "QTreeWidget{border:none;border-radius:0;background:%1;padding:4px 4px;}"
        "QTreeWidget::item{height:26px;padding:0 6px;border-radius:5px;margin:1px 0;}"
        "QTreeWidget::item:hover:!selected{background:%2;}"
        "QTreeWidget::item:selected{background:%3;color:%4;}"
        "QTreeWidget::item:selected:!active{background:%2;color:%4;}"
        "QTreeWidget::branch:selected{background:transparent;}"
    )
            .arg ( c.field.name (), c.hover.name (), c.selected.name (), c.text.name () ) );
    table->setShowGrid ( prefs.enabled ( "grid" ) );
    table->setStyleSheet ( QString (
        "QTableView{border:none;border-radius:0;background:%1;alternate-background-color:%2;gridline-color:%3;}"
        "QHeaderView{border:0;border-radius:0;background:%4;}"
        "QHeaderView::section{background:%4;border:0;border-bottom:1px solid %3;}"
        "QTableView::item{padding:0px 8px 0px 4px;border:none;}"
        "QTableView::item:hover:!selected{background:%5;}"
        "QTableView::item:selected{background:%6;color:%7;}"
        "QTableView::item:selected:!active{background:%5;color:%7;}"
    )
            .arg (
                c.field.name (),
                c.dark ? "#1E2128" : "#F7F9FC",
                c.line.name (),
                c.raised.name (),
                c.hover.name (),
                c.selected.name (),
                c.text.name ()
            ) );
    table->setSelectionBehavior (
        prefs.enabled ( "fullRow", true ) ? QAbstractItemView::SelectRows : QAbstractItemView::SelectItems
    );
    applyColumns ();
    QFont listFont = font (), treeFont = font (), commentFont = font ();
    if ( prefs.enabled ( "fontCustom" ) )
        listFont.fromString ( prefs.get ( "fileFont" ).toString () );
    if ( prefs.enabled ( "treeFontCustom" ) )
        treeFont.fromString ( prefs.get ( "treeFont" ).toString () );
    if ( prefs.enabled ( "commentFontCustom" ) )
        commentFont.fromString ( prefs.get ( "commentFont" ).toString () );
    comment->focusProxy ()->setFont ( commentFont );
    table->setFont ( listFont );
    icons->setFont ( listFont );
    tree->setFont ( treeFont );
    table->horizontalHeader ()->setFixedHeight (
        std::max ( 30, table->horizontalHeader ()->fontMetrics ().height () + 10 )
    );
    table->verticalHeader ()->setDefaultSectionSize ( std::max ( 28, QFontMetrics ( listFont ).height () + 10 ) );
    if ( !prefs.enabled ( "imagePreview", true ) )
        image->hide ();
    listing->applyOptions ( dir, prefs );
    if ( treeExpanded != prefs.enabled ( "expandTree" ) )
    {
        treeExpanded = prefs.enabled ( "expandTree" );
        if ( treeExpanded )
            tree->expandAll ();
        else
        {
            tree->collapseAll ();
            for ( auto* node = items.value ( dir ); node; node = node->parent () )
                node->setExpanded ( true );
        }
    }
    int mode = prefs.number ( "view" );
    if ( a && prefs.enabled ( "autoThumbs" ) )
    {
        int pictures = 0;
        for ( int i = 0; i < listing->rowCount (); ++i )
            if ( const auto* e = listing->entry ( i ); e && isPicture ( e->name () ) )
                ++pictures;
        if ( pictures > 2 && pictures * 2 >= listing->rowCount () )
            mode = 3;
    }
    setView ( mode );
    updatePreview ();
}
void Navigator::display ( const Archive* archive, QString folder )
{
    ++previewGeneration;
    a = archive;
    dir.clear ();
    folderHistory.clear ();
    folderIndex = -1;
    comment->setPlainText ( a ? a->comment : QString{} );
    image->hide ();
    expandTree ();
    if ( !a )
    {
        listing->showFolder ( nullptr, {}, prefs );
        return;
    }
    if ( folder.isEmpty () && prefs.enabled ( "enterRoot" ) )
    {
        auto roots = a->children.value ( QString{} );
        if ( roots.size () == 1 && a->entries.at ( roots.front () ).folder )
            folder = a->entries.at ( roots.front () ).path;
    }
    changeDirectory ( folder );
    view ()->setFocus ();
}
void Navigator::expandTree ()
{
    QSignalBlocker block ( tree );
    tree->clear ();
    items.clear ();
    if ( !a )
        return;
    auto* root = new QTreeWidgetItem ( tree, { a->name () } );
    root->setIcon ( 0, entryIcon ( a->name (), false, 16 ) );
    root->setData ( 0, Qt::UserRole, QString{} );
    root->setToolTip ( 0, a->path );
    items.insert ( QString{}, root );
    auto fill = [ & ] ( auto&& self, QTreeWidgetItem* parent, const QString& path ) -> void
    {
        const auto rows = a->children.value ( path );
        for ( int i : rows )
        {
            const auto& entry = a->entries.at ( i );
            if ( !entry.folder )
                continue;
            auto* node = new QTreeWidgetItem ( parent, { entry.name () } );
            node->setIcon ( 0, entryIcon ( entry.path, true, 16 ) );
            node->setData ( 0, Qt::UserRole, entry.path );
            node->setToolTip ( 0, entry.path );
            items.insert ( entry.path, node );
            self ( self, node, entry.path );
        }
    };
    fill ( fill, root, {} );
    root->sortChildren ( 0, Qt::AscendingOrder );
    root->setExpanded ( true );
    treeExpanded = prefs.enabled ( "expandTree" );
    if ( treeExpanded )
        tree->expandAll ();
}
void Navigator::changeDirectory ( QString path )
{
    if ( !a )
        return;
    while ( !path.isEmpty () && !items.contains ( path ) )
        path = path.section ( '/', 0, -2 );
    if ( folderIndex < 0 || folderHistory.at ( folderIndex ) != path )
    {
        // A fresh navigation after Back replaces the forward branch.
        folderHistory.resize ( ++folderIndex );
        folderHistory.append ( path );
    }
    dir = std::move ( path );
    ++previewGeneration;
    image->hide ();
    listing->showFolder ( a, dir, prefs );
    {
        QSignalBlocker blocked ( tree );
        tree->setCurrentItem ( items.value ( dir ) );
        if ( auto* node = items.value ( dir ) )
            node->setExpanded ( true );
    }
    if ( prefs.enabled ( "autoThumbs" ) )
    {
        int pictures = 0;
        for ( int i = 0; i < listing->rowCount (); ++i )
            if ( auto* e = listing->entry ( i ); e && isPicture ( e->name () ) )
                ++pictures;
        setView ( pictures > 2 && pictures * 2 >= listing->rowCount () ? 3 : prefs.number ( "view" ) );
    }
    thumbRow = 0;
    QTimer::singleShot ( 1, this, &Navigator::nextThumb );
    emit directoryChanged ( dir );
    emit selectionUpdated ();
}
void Navigator::setFilter ( const QString& text )
{
    listing->setFilter ( text );
    emit selectionUpdated ();
}
void Navigator::focusView ()
{
    view ()->setFocus ();
}
void Navigator::moveInHistory ( int delta )
{
    const auto next = folderIndex + delta;
    if ( next < 0 || next >= folderHistory.size () )
        return;
    folderIndex = next;
    changeDirectory ( folderHistory.at ( next ) );
}
void Navigator::selectPath ( const QString& path )
{
    if ( !a || !a->index.contains ( path ) )
        return;
    changeDirectory ( a->entry ( path ).parent () );
    for ( int r = 0; r < listing->rowCount (); ++r )
    {
        if ( const auto* e = listing->entry ( r ); e && e->path == path )
        {
            auto idx = listing->index ( r, 0 );
            view ()->selectionModel ()->setCurrentIndex (
                idx,
                QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
            );
            view ()->scrollTo ( idx );
            view ()->setFocus ();
            break;
        }
    }
}
void Navigator::activateRow ( const QModelIndex& idx )
{
    if ( !a || !idx.isValid () )
        return;
    const auto* e = listing->entry ( idx.row () );
    if ( !e )
        up ();
    else if ( e->folder )
        changeDirectory ( e->path );
    else
        emit activated ( e->path );
}
void Navigator::selectCurrentFolder ()
{
    auto* selection = view ()->selectionModel ();
    auto  current   = view ()->currentIndex ();
    if ( selection->hasSelection () && ( !selection->isSelected ( current ) || !listing->entry ( current.row () ) ) )
    {
        // Ctrl+arrows can move the cursor off the selected files. Skip the
        // synthetic parent when selecting every member in a subfolder.
        const auto ranges = selection->selection ();
        for ( const auto& range : ranges )
        {
            const int row = listing->entry ( range.top () ) ? range.top () : range.top () + 1;
            if ( row <= range.bottom () )
            {
                current = listing->index ( row, 0 );
                break;
            }
        }
    }
    activateRow ( current );
}
void Navigator::up ()
{
    // selectPath changes dir before it looks up the child to focus.
    const auto previous = dir;
    if ( !previous.isEmpty () )
        selectPath ( previous );
}
QAbstractItemView* Navigator::view () const
{
    return pages->currentWidget () == table ? static_cast<QAbstractItemView*> ( table )
                                            : static_cast<QAbstractItemView*> ( icons );
}
void Navigator::stepView ( int delta )
{
    const int mode = view () == table ? 0 : largeIcons ? 3 : icons->viewMode () == QListView::ListMode ? 1 : 2;
    const int size = qBound ( 64, prefs.number ( "previewSize", 128 ), 256 );
    if ( mode == 3 && ( delta > 0 || size > 64 ) )
    {
        const int next = qBound ( 64, size + delta * 16, 256 );
        if ( size != next )
        {
            prefs.set ( "previewSize", next );
            setView ( 3 );
        }
    }
    else if ( mode + delta >= 0 )
    {
        prefs.set ( "view", mode + delta );
        setView ( mode + delta );
    }
}
void Navigator::setView ( int type )
{
    largeIcons = type == 3;
    if ( type == 0 )
        pages->setCurrentWidget ( table );
    else
    {
        icons->setViewMode ( type == 1 ? QListView::ListMode : QListView::IconMode );
        icons->setFlow ( type == 1 ? QListView::TopToBottom : QListView::LeftToRight );
        icons->setMovement ( QListView::Static );
        icons->setWrapping ( true );
        icons->setDragDropMode ( QAbstractItemView::DragOnly );
        const int size = qBound ( 64, prefs.number ( "previewSize", 128 ), 256 );
        const int side = type == 1 ? 16 : largeIcons ? size : 44;
        const int line = icons->fontMetrics ().height ();
        icons->setIconSize ( QSize ( side, side ) );
        const int width = std::max ( largeIcons ? size + 38 : 112, line * 6 );
        icons->setGridSize (
            type == 1 ? QSize ( 200, std::max ( 24, line + 6 ) ) : QSize ( width, side + line * 2 + 18 )
        );
        pages->setCurrentWidget ( icons );
    }
    setFocusProxy ( view () );
    thumbRow = 0;
    ++previewGeneration;
    QTimer::singleShot ( 0, this, &Navigator::nextThumb );
    emit modeChanged ( type );
}
void Navigator::selectAll ()
{
    view ()->selectAll ();
}
int Navigator::rowCount () const
{
    return listing->rowCount ();
}
QStringList Navigator::selection () const
{
    QStringList list;
    if ( !a )
        return list;
    auto*      selection = view ()->selectionModel ();
    const auto ranges    = selection->selection ();
    QSet<int>  seen;
    for ( const auto& range : ranges )
    {
        if ( !range.isValid () )
            continue;
        for ( int row = range.top (); row <= range.bottom (); ++row )
        {
            if ( seen.contains ( row ) )
                continue;
            if ( const auto* e = listing->entry ( row ) )
                list << e->path;
            seen.insert ( row );
        }
    }
    return list;
}
void Navigator::fillColumnMenu ( QMenu* menu )
{
    auto labels = Listing::columns ();
    for ( int i = 1; i < labels.size (); ++i )
    {
        auto* item = menu->addAction ( labels.at ( i ) );
        item->setCheckable ( true );
        item->setChecked ( !table->isColumnHidden ( i ) );
        connect (
            item,
            &QAction::toggled,
            this,
            [ this, i ] ( bool shown )
            {
                table->setColumnHidden ( i, !shown );
                prefs.set ( "column" + QString::number ( i ), shown );
            }
        );
    }
    menu->addSeparator ();
    auto* reset = menu->addAction (
        "恢复默认列布局",
        this,
        [ this ]
        {
            applyColumns ( true );
        }
    );
    reset->setObjectName ( "resetColumns" );
}
void Navigator::chooseColumn ()
{
    QMenu menu ( this );
    fillColumnMenu ( &menu );
    menu.exec ( QCursor::pos () );
}
void Navigator::updatePreview ()
{
    if ( !a || !prefs.enabled ( "imagePreview", true ) || !sidebar->isVisible () )
    {
        image->hide ();
        return;
    }
    auto selected = selection ();
    if ( selected.size () != 1 || !isPicture ( selected.first () ) )
    {
        image->hide ();
        nextThumb ();
        return;
    }
    if ( watcher.isRunning () )
    {
        idle.start ( 90 );
        return;
    }
    auto& e = a->entry ( selected.first () );
    if ( e.encrypted || e.size > Engine::previewLimit || e.folder )
    {
        image->hide ();
        return;
    }
    startImage ( e, -1 );
}
void Navigator::nextThumb ()
{
    if ( !a || !largeIcons || !prefs.enabled ( "imagePreview", true ) || watcher.isRunning () || idle.isActive () )
        return;
    // The direct ZIP decoder can retrieve a single compressed member without
    // replaying a solid archive. Restrict other formats to user-driven preview.
    if ( !a->nativeZip )
        return;
    while ( thumbRow < std::min ( 500, listing->rowCount () ) )
    {
        int         r = thumbRow++;
        const auto* e = listing->entry ( r );
        if ( e && !e->folder && !e->encrypted && e->size <= Engine::previewLimit && isPicture ( e->path ) )
        {
            startImage ( *e, r );
            break;
        }
    }
}
void Navigator::startImage ( const Entry& e, int row )
{
    pending = e.path;
    watcher.setProperty ( "generation", previewGeneration );
    watcher.setProperty ( "row", row );
    watcher.setFuture (
        QtConcurrent::run (
            [ snapshot = *a, key = e.path, row ]
            {
                try
                {
                    QByteArray bytes = Engine{}.preview ( snapshot, key );
                    QBuffer    buffer ( &bytes );
                    buffer.open ( QIODevice::ReadOnly );
                    QImageReader reader ( &buffer );
                    reader.setAutoTransform ( true );
                    const int n    = row < 0 ? 720 : 216;
                    auto      size = reader.size ();
                    if ( !size.isValid () || qint64 ( size.width () ) * size.height () > 150000000 )
                        return QImage{};
                    if ( size.width () > n || size.height () > n )
                        reader.setScaledSize ( size.scaled ( n, n, Qt::KeepAspectRatio ) );
                    return reader.read ();
                }
                catch ( ... )
                {
                    return QImage{};
                }
            }
        )
    );
}

namespace
{
class Command final : public QAbstractButton
{
    Glyph g;

public:
    Command ( QWidget* owner, Glyph glyph, const QString& text, QAction* action, QMenu* menu )
        : QAbstractButton ( owner )
        , g ( glyph )
    {
        setFocusPolicy ( Qt::NoFocus );
        setCursor ( Qt::PointingHandCursor );
        setText ( text );
        setAccessibleName ( text );
        if ( action )
        {
            setToolTip ( action->text ().remove ( '&' ) + "  " + action->shortcut ().toString () );
            setEnabled ( action->isEnabled () );
            connect (
                action,
                &QAction::changed,
                this,
                [ this, action ]
                {
                    setEnabled ( action->isEnabled () );
                }
            );
            connect ( this, &QAbstractButton::clicked, action, &QAction::trigger );
        }
        else if ( menu )
        {
            auto* menuAction = menu->menuAction ();
            setEnabled ( menuAction->isEnabled () );
            connect (
                menuAction,
                &QAction::changed,
                this,
                [ this, menuAction ]
                {
                    setEnabled ( menuAction->isEnabled () );
                }
            );
            setToolTip ( menu->title ().remove ( '&' ) );
            connect (
                this,
                &QAbstractButton::clicked,
                this,
                [ this, menu ]
                {
                    menu->popup ( mapToGlobal ( QPoint ( 0, height () + 2 ) ) );
                }
            );
        }
    }
    void paintEvent ( QPaintEvent* ) override
    {
        QPainter p ( this );
        p.setRenderHint ( QPainter::Antialiasing, true );
        const bool enabled = isEnabled ();
        if ( underMouse () && enabled )
        {
            p.setPen ( QPen ( colors ().line, 0.8 ) );
            p.setBrush ( isDown () ? colors ().pressed : colors ().hover );
            p.drawRoundedRect ( QRectF ( rect () ).adjusted ( 1.0, 2.0, -1.0, -2.0 ), 6.0, 6.0 );
        }
        const bool showText = height () > 50 && g != Glyph::Down;
        const auto textCol  = enabled ? colors ().text : colors ().subdued;
        if ( g == Glyph::Down )
        {
            az::icon ( Glyph::Down, 12, enabled ? colors ().subdued : colors ().line )
                .paint ( &p, ( width () - 12 ) / 2, ( height () - 12 ) / 2 - ( height () > 50 ? 7 : 0 ), 12, 12 );
            return;
        }
        if ( showText )
        {
            QFont f = font ();
            f.setPointSizeF ( 8.5 );
            f.setWeight ( QFont::Medium );
            p.setFont ( f );
            p.setPen ( textCol );
            p.drawText ( QRect ( 0, height () - 27, width (), 20 ), Qt::AlignCenter, text () );
        }
        const int size = g == Glyph::Star ? 18 : showText ? 28 : 22;
        const int ix   = ( width () - size ) / 2;
        const int iy   = showText ? 11 : ( height () - size ) / 2;
        QIcon     ic   = az::icon ( g, size );
        ic.paint ( &p, ix, iy, size, size, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled );
    }
};
} // namespace

AddressBar::AddressBar ( QWidget* parent )
    : QWidget ( parent )
{
    setObjectName ( "addressBar" );
    setFixedHeight ( 40 );
    auto* root = new QHBoxLayout ( this );
    root->setContentsMargins ( 8, 5, 8, 5 );
    root->setSpacing ( 6 );

    auto makeNav = [ this ] ( const QString& name, Glyph g, const QString& tip )
    {
        auto* btn = new QToolButton;
        btn->setObjectName ( name );
        btn->setIconSize ( { 15, 15 } );
        btn->setFixedSize ( 28, 28 );
        btn->setToolTip ( tip );
        btn->setAccessibleName ( tip );
        btn->setCursor ( Qt::PointingHandCursor );
        btn->setFocusPolicy ( Qt::NoFocus );
        btn->setProperty ( "glyph", int ( g ) );
        return btn;
    };
    backBtn    = makeNav ( "navBack", Glyph::Back, "后退 (Alt+←)" );
    forwardBtn = makeNav ( "navForward", Glyph::Next, "前进 (Alt+→)" );
    upBtn      = makeNav ( "navUp", Glyph::Up, "上一级 (Backspace)" );
    connect ( backBtn, &QToolButton::clicked, this, &AddressBar::backRequested );
    connect ( forwardBtn, &QToolButton::clicked, this, &AddressBar::forwardRequested );
    connect ( upBtn, &QToolButton::clicked, this, &AddressBar::upRequested );
    root->addWidget ( backBtn );
    root->addWidget ( forwardBtn );
    root->addWidget ( upBtn );

    // Breadcrumb / editable address box
    addressBox = new QFrame;
    addressBox->setObjectName ( "addressBox" );
    addressBox->setCursor ( Qt::IBeamCursor );
    addressBox->installEventFilter ( this );
    auto* boxLayout = new QHBoxLayout ( addressBox );
    boxLayout->setContentsMargins ( 6, 2, 6, 2 );
    boxLayout->setSpacing ( 4 );

    formatBadge = new QLabel;
    formatBadge->setObjectName ( "archiveTypeBadge" );
    QFont bf = formatBadge->font ();
    bf.setPointSizeF ( 7.6 );
    bf.setWeight ( QFont::Bold );
    formatBadge->setFont ( bf );
    formatBadge->setAlignment ( Qt::AlignCenter );
    boxLayout->addWidget ( formatBadge );

    crumbHost = new QWidget;
    crumbHost->setObjectName ( "addressCrumbs" );
    crumbHost->installEventFilter ( this );
    crumbLayout = new QHBoxLayout ( crumbHost );
    crumbLayout->setContentsMargins ( 2, 0, 2, 0 );
    crumbLayout->setSpacing ( 2 );
    boxLayout->addWidget ( crumbHost, 1 );

    pathEdit = new QLineEdit;
    pathEdit->setObjectName ( "addressInput" );
    pathEdit->setPlaceholderText ( "输入压缩包内路径，按 Enter 跳转" );
    pathEdit->setFrame ( false );
    pathEdit->hide ();
    pathEdit->installEventFilter ( this );
    boxLayout->addWidget ( pathEdit, 1 );
    connect (
        pathEdit,
        &QLineEdit::returnPressed,
        this,
        [ this ]
        {
            QString target = QDir::fromNativeSeparators ( pathEdit->text ().trimmed () );
            while ( target.startsWith ( '/' ) )
                target.remove ( 0, 1 );
            while ( target.endsWith ( '/' ) )
                target.chop ( 1 );
            setEditing ( false );
            emit pathRequested ( target );
        }
    );
    connect (
        pathEdit,
        &QLineEdit::editingFinished,
        this,
        [ this ]
        {
            if ( editing && !pathEdit->hasFocus () )
                setEditing ( false );
        }
    );
    root->addWidget ( addressBox, 1 );

    // Compact quick filter box
    filterEdit = new QLineEdit;
    filterEdit->setObjectName ( "quickFilter" );
    filterEdit->setPlaceholderText ( "筛选当前目录..." );
    filterEdit->setClearButtonEnabled ( true );
    filterEdit->setFixedWidth ( 196 );
    filterEdit->setFixedHeight ( 28 );
    filterEdit->addAction ( icon ( Glyph::Find, 14, colors ().subdued ), QLineEdit::LeadingPosition );
    filterEdit->installEventFilter ( this );
    connect ( filterEdit, &QLineEdit::textChanged, this, &AddressBar::filterChanged );
    root->addWidget ( filterEdit );

    applyTheme ();
}

void AddressBar::setEditing ( bool on )
{
    editing = on;
    crumbHost->setVisible ( !on );
    pathEdit->setVisible ( on );
    if ( on )
    {
        pathEdit->setText ( QDir::toNativeSeparators ( currentDir ) );
        pathEdit->setFocus ();
        pathEdit->selectAll ();
    }
    applyTheme ();
}

void AddressBar::focusPathEdit ()
{
    setEditing ( true );
}

void AddressBar::focusFilter ()
{
    if ( filterEdit->isVisible () )
    {
        filterEdit->setFocus ();
        filterEdit->selectAll ();
    }
}

void AddressBar::clearFilter ()
{
    if ( filterEdit && !filterEdit->text ().isEmpty () )
        filterEdit->clear ();
}

void AddressBar::updateState (
    const QString& name,
    const QString& format,
    const QString& directory,
    bool           canBack,
    bool           canForward,
    bool           canUp
)
{
    archiveName   = name;
    archiveFormat = format.toUpper ();
    currentDir    = directory;
    backBtn->setEnabled ( canBack );
    forwardBtn->setEnabled ( canForward );
    upBtn->setEnabled ( canUp );
    formatBadge->setText ( archiveFormat.isEmpty () ? QStringLiteral ( "ARC" ) : archiveFormat );
    formatBadge->setVisible ( !archiveName.isEmpty () );
    if ( !editing )
        rebuildCrumbs ();
    else
        pathEdit->setText ( QDir::toNativeSeparators ( currentDir ) );
    applyTheme ();
}

void AddressBar::rebuildCrumbs ()
{
    while ( auto* item = crumbLayout->takeAt ( 0 ) )
    {
        if ( auto* w = item->widget () )
            w->deleteLater ();
        delete item;
    }
    if ( archiveName.isEmpty () )
    {
        crumbLayout->addStretch ( 1 );
        return;
    }
    const auto& c      = colors ();
    auto        addSeg = [ this, &c ] ( const QString& label, const QString& target, bool current )
    {
        auto* btn = new QToolButton;
        btn->setText ( label );
        btn->setCursor ( Qt::PointingHandCursor );
        btn->setFocusPolicy ( Qt::NoFocus );
        btn->setAutoRaise ( true );
        btn->setStyleSheet ( QString (
            "QToolButton{border:0;border-radius:4px;padding:2px 6px;color:%1;font-weight:%2;background:transparent;}"
            "QToolButton:hover{background:%3;color:%4;}"
        )
                .arg (
                    current ? c.text.name () : c.subdued.name (),
                    current ? "600" : "400",
                    c.hover.name (),
                    c.text.name ()
                ) );
        connect (
            btn,
            &QToolButton::clicked,
            this,
            [ this, target ]
            {
                emit pathRequested ( target );
            }
        );
        crumbLayout->addWidget ( btn );
    };
    auto addSep = [ this, &c ]
    {
        auto* sep = new QLabel ( "›" );
        sep->setStyleSheet ( QString ( "color:%1;padding:0 1px;" ).arg ( c.subdued.name () ) );
        crumbLayout->addWidget ( sep );
    };

    const QStringList parts = currentDir.split ( '/', Qt::SkipEmptyParts );
    addSeg ( archiveName, QString{}, parts.isEmpty () );
    QString accum;
    for ( int i = 0; i < parts.size (); ++i )
    {
        addSep ();
        accum = accum.isEmpty () ? parts.at ( i ) : accum + '/' + parts.at ( i );
        addSeg ( parts.at ( i ), accum, i + 1 == parts.size () );
    }
    crumbLayout->addStretch ( 1 );
}

void AddressBar::applyTheme ()
{
    const auto& c = colors ();
    for ( auto* btn : { backBtn, forwardBtn, upBtn } )
    {
        const auto g = static_cast<Glyph> ( btn->property ( "glyph" ).toInt () );
        btn->setIcon ( icon ( g, 15, c.text ) );
        btn->setStyleSheet ( QString (
            "QToolButton{background:transparent;border:0;border-radius:6px;padding:0;}"
            "QToolButton:hover{background:%1;}"
            "QToolButton:pressed{background:%2;}"
        )
                .arg ( c.hover.name (), c.pressed.name () ) );
    }
    if ( addressBox )
        addressBox->setStyleSheet (
            QString ( "QFrame#addressBox{background:%1;border:1px solid %2;border-radius:6px;}" )
                .arg ( c.field.name (), editing ? c.accent.name () : c.line.name () )
        );
    if ( formatBadge )
    {
        QColor badgeBg ( c.dark ? "#1E3A5F" : "#DBEAFE" );
        QColor badgeFg ( c.dark ? "#60A5FA" : "#1D4ED8" );
        if ( archiveFormat == "7Z" || archiveFormat == "XZ" )
        {
            badgeBg = QColor ( c.dark ? "#1F3B2F" : "#DCFCE7" );
            badgeFg = QColor ( c.dark ? "#34D399" : "#047857" );
        }
        else if ( archiveFormat == "RAR" )
        {
            badgeBg = QColor ( c.dark ? "#3A264A" : "#F3E8FF" );
            badgeFg = QColor ( c.dark ? "#C084FC" : "#7E22CE" );
        }
        else if ( archiveFormat.startsWith ( "TAR" ) || archiveFormat == "GZ" || archiveFormat == "BZ2" )
        {
            badgeBg = QColor ( c.dark ? "#3B2F1B" : "#FEF3C7" );
            badgeFg = QColor ( c.dark ? "#FBBF24" : "#B45309" );
        }
        formatBadge->setStyleSheet (
            QString ( "QLabel#archiveTypeBadge{background:%1;color:%2;border-radius:4px;padding:1px 6px;}" )
                .arg ( badgeBg.name (), badgeFg.name () )
        );
    }
    if ( pathEdit )
        pathEdit->setStyleSheet ( "QLineEdit#addressInput{background:transparent;border:0;padding:1px 2px;}" );
    if ( filterEdit )
    {
        filterEdit->setStyleSheet ( QString (
            "QLineEdit#quickFilter{background:%1;border:1px solid %2;border-radius:6px;padding:2px 8px;}"
            "QLineEdit#quickFilter:focus{border:1px solid %3;}"
        )
                .arg ( c.field.name (), c.line.name (), c.accent.name () ) );
        const auto acts = filterEdit->actions ();
        if ( !acts.isEmpty () )
            acts.first ()->setIcon ( icon ( Glyph::Find, 14, c.subdued ) );
    }
    if ( !editing )
        rebuildCrumbs ();
    update ();
}

bool AddressBar::eventFilter ( QObject* obj, QEvent* event )
{
    if ( ( obj == addressBox || obj == crumbHost ) && event->type () == QEvent::MouseButtonPress && !editing )
    {
        auto* me = static_cast<QMouseEvent*> ( event );
        if ( me->button () == Qt::LeftButton )
        {
            setEditing ( true );
            return true;
        }
    }
    if ( obj == pathEdit && event->type () == QEvent::ShortcutOverride )
    {
        auto* ke = static_cast<QKeyEvent*> ( event );
        if ( ke->key () == Qt::Key_Escape )
        {
            ke->accept ();
            return true;
        }
    }
    if ( obj == pathEdit && event->type () == QEvent::KeyPress )
    {
        auto* ke = static_cast<QKeyEvent*> ( event );
        if ( ke->key () == Qt::Key_Escape )
        {
            setEditing ( false );
            emit escapeToView ();
            return true;
        }
    }
    if ( obj == filterEdit && event->type () == QEvent::ShortcutOverride )
    {
        auto* ke = static_cast<QKeyEvent*> ( event );
        if ( ke->key () == Qt::Key_Escape )
        {
            ke->accept ();
            return true;
        }
    }
    if ( obj == filterEdit && event->type () == QEvent::KeyPress )
    {
        auto* ke = static_cast<QKeyEvent*> ( event );
        if ( ke->key () == Qt::Key_Escape )
        {
            if ( !filterEdit->text ().isEmpty () )
                filterEdit->clear ();
            emit escapeToView ();
            return true;
        }
    }
    return QWidget::eventFilter ( obj, event );
}

void AddressBar::resizeEvent ( QResizeEvent* event )
{
    QWidget::resizeEvent ( event );
    if ( filterEdit )
    {
        const bool show = width () >= 640;
        filterEdit->setVisible ( show );
        filterEdit->setFixedWidth ( width () < 780 ? 150 : 196 );
    }
}

void AddressBar::paintEvent ( QPaintEvent* )
{
    QPainter p ( this );
    p.fillRect ( rect (), colors ().raised );
    p.setPen ( colors ().line );
    p.drawLine ( 0, height () - 1, width (), height () - 1 );
}

Toolbar::Toolbar ( QWidget* parent )
    : QWidget ( parent )
{
    setObjectName ( "archiveToolbar" );
    setSize ( false );
}
void Toolbar::build (
    QAction* open,
    QMenu*   history,
    QAction* extract,
    QMenu*   destinations,
    QAction* create,
    QAction* add,
    QAction* remove,
    QAction* test,
    QAction* scan,
    QMenu*   viewMenu,
    QMenu*   codeMenu,
    QAction* home
)
{
    auto push = [ & ] ( int x, int w, Glyph g, QString label, QAction* act, QMenu* menu = nullptr )
    {
        auto* cmd = new Command ( this, g, label, act, menu );
        cmd->setObjectName ( "tool-" + label );
        pieces.append ( cmd );
        rects.append ( QRect ( x, 3, w, 68 ) );
    };
    push ( 2, 64, Glyph::Open, "打开", open );
    push ( 66, 16, Glyph::Down, "最近的文件", nullptr, history );
    push ( 82, 64, Glyph::Extract, "解压", extract );
    push ( 146, 16, Glyph::Down, "解压菜单", nullptr, destinations );
    push ( 182, 68, Glyph::New, "新建", create );
    push ( 276, 68, Glyph::Add, "添加", add );
    push ( 356, 68, Glyph::Delete, "删除", remove );
    push ( 450, 68, Glyph::Test, "测试", test );
    push ( 530, 68, Glyph::Scan, "扫描", scan );
    push ( 624, 68, Glyph::View, "查看", nullptr, viewMenu );
    push ( 704, 68, Glyph::Codepage, "代码页", nullptr, codeMenu );
    push ( 775, 28, Glyph::Star, "启动画面", home );
    resizeEvent ( nullptr );
}
void Toolbar::setSize ( bool small )
{
    compact = small;
    setFixedHeight ( small ? 40 : 74 );
    resizeEvent ( nullptr );
}
void Toolbar::showButtons ( const QStringList& hidden )
{
    for ( auto* piece : std::as_const ( pieces ) )
    {
        const auto text = piece->objectName ().mid ( 5 );
        piece->setVisible (
            !hidden.contains ( text ) && !( text == "最近的文件" && hidden.contains ( "打开" ) )
            && !( text == "解压菜单" && hidden.contains ( "解压" ) )
        );
    }
    resizeEvent ( nullptr );
    update ();
}
void Toolbar::resizeEvent ( QResizeEvent* )
{
    // Reserve the unscaled Home button before rounding shared edges.
    const double scale = std::min ( compact ? .76 : 1., std::max ( 0, width () - 34 ) / 772. );
    if ( pieces.isEmpty () )
        return;
    constexpr int group[]{ 0, 0, 0, 0, 1, 2, 2, 3, 3, 4, 4 };
    separators.clear ();
    int last = -1, x = 4;
    for ( int i = 0; i < pieces.size () - 1; ++i )
    {
        if ( pieces.at ( i )->isHidden () )
            continue;
        const auto& r = rects.at ( i );
        if ( last >= 0 && group[ i ] != group[ last ] )
        {
            const int gap = group[ last ] == 0 ? 20 : 24;
            separators << qRound ( ( x + gap / 2 ) * scale );
            x += gap;
        }
        else if ( last >= 0 && group[ i ] != 0 )
            x += 10;
        const int left = qRound ( scale * x ), right = qRound ( scale * ( x + r.width () ) );
        pieces[ i ]->setGeometry ( left, compact ? 3 : r.y (), right - left, compact ? 34 : r.height () );
        x += r.width ();
        last = i;
    }
    pieces.last ()->setGeometry ( width () - 32, compact ? 6 : 6, 28, 28 );
}
void Toolbar::paintEvent ( QPaintEvent* )
{
    QPainter p ( this );
    p.fillRect ( rect (), colors ().raised );
    p.setPen ( colors ().line );
    for ( int x : std::as_const ( separators ) )
        p.drawLine ( x, compact ? 9 : 16, x, compact ? 31 : 54 );
    p.drawLine ( 0, height () - 1, width (), height () - 1 );
}
} // namespace az
