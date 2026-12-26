#include "test_store.h"
#include "window.h"

#include <QApplication>
#include <QCheckBox>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

// Link this adapter instead of the native registry adapter in this executable.
namespace AstraThumbnail
{
Memory     store;
int        updates{};
const Text dll = L"E:\\测试\\AstraZipThumbnail.dll";
State      state ( Format format )
{
    const bool zip = format == Format::Zip;
    return registration::inspect ( store, zip ? L".zip" : L".cbz", zip ? L"{Z}" : L"{C}", dll );
}
Result setEnabled ( Format format, bool enabled )
{
    ++updates;
    const bool zip = format == Format::Zip;
    auto       r   = change ( store, enabled, zip ? L".zip" : L".cbz", zip ? L"{Z}" : L"{C}", dll );
    return r == ok ? Result::Ok : r == conflict ? Result::Conflict : Result::Failed;
}
} // namespace AstraThumbnail

#define CHECK( x )                                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        if ( !( x ) )                                                                                                  \
            qFatal ( "Failed at line %d: %s", __LINE__, #x );                                                          \
    }                                                                                                                  \
    while ( false )
int main ( int argc, char** argv )
{
    using namespace AstraThumbnail;
    QApplication app ( argc, argv );
    if ( app.platformName () == "offscreen" )
        QFontDatabase::addApplicationFont ( qEnvironmentVariable ( "WINDIR" ) + "/Fonts/msyh.ttc" );
    az::installStyle ();
    QTemporaryDir temp ( QDir::currentPath () + "/thumb-ui-XXXXXX" );
    CHECK ( temp.isValid () );
    az::Window window ( temp.filePath ( "settings.ini" ) );
    window.show ();
    window.activateWindow ();
    CHECK ( QTest::qWaitForWindowActive ( &window ) );
    const Text cbz  = Text ( L".cbz\\ShellEx\\" ) + thumbnail;
    auto       edit = [ & ] ( auto action, QString expected = {}, bool cancel = false )
    {
        bool    opened = false;
        QString feedback;
        QTimer::singleShot (
            60,
            &window,
            [ & ]
            {
                auto* dialog = QApplication::activeModalWidget ();
                CHECK ( dialog && dialog->objectName () == "settingsDialog" );
                opened     = true;
                auto* menu = dialog->findChild<QListWidget*> ( "settingsNav" );
                CHECK ( menu );
                QTest::mouseClick (
                    menu->viewport (),
                    Qt::LeftButton,
                    Qt::NoModifier,
                    menu->visualItemRect ( menu->item ( 1 ) ).center ()
                );
                auto* zip   = dialog->findChild<QCheckBox*> ( "opt-thumbnail-zip" );
                auto* comic = dialog->findChild<QCheckBox*> ( "opt-thumbnail-cbz" );
                CHECK ( zip && comic && zip->isVisible () && comic->isVisible () );
                action ( zip, comic );
                if ( cancel )
                {
                    dialog->close ();
                    return;
                }
                QTimer::singleShot (
                    60,
                    dialog,
                    [ & ]
                    {
                        auto* message = QApplication::activeModalWidget ();
                        CHECK ( message && message->windowTitle () == "资源管理器缩略图" );
                        feedback = message->findChild<QLabel*> ()->text ();
                        message->close ();
                    }
                );
                dialog->findChild<QPushButton*> ( "settingsOk" )->click ();
            }
        );
        QTest::keyClick ( &window, Qt::Key_F5 );
        CHECK ( opened && feedback == expected );
        window.activateWindow ();
        CHECK ( QTest::qWaitForWindowActive ( &window ) );
    };
    edit (
        [] ( auto* zip, auto* comic )
        {
            CHECK ( !zip->isChecked () && !comic->isChecked () );
            zip->click ();
        },
        {},
        true
    );
    edit (
        [] ( auto* zip, auto* )
        {
            zip->click ();
            zip->click ();
        }
    );
    CHECK ( updates == 0 && store.keys.empty () );
    edit (
        [] ( auto* zip, auto* )
        {
            zip->click ();
        },
        "ZIP 封面已启用。"
    );
    CHECK ( updates == 1 && state ( Format::Zip ) == State::Owned );
    edit (
        [ & ] ( auto* zip, auto* comic )
        {
            CHECK ( zip->isChecked () && !comic->isChecked () );
            comic->click ();
            store.keys[ cbz ][ L"" ] = L"Other";
        },
        "CBZ 缩略图注册已更改，未覆盖其他程序的设置。"
    );
    CHECK ( updates == 2 && store.keys[ cbz ][ L"" ] == L"Other" );
    edit (
        [] ( auto* zip, auto* comic )
        {
            CHECK ( zip->isChecked () && !comic->isChecked () && !comic->isEnabled () );
            QTest::qWait ( 80 );
            CHECK ( zip->window ()->grab ().save ( "thumbnail-settings.png" ) );
            zip->click ();
        },
        "ZIP 封面已关闭。"
    );
    CHECK ( updates == 3 && store.keys.size () == 1 && store.keys[ cbz ][ L"" ] == L"Other" );
    store.keys.clear ();
    edit (
        [] ( auto* zip, auto* comic )
        {
            zip->click ();
            comic->click ();
        },
        "ZIP 封面已启用。\nCBZ 封面已启用。"
    );
    CHECK ( updates == 5 && state ( Format::Cbz ) == State::Owned );
    edit (
        [] ( auto*, auto* comic )
        {
            comic->click ();
        },
        "CBZ 封面已关闭。"
    );
    CHECK ( updates == 6 && state ( Format::Zip ) == State::Owned && state ( Format::Cbz ) == State::Off );
    qInfo ( "F5: cancel, unchanged, both formats, conflict and independent removal passed" );
}
