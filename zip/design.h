#pragma once

#include <functional>
#include <QColor>
#include <QComboBox>
#include <QIcon>
#include <QSettings>
#include <QSpinBox>
#include <QWidget>

class QMenu;
class QPushButton;
class QAbstractButton;
class QAction;
class QMimeData;
class QPlainTextEdit;
class QTextEdit;
class QListWidget;
class QLabel;

namespace az
{
enum class Glyph
{
    Open,
    New,
    Extract,
    Test,
    View,
    Scan,
    Codepage,
    Add,
    Delete,
    Close,
    Up,
    Down,
    Arrow,
    Folder,
    File,
    Picture,
    Video,
    Music,
    Text,
    Zip,
    Tool,
    Info,
    Lock,
    Find,
    Computer,
    Desktop,
    Back,
    Next,
    Copy,
    Save,
    Check,
    Pause,
    Resume,
    Stop,
    Star,
    Maximize,
    Rotate,
    Documents,
    Photos,
    Globe,
    Sliders,
    Panel,
    Shield,
    Gallery,
    ArchiveLocation
};

struct Colors
{
    QColor bg, field, raised, text, subdued, line, hover, accent, selected;
    bool   dark = true;
    QColor pressed{};
};

class Options
{
    QSettings ini;

public:
    explicit Options ( const QString& path );
    static QString defaultPath ();
    QVariant       get ( const QString& name, const QVariant& fallback = {} ) const
    {
        return ini.value ( name, fallback );
    }
    bool enabled ( const QString& name, bool fallback = false ) const
    {
        return get ( name, fallback ).toBool ();
    }
    int number ( const QString& name, int fallback = 0 ) const
    {
        return get ( name, fallback ).toInt ();
    }
    void set ( const QString& name, const QVariant& value )
    {
        ini.setValue ( name, value );
    }
    QStringList recent () const;
    QString     temporaryRoot () const;
    void        remember ( const QString& path );
    void        reset ();
    bool        sync ()
    {
        ini.sync ();
        return ini.status () == QSettings::NoError;
    }
    QString path () const
    {
        return ini.fileName ();
    }
};

// Both controls read and save literal ZIP comment text. Only their rendering
// and editing implementation changes with the compatibility preference.
class CommentControl final : public QWidget
{
    QPlainTextEdit* plain = nullptr;
    QTextEdit*      rich  = nullptr;
    const QString   name;
    const bool      readOnly;
    QString         hint;

public:
    CommentControl ( const Options& prefs, const QString& name, const QString& text = {}, bool readOnly = false );
    void    applyOptions ( const Options& prefs );
    void    setPlaceholderText ( const QString& text );
    void    setPlainText ( const QString& text );
    QString toPlainText () const;
};

const Colors& colors ();
QColor accentInk ();
void drawFolderHighlight ( QPainter& painter, const QRect& row, bool selected );
void          installStyle ();
void          applyTheme ( const Options& prefs );
QIcon         icon ( Glyph glyph, int size = 24, QColor color = {} );
QIcon         entryIcon ( const QString& name, bool folder, int size = 20 );
QString       fileType ( const QString& name, bool folder );
QPushButton*  button ( const QString& text, bool primary = false );
void          showFolder ( QWidget* parent, const QString& folder );
void          report ( QWidget* parent, const QString& title, const QString& message, const QString& details = {} );
bool          confirm ( QWidget* parent, const QString& title, const QString& message, const QString& action = "确定" );
QStringList   localPaths ( const QMimeData* data );

class ComboBox final : public QComboBox
{
    void paintEvent ( QPaintEvent* ) override;
};

class SpinBox final : public QSpinBox
{
    void paintEvent ( QPaintEvent* ) override;
};

class StartPage : public QWidget
{
    Q_OBJECT
    QAbstractButton *                      open = nullptr, *create = nullptr, *batch = nullptr, *recent = nullptr;
    QAbstractButton*                       help        = nullptr;
    QPushButton*                           clearRecent = nullptr;
    QWidget*                               recentCard  = nullptr;
    QListWidget*                           recentList  = nullptr;
    QLabel*                                recentEmpty = nullptr;
    Options*                               prefs       = nullptr;
    std::function<void ( const QString& )> openFileCallback;
    QAbstractButton* settings = nullptr;
    QLabel* recentTitle = nullptr;
    QLabel* dropTip = nullptr;

public:
    StartPage (
        QAction*                               openAction,
        QAction*                               newAction,
        QMenu*                                 history,
        QMenu*                                 helpMenu,
        QAction*                               batchAction = nullptr,
        Options*                               options     = nullptr,
        std::function<void ( const QString& )> openRecent  = {},
        QAction* settingsAction = nullptr
    );
    void refreshRecent ();
    void applyTheme ();

};
} // namespace az
