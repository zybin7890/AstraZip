#include "navigator.h"
#include "zip_index.h"

#include <algorithm>
#include <QAbstractButton>
#include <QAction>
#include <QBuffer>
#include <QCollator>
#include <QContextMenuEvent>
#include <QHeaderView>
#include <QImageReader>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyleOptionHeader>
#include <QTableView>
#include <QtConcurrentRun>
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
// Leave the full text width to the column label. Keep native hit testing,
// section movement, keyboard sorting and header menus.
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
        p->save ();
        QHeaderView::paintSection ( p, area, index );
        p->restore ();
        if ( !isSortIndicatorShown () || index != sortIndicatorSection () )
            return;
        p->save ();
        p->setRenderHint ( QPainter::Antialiasing );
        p->setPen ( QPen ( colors ().subdued, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
        p->translate ( area.center ().x (), area.top () + 2 );
        const qreal dy = sortIndicatorOrder () == Qt::AscendingOrder ? 1.25 : -1.25;
        p->drawPolyline ( QPolygonF{ { -3, dy }, { 0, -dy }, { 3, dy } } );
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
class PreviewLabel final : public QLabel
{
    QImage original;
    void fit ()
    {
        if ( original.isNull () || width () < 1 || height () < 1 )
            return;
        const auto dpr = devicePixelRatioF ();
        auto pixmap = QPixmap::fromImage ( original.scaled ( size () * dpr, Qt::KeepAspectRatio,
                                                              Qt::SmoothTransformation ) );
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
        const auto dot = name.lastIndexOf ( '.' );
        return !e.folder && dot > 0 ? name.mid ( dot + 1 ) : QString{};
    }
    case 12:
    {
        QStringList flags;
        if ( e.zipMetadata & AZ_META_ZIP64 ) flags << "ZIP64";
        if ( e.zipMetadata & AZ_META_UTF8 ) flags << "UTF-8";
        if ( e.zipMetadata & AZ_META_UNICODE_PATH ) flags << "Unicode 路径";
        if ( e.zipMetadata & AZ_META_NTFS ) flags << "NTFS";
        if ( e.zipMetadata & AZ_META_UNIX_TIME ) flags << "Unix 时间";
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
    beginResetModel ();
    archive = a;
    rows.clear ();
    fullPaths = false;
    thumbnails.clear ();
    folderSize = prefs.enabled ( "folderSize" );
    if ( a )
    {
        rows = a->children.value ( path );
        if ( !path.isEmpty () && prefs.enabled ( "dots", true ) )
            rows.prepend ( -1 );
    }
    endResetModel ();
    sort ( column, order );
}
void Listing::showMatches ( const Archive* a, QList<int> matches )
{
    beginResetModel ();
    archive    = a;
    rows       = std::move ( matches );
    folderSize = fullPaths = true;
    thumbnails.clear ();
    endResetModel ();
}
void Listing::applyOptions ( const QString& path, const Options& prefs )
{
    const bool wantParent = archive && !path.isEmpty () && prefs.enabled ( "dots", true );
    const bool hasParent  = !rows.isEmpty () && rows.first () < 0;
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
    tree->setMinimumWidth ( 95 );
    tree->setSelectionMode ( QAbstractItemView::SingleSelection );
    tree->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
    tree->setStyleSheet (
        "QTreeWidget{border:none;border-radius:0;}QTreeWidget::item{min-height:18px;padding:0 2px;}"
        "QTreeWidget::item:selected:!active{background:rgba(145,145,145,51);}"
    );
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
    connect ( main, &QSplitter::splitterMoved, this, [this] {
        if ( comment->isVisible () )
            prefs.set ( "commentHeight", comment->height () );
    } );
    connect ( sidebar, &QSplitter::splitterMoved, this, [this] {
        if ( image->isVisible () )
            prefs.set ( "previewHeight", image->height () );
    } );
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
    icons->setMovement ( QListView::Static );
    icons->setUniformItemSizes ( true );
    icons->setWrapping ( true );
    icons->setWordWrap ( true );
    table->setIconSize ( { 16, 16 } );
    table->setWordWrap ( false );
    table->setTabKeyNavigation ( false );
    table->setSelectionBehavior ( QAbstractItemView::SelectRows );
    table->verticalHeader ()->hide ();
    table->verticalHeader ()->setMinimumSectionSize ( 18 );
    table->verticalHeader ()->setDefaultSectionSize ( 19 );
    icons->setStyleSheet ( "QListView{border:none;}" );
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
    table->sortByColumn ( std::clamp ( prefs.number ( "sortColumn" ), 0, header->count () - 1 ),
                          prefs.enabled ( "sortDescending" ) ? Qt::DescendingOrder : Qt::AscendingOrder );
    connect ( header, &QHeaderView::sortIndicatorChanged, this, [this] ( int col, Qt::SortOrder order ) {
        if ( col >= 0 )
        {
            prefs.set ( "sortColumn", col );
            prefs.set ( "sortDescending", order == Qt::DescendingOrder );
        }
    } );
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
                    sidebar->setSizes ( { std::max ( 32, sidebar->height () - sidebar->handleWidth () - height ), height } );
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
    table->setShowGrid ( prefs.enabled ( "grid" ) );
    table->setStyleSheet (
        "QTableView{border:none;border-radius:0;gridline-color:" + colors ().line.name ()
        + ";}"
          "QHeaderView{border:0;border-radius:0;}QHeaderView::section{padding:1px 4px 0px;border-color:"
        + colors ().field.name ()
        + ";}QTableView::item{padding:0px 5px 0px 1px;}"
          "QScrollBar:horizontal{height:16px;margin:0 17px;}"
          "QScrollBar::handle:horizontal{margin:6px 0;}"
          "QScrollBar::handle:horizontal:hover{margin:5px 0;}"
    );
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
        std::max ( 20, table->horizontalHeader ()->fontMetrics ().height () + 3 )
    );
    table->verticalHeader ()->setDefaultSectionSize ( std::max ( 19, QFontMetrics ( listFont ).height () + 2 ) );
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
    emit selectionUpdated ();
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
        icons->setIconSize ( type == 1 ? QSize ( 16, 16 ) : largeIcons ? QSize ( size, size ) : QSize ( 40, 40 ) );
        icons->setGridSize ( type == 1 ? QSize ( 200, 23 ) : largeIcons ? QSize ( size + 38, size + 40 ) : QSize ( 100, 81 ) );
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
void toolArt ( QPainter& p, Glyph g, QColor color )
{
    p.setRenderHint ( QPainter::Antialiasing );
    p.setBrush ( Qt::NoBrush );
    p.setPen ( QPen ( color, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
    auto line = [ & ] ( qreal x, qreal y, qreal a, qreal b )
    {
        p.drawLine ( QPointF ( x, y ), QPointF ( a, b ) );
    };
    auto round = [ & ] ( qreal x, qreal y, qreal w, qreal h, qreal r )
    {
        p.drawRoundedRect ( QRectF ( x, y, w, h ), r, r );
    };
    auto points = [ & ] ( QPolygonF poly )
    {
        p.drawPolyline ( poly );
    };
    switch ( g )
    {
    case Glyph::Open:
        round ( 2, 2, 17, 20, 2 );
        points ( { { 20, 5 }, { 22, 6 }, { 22, 18 }, { 20, 19 } } );
        line ( 7, 12, 14, 12 );
        points ( { { 11, 9 }, { 14, 12 }, { 11, 15 } } );
        break;
    case Glyph::Extract:
        points (
            { { 6, 2 },
                { 4, 2 },
                { 2, 4 },
                { 2, 20 },
                { 4, 22 },
                { 20, 22 },
                { 22, 20 },
                { 22, 4 },
                { 20, 2 },
                { 18, 2 } }
        );
        line ( 8, 3, 9, 5 );
        line ( 16, 3, 15, 5 );
        line ( 10, 7, 11, 9 );
        line ( 14, 7, 13, 9 );
        round ( 10, 11, 4, 7, 1 );
        line ( 11, 14, 13, 14 );
        break;
    case Glyph::New:
        round ( 2, 2, 20, 20, 3 );
        round ( 10.5, 5, 3, 6, 1 );
        for ( int i = 0; i < 4; ++i )
            line ( 10.5 + ( i % 2 ) * 2, 13 + i * 2, 11.5 + ( i % 2 ) * 2, 13 + i * 2 );
        break;
    case Glyph::Add:
    case Glyph::Delete:
        points ( { { 5, 2 }, { 14, 2 }, { 21, 9 }, { 21, 20 }, { 19, 22 }, { 5, 22 }, { 3, 20 }, { 3, 4 }, { 5, 2 } } );
        points ( { { 14, 3 }, { 14, 9 }, { 20, 9 } } );
        line ( 9, 15, 15, 15 );
        if ( g == Glyph::Add )
            line ( 12, 12, 12, 18 );
        break;
    case Glyph::Test:
        for ( int i = 0; i < 3; ++i )
            line ( 10, 5 + 7 * i, 22, 5 + 7 * i );
        points ( { { 2, 4 }, { 4, 6 }, { 7, 2 } } );
        points ( { { 2, 11 }, { 4, 13 }, { 7, 9 } } );
        line ( 2, 17, 6, 21 );
        line ( 2, 21, 6, 17 );
        break;
    case Glyph::View:
        round ( 2, 4, 20, 16, 3 );
        line ( 9, 5, 9, 19 );
        line ( 3, 10, 21, 10 );
        line ( 3, 15, 21, 15 );
        break;
    case Glyph::Codepage:
        p.drawEllipse ( QPointF ( 12, 12 ), 9.5, 9.5 );
        p.drawEllipse ( QPointF ( 12, 12 ), 4, 9.5 );
        line ( 4, 9, 20, 9 );
        line ( 4, 15, 20, 15 );
        break;
    case Glyph::Scan:
        points (
            { { 12, 1 }, { 22, 5 }, { 21, 15 }, { 18, 20 }, { 12, 23 }, { 6, 20 }, { 3, 15 }, { 2, 5 }, { 12, 1 } }
        );
        points ( { { 8, 12 }, { 11, 15 }, { 16, 9 } } );
        break;
    case Glyph::Star:
        points ( { { 2, 10 }, { 12, 2 }, { 22, 10 }, { 22, 22 }, { 2, 22 }, { 2, 10 } } );
        points ( { { 9, 21 }, { 9, 13 }, { 15, 13 }, { 15, 21 } } );
        break;
    default:
        az::icon ( g, 26, color ).paint ( &p, -1, -1, 26, 26 );
        break;
    }
}
class Command final : public QAbstractButton
{
    Glyph g;

public:
    Command ( QWidget* owner, Glyph glyph, const QString& text, QAction* action, QMenu* menu )
        : QAbstractButton ( owner )
        , g ( glyph )
    {
        setFocusPolicy ( Qt::NoFocus );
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
                    menu->popup ( mapToGlobal ( QPoint ( 0, height () ) ) );
                }
            );
        }
    }
    void paintEvent ( QPaintEvent* ) override
    {
        QPainter p ( this );
        p.setRenderHint ( QPainter::Antialiasing );
        if ( underMouse () && isEnabled () )
        {
            p.setPen ( Qt::NoPen );
            p.setBrush ( QColor ( 135, 151, 175, isDown () ? 60 : 35 ) );
            p.drawRoundedRect ( QRectF ( rect () ).adjusted ( 1, 1, -1, -1 ), 5, 5 );
        }
        const bool showText = height () > 50 && g != Glyph::Down;
        const auto color    = isEnabled () ? colors ().text : colors ().subdued;
        p.setPen ( color );
        if ( showText )
            p.drawText ( QRect ( 0, height () - 31, width (), 22 ), Qt::AlignCenter, text () );
        if ( g == Glyph::Down )
        {
            az::icon ( Glyph::Down, 11, color )
                .paint ( &p, ( width () - 11 ) / 2, ( height () - 11 ) / 2 - ( height () > 50 ? 8 : 0 ), 11, 11 );
            return;
        }
        const int size = g == Glyph::Star ? 17 : showText ? 26 : 21;
        p.translate ( ( width () - size ) / 2., showText ? 11. : ( height () - size ) / 2. );
        p.scale ( size / 24., size / 24. );
        toolArt ( p, g, color );
    }
};
} // namespace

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
        rects.append ( QRect ( x, 3, w, 70 ) );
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
    setFixedHeight ( small ? 39 : 76 );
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
    const double scale = std::min ( compact ? .76 : 1., std::max ( 0, width () - 32 ) / 772. );
    if ( pieces.isEmpty () )
        return;
    // Retain the original inter-group spacing, packing hidden controls out
    // so that a customized toolbar doesn't leave unclickable gaps.
    constexpr int group[]{ 0, 0, 0, 0, 1, 2, 2, 3, 3, 4, 4 };
    separators.clear ();
    int last = -1, x = 2;
    for ( int i = 0; i < pieces.size () - 1; ++i )
    {
        if ( pieces.at ( i )->isHidden () )
            continue;
        const auto& r = rects.at ( i );
        if ( last >= 0 && group[ i ] != group[ last ] )
        {
            const int gap = group[ last ] == 0 ? 20 : 26;
            separators << qRound ( ( x + gap / 2 ) * scale );
            x += gap;
        }
        else if ( last >= 0 && group[ i ] != 0 )
            x += 12;
        const int left = qRound ( scale * x ), right = qRound ( scale * ( x + r.width () ) );
        pieces[ i ]->setGeometry ( left, compact ? 2 : r.y (), right - left, compact ? 35 : r.height () );
        x += r.width ();
        last = i;
    }
    pieces.last ()->setGeometry ( width () - 30, 2, 28, 28 );
}
void Toolbar::paintEvent ( QPaintEvent* )
{
    QPainter        p ( this );
    QLinearGradient fill ( 0, 0, width (), height () );
    if ( colors ().dark )
    {
        fill.setColorAt ( 0, QColor ( "#1c2028" ) );
        fill.setColorAt ( .5, QColor ( "#1f222b" ) );
        fill.setColorAt ( 1, QColor ( "#1c2029" ) );
    }
    else
    {
        fill.setColorAt ( 0, QColor ( "#f2f6ff" ) );
        fill.setColorAt ( 1, QColor ( "#edf1fa" ) );
    }
    p.fillRect ( rect (), fill );
    p.setPen ( colors ().line );
    for ( int x : std::as_const ( separators ) )
        p.drawLine ( x, compact ? 6 : 16, x, compact ? 32 : 47 );
}
} // namespace az
