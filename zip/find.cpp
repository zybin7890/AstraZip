#include "dialogs.h"
#include "navigator.h"

#include <algorithm>
#include <limits>
#include <QCheckBox>
#include <QDateEdit>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QShortcut>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>

namespace az
{
namespace
{
class ResultsView final : public QTableView
{
    void paintEvent ( QPaintEvent* event ) override
    {
        QTableView::paintEvent ( event );
        QPainter p ( viewport () );
        p.setPen ( QPen ( colors ().line, 0 ) );
        for ( int c = 0; c < horizontalHeader ()->count () - 1; ++c )
        {
            const int x = columnViewportPosition ( c ) + columnWidth ( c ) - 1;
            p.drawLine ( x, 0, x, viewport ()->height () );
        }
    }
};

class DateInput final : public QDateEdit
{
public:
    using QDateEdit::QDateEdit;
    void paintEvent ( QPaintEvent* event ) override
    {
        QDateEdit::paintEvent ( event );
        QPainter p ( this );
        icon ( Glyph::Down, 14 ).paint ( &p, width () - 20, ( height () - 14 ) / 2, 14, 14 );
    }
};

struct Search
{
    enum Scope
    {
        ArchiveWide,
        Branch,
        Direct
    } scope = ArchiveWide;
    enum Kind
    {
        Files,
        Folders,
        Anything
    } kind                                = Files;
    Qt::CaseSensitivity       sensitivity = Qt::CaseInsensitive;
    QString                   prefix, literal;
    QList<QRegularExpression> masks;
    qint64                    minimum = -1, maximum = -1;
    QDate                     first, last;
    bool                      nameOnly = false;

    bool setText ( QString text )
    {
#ifndef Q_OS_WIN
        text.replace ( '\\', '/' );
#endif
        // Plain text includes spaces and semicolons. Globs apply to the whole
        // displayed path, with * and ? also allowed to cross folder boundaries.
        if ( !text.contains ( '*' ) && !text.contains ( '?' ) )
        {
            literal = std::move ( text );
            return true;
        }
        for ( const auto& mask : text.split ( ';', Qt::SkipEmptyParts ) )
        {
            auto expression = QRegularExpression::escape ( mask );
            expression.replace ( "\\*", ".*" ).replace ( "\\?", "." );
            QRegularExpression pattern ( QRegularExpression::anchoredPattern ( expression ) );
            if ( sensitivity == Qt::CaseInsensitive )
                pattern.setPatternOptions ( QRegularExpression::CaseInsensitiveOption );
            if ( !pattern.isValid () )
                return false;
            masks.append ( std::move ( pattern ) );
        }
        return true;
    }
    bool matches ( const Entry& entry ) const
    {
        if ( ( kind == Files && entry.folder ) || ( kind == Folders && !entry.folder ) )
            return false;
        if ( scope != ArchiveWide && !entry.path.startsWith ( prefix ) )
            return false;
        if ( scope == Direct && entry.path.indexOf ( '/', prefix.size () ) >= 0 )
            return false;
        if ( ( minimum >= 0 && entry.size < minimum )
             || ( maximum >= 0 && ( entry.size < 0 || entry.size > maximum ) ) )
            return false;
        if ( first.isValid () || last.isValid () )
        {
            const auto day = QDate::fromString ( entry.modified.left ( 10 ), Qt::ISODate );
            if ( !day.isValid () || ( first.isValid () && day < first ) || ( last.isValid () && day > last ) )
                return false;
        }
        if ( literal.isEmpty () && masks.isEmpty () )
            return true;
        const auto value = nameOnly ? entry.name () : QDir::toNativeSeparators ( entry.path );
        if ( masks.isEmpty () )
            return value.contains ( literal, sensitivity );
        return std::any_of (
            masks.cbegin (),
            masks.cend (),
            [ & ] ( const auto& m )
            {
                return m.match ( value ).hasMatch ();
            }
        );
    }
};

bool readSize ( const QString& text, qint64 scale, qint64& size )
{
    if ( text.isEmpty () )
        return true;
    bool       ok = false;
    const auto n  = text.toLongLong ( &ok );
    if ( !ok || n < 0 || n > std::numeric_limits<qint64>::max () / scale )
        return false;
    size = n * scale;
    return true;
}
} // namespace

FindResult findEntries (
    QWidget*                                              parent,
    const Archive&                                        archive,
    const QString&                                        folder,
    bool                                                  allowDelete,
    const std::function<bool ( QWidget*, const Entry& )>& preview,
    Options*                                              options
)
{
    QDialog dialog ( parent );
    dialog.setWindowTitle ( "查找文件" );
    dialog.setObjectName ( "findDialog" );
    dialog.setSizeGripEnabled ( true );
    dialog.resize ( 756, 522 );
    dialog.setMinimumSize ( 632, 368 );
    auto* layout = new QVBoxLayout ( &dialog );
    layout->setContentsMargins ( 10, 8, 10, 8 );
    layout->setSpacing ( 6 );

    auto* query = new QHBoxLayout;
    query->setSpacing ( 6 );
    auto* label = new QLabel ( "查找内容(&F):" );
    label->setMinimumWidth ( 106 );
    auto* input = new QLineEdit;
    input->setObjectName ( "findInput" );
    input->setClearButtonEnabled ( true );
    input->setToolTip ( "按路径查找。* 匹配任意字符，? 匹配单个字符。可用分号分隔通配符，如 *.txt;*.csv" );
    label->setBuddy ( input );
    auto* toggle = new QToolButton;
    toggle->setObjectName ( "findAdvanced" );
    toggle->setAccessibleName ( "高级筛选" );
    toggle->setToolTip ( "高级筛选" );
    toggle->setIcon ( icon ( Glyph::Sliders, 18 ) );
    toggle->setCheckable ( true );
    toggle->setFixedSize ( 28, 26 );
    toggle->setStyleSheet ( "QToolButton{border-radius:5px;padding:2px;}" );
    query->addWidget ( label );
    query->addWidget ( input, 1 );
    query->addWidget ( toggle );
    layout->addLayout ( query );

    auto* more = new QWidget;
    more->setObjectName ( "findFilters" );
    auto* grid = new QGridLayout ( more );
    grid->setContentsMargins ( 0, 2, 0, 2 );
    grid->setHorizontalSpacing ( 10 );
    grid->setVerticalSpacing ( 6 );
    auto* scope = new ComboBox;
    scope->setObjectName ( "findScope" );
    scope->addItem ( "整个压缩包", Search::ArchiveWide );
    if ( !folder.isEmpty () )
        scope->addItem ( "当前及子文件夹", Search::Branch );
    scope->addItem ( "仅当前文件夹", Search::Direct );
    scope->setToolTip (
        "当前文件夹  " + ( folder.isEmpty () ? QString ( "/" ) : QDir::toNativeSeparators ( folder ) )
    );
    auto* kind = new ComboBox;
    kind->setObjectName ( "findKind" );
    kind->addItems ( { "文件", "文件夹", "文件和文件夹" } );
    auto* sensitive = new QCheckBox ( "区分大小写" );
    sensitive->setObjectName ( "findCase" );
    auto* nameOnly = new QCheckBox ( "仅匹配文件名" );
    nameOnly->setObjectName ( "findNameOnly" );
    grid->addWidget ( new QLabel ( "查找范围" ), 0, 0 );
    grid->addWidget ( scope, 0, 1 );
    grid->addWidget ( kind, 0, 2 );
    grid->addWidget ( sensitive, 0, 3 );
    grid->addWidget ( nameOnly, 0, 4 );

    auto bound = [] ( const QString& name, const QString& prompt )
    {
        auto* box = new QLineEdit;
        box->setObjectName ( name );
        box->setPlaceholderText ( prompt );
        box->setAccessibleName ( prompt );
        box->setValidator ( new QRegularExpressionValidator ( QRegularExpression ( "[0-9]{0,19}" ), box ) );
        box->setMinimumWidth ( 90 );
        box->setClearButtonEnabled ( true );
        return box;
    };
    auto *minimum = bound ( "findMin", "最小值" ), *maximum = bound ( "findMax", "最大值" );
    auto* units = new ComboBox;
    units->setObjectName ( "findUnit" );
    units->addItems ( { "字节", "KiB", "MiB", "GiB" } );
    auto* reset = button ( "重置筛选" );
    reset->setObjectName ( "findReset" );
    grid->addWidget ( new QLabel ( "原始大小" ), 1, 0 );
    grid->addWidget ( minimum, 1, 1 );
    grid->addWidget ( maximum, 1, 2 );
    grid->addWidget ( units, 1, 3 );
    grid->addWidget ( reset, 1, 4 );

    auto* range = new ComboBox;
    range->setObjectName ( "findPeriod" );
    range->addItems ( { "不限", "今天", "最近 7 天", "最近 30 天", "自定义日期" } );
    auto date = [] ( const QString& name, const QDate& initial )
    {
        auto* box = new DateInput ( initial );
        box->setObjectName ( name );
        box->setCalendarPopup ( true );
        box->setDisplayFormat ( "yyyy-MM-dd" );
        box->setStyleSheet (
            "QDateEdit{background:" + colors ().raised.name () + ";border:1px solid " + colors ().line.name ()
            + ";border-bottom-color:" + colors ().subdued.name ()
            + ";border-radius:5px;padding:3px 6px;}"
              "QDateEdit:focus{border-bottom:2px solid "
            + colors ().accent.name ()
            + ";}"
              "QDateEdit::drop-down{border:0;width:22px;background:transparent;}QDateEdit::down-arrow{image:none;}"
        );
        return box;
    };
    auto *from = date ( "findStart", QDate::currentDate ().addDays ( -29 ) ),
         *to   = date ( "findEnd", QDate::currentDate () );
    from->setAccessibleName ( "开始日期" );
    to->setAccessibleName ( "结束日期" );
    auto* dates   = new QWidget;
    auto* dateRow = new QHBoxLayout ( dates );
    dateRow->setContentsMargins ( 0, 0, 0, 0 );
    dateRow->addWidget ( from, 1 );
    dateRow->addWidget ( new QLabel ( "至" ) );
    dateRow->addWidget ( to, 1 );
    dates->hide ();
    grid->addWidget ( new QLabel ( "修改日期" ), 2, 0 );
    grid->addWidget ( range, 2, 1 );
    grid->addWidget ( dates, 2, 2, 1, 3 );
    grid->setColumnStretch ( 1, 2 );
    grid->setColumnStretch ( 2, 2 );
    grid->setColumnStretch ( 3, 1 );
    grid->setColumnStretch ( 4, 1 );
    layout->addWidget ( more );
    more->hide ();
    QObject::connect ( toggle, &QToolButton::toggled, more, &QWidget::setVisible );

    auto* line = new QFrame;
    line->setFrameShape ( QFrame::HLine );
    line->setFixedHeight ( 1 );
    line->setStyleSheet ( "background:" + colors ().line.name () + ";border:0;" );
    layout->addWidget ( line );
    auto* table = new ResultsView;
    table->setObjectName ( "findResults" );
    auto* results = new Listing ( table );
    results->showMatches ( &archive, {} );
    table->setModel ( results );
    table->setEditTriggers ( QAbstractItemView::NoEditTriggers );
    table->setSelectionMode ( QAbstractItemView::ExtendedSelection );
    table->setSelectionBehavior ( QAbstractItemView::SelectRows );
    table->setWordWrap ( false );
    table->setShowGrid ( false );
    table->setAlternatingRowColors ( true );
    table->setIconSize ( { 18, 18 } );
    table->setHorizontalScrollMode ( QAbstractItemView::ScrollPerPixel );
    table->setTextElideMode ( Qt::ElideMiddle );
    table->verticalHeader ()->hide ();
    table->verticalHeader ()->setMinimumSectionSize ( 26 );
    table->verticalHeader ()->setDefaultSectionSize ( std::max ( 28, table->fontMetrics ().height () + 10 ) );
    auto* header = table->horizontalHeader ();
    header->setMinimumSectionSize ( 58 );
    header->setFixedHeight ( std::max ( 30, header->fontMetrics ().height () + 10 ) );
    header->setDefaultAlignment ( Qt::AlignLeft | Qt::AlignVCenter );
    header->setSortIndicator ( -1, Qt::AscendingOrder );
    table->setSortingEnabled ( true );
    const int widths[] =
        { options ? std::clamp ( options->number ( "findNameWidth", 300 ), 58, 4096 ) : 300, 100, 100, 150, 154 };
    for ( int c = 0; c < results->columnCount (); ++c )
        table->setColumnWidth ( c, widths[ c ] );
    if ( options )
        QObject::connect (
            header,
            &QHeaderView::sectionResized,
            table,
            [ options ] ( int col, int, int width )
            {
                if ( !col && width >= 58 )
                    options->set ( "findNameWidth", width );
            }
        );
    table->setStyleSheet ( QString (
        "QTableView#findResults{border:1px solid %1;border-radius:8px;background:%2;alternate-background-color:%3;}"
        "QTableView#findResults::item{padding:0 8px;border:none;}"
        "QHeaderView::section{background:%4;border:0;border-bottom:1px solid %1;padding:3px 8px;}"
    )
            .arg (
                colors ().line.name (),
                colors ().field.name (),
                colors ().dark ? "#1E2128" : "#F7F9FC",
                colors ().raised.name ()
            ) );
    layout->addWidget ( table, 1 );

    auto* bottom = new QHBoxLayout;
    bottom->setContentsMargins ( 0, 0, 10, 0 );
    bottom->setSpacing ( 12 );
    auto* status = new QLabel;
    status->setObjectName ( "findCount" );
    status->setSizePolicy ( QSizePolicy::Ignored, QSizePolicy::Preferred );
    status->setTextFormat ( Qt::PlainText );
    bottom->addWidget ( status, 1 );
    auto action = [ & ] ( const QString& name, const QString& text )
    {
        auto* key = button ( text );
        key->setObjectName ( name );
        key->setMinimumSize ( 78, 28 );
        key->setStyleSheet ( "QPushButton:disabled{color:" + colors ().subdued.name () + ";}" );
        bottom->addWidget ( key );
        return key;
    };
    auto *show = action ( "findPreview", "预览" ), *go = action ( "findGo", "定位" );
    auto *remove = action ( "findRemove", "删除" ), *extract = action ( "findExtract", "解压" );
    auto* close = action ( "findClose", "关闭" );
    layout->addLayout ( bottom );

    FindResult result;
    auto*      selection     = table->selectionModel ();
    auto       updateActions = [ & ]
    {
        const auto ranges = selection->selection ();
        int        n      = 0;
        for ( const auto& r : ranges )
            n += r.height ();
        const auto* entry = n == 1 ? results->entry ( ranges.first ().top () ) : nullptr;
        go->setVisible ( entry );
        go->setEnabled ( entry );
        show->setVisible ( entry && !entry->folder );
        show->setEnabled ( entry && !entry->folder && preview && entry->size <= Engine::previewLimit );
        show->setToolTip (
            entry && entry->size > Engine::previewLimit ? "仅支持预览 32 MB 以内的文件。"
            : entry && allowDelete && archive.canUpdateDocument ( *entry ) && entry->size <= 4 * 1024 * 1024
                ? "预览文件或编辑 UTF-8 文本 (F3)"
                : "只读预览 (F3)"
        );
        extract->setEnabled ( n != 0 );
        remove->setEnabled ( n != 0 && allowDelete );
        if ( results->rowCount () )
            status->setText ( n ? QString ( "已选择 %1 / %2" ).arg ( n ).arg ( results->rowCount () ) : QString{} );
    };
    QObject::connect ( selection, &QItemSelectionModel::selectionChanged, &dialog, updateActions );

    // Keep only archive indices. Yield between scan slices, never exposing a
    // stale or partial selection to extraction or deletion.
    Search     filter;
    QList<int> matches;
    int        cursor      = 0;
    bool       focusResult = false;
    QTimer     debounce, slice;
    debounce.setSingleShot ( true );
    slice.setSingleShot ( true );
    auto scan = [ & ]
    {
        QElapsedTimer budget;
        budget.start ();
        const int count = int ( archive.entries.size () );
        while ( cursor < count )
        {
            const int end = cursor + std::min ( 512, count - cursor );
            for ( ; cursor < end; ++cursor )
                if ( filter.matches ( archive.entries.at ( cursor ) ) )
                    matches.append ( cursor );
            if ( cursor < count && budget.elapsed () >= 6 )
            {
                status->setText ( QString ( "正在查找  %1 / %2" ).arg ( cursor ).arg ( count ) );
                slice.start ( 0 );
                return;
            }
        }
        results->showMatches ( &archive, std::move ( matches ) );
        if ( header->sortIndicatorSection () >= 0 )
            results->sort ( header->sortIndicatorSection (), header->sortIndicatorOrder () );
        status->setText ( results->rowCount () ? QString{} : "没有找到匹配的文件。" );
        if ( focusResult && results->rowCount () )
        {
            table->setFocus ();
            table->selectRow ( 0 );
        }
        updateActions ();
    };
    auto clearResults = [ & ]
    {
        debounce.stop ();
        slice.stop ();
        if ( results->rowCount () )
            results->showMatches ( &archive, {} );
        status->clear ();
        updateActions ();
    };
    auto refresh = [ & ] ( bool select )
    {
        clearResults ();
        cursor = 0;
        matches.clear ();
        focusResult  = select;
        filter       = {};
        filter.kind  = Search::Kind ( kind->currentIndex () );
        filter.scope = Search::Scope ( scope->currentData ().toInt () );
        if ( !folder.isEmpty () )
            filter.prefix = folder + '/';
        filter.nameOnly = nameOnly->isChecked ();
        if ( sensitive->isChecked () )
            filter.sensitivity = Qt::CaseSensitive;
        const bool active = filter.nameOnly || sensitive->isChecked () || scope->currentIndex ()
                         || kind->currentIndex () || !minimum->text ().isEmpty () || !maximum->text ().isEmpty ()
                         || range->currentIndex ();
        toggle->setIcon ( icon ( Glyph::Sliders, 18, active ? colors ().accent : colors ().text ) );
        toggle->setToolTip ( active ? "高级筛选（已启用）" : "高级筛选" );
        if ( !filter.setText ( input->text () ) )
        {
            status->setText ( "无效的通配符。" );
            return;
        }
        const qint64 factor = qint64 ( 1 ) << ( units->currentIndex () * 10 );
        if ( !readSize ( minimum->text (), factor, filter.minimum )
             || !readSize ( maximum->text (), factor, filter.maximum ) )
        {
            status->setText ( "大小超出可用范围。" );
            return;
        }
        if ( filter.maximum >= 0 && filter.minimum > filter.maximum )
        {
            status->setText ( "最小值不能大于最大值。" );
            return;
        }
        if ( range->currentIndex () == 4 )
        {
            filter.first = from->date ();
            filter.last  = to->date ();
            if ( filter.first > filter.last )
            {
                status->setText ( "开始日期不能晚于结束日期。" );
                return;
            }
        }
        else if ( range->currentIndex () > 0 )
        {
            const int days[] = { 0, 1, 7, 30 };
            filter.last      = QDate::currentDate ();
            filter.first     = filter.last.addDays ( 1 - days[ range->currentIndex () ] );
        }
        scan ();
    };
    auto queue = [ & ]
    {
        clearResults ();
        debounce.start ( 110 );
    };
    QObject::connect ( &slice, &QTimer::timeout, &dialog, scan );
    QObject::connect (
        &debounce,
        &QTimer::timeout,
        &dialog,
        [ & ]
        {
            refresh ( false );
        }
    );
    for ( auto* field : { input, minimum, maximum } )
    {
        QObject::connect ( field, &QLineEdit::textChanged, &dialog, queue );
        QObject::connect (
            field,
            &QLineEdit::returnPressed,
            &dialog,
            [ & ]
            {
                refresh ( true );
            }
        );
    }
    for ( auto* box : { scope, kind, units, range } )
        QObject::connect ( box, &QComboBox::currentIndexChanged, &dialog, queue );
    QObject::connect (
        range,
        &QComboBox::currentIndexChanged,
        dates,
        [ = ] ( int value )
        {
            dates->setVisible ( value == 4 );
        }
    );
    for ( auto* box : { from, to } )
        QObject::connect ( box, &QDateEdit::dateChanged, &dialog, queue );
    for ( auto* box : { nameOnly, sensitive } )
        QObject::connect ( box, &QCheckBox::toggled, &dialog, queue );
    QObject::connect (
        reset,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            for ( auto* box : { scope, kind, units, range } )
                box->setCurrentIndex ( 0 );
            sensitive->setChecked ( false );
            nameOnly->setChecked ( false );
            minimum->clear ();
            maximum->clear ();
            from->setDate ( QDate::currentDate ().addDays ( -29 ) );
            to->setDate ( QDate::currentDate () );
            refresh ( false );
            input->setFocus ();
        }
    );

    auto finish = [ & ] ( FindResult::Operation operation )
    {
        const auto rows = selection->selectedRows ();
        if ( rows.isEmpty () || ( operation == FindResult::Remove && !allowDelete ) )
            return;
        result.operation = operation;
        for ( const auto& row : rows )
            result.paths.append ( row.data ( Qt::UserRole ).toString () );
        dialog.accept ();
    };
    QObject::connect (
        go,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            finish ( FindResult::Locate );
        }
    );
    QObject::connect (
        table,
        &QTableView::activated,
        &dialog,
        [ & ] ( const QModelIndex& index )
        {
            if ( index.isValid () )
            {
                result.paths = { index.data ( Qt::UserRole ).toString () };
                dialog.accept ();
            }
        }
    );
    QObject::connect (
        show,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            const auto rows = selection->selectedRows ();
            if ( rows.size () == 1 && preview && preview ( &dialog, *results->entry ( rows.first ().row () ) ) )
                dialog.accept ();
        }
    );
    QObject::connect (
        extract,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            finish ( FindResult::Extract );
        }
    );
    QObject::connect (
        remove,
        &QPushButton::clicked,
        &dialog,
        [ & ]
        {
            finish ( FindResult::Remove );
        }
    );
    QObject::connect ( close, &QPushButton::clicked, &dialog, &QDialog::reject );
    QObject::connect (
        new QShortcut ( QKeySequence ( "F3" ), &dialog ),
        &QShortcut::activated,
        show,
        &QPushButton::click
    );
    auto* down = new QShortcut ( QKeySequence ( Qt::Key_Down ), input );
    down->setContext ( Qt::WidgetShortcut );
    QObject::connect (
        down,
        &QShortcut::activated,
        &dialog,
        [ & ]
        {
            refresh ( true );
        }
    );
    refresh ( false );
    input->setFocus ();
    if ( dialog.exec () != QDialog::Accepted )
        return {};
    return result;
}
} // namespace az
