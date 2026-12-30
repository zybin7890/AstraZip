#pragma once

#include "archive.h"
#include "design.h"

#include <QMainWindow>
#include <QPointer>

class QStackedWidget;
class QLabel;
class QToolButton;
class QActionGroup;

namespace az
{
class Navigator;
class Toolbar;
class AddressBar;
using ArchiveRemoval = std::function<bool ( const QString& path, bool permanent )>;
class Window final : public QMainWindow
{
    Q_OBJECT
    Options               prefs;
    const QString         documentEditor;
    const ArchiveRemoval  removeArchiveFile;
    Archive               archive;
    std::shared_ptr<void> readLock;
    void                  refreshReadLock ();
    struct Frame
    {
        Archive archive;
        QString folder, password;
        // Keep the child's extracted archive alive only while it is open.
        std::shared_ptr<QTemporaryDir> child;
    };
    QList<Frame>                          back;
    QList<std::shared_ptr<QTemporaryDir>> scratch;
    QString                               password, lastFolder;
    QStackedWidget*                       stack      = nullptr;
    StartPage*                            home       = nullptr;
    QWidget*                              browser    = nullptr;
    Navigator*                            nav        = nullptr;
    Toolbar*                              tools      = nullptr;
    AddressBar*                           addressBar = nullptr;
    QLabel*                               summary    = nullptr;
    QLabel *                              formatChip = nullptr, *ratioChip = nullptr;
    QToolButton *                         detailToggle = nullptr, *iconToggle = nullptr, *location = nullptr;
    QMenu *                  history = nullptr, *extractMenu = nullptr, *codeMenu = nullptr, *displayMenu = nullptr;
    QHash<QString, QAction*> commands;
    bool                     ready () const;
    QString                  outerDirectory () const;
    QString                  displayPath () const;
    void                     buildUi ();
    void                     shortcuts ();
    void                     updateState ();
    void                     updateHistory ();
    void                     updateSummary ();
    void                     applyOptions ();
    void                     changeView ( int mode );
    void                     start ( bool show );
    void                     closeArchive ();
    void                     closeEvent ( QCloseEvent* e ) override;
    void                     moveEvent ( QMoveEvent* e ) override;
    void                     dragEnterEvent ( QDragEnterEvent* e ) override;
    void                     dropEvent ( QDropEvent* e ) override;
    void                     openPicker ();
    bool                     isArchiveList ( const QStringList& paths ) const;
    void                     batch ( QStringList paths, const QString& operation = {} );
    bool                     openFile (
        const QString& path,
        int            codepage = -1,
        QString        secret   = {},
        QString        dir      = {},
        bool           nested   = false
    );
    void runArchiveCommand ( QString mode, bool offerRecycle = false );
    void fileMenu ( QPoint point );
    void goUp ();
    enum class OpenMode
    {
        Normal,
        Edit,
        External,
        Internal
    };
    void activate ( const QString& path, OpenMode mode = OpenMode::Normal );
    void editDocument ( const Entry& entry, bool viewing = false, const QString& viewer = {} );
    void showSettings ( int page = 0 );
    void customize ();
    void editComment ();
    void pack ( QStringList paths = {}, bool convert = false );
    void createPackages ( const QList<Pack>& plans, bool convert, bool recycle );
    void quickPack ( const QStringList& inputs, const QString& format );
    bool modify ( const Edit& op, QWidget* owner = nullptr );
    void add ( const QStringList& files );
    void rename ( bool folder );
    void removeFiles ( QStringList paths = {} );
    bool previewEntry ( QWidget* owner, const Entry& entry, bool edit );
    void previewSelection ();
    void extractDialog ( QStringList requested = {}, bool all = false );
    void extract (
        Unpack options,
        bool   recycle        = false,
        bool   quit           = false,
        bool   offerRecycle   = false,
        int    conflictPolicy = -1
    );
    void        testArchive ();
    void        scanArchive ();
    void        find ();
    void        repair ();
    void        copyFiles ( bool drag = false );
    void        copyNames ();
    void        openFolder ();
    void        newWindow ();
    void        deleteArchive ( bool permanent );
    void        toggleTop ( bool enabled );
    QStringList materialize ( const QStringList& paths, std::shared_ptr<QTemporaryDir>* child = nullptr );
    bool        recognized ( const QString& name ) const;

public:
    explicit Window (
        const QString& settingsFile   = {},
        const QString& documentEditor = {},
        ArchiveRemoval remove         = {}
    );
    void           launch ( QStringList args );
    const Archive& current () const
    {
        return archive;
    }
};
} // namespace az
