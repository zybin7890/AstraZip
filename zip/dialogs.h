#pragma once

#include "archive.h"
#include "design.h"

#include <QDialog>
#include <QImage>

class QCheckBox;
class QFrame;
class QComboBox;
class QLineEdit;
class QRadioButton;
class QTreeWidget;
class QTreeView;
class QFileSystemModel;
class QLabel;
class QHBoxLayout;
class QPlainTextEdit;
class QStackedWidget;

namespace az
{
QStringList getInputs ( QWidget* parent );
bool        askName ( QWidget* parent, bool folder, QString& name );
QStringList codePageNames ();
QList<int>  codePages ();

class PackDialog final : public QDialog
{
    Options&                            options;
    const Archive*                      original;
    QString                             preferredFolder;
    QTreeWidget*                        sources;
    QLineEdit*                          output;
    QComboBox *                         format, *levels, *volumes;
    QCheckBox *                         verify, *discard, *each, *more;
    QPushButton *                       password, *advanced, *start;
    Pack                                settings;
    int                                 savedLevel = -1;
    QHash<QString, QPair<QString, int>> codecChanges;
    QFrame*                             advancedPane = nullptr;
    int                                 addedWidth   = 0;
    CommentControl*                     comment;
    QCheckBox *                         useComment, *saveComment, *tarLinks;
    void                                loadCodec ();
    bool                                customName = false;
    QString                             outputFolder () const;
    QString                             outputPath () const;
    void                                updateName ( bool keepStem );
    void                                addFiles ( const QStringList& files );
    void                                createAdvancedPane ();
    void                                showAdvancedPane ();
    void                                accept () override;
    void                                dragEnterEvent ( QDragEnterEvent* ) override;
    void                                dropEvent ( QDropEvent* ) override;

public:
    QList<Pack> plans;
    bool        recycle = false;
    PackDialog (
        QWidget*           parent,
        Options&           prefs,
        const QStringList& files       = {},
        const Archive*     convert     = nullptr,
        const QString&     destination = {}
    );
};

class ExtractDialog final : public QDialog
{
    Options&          options;
    const Archive&    archive;
    bool              nested = false;
    QComboBox *       folder, *after, *conflict;
    QRadioButton*     selected;
    QCheckBox *       named, *remember, *afterEnabled;
    QTreeView*        paths;
    QFileSystemModel* fs;
    void              choosePath ( const QString& path );
    void              accept () override;

public:
    Unpack request;
    int    conflictPolicy = 0;
    bool   recycle = false, quit = false;
    ExtractDialog (
        QWidget*       parent,
        Options&       prefs,
        const Archive& a,
        QStringList    selection,
        const QString& outerDirectory = {}
    );
};

class PreviewDialog final : public QDialog
{
    QPlainTextEdit* text;
    QString         original;
    QByteArray      source;
    QByteArray      textData () const;
    void            reject () override;
    QLabel*         picture;
    QImage          image;
    double          scale = 1;
    bool            fit   = true;
    void            display ();
    void            resizeEvent ( QResizeEvent* ) override;
    void            wheelEvent ( QWheelEvent* ) override;
    void            accept () override;

public:
    QByteArray edited;
    PreviewDialog ( QWidget* parent, const Entry& item, const QByteArray& data, bool edit );
};

class SettingsDialog final : public QDialog
{
    Options&                      prefs;
    QList<std::function<void ()>> changes;
    QStackedWidget*               pages;
    void                          initialize ();
    void                          accept () override;

public:
    SettingsDialog ( QWidget* parent, Options& options, int initialPage = 0 );
};
struct FindResult
{
    enum Operation
    {
        Locate,
        Extract,
        Remove
    } operation = Locate;
    QStringList paths;
};
FindResult findEntries (
    QWidget*                                              parent,
    const Archive&                                        archive,
    const QString&                                        folder,
    bool                                                  allowDelete,
    const std::function<bool ( QWidget*, const Entry& )>& preview,
    Options*                                              options = nullptr
);
void showDigest ( QWidget* parent, Options& prefs, QString file );
void showFileDigests ( QWidget* parent, Options& prefs, const QStringList& files = {} );
void showMemberDigests (
    QWidget*           parent,
    Options&           prefs,
    const Archive&     archive,
    const QStringList& paths,
    QString&           password,
    bool               all = false
);
void showInfo ( QWidget* parent, const QString& title, const QString& content );
void showAbout ( QWidget* parent );
void showGuide ( QWidget* parent );
void showSummary (
    QWidget*       parent,
    Options&       prefs,
    bool           extract,
    const QString& archive,
    const QString& destination,
    const QString& log,
    qint64         milliseconds
);
} // namespace az
