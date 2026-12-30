#pragma once

#include "archive.h"
#include "design.h"

#include <QAbstractTableModel>
#include <QFutureWatcher>
#include <QImage>
#include <QPointer>
#include <QTimer>

class QLabel;
class QListView;
class QSplitter;
class QStackedWidget;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;
class QAbstractItemView;
class QToolButton;
class QLineEdit;
class QHBoxLayout;

namespace az
{
class Listing final : public QAbstractTableModel
{
    Q_OBJECT
    const Archive*        archive = nullptr;
    QList<int>            allRows;
    QList<int>            rows;
    QString               filterText;
    QHash<QString, QIcon> thumbnails;
    int                   column     = 0;
    Qt::SortOrder         order      = Qt::AscendingOrder;
    bool                  folderSize = false, fullPaths = false;
    void                  rebuildFilter ();

public:
    explicit Listing ( QObject* parent );
    void    showFolder ( const Archive* a, const QString& path, const Options& opts );
    void    showMatches ( const Archive* a, QList<int> matches );
    void    setFilter ( const QString& text );
    QString filter () const
    {
        return filterText;
    }
    void               applyOptions ( const QString& path, const Options& opts );
    int                rowCount ( const QModelIndex& i = {} ) const override;
    int                columnCount ( const QModelIndex& i = {} ) const override;
    QVariant           headerData ( int index, Qt::Orientation dir, int role ) const override;
    QVariant           data ( const QModelIndex& index, int role ) const override;
    void               sort ( int col, Qt::SortOrder order ) override;
    const Entry*       entry ( int row ) const;
    QIcon              thumbnail ( const Entry& item ) const
    {
        return thumbnails.value ( item.path );
    }
    void               setThumb ( int row, const QImage& image );
    static QStringList columns ();
};

class AddressBar final : public QWidget
{
    Q_OBJECT
    QToolButton *backBtn = nullptr, *forwardBtn = nullptr, *upBtn = nullptr;
    QWidget*     crumbHost   = nullptr;
    QHBoxLayout* crumbLayout = nullptr;
    QLabel*      formatBadge = nullptr;
    QLineEdit*   pathEdit    = nullptr;
    QLineEdit*   filterEdit  = nullptr;
    QFrame*      addressBox  = nullptr;
    QString      archiveName, archiveFormat, currentDir;
    bool         editing = false;
    void         rebuildCrumbs ();
    void         setEditing ( bool on );

public:
    explicit AddressBar ( QWidget* parent = nullptr );
    void updateState (
        const QString& name,
        const QString& format,
        const QString& directory,
        bool           canBack,
        bool           canForward,
        bool           canUp
    );
    void focusPathEdit ();
    void focusFilter ();
    void clearFilter ();
    void applyTheme ();

protected:
    bool eventFilter ( QObject* obj, QEvent* event ) override;
    void resizeEvent ( QResizeEvent* event ) override;
    void paintEvent ( QPaintEvent* event ) override;

signals:
    void backRequested ();
    void forwardRequested ();
    void upRequested ();
    void pathRequested ( const QString& directory );
    void filterChanged ( const QString& text );
    void escapeToView ();
};

class Navigator final : public QWidget
{
    Q_OBJECT
    const Archive*                   a = nullptr;
    Options&                         prefs;
    QString                          dir;
    QStringList                      folderHistory;
    qsizetype                        folderIndex = -1;
    QTreeWidget*                     tree;
    QTableView*                      table;
    QListView*                       icons;
    QStackedWidget*                  pages;
    CommentControl*                  comment;
    QLabel*                          image;
    QSplitter *                      split, *sidebar;
    Listing*                         listing;
    QHash<QString, QTreeWidgetItem*> items;
    QTimer                           idle;
    QFutureWatcher<QImage>           watcher;
    QString                          pending;
    int                              thumbRow          = 0;
    int                              previewGeneration = 0;
    bool                             largeIcons = false, treeExpanded = false;
    bool                             applyingColumns = false;

    void               applyColumns ( bool reset = false );
    void               expandTree ();
    void               updatePreview ();
    void               nextThumb ();
    void               startImage ( const Entry& e, int row );
    void               activateRow ( const QModelIndex& idx );
    QAbstractItemView* view () const;

public:
    explicit Navigator ( Options& settings );
    void        display ( const Archive* archive, QString folder = {} );
    void        applyOptions ();
    void        changeDirectory ( QString path );
    void        moveInHistory ( int delta );
    void        stepView ( int delta );
    void        selectPath ( const QString& path );
    void        up ();
    void        setView ( int type );
    void        selectAll ();
    void        chooseColumn ();
    QStringList selection () const;
    QString     directory () const
    {
        return dir;
    }
    bool canGoBack () const
    {
        return folderIndex > 0;
    }
    bool canGoForward () const
    {
        return folderIndex >= 0 && folderIndex + 1 < folderHistory.size ();
    }
    void setFilter ( const QString& text );
    void focusView ();
    int  rowCount () const;
    void fillColumnMenu ( QMenu* menu );
    void selectCurrentFolder ();
signals:
    void activated ( const QString& path );
    void selectionUpdated ();
    void directoryChanged ( const QString& path );
    void contextRequested ( QPoint globalPos );
    void dragRequested ();
    void modeChanged ( int type );
};

class Toolbar final : public QWidget
{
    QList<QWidget*> pieces;
    QList<QRect>    rects;
    QList<int>      separators;
    bool            compact = false;

public:
    explicit Toolbar ( QWidget* parent = nullptr );
    void build (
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
    );
    void setSize ( bool small );
    void showButtons ( const QStringList& hidden );

protected:
    void resizeEvent ( QResizeEvent* ) override;
    void paintEvent ( QPaintEvent* ) override;
};
} // namespace az
