#include "dialogs.h"
#include "navigator.h"
#include "window.h"
#include "zipx_fixture.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCalendarWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateEdit>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileSystemModel>
#include <QFontDatabase>
#include <QHeaderView>
#include <QHelpEvent>
#include <QHoverEvent>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSettings>
#include <QStackedWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QWindow>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace az;

class InterfaceTest final : public QObject
{
    Q_OBJECT
    QTemporaryDir           temp;
    QString                 pictures, sample, fixture;
    QByteArray              original = "Test data for AstraZip.\n";
    std::unique_ptr<Window> window;
    QString                 externalFile;
    Q_INVOKABLE void        openFixture ( QUrl url )
    {
        externalFile = url.toLocalFile ();
    }
    void shot ( QWidget* w, const QString& name )
    {
        if ( pictures.isEmpty () )
            return;
        QTest::qWait ( 180 );
        if ( !w->grab ().save ( pictures + "/" + name + ".png" ) )
            qWarning ( "Cannot save UI snapshot" );
    }
    // Preview can finish before or after the progress dialog appears. Wait for
    // the real modal and scope its observer to the test owning the captures.
    auto onModal ( auto action )
    {
        // A nested operation may process events before the child dialog opens.
        // The dialog that triggered it must remain untouched while we wait.
        const QPointer<QWidget> origin = QApplication::activeModalWidget ();
        auto                    timer  = std::make_unique<QTimer> ();
        connect (
            timer.get (),
            &QTimer::timeout,
            this,
            [ t = timer.get (), action, origin ]
            {
                QPointer<QWidget> w = QApplication::activeModalWidget ();
                if ( !w || w == origin || w->objectName () == "jobDialog" || !w->isVisible () || !w->windowHandle ()
                     || !w->windowHandle ()->isExposed () )
                    return;
                t->stop ();
                action ();
                if ( w && w->isVisible () )
                    w->close ();
            }
        );
        timer->start ( 25 );
        return timer;
    }
    QWidget* modal ( const QString& name )
    {
        auto* w = QApplication::activeModalWidget ();
        if ( !w || w->objectName () != name )
        {
            qWarning () << "Expected" << name << "got" << w;
            if ( w )
                w->close ();
            return nullptr;
        }
        return w;
    }
    static Archive findSample ()
    {
        Archive a;
        auto    add = [ & ] ( QString path, qint64 bytes, QString date )
        {
            Entry e;
            e.path     = path;
            e.size     = bytes;
            e.packed   = bytes / 2;
            e.modified = date + " 09:12:05";
            e.folder   = bytes < 0;
            a.entries.append ( e );
        };
        add ( "2026/表单/登记.txt", 2048, "2026-01-01" );
        add ( "2026/图册/样张.txt", 4096, "2026-12-26" );
        add ( "2025/归档.csv", 6144, "2025-07-20" );
        add ( "说明.txt", 128, "2026-12-25" );
        add ( "2026", -1, "2026-01-01" );
        add ( "2026/图册", -1, "2026-12-26" );
        add ( "2026/表单", -1, "2026-01-01" );
        add ( "2025", -1, "2025-07-20" );
        return a;
    }
private slots:
    void initTestCase ()
    {
        QVERIFY ( temp.isValid () );
        pictures = qEnvironmentVariable ( "ASTRAZIP_TEST_SHOTS" );
        if ( !pictures.isEmpty () )
            QVERIFY ( QDir ().mkpath ( pictures ) );
        sample  = qEnvironmentVariable ( "ASTRAZIP_TEST_SAMPLE" );
        fixture = temp.filePath ( "项目" );
        QVERIFY ( QDir ().mkpath ( fixture + "/资料" ) );
        QFile f ( fixture + "/资料/示例.txt" );
        QVERIFY ( f.open ( QIODevice::WriteOnly ) );
        QCOMPARE ( f.write ( original ), original.size () );
        f.close ();
        if ( sample.isEmpty () )
        {
            Pack plan;
            plan.path   = temp.filePath ( "样本.zip" );
            plan.inputs = { fixture };
            try
            {
                sample = Engine ().create ( plan );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
        }
#ifdef Q_OS_WIN
        if ( !pictures.isEmpty () && qApp->platformName () == "offscreen" )
            QFontDatabase::addApplicationFont ( qEnvironmentVariable ( "WINDIR" ) + "/Fonts/msyh.ttc" );
#endif
        installStyle ();
        window = std::make_unique<Window> ( temp.filePath ( "prefs.ini" ) );
        window->show ();
        window->activateWindow ();
        QTRY_VERIFY ( window->isVisible () );
        QTRY_VERIFY ( window->isActiveWindow () );
    }
    void welcome ()
    {
        auto* page = window->findChild<QWidget*> ( "startPage" );
        QVERIFY ( page && page->isVisible () );
        QVERIFY ( page->findChild<QAbstractButton*> ( "startOpen" )->isEnabled () );
        shot ( window.get (), "home" );
        if ( !pictures.isEmpty () )
        {
            const QPoint spot ( page->width () / 2 - 17, page->height () / 4 );
            QHoverEvent  hover ( QEvent::HoverMove, spot, page->mapToGlobal ( spot ), QPoint ( -1, -1 ) );
            QApplication::sendEvent ( page, &hover );
            shot ( window.get (), "home-hover" );
        }
        bool seen          = false;
        auto welcomeDialog = onModal (
            [ & ]
            {
                if ( auto* dialog = modal ( "packDialog" ) )
                {
                    shot ( dialog, "new" );
                    auto* formats = dialog->findChild<QComboBox*> ( "packFormat" );
                    QTest::mouseClick (
                        formats,
                        Qt::LeftButton,
                        Qt::NoModifier,
                        QPoint ( formats->width () - 10, formats->height () / 2 )
                    );
                    QTest::qWait ( 220 );
                    const bool popup = formats->view ()->isVisible ();
                    if ( popup )
                        shot ( formats->view ()->window (), "formats" );
                    formats->hidePopup ();
                    seen = popup;
                    dialog->close ();
                }
            }
        );
        QTest::mouseClick ( page->findChild<QAbstractButton*> ( "startNew" ), Qt::LeftButton );
        QVERIFY ( seen );
    }
    void keyboardStartPage ()
    {
        Window session ( temp.filePath ( "start-page.ini" ) );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        auto* open   = session.findChild<QAbstractButton*> ( "startOpen" );
        auto* create = session.findChild<QAbstractButton*> ( "startNew" );
        QVERIFY ( open && create && create->isVisible () );
        open->setFocus ( Qt::TabFocusReason );
        QTest::keyClick ( open, Qt::Key_Tab );
        QCOMPARE ( session.focusWidget (), static_cast<QWidget*> ( create ) );
        shot ( &session, "home-focus" );
        for ( auto key : { Qt::Key_Return, Qt::Key_Enter, Qt::Key_Space } )
        {
            bool seen   = false;
            auto prompt = onModal (
                [ & ]
                {
                    auto* dialog = modal ( "packDialog" );
                    if ( dialog )
                    {
                        seen = true;
                        QTest::keyClick ( dialog, Qt::Key_Escape );
                    }
                }
            );
            QTest::keyClick ( session.focusWidget (), key );
            QVERIFY ( seen );
            // The offscreen plugin has no window manager to reactivate the parent.
            if ( qApp->platformName () == "offscreen" )
                session.activateWindow ();
            QTRY_VERIFY ( session.isActiveWindow () );
            QCOMPARE ( session.focusWidget (), static_cast<QWidget*> ( create ) );
        }
    }
    void referenceArchive ()
    {
        window->launch ( { "--browse", sample } );
        QCOMPARE ( window->current ().name (), QFileInfo ( sample ).fileName () );
        shot ( window.get (), "open" );
        auto*      bar      = window->menuBar ();
        auto*      fileMenu = bar->actions ().first ();
        auto*      file     = fileMenu->menu ();
        const auto button   = bar->actionGeometry ( fileMenu );
        QVERIFY ( bar->rect ().contains ( button ) );
        QTest::mouseClick ( bar, Qt::LeftButton, Qt::NoModifier, button.center () );
        QVERIFY ( file->isVisible () );
        shot ( file, "menu" );
        file->hide ();
        bool dialogShown   = false;
        auto extractPrompt = onModal (
            [ & ]
            {
                if ( auto* d = modal ( "extractDialog" ) )
                {
                    dialogShown = true;
                    shot ( d, "extract" );
                    d->close ();
                }
            }
        );
        QTest::mouseClick ( window->findChild<QAbstractButton*> ( "tool-解压" ), Qt::LeftButton );
        QVERIFY ( dialogShown );
        window->findChild<QAction*> ( "act-close" )->trigger ();
    }
    void toolbarLayout ()
    {
        window->launch ( { "--browse", sample } );
        auto* toolbar = window->findChild<QWidget*> ( "archiveToolbar" );
        QVERIFY ( toolbar && toolbar->isVisible () );
        const auto buttons = toolbar->findChildren<QAbstractButton*> ( Qt::FindDirectChildrenOnly );
        QVERIFY ( buttons.size () >= 2 );
        const auto original = window->size ();
        for ( int mode : { 1, 0 } )
        {
            window->findChild<QAction*> ( "act-toolbar" + QString::number ( mode ) )->trigger ();
            for ( int width : { 612, 681, 805, 806, 963 } )
            {
                window->resize ( width, original.height () );
                for ( auto* a : buttons )
                {
                    if ( a->isHidden () )
                        continue;
                    QVERIFY ( toolbar->rect ().contains ( a->geometry () ) );
                    for ( auto* b : buttons )
                        if ( a != b && !b->isHidden () )
                            QVERIFY2 (
                                !a->geometry ().intersects ( b->geometry () ),
                                qPrintable ( a->text () + " / " + b->text () )
                            );
                }
                if ( width == 612 && !mode )
                    shot ( window.get (), "narrow" );
            }
        }
        window->resize ( original );
        auto* header = window->findChild<QTableView*> ( "fileTable" )->horizontalHeader ();
        QVERIFY ( header->sectionsClickable () && header->isSortIndicatorShown () );
        QCOMPARE ( header->sortIndicatorSection (), 0 );
        auto         order = header->sortIndicatorOrder ();
        const QPoint center (
            header->sectionViewportPosition ( 0 ) + header->sectionSize ( 0 ) / 2,
            header->height () / 2
        );
        QTest::mouseClick ( header->viewport (), Qt::LeftButton, Qt::NoModifier, center );
        QVERIFY ( header->sortIndicatorOrder () != order );
        QTest::mouseClick ( header->viewport (), Qt::LeftButton, Qt::NoModifier, center );
        QCOMPARE ( header->sortIndicatorOrder (), order );
        window->findChild<QAction*> ( "act-close" )->trigger ();
    }
    void columnLayout ()
    {
        const auto file = temp.filePath ( "columns.ini" );
        {
            Options   prefs ( file );
            Navigator nav ( prefs );
            nav.show ();
            auto* table  = nav.findChild<QTableView*> ( "fileTable" );
            auto* header = table->horizontalHeader ();
            QVERIFY ( header->sectionsMovable () );
            header->moveSection ( 2, 1 );
            header->resizeSection ( 2, 149 );
            QMenu menu;
            nav.fillColumnMenu ( &menu );
            menu.actions ().at ( 2 )->trigger ();
            QVERIFY ( table->isColumnHidden ( 3 ) );
        }
        {
            Options   prefs ( file );
            Navigator nav ( prefs );
            nav.show ();
            auto* table  = nav.findChild<QTableView*> ( "fileTable" );
            auto* header = table->horizontalHeader ();
            QCOMPARE ( header->logicalIndex ( 1 ), 2 );
            QCOMPARE ( header->sectionSize ( 2 ), 149 );
            QVERIFY ( table->isColumnHidden ( 3 ) );
            QMenu menu;
            nav.fillColumnMenu ( &menu );
            auto* reset = menu.findChild<QAction*> ( "resetColumns" );
            QVERIFY ( reset );
            reset->trigger ();
            QCOMPARE ( header->logicalIndex ( 1 ), 1 );
            QCOMPARE ( header->sectionSize ( 2 ), 100 );
            QVERIFY ( !table->isColumnHidden ( 3 ) );
        }
        Options   prefs ( file );
        Navigator nav ( prefs );
        auto*     table = nav.findChild<QTableView*> ( "fileTable" );
        for ( int i = 0; i < table->model ()->columnCount (); ++i )
        {
            QCOMPARE ( table->horizontalHeader ()->logicalIndex ( i ), i );
            QCOMPARE ( table->isColumnHidden ( i ), i > 4 );
        }
        QCOMPARE ( table->columnWidth ( 2 ), 100 );
    }
    void preferences ()
    {
        bool seen        = false;
        auto prefsPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "settingsDialog" );
                if ( !d )
                    return;
                shot ( d, "settings" );
                auto* menu = d->findChild<QListWidget*> ( "settingsNav" );
                QTest::mouseClick (
                    menu->viewport (),
                    Qt::LeftButton,
                    Qt::NoModifier,
                    menu->visualItemRect ( menu->item ( 3 ) ).center ()
                );
                auto* enabled = d->findChild<QCheckBox*> ( "opt-parallel" );
                QVERIFY ( enabled->isVisible () );
                QVERIFY ( enabled->isChecked () );
                shot ( d, "settings-unpack" );
                menu->setCurrentRow ( 0 );
                auto* grid = d->findChild<QCheckBox*> ( "opt-grid" );
                QTest::mouseClick ( grid, Qt::LeftButton, Qt::NoModifier, QPoint ( 12, grid->height () / 2 ) );
                seen = true;
                QTest::mouseClick ( d->findChild<QPushButton*> ( "settingsOk" ), Qt::LeftButton );
            }
        );
        window->findChild<QAction*> ( "act-settings" )->trigger ();
        QVERIFY ( seen );
        QVERIFY ( window->findChild<QTableView*> ( "fileTable" )->showGrid () );
    }
    void updatePreferences ()
    {
        auto* action = window->findChild<QAction*> ( "checkForUpdates" );
        QVERIFY ( action && action->isEnabled () );
        QCOMPARE ( action->text (), QString ( "检查更新…" ) );
        const auto file = temp.filePath ( "updates.ini" );
        {
            Options        prefs ( file );
            SettingsDialog dialog ( window.get (), prefs, 0 );
            dialog.show ();
            dialog.activateWindow ();
            QTRY_VERIFY ( dialog.isActiveWindow () );
            auto* automatic = dialog.findChild<QCheckBox*> ( "opt-checkUpdates" );
            auto* preview   = dialog.findChild<QCheckBox*> ( "opt-previewUpdates" );
            auto* verify    = dialog.findChild<QCheckBox*> ( "opt-testEdit" );
            auto* start     = dialog.findChild<QCheckBox*> ( "opt-showStart" );
            auto* geometry  = dialog.findChild<QCheckBox*> ( "opt-rememberWindow" );
            auto* title     = dialog.findChild<QCheckBox*> ( "opt-titlePath" );
            auto* nav       = dialog.findChild<QListWidget*> ( "settingsNav" );
            QVERIFY ( automatic && preview && verify && start && geometry && title && nav );
            QVERIFY ( automatic->isVisible () && preview->isVisible () && !start->isVisible () );
            QVERIFY ( !automatic->isChecked () && !preview->isChecked () && verify->isChecked () );
            QVERIFY ( preview->isEnabled () );
            automatic->click ();
            preview->click ();
            nav->setCurrentRow ( 7 );
            QVERIFY ( start->isVisible () && start->isChecked () );
            QVERIFY ( geometry->isVisible () && geometry->isChecked () );
            QVERIFY ( title->isVisible () && title->isChecked () );
            start->click ();
            QTest::keyClick ( &dialog, Qt::Key_Escape );
            QVERIFY ( !dialog.isVisible () );
            QCOMPARE ( dialog.result (), int ( QDialog::Rejected ) );
            QVERIFY ( !prefs.get ( "checkUpdates" ).isValid () && !prefs.get ( "previewUpdates" ).isValid () );
            QVERIFY ( prefs.enabled ( "showStart", true ) );
        }
        {
            Options        prefs ( file );
            SettingsDialog dialog ( window.get (), prefs, 0 );
            dialog.show ();
            dialog.findChild<QCheckBox*> ( "opt-checkUpdates" )->click ();
            dialog.findChild<QCheckBox*> ( "opt-previewUpdates" )->click ();
            dialog.findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 7 );
            dialog.findChild<QCheckBox*> ( "opt-showStart" )->click ();
            dialog.findChild<QPushButton*> ( "settingsOk" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
        }
        QSettings saved ( file, QSettings::IniFormat );
        QVERIFY ( saved.value ( "checkUpdates" ).toBool () && saved.value ( "previewUpdates" ).toBool () );
        QVERIFY ( !saved.value ( "showStart", true ).toBool () && saved.value ( "testEdit" ).toBool () );
        Options        prefs ( file );
        SettingsDialog dialog ( window.get (), prefs, 0 );
        dialog.show ();
        auto* automatic = dialog.findChild<QCheckBox*> ( "opt-checkUpdates" );
        auto* preview   = dialog.findChild<QCheckBox*> ( "opt-previewUpdates" );
        QVERIFY ( automatic->isChecked () && preview->isChecked () );
        automatic->click ();
        QVERIFY ( preview->isEnabled () && preview->isChecked () );
        dialog.findChild<QPushButton*> ( "settingsOk" )->click ();
        saved.sync ();
        QVERIFY ( !saved.value ( "checkUpdates", true ).toBool () && saved.value ( "previewUpdates" ).toBool () );
    }
    void createAndBrowse ()
    {
        const auto target       = temp.filePath ( "示例.zip" );
        bool       seen         = false;
        auto       createPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "packDialog" );
                if ( !d )
                    return;
                d->findChild<QLineEdit*> ( "packPath" )->setText ( target );
                seen = true;
                QTest::mouseClick ( d->findChild<QPushButton*> ( "packStart" ), Qt::LeftButton );
            }
        );
        window->launch ( { "--pack", fixture } );
        QVERIFY ( seen );
        QVERIFY ( QFileInfo::exists ( target ) );
        QCOMPARE ( window->current ().name (), QString ( "示例.zip" ) );
        auto* table = window->findChild<QTableView*> ( "fileTable" );
        QVERIFY ( table->isVisible () );
        QCOMPARE ( table->model ()->rowCount (), 1 );
        auto doubleClick = [ & ] ( int row )
        {
            auto center = table->visualRect ( table->model ()->index ( row, 0 ) ).center ();
            QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, center );
            QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, center );
        };
        doubleClick ( 0 );
        QCOMPARE ( table->model ()->index ( 1, 0 ).data ().toString (), QString ( "资料" ) );
        doubleClick ( 1 );
        QCOMPARE ( table->model ()->index ( 1, 0 ).data ().toString (), QString ( "示例.txt" ) );
        bool displayed     = false;
        auto previewPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "previewDialog" );
                if ( !d )
                    return;
                auto* text = d->findChild<QPlainTextEdit*> ( "previewText" );
                displayed  = text && text->toPlainText ().toUtf8 () == original;
                shot ( d, "preview" );
                d->close ();
            }
        );
        doubleClick ( 1 );
        QVERIFY ( displayed );
    }
    void extractAndVerify ()
    {
        const auto output        = temp.filePath ( "输出目录" );
        bool       seen          = false;
        auto       extractPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "extractDialog" );
                if ( !d )
                    return;
                d->findChild<QComboBox*> ( "extractPath" )->setEditText ( output );
                d->findChild<QCheckBox*> ( "extractNamed" )->setChecked ( false );
                seen = true;
                QTest::mouseClick ( d->findChild<QPushButton*> ( "extractStart" ), Qt::LeftButton );
            }
        );
        window->findChild<QAction*> ( "act-extract" )->trigger ();
        QVERIFY ( seen );
        QFile f ( output + "/项目/资料/示例.txt" );
        QVERIFY ( f.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( f.readAll (), original );
    }
    void menusAndEditing ()
    {
        auto action = [ & ] ( QString key )
        {
            return window->findChild<QAction*> ( "act-" + key );
        };
        bool found      = false;
        auto findPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "findDialog" );
                if ( !d )
                    return;
                auto* field = d->findChild<QLineEdit*> ( "findInput" );
                field->setText ( "*.txt" );
                QTest::keyClick ( field, Qt::Key_Return );
                auto* results = d->findChild<QTableView*> ( "findResults" );
                if ( results && results->model ()->rowCount () == 1
                     && results->model ()->index ( 0, 0 ).data ( Qt::UserRole ).toString () == "项目/资料/示例.txt" )
                {
                    found = true;
                    shot ( d, "find" );
                    QTest::mouseClick ( d->findChild<QPushButton*> ( "findGo" ), Qt::LeftButton );
                }
                else
                    d->close ();
            }
        );
        action ( "find" )->trigger ();
        QVERIFY ( found );
        auto*         nav    = window->findChild<Navigator*> ();
        const QString member = "项目/资料/示例.txt";
        QCOMPARE ( nav->selection (), QStringList{ member } );
        action ( "tree" )->trigger ();
        action ( "tree" )->trigger ();
        action ( "comment" )->trigger ();
        QVERIFY ( window->findChild<QPlainTextEdit*> ( "archiveComment" )->isVisible () );
        action ( "comment" )->trigger ();
        QCOMPARE ( nav->selection (), QStringList{ member } );
        action ( "view3" )->trigger ();
        QVERIFY ( window->findChild<QListView*> ( "fileIcons" )->isVisible () );
        action ( "view0" )->trigger ();
        QCOMPARE ( nav->selection (), QStringList{ member } );
        action ( "toolbar1" )->trigger ();
        auto* toolbar = window->findChild<QWidget*> ( "archiveToolbar" );
        QVERIFY ( toolbar->height () < 50 );
        action ( "toolbar0" )->trigger ();
        QVERIFY ( toolbar->height () > 60 );
        bool edit       = false;
        auto editPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "previewDialog" );
                if ( !d )
                    return;
                auto* text = d->findChild<QPlainTextEdit*> ( "previewText" );
                if ( !text || text->isReadOnly () )
                {
                    d->close ();
                    return;
                }
                text->moveCursor ( QTextCursor::End );
                text->insertPlainText ( "修改内容" );
                edit = true;
                QTest::mouseClick ( d->findChild<QPushButton*> ( "previewCommit" ), Qt::LeftButton );
            }
        );
        action ( "preview" )->trigger ();
        QVERIFY ( edit );
        try
        {
            QCOMPARE ( Engine ().preview ( window->current (), member ), original + QByteArray ( "修改内容" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void shortcutsAndView ()
    {
        auto* tree = window->findChild<QTreeWidget*> ( "folderTree" );
        auto* page = window->findChild<QWidget*> ( "startPage" );
        QVERIFY ( tree->isVisible () );
        window->activateWindow ();
        QTest::qWait ( 80 );
        QTest::keyClick ( window.get (), Qt::Key_F7 );
        QTRY_VERIFY ( !tree->isVisible () );
        QTest::keyClick ( window.get (), Qt::Key_F7 );
        QTRY_VERIFY ( tree->isVisible () );
        QTest::keyClick ( window.get (), Qt::Key_F6 );
        QTRY_VERIFY ( page->isVisible () );
        QTest::keyClick ( window.get (), Qt::Key_F6 );
        QTRY_VERIFY ( !page->isVisible () );
        QTest::keyClick ( window.get (), Qt::Key_F4 );
        QTRY_VERIFY ( page->isVisible () );
        QVERIFY ( window->current ().path.isEmpty () );
    }
    void shellCommands ()
    {
        const auto dir = temp.filePath ( "右键集成" );
        QVERIFY ( QDir ().mkpath ( dir ) );
        const auto input = dir + "/文档.txt";
        QVERIFY ( QFile::copy ( fixture + "/资料/示例.txt", input ) );
        window->launch ( { "--quick-zip", input } );
        QCOMPARE ( window->current ().name (), "文档.zip" );
        window->launch ( { "--quick-zip", input } );
        QCOMPARE ( window->current ().name (), "文档 (2).zip" );
        const auto zip = dir + "/文档.zip";
        window->launch ( { "--named", zip } );
        QFile named ( dir + "/文档/文档.txt" );
        QVERIFY ( named.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( named.readAll (), original );
        named.close ();
        QFile changed ( input );
        QVERIFY ( changed.open ( QIODevice::WriteOnly ) );
        QVERIFY ( changed.write ( "changed" ) > 0 );
        changed.close ();
        window->launch ( { "--here", zip } );
        QFile unpacked ( dir + "/文档 (2).txt" );
        QVERIFY ( unpacked.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( unpacked.readAll (), original );
        unpacked.close ();
        QVERIFY ( changed.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( changed.readAll (), "changed" );
        changed.close ();
        window->activateWindow ();
        QTRY_VERIFY_WITH_TIMEOUT ( window->isActiveWindow (), 1000 );
        QTest::keyClick ( window.get (), Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier );
        QTRY_VERIFY_WITH_TIMEOUT ( QFileInfo::exists ( dir + "/文档 (3).txt" ), 1200 );
        window->launch ( { "--quick-7z", input } );
        QCOMPARE ( window->current ().name (), "文档.7z" );
        QVERIFY ( !window->findChild<QAbstractButton*> ( "tool-代码页" )->isEnabled () );
        window->launch ( { "--smart", dir + "/文档.7z" } );
        QFile smart ( dir + "/文档 (4).txt" );
        QVERIFY ( smart.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( smart.readAll (), "changed" );
    }
    void checksumAndTheme ()
    {
        bool checked      = false;
        auto digestPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "digestDialog" );
                if ( !d )
                    return;
                auto* result = d->findChild<QLabel*> ( "digestResult" );
                auto* input  = d->findChild<QLineEdit*> ( "digestCompare" );
                auto* value  = d->findChild<QLineEdit*> ( "digest-SHA-256" );
                input->setText ( "ff00" );
                const bool mismatch = result->text () == "校验值不一致";
                input->setText ( value->text ().toUpper () );
                checked = mismatch && result->text () == "SHA-256 一致";
                shot ( d, "checksum" );
                d->close ();
            }
        );
        window->launch ( { "--checksum", fixture + "/资料/示例.txt" } );
        QVERIFY ( checked );
        auto changeTheme = [ & ] ( int index )
        {
            auto settingsPrompt = onModal (
                [ &, index ]
                {
                    auto* d = modal ( "settingsDialog" );
                    if ( !d )
                        return;
                    d->findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 5 );
                    d->findChild<QComboBox*> ( "opt-theme" )->setCurrentIndex ( index );
                    QTest::mouseClick ( d->findChild<QPushButton*> ( "settingsOk" ), Qt::LeftButton );
                }
            );
            window->findChild<QAction*> ( "act-settings" )->trigger ();
        };
        changeTheme ( 1 );
        QVERIFY ( !colors ().dark );
        shot ( window.get (), "light" );
        changeTheme ( 2 );
        QVERIFY ( colors ().dark );
    }
    void nestedArchiveAndImage ()
    {
        const auto dir = temp.filePath ( "嵌套" );
        QVERIFY ( QDir ().mkpath ( dir ) );
        const auto picture = temp.filePath ( "图像.png" );
        QImage     img ( 64, 36, QImage::Format_RGB32 );
        img.fill ( QColor ( "#4478ab" ) );
        QVERIFY ( img.save ( picture ) );
        Pack inner, outer;
        inner.path   = temp.filePath ( "内层.zip" );
        inner.inputs = { picture };
        outer.path   = dir + "/外层.7z";
        outer.format = "7z";
        outer.inputs = { inner.path };
        try
        {
            Engine ().create ( inner );
            Engine ().create ( outer );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        window->launch ( { "--browse", outer.path } );
        auto* table = window->findChild<QTableView*> ( "fileTable" );
        QCOMPARE ( table->model ()->rowCount (), 1 );
        const auto pos = table->visualRect ( table->model ()->index ( 0, 0 ) ).center ();
        QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
        QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
        QCOMPARE ( window->current ().name (), "内层.zip" );
        QVERIFY ( window->windowTitle ().contains ( "外层.7z" ) );
        table->selectRow ( 0 );
        auto* image = window->findChild<QLabel*> ( "sidebarPreview" );
        QTRY_VERIFY_WITH_TIMEOUT ( image->isVisible (), 2000 );
        auto* toggle = window->findChild<QAction*> ( "act-imagePreview" );
        toggle->trigger ();
        QVERIFY ( !image->isVisible () );
        toggle->trigger ();
        bool seen          = false;
        auto extractPrompt = onModal (
            [ & ]
            {
                if ( auto* dialog = modal ( "extractDialog" ) )
                {
                    const auto folder = dialog->findChild<QComboBox*> ( "extractPath" )->currentText ();
                    seen              = QDir::fromNativeSeparators ( folder ) == dir;
                    dialog->close ();
                }
            }
        );
        window->findChild<QAction*> ( "act-extract" )->trigger ();
        QVERIFY ( seen );
        window->findChild<QAction*> ( "act-same" )->trigger ();
        QCOMPARE ( QImage ( dir + "/内层/图像.png" ).size (), img.size () );
        window->findChild<QAction*> ( "act-close" )->trigger ();
        QCOMPARE ( window->current ().name (), "外层.7z" );
        QCOMPARE ( window->findChild<Navigator*> ()->selection (), QStringList{ "内层.zip" } );
    }
    void batchArchives ()
    {
        const auto dup  = temp.filePath ( "第二份.zip" );
        const auto bad  = temp.filePath ( "故障样本.zip" );
        const auto root = temp.filePath ( "批量导出" );
        QVERIFY ( QFile::copy ( sample, dup ) );
        QFile broken ( bad );
        QVERIFY ( broken.open ( QIODevice::WriteOnly ) );
        broken.write ( "bad zip" );
        broken.close ();
        const auto old      = window->current ().path;
        bool       operated = false;
        auto       prompt   = onModal (
            [ & ]
            {
                auto* d = modal ( "batchDialog" );
                QVERIFY ( d );
                auto* mode  = d->findChild<QComboBox*> ( "batchMode" );
                auto* table = d->findChild<QTreeWidget*> ( "batchFiles" );
                auto* path  = d->findChild<QLineEdit*> ( "batchPath" );
                auto* go    = d->findChild<QPushButton*> ( "batchRun" );
                QVERIFY ( mode && table && path && go );
                QCOMPARE ( table->topLevelItemCount (), 3 );
                QCOMPARE ( mode->currentIndex (), 3 );
                QVERIFY ( !path->isEnabled () );
                QTest::mouseClick ( go, Qt::LeftButton );
                QCOMPARE ( table->topLevelItem ( 0 )->text ( 2 ), QString ( "测试通过" ) );
                QVERIFY ( table->topLevelItem ( 1 )->text ( 2 ) != "测试通过" );
                QCOMPARE ( table->topLevelItem ( 2 )->text ( 2 ), QString ( "测试通过" ) );
                QVERIFY ( !QFileInfo::exists ( root ) );
                mode->setCurrentIndex ( 1 );
                QVERIFY ( path->isEnabled () );
                path->setText ( root );
                QTest::mouseClick ( go, Qt::LeftButton );
                shot ( d, "batch" );
                for ( auto index : { 0, 2 } )
                {
                    auto*      item   = table->topLevelItem ( index );
                    const auto folder = QDir ( root ).filePath ( QFileInfo ( item->text ( 0 ) ).completeBaseName () );
                    QCOMPARE ( item->data ( 2, Qt::UserRole ).toString (), folder );
                    QVERIFY ( QFileInfo ( folder ).isDir () );
                    if ( qEnvironmentVariableIsEmpty ( "ASTRAZIP_TEST_SAMPLE" ) )
                    {
                        QFile output ( folder + "/项目/资料/示例.txt" );
                        QVERIFY ( output.open ( QIODevice::ReadOnly ) );
                        QCOMPARE ( output.readAll (), original );
                    }
                }
                QVERIFY ( !QFileInfo::exists ( root + "/故障样本" ) );
                operated = true;
                d->close ();
            }
        );
        window->launch ( { "--check", sample, bad, dup, sample } );
        QVERIFY ( operated );
        QCOMPARE ( window->current ().path, old );
    }
    void summary ()
    {
        Options options ( temp.filePath ( "summary.ini" ) );
        options.set ( "stayExtract", true );
        bool seen           = false;
        auto completePrompt = onModal (
            [ & ]
            {
                if ( auto* dialog = modal ( "summaryDialog" ) )
                {
                    shot ( dialog, "complete" );
                    seen = true;
                    dialog->close ();
                }
            }
        );
        showSummary ( window.get (), options, true, sample, temp.path (), "解压测试文件完成。", 315 );
        QVERIFY ( seen );
    }
#ifdef Q_OS_WIN
    void createSelfExtracting ()
    {
        const auto target = temp.filePath ( "离线资料.exe" );
        bool       seen   = false;
        auto       prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "packDialog" );
                if ( !d )
                    return;
                auto* formats = d->findChild<QComboBox*> ( "packFormat" );
                auto* volumes = d->findChild<QComboBox*> ( "packVolume" );
                auto* name    = d->findChild<QLineEdit*> ( "packPath" );
                formats->setCurrentIndex ( formats->findData ( "7z" ) );
                volumes->setCurrentIndex ( 1 );
                formats->setCurrentIndex ( formats->findData ( "exe" ) );
                QCOMPARE ( volumes->currentIndex (), 0 );
                QVERIFY ( !volumes->isEnabled () );
                QVERIFY ( name->text ().endsWith ( ".exe" ) );
                QVERIFY ( d->findChild<QPushButton*> ( "packPassword" )->isEnabled () );
                shot ( d, "create-sfx" );
                name->setText ( target );
                seen = true;
                QTest::mouseClick ( d->findChild<QPushButton*> ( "packStart" ), Qt::LeftButton );
            }
        );
        window->launch ( { "--pack", fixture } );
        QVERIFY ( seen );
        QVERIFY ( looksLikeArchive ( target ) );
        QCOMPARE ( window->current ().name (), QString ( "离线资料.exe" ) );
        QCOMPARE ( window->current ().format, QString ( "7z" ) );
        QVERIFY ( !window->current ().editable () );
    }
#endif
    void zpaqWorkflow ()
    {
        const auto target = temp.filePath ( "离线资料.zpaq" );
        Window     session ( temp.filePath ( "zpaq.ini" ) );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isVisible () );
        bool accepted = false;
        auto create   = onModal (
            [ & ]
            {
                auto* d = modal ( "packDialog" );
                if ( !d )
                    return;
                auto* formats = d->findChild<QComboBox*> ( "packFormat" );
                auto* volumes = d->findChild<QComboBox*> ( "packVolume" );
                auto* levels  = d->findChild<QComboBox*> ( "packLevel" );
                auto* name    = d->findChild<QLineEdit*> ( "packPath" );
                d->findChild<QCheckBox*> ( "packMore" )->setChecked ( true );
                volumes->setCurrentIndex ( 1 );
                levels->setCurrentIndex ( 0 );
                formats->setCurrentIndex ( formats->findData ( "zpaq" ) );
                QVERIFY ( !volumes->isEnabled () && volumes->currentIndex () == 0 );
                QVERIFY ( !d->findChild<QPushButton*> ( "packPassword" )->isEnabled () );
                QVERIFY ( name->text ().endsWith ( ".zpaq" ) );
                QCOMPARE ( levels->currentIndex (), 1 );
                QVERIFY ( !( levels->model ()->index ( 0, 0 ).flags () & Qt::ItemIsEnabled ) );
                for ( int i = 1; i <= 3; ++i )
                    QVERIFY ( levels->itemText ( i ).startsWith ( "m" + QString::number ( i ) ) );
                levels->setCurrentIndex ( 2 );
                name->setText ( "离线资料.zpaq" );
                if ( !pictures.isEmpty () )
                {
                    auto*      source       = d->findChild<QTreeWidget*> ( "packSources" )->topLevelItem ( 0 );
                    const auto originalPath = source->text ( 2 );
                    source->setText ( 2, QDir::toNativeSeparators ( "项目/资料" ) );
                    shot ( d, "zpaq-create" );
                    source->setText ( 2, originalPath );
                }
                name->setText ( target );
                accepted = true;
                QTest::mouseClick ( d->findChild<QPushButton*> ( "packStart" ), Qt::LeftButton );
            }
        );
        session.launch ( { "--pack", fixture + "/资料/示例.txt" } );
        QVERIFY ( accepted && QFileInfo::exists ( target ) );
        QVERIFY ( session.current ().zpaq );
        QVERIFY ( !session.findChild<QAction*> ( "act-add" )->isEnabled () );
        QVERIFY ( session.findChild<QAction*> ( "act-test" )->isEnabled () );
        QVERIFY ( session.findChild<QAction*> ( "act-extract" )->isEnabled () );
        auto* table = session.findChild<QTableView*> ( "fileTable" );
        QCOMPARE ( table->model ()->index ( 0, 0 ).data ().toString (), QString ( "示例.txt" ) );
        bool previewed = false;
        auto preview   = onModal (
            [ & ]
            {
                auto* d = modal ( "previewDialog" );
                if ( !d )
                    return;
                auto* text = d->findChild<QPlainTextEdit*> ( "previewText" );
                previewed  = text && text->toPlainText ().toUtf8 () == original && text->isReadOnly ();
                shot ( d, "zpaq-preview" );
            }
        );
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        QCOMPARE ( session.focusWidget (), static_cast<QWidget*> ( table ) );
        QTest::keyClick ( session.focusWidget (), Qt::Key_Home );
        QCOMPARE ( session.findChild<Navigator*> ()->selection (), QStringList{ "示例.txt" } );
        QVERIFY ( session.findChild<QAction*> ( "act-preview" )->isEnabled () );
        QTest::keyClick ( session.focusWidget (), Qt::Key_F3 );
        QVERIFY ( previewed );
    }
    void bandizipShortcuts ()
    {
        const auto ini = temp.filePath ( "bandizip-keys.ini" );
        {
            Window plain ( ini );
            QCOMPARE ( plain.findChild<QAction*> ( "act-saveAs" )->shortcut (), QKeySequence ( "Ctrl+Shift+A" ) );
            QVERIFY ( plain.findChild<QAction*> ( "act-top" )->shortcuts ().isEmpty () );
            QCOMPARE ( plain.findChild<QAction*> ( "act-remove" )->shortcuts ().size (), 1 );
        }
        Options options ( ini );
        options.set ( "bandizipShortcuts", true );
        QVERIFY ( options.sync () );
        Window session ( ini );
        auto   action = [ & ] ( const QString& id )
        {
            return session.findChild<QAction*> ( "act-" + id );
        };
        QVERIFY ( action ( "saveAs" )->shortcuts ().isEmpty () );
        QCOMPARE ( action ( "top" )->shortcut (), QKeySequence ( "Ctrl+Shift+A" ) );
        QCOMPARE ( action ( "close" )->shortcut (), QKeySequence ( "F4" ) );
        for ( const bool enable : { false, true } )
        {
            auto changeLayout = onModal (
                [ & ]
                {
                    auto* d = modal ( "settingsDialog" );
                    QVERIFY ( d );
                    auto* setting = d->findChild<QCheckBox*> ( "opt-bandizipShortcuts" );
                    QVERIFY ( setting && setting->isVisible () );
                    QCOMPARE ( setting->isChecked (), !enable );
                    setting->click ();
                    d->findChild<QPushButton*> ( "settingsOk" )->click ();
                }
            );
            action ( "settings" )->trigger ();
            QCOMPARE ( action ( "top" )->shortcut ().isEmpty (), !enable );
            QCOMPARE ( action ( "saveAs" )->shortcut ().isEmpty (), enable );
            QCOMPARE ( action ( "view3" )->shortcut ().isEmpty (), !enable );
            QCOMPARE ( action ( "remove" )->shortcuts ().size (), enable ? 2 : 1 );
        }
        QCOMPARE ( action ( "remove" )->shortcut (), QKeySequence ( "Del" ) );
        QVERIFY ( action ( "commentEdit" )->shortcuts ().contains ( QKeySequence ( "Ctrl+Shift+M" ) ) );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        Pack plan;
        plan.path   = temp.filePath ( "keys.zip" );
        plan.inputs = { fixture + "/资料/示例.txt" };
        try
        {
            session.launch ( { "--browse", Engine ().create ( plan ) } );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        QVERIFY ( action ( "commentEdit" )->isEnabled () );
        for ( int i = 0; i < 4; ++i )
        {
            QTest::keyClick ( &session, Qt::Key ( Qt::Key_1 + i ), Qt::ControlModifier | Qt::ShiftModifier );
            QVERIFY ( action ( "view" + QString::number ( 3 - i ) )->isChecked () );
        }
        const auto handle = session.winId ();
        for ( const bool pinned : { true, false } )
        {
            QTest::keyClick ( &session, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier );
            QCOMPARE ( action ( "top" )->isChecked (), pinned );
            QCoreApplication::processEvents ();
            QCOMPARE ( session.winId (), handle );
            QCOMPARE ( session.windowHandle ()->flags ().testFlag ( Qt::WindowStaysOnTopHint ), pinned );
#ifdef Q_OS_WIN
            if ( qApp->platformName () == "windows" )
            {
                const auto style = GetWindowLongPtrW ( reinterpret_cast<HWND> ( handle ), GWL_EXSTYLE );
                QCOMPARE ( bool ( style & WS_EX_TOPMOST ), pinned );
            }
#endif
            QVERIFY ( session.isActiveWindow () );
        }
        bool editor     = false;
        auto editPrompt = onModal (
            [ & ]
            {
                editor = QApplication::activeModalWidget ()->windowTitle () == "压缩文件注释";
            }
        );
        QTest::keyClick ( &session, Qt::Key_F9 );
        QVERIFY ( editor );
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        action ( "select" )->trigger ();
        QVERIFY ( action ( "remove" )->isEnabled () );
        bool confirmed    = false;
        auto deletePrompt = onModal (
            [ & ]
            {
                auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                confirmed = box && box->windowTitle () == "删除文件" && box->defaultButton ()
                         && box->buttonRole ( box->defaultButton () ) == QMessageBox::RejectRole;
            }
        );
        QTest::keyClick ( &session, Qt::Key_D, Qt::ControlModifier );
        QVERIFY ( confirmed );
        QCOMPARE ( session.current ().files, 1 );
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        QTest::keyClick ( &session, Qt::Key_F4, Qt::ControlModifier );
        QVERIFY ( session.current ().path.isEmpty () );
    }
    void keyboardAfterOpening ()
    {
        Window session ( temp.filePath ( "keyboard.ini" ) );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        session.launch ( { "--browse", sample } );
        auto* table = session.findChild<QTableView*> ( "fileTable" );
        QVERIFY ( table && table->isVisible () );
        QCOMPARE ( session.focusWidget (), static_cast<QWidget*> ( table ) );
        auto* navigator = session.findChild<Navigator*> ();
        QVERIFY ( navigator->selection ().isEmpty () );
        QTest::keyClick ( session.focusWidget (), Qt::Key_Home );
        QCOMPARE ( table->currentIndex (), table->model ()->index ( 0, 0 ) );
        QCOMPARE ( navigator->selection ().size (), 1 );
        if ( session.current ().zpaq && session.current ().files == 1 && session.current ().folders == 0
             && table->currentIndex ().data ().toString ().endsWith ( ".txt", Qt::CaseInsensitive ) )
        {
            bool seen   = false;
            auto prompt = onModal (
                [ & ]
                {
                    auto* dialog = modal ( "previewDialog" );
                    if ( !dialog )
                        return;
                    auto* doc = dialog->findChild<QPlainTextEdit*> ( "previewText" );
                    seen      = doc && doc->isReadOnly () && !doc->toPlainText ().isEmpty ();
                    shot ( dialog, "keyboard-preview" );
                }
            );
            QVERIFY ( session.findChild<QAction*> ( "act-preview" )->isEnabled () );
            shot ( &session, "keyboard-home" );
            QTest::keyClick ( session.focusWidget (), Qt::Key_F3 );
            QVERIFY ( seen );
            if ( qApp->platformName () == "offscreen" )
                session.activateWindow ();
            QTRY_VERIFY ( session.isActiveWindow () );
            QTRY_COMPARE ( session.focusWidget (), static_cast<QWidget*> ( table ) );
        }
        QTest::keyClick ( session.focusWidget (), Qt::Key_Down );
        QVERIFY ( table->currentIndex ().isValid () );
        QTest::keyClick ( session.focusWidget (), Qt::Key_F6 );
        QTRY_VERIFY ( !table->isVisible () );
        QTest::keyClick ( session.focusWidget (), Qt::Key_F6 );
        QTRY_VERIFY ( table->isVisible () );
        QCOMPARE ( session.focusWidget (), static_cast<QWidget*> ( table ) );
    }
    void archiveContextMenu ()
    {
        const auto file   = temp.filePath ( "Context.zip" );
        const auto prefs  = temp.filePath ( "context.ini" );
        const auto folder = temp.filePath ( "01 Files" );
        const auto empty  = temp.filePath ( "02 Empty" );
        const auto note   = temp.filePath ( "03 Note.txt" );
        const auto second = temp.filePath ( "04 Second.txt" );
        QVERIFY ( QDir ().mkpath ( folder ) && QDir ().mkpath ( empty ) );
        auto write = [] ( QString path, QByteArray text )
        {
            QFile output ( path );
            return output.open ( QIODevice::WriteOnly ) && output.write ( text ) == text.size ();
        };
        QVERIFY ( write ( folder + "/body.txt", "Inside folder\n" ) );
        QVERIFY ( write ( note, "Plain text fixture only\n" ) );
        QVERIFY ( write ( second, "More plain text\n" ) );
        try
        {
            Pack child;
            child.path   = temp.filePath ( "05 Child.zip" );
            child.inputs = { fixture };
            Pack plan;
            plan.path   = file;
            plan.inputs = { folder, empty, note, second, Engine ().create ( child ) };
            Engine ().create ( plan );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        Options options ( prefs );
        options.set ( "oneClick", true );
        QVERIFY ( options.sync () );
        Window session ( prefs );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        session.launch ( { "--browse", file } );
        auto* nav   = session.findChild<Navigator*> ();
        auto* table = session.findChild<QTableView*> ( "fileTable" );
        auto* icons = session.findChild<QListView*> ( "fileIcons" );
        QVERIFY ( nav && table && icons && table->isVisible () );
        QCOMPARE ( nav->rowCount (), 5 );

        QList<bool> enabled;
        int         mode = -1;
        QStringList captions;
        auto        menu = [ & ] ( QAbstractItemView* view, int row, int action, const QString& shotName = {} )
        {
            mode = -1;
            enabled.clear ();
            captions.clear ();
            QTimer watch;
            connect (
                &watch,
                &QTimer::timeout,
                &session,
                [ & ]
                {
                    auto* popup = qobject_cast<QMenu*> ( QApplication::activePopupWidget () );
                    if ( !popup || !popup->isVisible () )
                        return;
                    watch.stop ();
                    const auto actions = popup->actions ();
                    for ( auto* item : actions )
                    {
                        if ( item->isChecked () )
                            mode = int ( enabled.size () ) - 20;
                        enabled.append ( item->isEnabled () );
                        captions.append ( item->text () );
                    }
                    if ( !shotName.isEmpty () )
                    {
                        shot ( &session, shotName + "-selection" );
                        shot ( popup, shotName );
                    }
                    if ( action >= 0 && action < actions.size () && actions.at ( action )->isEnabled () )
                    {
                        // A just-opened Qt 6.8 menu may ignore a synthetic click before the cursor has moved.
                        // Navigate the actual enabled rows, then activate the highlighted entry.
                        auto* item = actions.at ( action );
                        for ( qsizetype step = 0; step < actions.size () && popup->activeAction () != item; ++step )
                            QTest::keyClick ( popup, Qt::Key_Down );
                        if ( popup->activeAction () == item )
                            QTest::keyClick ( popup, Qt::Key_Return );
                    }
                    if ( popup->isVisible () )
                        popup->close ();
                }
            );
            watch.start ( 5 );
            if ( row == -2 )
                QTest::keyClick ( view, Qt::Key_F10, Qt::ShiftModifier );
            else if ( row == -3 )
                QTest::keyClick ( view, Qt::Key_Menu );
            else
            {
                auto*      viewport = view->viewport ();
                const auto point    = row < 0 ? QPoint ( 30, viewport->height () - 8 )
                                              : view->visualRect ( view->model ()->index ( row, 0 ) ).center ();
                QTest::mouseClick ( viewport, Qt::RightButton, {}, point );
                if ( watch.isActive () )
                {
                    // QTest's synthetic mouse events do not go through the native window procedure.
                    QContextMenuEvent context ( QContextMenuEvent::Mouse, point, viewport->mapToGlobal ( point ) );
                    QApplication::sendEvent ( viewport, &context );
                }
            }
            return enabled.size () == 24;
        };
        QVERIFY ( menu ( table, 2, -1, "context-file" ) );
        QCOMPARE ( nav->selection (), QStringList{ "03 Note.txt" } );
        QCOMPARE ( mode, 0 );
        QCOMPARE ( captions.at ( 0 ), QString ( "解压全部文件...\tCtrl+E" ) );
        QCOMPARE ( captions.at ( 3 ), QString ( "校验和信息..." ) );
        QCOMPARE ( captions.at ( 6 ), QString ( "编辑\tF3" ) );
        QVERIFY ( enabled.at ( 6 ) && enabled.at ( 7 ) && !enabled.at ( 13 ) );
        const auto fileMenu = captions;
        bool       opened   = false;
        auto       editor   = onModal (
            [ & ]
            {
                auto* widget = modal ( "previewDialog" );
                QVERIFY ( widget );
                auto* text = widget->findChild<QPlainTextEdit*> ( "previewText" );
                QVERIFY ( text && !text->isReadOnly () && text->toPlainText ().contains ( "Plain text fixture only" ) );
                opened = true;
                shot ( widget, "context-edit" );
            }
        );
        QVERIFY ( menu ( table, -3, 6 ) );
        QVERIFY ( opened );
        QVERIFY ( menu ( table, -2, 12 ) ); // Shift+F10, Select All
        QCOMPARE ( nav->selection ().size (), 5 );
        QVERIFY ( menu ( table, 2, -1, "context-group" ) );
        QCOMPARE ( table->currentIndex ().row (), 2 );
        QCOMPARE ( nav->selection ().size (), 5 );
        QCOMPARE ( captions, fileMenu );
        QVERIFY (
            enabled.at ( 1 ) && enabled.at ( 5 ) && enabled.at ( 10 ) && !enabled.at ( 6 ) && !enabled.at ( 7 )
            && !enabled.at ( 11 )
        );
        bool digest = false;
        auto dialog = onModal (
            [ & ]
            {
                auto* widget = modal ( "memberDigestDialog" );
                QVERIFY ( widget );
                auto* results = widget->findChild<QTableView*> ( "memberDigests" );
                auto* search  = widget->findChild<QLineEdit*> ( "digestFind" );
                QVERIFY ( results && search );
                auto* model = results->model ();
                QCOMPARE ( model->rowCount (), 6 );
                QCOMPARE (
                    model->index ( 1, 0 ).data ().toString (),
                    QDir::toNativeSeparators ( "01 Files/body.txt" )
                );
                QCOMPARE ( model->index ( 2, 3 ).data ().toString (), QString ( "-" ) );
                QCOMPARE ( model->index ( 3, 2 ).data ().toString (), QString ( "7c359b57" ) );
                QCOMPARE ( model->index ( 3, 4 ).data ().toString ().size (), 64 );
                QVERIFY ( results->isColumnHidden ( 1 ) );
                shot ( widget, "context-digests" );
                for ( auto* field : widget->findChildren<QCheckBox*> () )
                    if ( field->text () == "文件大小" )
                        field->click ();
                QVERIFY ( !results->isColumnHidden ( 1 ) );
                results->setFocus ();
                QTest::keyClick ( results, Qt::Key_F, Qt::ControlModifier );
                QTRY_COMPARE ( widget->focusWidget (), static_cast<QWidget*> ( search ) );
                QTest::keyClicks ( search, "7C359B57" );
                QCOMPARE ( model->rowCount (), 1 );
                QCOMPARE ( model->index ( 0, 0 ).data ().toString (), QString ( "03 Note.txt" ) );
                QCOMPARE ( model->index ( 0, 1 ).data ().toLongLong (), 24 );
                search->setText ( "body" );
                QCOMPARE ( model->rowCount (), 1 );
                QCOMPARE ( model->index ( 0, 2 ).data ().toString (), QString ( "cf009b7f" ) );
                digest = true;
            }
        );
        QVERIFY ( menu ( table, -3, 3 ) );
        QVERIFY ( digest );
        QVERIFY ( menu ( table, -1, -1, "context-blank" ) );
        QVERIFY ( nav->selection ().isEmpty () );
        QCOMPARE ( table->currentIndex ().row (), 2 );
        QCOMPARE ( captions, fileMenu );
        for ( int i : { 1, 3, 5, 6, 7, 10, 11, 13, 16, 18 } )
            QVERIFY ( !enabled.at ( i ) );
        QVERIFY ( menu ( table, -3, -1 ) );
        QVERIFY ( nav->selection ().isEmpty () && !enabled.at ( 5 ) );
        QVERIFY ( menu ( table, 0, 5, "context-folder" ) );
        QCOMPARE ( nav->directory (), QString ( "01 Files" ) );
        QVERIFY ( menu ( table, 0, 13, "context-parent" ) );
        QVERIFY ( enabled.at ( 13 ) && !enabled.at ( 5 ) && !enabled.at ( 10 ) );
        QVERIFY ( nav->directory ().isEmpty () );
        QCOMPARE ( nav->selection (), QStringList{ "01 Files" } );
        QVERIFY ( menu ( table, 4, 7 ) );
        QVERIFY ( !session.current ().path.isEmpty () && session.current ().path != file );
        QVERIFY ( menu ( table, -3, 13 ) );
        QVERIFY ( enabled.at ( 13 ) && !enabled.at ( 9 ) && !enabled.at ( 14 ) );
        QCOMPARE ( session.current ().path, file );
        QVERIFY ( menu ( table, 2, 21 ) );
        for ( int i : { 1, 2, 3 } )
        {
            QTRY_VERIFY ( icons->isVisible () );
            QTRY_VERIFY ( icons->visualRect ( icons->model ()->index ( 3, 0 ) ).isValid () );
            QVERIFY ( menu ( icons, 3, i == 3 ? 20 : 21 + i ) );
            QCOMPARE ( mode, i );
            QCOMPARE ( nav->selection (), QStringList{ "04 Second.txt" } );
        }
        QVERIFY ( table->isVisible () );
    }
    void keyboardBoundaries ()
    {
        Archive archive;
        archive.path = "导航.zip";
        for ( const auto& name : QStringList{ "A.txt", "B.txt", "C.txt", "D.txt" } )
        {
            archive.children[ {} ].append ( int ( archive.entries.size () ) );
            archive.index.insert ( name, int ( archive.entries.size () ) );
            archive.entries.append ( Entry{ .path = name } );
        }
        Options   prefs ( temp.filePath ( "boundaries.ini" ) );
        Navigator nav ( prefs );
        nav.resize ( 700, 360 );
        nav.show ();
        nav.activateWindow ();
        QTRY_VERIFY ( nav.isActiveWindow () );
        nav.display ( &archive );
        for ( int mode : { 0, 1, 2, 3 } )
        {
            nav.setView ( mode );
            nav.setFocus ();
            auto* view = qobject_cast<QAbstractItemView*> ( nav.focusWidget () );
            QVERIFY ( view && view->isVisible () );
            view->selectionModel ()->setCurrentIndex ( view->model ()->index ( 0, 0 ), QItemSelectionModel::Clear );
            QVERIFY ( nav.selection ().isEmpty () );
            QTest::keyClick ( view, Qt::Key_Home );
            QCOMPARE ( nav.selection (), QStringList{ "A.txt" } );
            QTest::keyClick ( view, Qt::Key_End );
            QCOMPARE ( nav.selection (), QStringList{ "D.txt" } );
            QCOMPARE ( view->currentIndex ().column (), 0 );
            QTest::keyClick ( view, Qt::Key_Home, Qt::ShiftModifier );
            QCOMPARE ( nav.selection ().size (), 4 );
            QTest::keyClick ( view, Qt::Key_Home );
            QCOMPARE ( nav.selection (), QStringList{ "A.txt" } );
            QTest::keyClick ( view, Qt::Key_End, Qt::ShiftModifier );
            QCOMPARE ( nav.selection ().size (), 4 );
            QTest::keyClick ( view, Qt::Key_End );
            QCOMPARE ( nav.selection (), QStringList{ "D.txt" } );
            view->clearSelection ();
            QTest::keyClick ( view, Qt::Key_End );
            QCOMPARE ( nav.selection (), QStringList{ "D.txt" } );
            view->clearSelection ();
            QTest::keyClick ( view, Qt::Key_Down );
            QCOMPARE ( nav.selection (), QStringList{ "D.txt" } );
            QTest::keyClick ( view, Qt::Key_Home, Qt::ControlModifier );
            QCOMPARE ( nav.selection (), QStringList{ "D.txt" } );
            QTest::keyClick ( view, Qt::Key_Home );
            QCOMPARE ( nav.selection (), QStringList{ "A.txt" } );
        }
        nav.setView ( 0 );
        auto* table = nav.findChild<QTableView*> ( "fileTable" );
        table->setFocus ();
        QTest::keyClick ( table, Qt::Key_Tab );
        QVERIFY ( !table->hasFocus () );
        QCOMPARE ( nav.selection (), QStringList{ "A.txt" } );
    }
    void repairArchive ()
    {
        const auto src = temp.filePath ( "尾部截断.zip" ), out = temp.filePath ( "修复结果.zip" );
        Pack       plan;
        plan.path   = temp.filePath ( "待修复原型.zip" );
        plan.inputs = { fixture + "/资料/示例.txt" };
        try
        {
            Engine ().create ( plan );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        QFile prototype ( plan.path );
        QVERIFY ( prototype.open ( QIODevice::ReadOnly ) );
        auto       data    = prototype.readAll ();
        const auto central = data.indexOf ( "PK\x01\x02" );
        QVERIFY ( central > 0 );
        data = data.left ( central ) + "PK\x03\x04...";
        QFile broken ( src );
        QVERIFY ( broken.open ( QIODevice::WriteOnly ) );
        QCOMPARE ( broken.write ( data ), data.size () );
        broken.close ();
        bool                    completed = false;
        std::unique_ptr<QTimer> summary;
        auto                    prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "repairDialog" );
                QVERIFY ( d );
                auto* source = d->findChild<QLineEdit*> ( "repairSource" );
                auto* target = d->findChild<QLineEdit*> ( "repairTarget" );
                auto* go     = d->findChild<QPushButton*> ( "startRepair" );
                QVERIFY ( source && target && go );
                source->setText ( src );
                QVERIFY ( target->text ().endsWith ( "-repaired.zip" ) );
                target->setText ( src );
                QVERIFY ( !go->isEnabled () );
                target->setText ( plan.path );
                QVERIFY ( !go->isEnabled () );
                target->setText ( out );
                QVERIFY ( go->isEnabled () );
                shot ( d, "repair" );
                QTest::mouseClick ( go, Qt::LeftButton );
                summary = onModal (
                    [ & ]
                    {
                        auto* result = QApplication::activeModalWidget ();
                        QCOMPARE ( result->windowTitle (), QString ( "修复已完成" ) );
                        const auto report = result->findChild<QLabel*> ()->text ();
                        QVERIFY ( report.contains ( "已恢复 1 项，已跳过 1 项" ) );
                        QVERIFY ( report.contains ( "截断" ) );
                        shot ( result, "repair-result" );
                        completed = true;
                        result->close ();
                    }
                );
            }
        );
        window->findChild<QAction*> ( "act-repair" )->trigger ();
        QVERIFY ( completed );
        QCOMPARE ( window->current ().name (), QString ( "修复结果.zip" ) );
        QVERIFY ( broken.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( broken.readAll (), data );
        try
        {
            QCOMPARE ( Engine ().preview ( window->current (), "示例.txt" ), original );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void compressionOptions ()
    {
        Options        prefs ( temp.filePath ( "compression.ini" ) );
        SettingsDialog settings ( window.get (), prefs, 4 );
        settings.show ();
        QTRY_VERIFY ( settings.isVisible () );
        auto* format = settings.findChild<QComboBox*> ( "opt-format" );
        auto* path   = settings.findChild<QLineEdit*> ( "opt-packDirectory" );
        auto* more   = settings.findChild<QCheckBox*> ( "opt-morePack" );
        QVERIFY ( format && path && more );
        format->setCurrentIndex ( format->findData ( "7z" ) );
        const auto base = temp.filePath ( "压缩目标" );
        path->setText ( QDir::toNativeSeparators ( base ) );
        more->setChecked ( false );
        shot ( &settings, "settings-pack" );
        QTest::mouseClick ( settings.findChild<QPushButton*> ( "settingsOk" ), Qt::LeftButton );
        QCOMPARE ( settings.result (), int ( QDialog::Accepted ) );
        QCOMPARE ( prefs.get ( "format" ).toString (), QString ( "7z" ) );
        QCOMPARE ( prefs.get ( "packDirectory" ).toString (), base );
        PackDialog dialog ( window.get (), prefs, { fixture } );
        dialog.show ();
        QTRY_VERIFY ( dialog.isVisible () );
        auto* show    = dialog.findChild<QCheckBox*> ( "packMore" );
        auto* remove  = dialog.findChild<QCheckBox*> ( "packDiscard" );
        auto* verify  = dialog.findChild<QCheckBox*> ( "packVerify" );
        auto* each    = dialog.findChild<QCheckBox*> ( "packEach" );
        auto* levels  = dialog.findChild<QComboBox*> ( "packLevel" );
        auto* formats = dialog.findChild<QComboBox*> ( "packFormat" );
        QVERIFY ( show && remove && verify && each && levels && formats );
        QCOMPARE ( formats->currentData ().toString (), QString ( "7z" ) );
        QVERIFY ( !show->isChecked () && !levels->isVisible () );
        show->setChecked ( true );
        QVERIFY ( levels->isVisible () );
        levels->setCurrentIndex ( 0 );
        formats->setCurrentIndex ( formats->findData ( "tgz" ) );
        QCOMPARE ( levels->currentIndex (), 1 );
        QVERIFY ( !( levels->model ()->index ( 0, 0 ).flags () & Qt::ItemIsEnabled ) );
        formats->setCurrentIndex ( formats->findData ( "7z" ) );
        QVERIFY ( levels->model ()->index ( 0, 0 ).flags () & Qt::ItemIsEnabled );
        remove->setChecked ( true );
        each->setChecked ( true );
        QVERIFY ( verify->isChecked () && !verify->isEnabled () );
        show->setChecked ( false );
        QVERIFY ( !remove->isChecked () && !each->isChecked () );
        QVERIFY ( verify->isEnabled () );
        QTest::mouseClick ( dialog.findChild<QPushButton*> ( "packStart" ), Qt::LeftButton );
        QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
        QCOMPARE ( dialog.plans.size (), 1 );
        QCOMPARE ( dialog.plans.first ().path, base + "/项目.7z" );
        QVERIFY ( !dialog.recycle );
    }
    void findSearch ()
    {
        bool seen   = false;
        auto prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "findDialog" );
                if ( !d )
                    return;
                auto* input  = d->findChild<QLineEdit*> ( "findInput" );
                auto* table  = d->findChild<QTableView*> ( "findResults" );
                auto* model  = table->model ();
                auto* remove = d->findChild<QPushButton*> ( "findRemove" );
                QCOMPARE ( model->columnCount (), 5 );
                QCOMPARE ( model->rowCount (), 4 );
                QVERIFY ( !remove->isEnabled () && !d->findChild<QWidget*> ( "findFilters" )->isVisible () );
                shot ( d, "find-home" );
                input->setText ( "登记" );
                QTRY_COMPARE ( model->rowCount (), 1 );
                QCOMPARE (
                    model->index ( 0, 0 ).data ().toString (),
                    QDir::toNativeSeparators ( "2026/表单/登记.txt" )
                );
                shot ( d, "find-hit" );
                const QList<QPair<QString, int>> cases = {
                    { "txt", 3 },
                    { "TXT", 3 },
                    { "*.txt", 3 },
                    { "2026", 2 },
                    { "2026\\图册", 1 },
#ifdef Q_OS_WIN
                    { "2026/图册", 0 },
#else
                    { "2026/图册", 1 },
#endif
                    { "图册 txt", 0 },
                    { "TXT|csv", 0 },
                    { "*.txt;*.csv", 4 },
                    { "登记", 1 },
                    { "202?", 0 },
                    { "txt;csv", 0 },
                    { "txt;登", 0 },
                    { "登记.txt", 1 },
                    { "202?*", 3 },
                    { "*图册*", 1 },
                    { "样张.*", 0 },
                    { " 说明 ", 0 },
                    { "2026*txt", 2 }
                };
                for ( const auto& [ query, expected ] : cases )
                {
                    input->setFocus ();
                    input->setText ( query );
                    QVERIFY ( !remove->isEnabled () );
                    QTest::keyClick ( input, Qt::Key_Return );
                    QVERIFY2 ( model->rowCount () == expected, qPrintable ( query ) );
                }
                QVERIFY ( remove->isEnabled () );
                seen = true;
                QTest::mouseClick ( remove, Qt::LeftButton );
            }
        );
        const auto result = findEntries ( window.get (), findSample (), {}, true, {} );
        QVERIFY ( seen );
        QCOMPARE ( result.operation, FindResult::Remove );
        QCOMPARE ( result.paths, QStringList{ "2026/表单/登记.txt" } );
    }
    void findAdvanced ()
    {
        bool seen   = false;
        auto prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "findDialog" );
                if ( !d )
                    return;
                auto* input   = d->findChild<QLineEdit*> ( "findInput" );
                auto* table   = d->findChild<QTableView*> ( "findResults" );
                auto* status  = d->findChild<QLabel*> ( "findCount" );
                auto* extract = d->findChild<QPushButton*> ( "findExtract" );
                auto* scope   = d->findChild<QComboBox*> ( "findScope" );
                auto* kind    = d->findChild<QComboBox*> ( "findKind" );
                auto *min = d->findChild<QLineEdit*> ( "findMin" ), *max = d->findChild<QLineEdit*> ( "findMax" );
                auto *from = d->findChild<QDateEdit*> ( "findStart" ), *to = d->findChild<QDateEdit*> ( "findEnd" );
                auto  count = [ & ]
                {
                    input->setFocus ();
                    QTest::keyClick ( input, Qt::Key_Return );
                    return table->model ()->rowCount ();
                };
                QTest::mouseClick ( d->findChild<QToolButton*> ( "findAdvanced" ), Qt::LeftButton );
                scope->setCurrentIndex ( 1 );
                input->setText ( "*.txt;*.csv" );
                d->findChild<QComboBox*> ( "findUnit" )->setCurrentIndex ( 1 );
                min->setText ( "2" );
                max->setText ( "4" );
                d->findChild<QComboBox*> ( "findPeriod" )->setCurrentIndex ( 4 );
                from->setDate ( QDate ( 2026, 1, 1 ) );
                to->setDate ( QDate ( 2026, 12, 26 ) );
                QTRY_COMPARE ( table->model ()->rowCount (), 2 );
                shot ( d, "find-filter" );
                d->resize ( 632, 368 );
                QTest::mouseClick (
                    from,
                    Qt::LeftButton,
                    Qt::NoModifier,
                    QPoint ( from->width () - 12, from->height () / 2 )
                );
                QTRY_VERIFY ( from->calendarWidget ()->isVisible () );
                QTest::keyClick ( from->calendarWidget (), Qt::Key_Escape );
                QTRY_VERIFY ( !from->calendarWidget ()->isVisible () );
                QCOMPARE ( count (), 2 );
                QVERIFY ( extract->isEnabled () && !d->findChild<QPushButton*> ( "findRemove" )->isEnabled () );
                shot ( d, "find-narrow" );
                to->setDate ( QDate ( 2026, 12, 25 ) );
                QCOMPARE ( count (), 1 );
                to->setDate ( QDate ( 2025, 12, 25 ) );
                QCOMPARE ( count (), 0 );
                QVERIFY ( status->text ().contains ( "日期" ) );
                max->setText ( "1" );
                QCOMPARE ( count (), 0 );
                QVERIFY ( status->text ().contains ( "最小值" ) );
                max->setText ( "9223372036854775807" );
                QCOMPARE ( count (), 0 );
                QVERIFY ( status->text ().contains ( "超出" ) );
                QTest::mouseClick ( d->findChild<QPushButton*> ( "findReset" ), Qt::LeftButton );
                QCOMPARE ( input->text (), QString ( "*.txt;*.csv" ) );
                QCOMPARE ( count (), 4 );
                scope->setCurrentIndex ( 2 );
                input->clear ();
                QCOMPARE ( count (), 0 );
                kind->setCurrentIndex ( 1 );
                QCOMPARE ( count (), 2 );
                kind->setCurrentIndex ( 2 );
                scope->setCurrentIndex ( 1 );
                QCOMPARE ( count (), 4 );
                input->setText ( "样张.*" );
                QCOMPARE ( count (), 0 );
                d->findChild<QCheckBox*> ( "findNameOnly" )->setChecked ( true );
                QCOMPARE ( count (), 1 );
                input->setText ( "TXT" );
                QCOMPARE ( count (), 2 );
                d->findChild<QCheckBox*> ( "findCase" )->setChecked ( true );
                QCOMPARE ( count (), 0 );
                QVERIFY ( !extract->isEnabled () );
                seen = true;
                d->close ();
            }
        );
        const auto result = findEntries ( window.get (), findSample (), "2026", false, {} );
        QVERIFY ( seen && result.paths.isEmpty () );
    }
    void findMany ()
    {
        Archive       a;
        constexpr int count = 6007;
        for ( int i = 0; i < count; ++i )
        {
            Entry e;
            e.path = QString ( "目录/条目%1.txt" ).arg ( i );
            e.size = i;
            a.entries.append ( e );
        }
        auto prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "findDialog" );
                if ( !d )
                    return;
                auto* table = d->findChild<QTableView*> ( "findResults" );
                auto* model = table->model ();
                d->findChild<QLineEdit*> ( "findInput" )->setText ( "*.txt" );
                QTRY_COMPARE ( model->rowCount (), count );
                table->selectRow ( count - 1 );
                table->sortByColumn ( 2, Qt::DescendingOrder );
                QVERIFY ( table->selectionModel ()->isRowSelected ( 0 ) );
                QCOMPARE ( model->index ( 0, 0 ).data ( Qt::UserRole ).toString (), a.entries.last ().path );
                table->selectionModel ()->select (
                    model->index ( 1, 0 ),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows
                );
                QVERIFY ( !d->findChild<QPushButton*> ( "findGo" )->isVisible () );
                QTest::mouseClick ( d->findChild<QPushButton*> ( "findExtract" ), Qt::LeftButton );
            }
        );
        const auto result = findEntries ( window.get (), a, {}, false, {} );
        QCOMPARE ( result.operation, FindResult::Extract );
        QCOMPARE ( result.paths.size (), 2 );
        QVERIFY ( result.paths.contains ( a.entries.last ().path ) );
        QVERIFY ( result.paths.contains ( a.entries.at ( count - 2 ).path ) );
    }
    void findPreview_data ()
    {
        QTest::addColumn<bool> ( "writable" );
        QTest::newRow ( "editable-zip" ) << true;
        QTest::newRow ( "readonly-cbz" ) << false;
    }
    void findPreview ()
    {
        QFETCH ( bool, writable );
        Pack plan;
        plan.path   = temp.filePath ( writable ? "查找预览.zip" : "查看副本.zip" );
        plan.inputs = { fixture };
        auto path   = Engine ().create ( plan );
        if ( !writable )
        {
            const auto alias = temp.filePath ( "查看副本.cbz" );
            QVERIFY ( QFile::rename ( path, alias ) );
            path = alias;
        }
        window->launch ( { "--browse", path } );
        bool seen   = false;
        auto prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "findDialog" );
                if ( !d )
                    return;
                auto* input = d->findChild<QLineEdit*> ( "findInput" );
                auto* table = d->findChild<QTableView*> ( "findResults" );
                input->setText ( "*.txt" );
                QTest::keyClick ( input, Qt::Key_Return );
                QVERIFY ( d->findChild<QPushButton*> ( "findPreview" )->isEnabled () );
                auto preview = onModal (
                    [ & ]
                    {
                        auto* view = modal ( "previewDialog" );
                        if ( !view )
                            return;
                        auto* text = view->findChild<QPlainTextEdit*> ( "previewText" );
                        seen = text && text->isReadOnly () == !writable && text->toPlainText ().toUtf8 () == original;
                        shot ( view, writable ? "find-edit" : "find-preview" );
                        view->close ();
                    }
                );
                QTest::keyClick ( table, Qt::Key_F3 );
                QVERIFY ( seen && d->isVisible () );
                QCOMPARE ( input->text (), QString ( "*.txt" ) );
                const auto pos = table->visualRect ( table->model ()->index ( 0, 0 ) ).center ();
                QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
            }
        );
        window->findChild<QAction*> ( "act-find" )->trigger ();
        QVERIFY ( seen );
        QCOMPARE ( window->findChild<Navigator*> ()->selection (), QStringList{ "项目/资料/示例.txt" } );
        window->findChild<QAction*> ( "act-close" )->trigger ();
    }
    void zipxFindEdit_data ()
    {
        QTest::addColumn<bool> ( "conflict" );
        QTest::newRow ( "save" ) << false;
        QTest::newRow ( "keep-on-error" ) << true;
    }
    void zipxFindEdit ()
    {
        QFETCH ( bool, conflict );
        QTemporaryDir dir;
        QVERIFY ( dir.isValid () );
        const auto    path    = dir.filePath ( "搜索.zipx" );
        const auto    moved   = dir.filePath ( "移动.zipx" );
        const QString member  = "项目/资料/示例.txt";
        const QString content = "通过搜索直接编辑。";
        Engine        engine;
        try
        {
            engine.create ( { path, { fixture }, "zipx" } );
            window->launch ( { "--browse", path } );
            int  visits  = 0;
            bool warning = false;
            auto search  = onModal (
                [ & ]
                {
                    auto* d = modal ( "findDialog" );
                    if ( !d )
                        return;
                    auto* input = d->findChild<QLineEdit*> ( "findInput" );
                    input->setText ( "*.txt" );
                    QTest::keyClick ( input, Qt::Key_Return );
                    auto* table = d->findChild<QTableView*> ( "findResults" );
                    QCOMPARE ( table->model ()->rowCount (), 1 );
                    std::unique_ptr<QTimer> watch;
                    watch = onModal (
                        [ & ]
                        {
                            if ( auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () ) )
                            {
                                QVERIFY ( conflict && !warning );
                                QVERIFY ( box->text ().contains ( "修改或移动" ) );
                                warning = true;
                                QVERIFY ( QFile::rename ( moved, path ) );
                                box->accept ();
                                watch->start ();
                                return;
                            }
                            auto* view = modal ( "previewDialog" );
                            if ( !view )
                                return;
                            auto* text = view->findChild<QPlainTextEdit*> ( "previewText" );
                            QVERIFY ( text && !text->isReadOnly () );
                            if ( ++visits == 1 )
                            {
                                QCOMPARE ( text->toPlainText ().toUtf8 (), original );
                                text->selectAll ();
                                text->insertPlainText ( content );
                                if ( conflict )
                                {
                                    QVERIFY ( QFile::rename ( path, moved ) );
                                    watch->start ();
                                }
                                else
                                    shot ( view, "zipx-find-edit" );
                            }
                            else
                            {
                                QVERIFY ( conflict && warning && visits == 2 );
                                QCOMPARE ( text->toPlainText (), content );
                                QVERIFY ( text->document ()->isUndoAvailable () );
                            }
                            QTest::keyClick ( text, Qt::Key_S, Qt::ControlModifier );
                        }
                    );
                    QTest::keyClick ( table, Qt::Key_F3 );
                    QVERIFY ( !d->isVisible () );
                }
            );
            window->findChild<QAction*> ( "act-find" )->trigger ();
            QCOMPARE ( visits, conflict ? 2 : 1 );
            QCOMPARE ( warning, conflict );
            QCOMPARE ( window->findChild<Navigator*> ()->selection (), QStringList{ member } );
            QCOMPARE ( engine.preview ( engine.open ( path ), member ), content.toUtf8 () );
            window->findChild<QAction*> ( "act-close" )->trigger ();
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void findActions ()
    {
        const auto keep = temp.filePath ( "保留.csv" ), out = temp.filePath ( "查找解压" );
        QVERIFY ( QFile::copy ( fixture + "/资料/示例.txt", keep ) );
        Pack plan;
        plan.path            = temp.filePath ( "查找测试.zip" );
        plan.inputs          = { fixture, keep };
        const QString member = "项目/资料/示例.txt";
        window->launch ( { "--browse", Engine ().create ( plan ) } );
        QCOMPARE ( window->current ().files, 2 );
        for ( int step = 0; step < 3; ++step )
        {
            bool                    prompted = false;
            std::unique_ptr<QTimer> next;
            auto                    choose = onModal (
                [ & ]
                {
                    auto* d = modal ( "findDialog" );
                    if ( !d )
                        return;
                    auto* input = d->findChild<QLineEdit*> ( "findInput" );
                    input->setText ( "*.txt" );
                    QTest::keyClick ( input, Qt::Key_Down );
                    auto* action = d->findChild<QPushButton*> ( step ? "findRemove" : "findExtract" );
                    QVERIFY ( action->isEnabled () );
                    next = onModal (
                        [ & ]
                        {
                            if ( !step )
                            {
                                auto* dest = modal ( "extractDialog" );
                                if ( !dest )
                                    return;
                                QVERIFY ( dest->findChild<QRadioButton*> ( "extractSelected" )->isChecked () );
                                dest->findChild<QComboBox*> ( "extractPath" )->setEditText ( out );
                                dest->findChild<QCheckBox*> ( "extractNamed" )->setChecked ( false );
                                prompted = true;
                                QTest::mouseClick ( dest->findChild<QPushButton*> ( "extractStart" ), Qt::LeftButton );
                            }
                            else
                            {
                                auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                                QVERIFY ( box && box->windowTitle () == "删除文件" );
                                const auto expected = step == 1 ? QMessageBox::RejectRole : QMessageBox::AcceptRole;
                                for ( auto* b : box->buttons () )
                                    if ( box->buttonRole ( b ) == expected )
                                    {
                                        prompted = true;
                                        QTest::mouseClick ( b, Qt::LeftButton );
                                        break;
                                    }
                            }
                        }
                    );
                    QTest::mouseClick ( action, Qt::LeftButton );
                }
            );
            window->activateWindow ();
            QTRY_VERIFY ( window->isActiveWindow () );
            QTest::keyClick ( window.get (), Qt::Key_F, Qt::ControlModifier );
            QVERIFY ( prompted );
            QVERIFY ( window->current ().index.contains ( "保留.csv" ) );
            QCOMPARE ( window->current ().index.contains ( member ), step != 2 );
            if ( step == 2 )
                QCOMPARE ( Engine ().preview ( window->current (), "保留.csv" ), original );
            if ( !step )
            {
                QFile extracted ( out + "/" + member );
                QVERIFY ( extracted.open ( QIODevice::ReadOnly ) );
                QCOMPARE ( extracted.readAll (), original );
                QVERIFY ( !QFileInfo::exists ( out + "/保留.csv" ) );
            }
        }
        window->findChild<QAction*> ( "act-close" )->trigger ();
    }
    void extractTreePosition ()
    {
        const QString top = temp.filePath ( "解压树" ), normal = top + "/01 目标";
        const auto    wide = top + "/02 " + QString ( 58, 'W' ) + " 末段";
        const auto    deep = normal + QString ( "/x" ).repeated ( 26 ) + "/深层目标";
        QVERIFY ( QDir ().mkpath ( deep ) );
        QVERIFY ( QDir ().mkpath ( wide ) );
        Options prefs ( temp.filePath ( "tree.ini" ) );
        prefs.set ( "rememberExtract", true );
        prefs.set (
            "destinations",
            QStringList{
                QDir::toNativeSeparators ( normal ),
                QDir::toNativeSeparators ( deep ),
                QDir::toNativeSeparators ( wide )
            }
        );
        Archive a;
        a.path = sample;
        ExtractDialog dialog ( window.get (), prefs, a, {} );
        dialog.show ();
        dialog.activateWindow ();
        QTRY_VERIFY ( dialog.isActiveWindow () );
        auto* tree = dialog.findChild<QTreeView*> ( "extractTree" );
        auto* dest = dialog.findChild<QComboBox*> ( "extractPath" );
        QVERIFY ( tree && dest );
        auto* bar  = tree->horizontalScrollBar ();
        auto  path = [ & ]
        {
            return tree->currentIndex ().data ( QFileSystemModel::FilePathRole ).toString ();
        };
        auto visible = [ & ]
        {
            const auto index = tree->currentIndex ();
            const auto rect  = tree->visualRect ( index );
            return tree->viewport ()->rect ().contains ( rect.left (), rect.center ().y () )
                && rect.left () + tree->sizeHintForIndex ( index ).width () <= tree->viewport ()->width ();
        };
        QTRY_COMPARE ( path (), normal );
        QTRY_VERIFY ( bar->maximum () > 0 );
        QTRY_VERIFY ( visible () );
        shot ( &dialog, "extract-tree" );
        QCOMPARE ( bar->value (), 0 );
        QVERIFY ( visible () );

        dest->setFocus ();
        QTest::keyClick ( dest, Qt::Key_Down );
        QTRY_COMPARE ( path (), deep );
        QTRY_VERIFY ( visible () );
        auto* vertical = tree->verticalScrollBar ();
        QTRY_VERIFY ( vertical->maximum () > 0 );
        // Include queued updates from QFileSystemModel before checking the final position.
        QCoreApplication::processEvents ();
        shot ( &dialog, "extract-deep" );
        QVERIFY ( tree->visualRect ( tree->currentIndex () ).top () >= tree->viewport ()->height () * 2 / 3 );
        QVERIFY ( bar->value () > 0 );
        dialog.resize ( dialog.minimumWidth (), dialog.height () );
        QTRY_VERIFY ( visible () );
        shot ( &dialog, "extract-narrow" );
        QCOMPARE ( tree->currentIndex ().data ( Qt::ToolTipRole ).toString (), QDir::toNativeSeparators ( deep ) );
        bar->triggerAction ( QAbstractSlider::SliderToMinimum );
        QCOMPARE ( bar->value (), 0 );
        tree->setFocus ();
        QTest::keyClick ( tree, Qt::Key_Up );
        QTRY_COMPARE ( path (), QFileInfo ( deep ).absolutePath () );
        QTRY_VERIFY ( visible () );
        QCOMPARE ( dest->currentText (), QDir::toNativeSeparators ( path () ) );
        QTest::keyClick ( tree, Qt::Key_Down );
        QTRY_COMPARE ( path (), deep );
        QTRY_VERIFY ( visible () );
        const auto   parent = tree->currentIndex ().parent ();
        const auto   box    = tree->visualRect ( parent );
        const QPoint point ( box.left () + 6, box.center ().y () );
        QVERIFY ( tree->viewport ()->rect ().contains ( point ) );
        QTest::mouseClick ( tree->viewport (), Qt::LeftButton, Qt::NoModifier, point );
        QTRY_COMPARE ( tree->currentIndex (), parent );
        QCOMPARE ( dest->currentText (), QDir::toNativeSeparators ( path () ) );

        dest->setFocus ();
        QTest::keyClick ( dest, Qt::Key_Down );
        QTRY_COMPARE ( path (), wide );
        shot ( &dialog, "extract-wide" );
        const auto   label = tree->visualRect ( tree->currentIndex () );
        const QPoint tip ( label.left () + 24, label.center ().y () );
        QVERIFY ( label.left () >= 0 && tree->viewport ()->rect ().contains ( tip ) );
        QHelpEvent help ( QEvent::ToolTip, tip, tree->viewport ()->mapToGlobal ( tip ) );
        QApplication::sendEvent ( tree->viewport (), &help );
        QCOMPARE ( QToolTip::text (), QDir::toNativeSeparators ( wide ) );
        QToolTip::hideText ();
        QVERIFY ( bar->value () < bar->maximum () );
        bar->triggerAction ( QAbstractSlider::SliderToMaximum );
        QCOMPARE ( bar->value (), bar->maximum () );
        dialog.resize ( dialog.width () + 30, dialog.height () );
        QTRY_COMPARE ( bar->value (), bar->maximum () );
        QVERIFY ( bar->value () > 0 );
        vertical->triggerAction ( QAbstractSlider::SliderToMinimum );
        dialog.resize ( dialog.width (), dialog.height () + 30 );
        QCoreApplication::processEvents ();
        QCOMPARE ( vertical->value (), 0 );

        dest->setFocus ();
        QTest::keyClick ( dest, Qt::Key_Up );
        QTRY_COMPARE ( path (), deep );
        QCoreApplication::processEvents ();
        const auto ancestor = tree->currentIndex ().parent ();
        QVERIFY ( tree->isExpanded ( ancestor ) );
        for ( auto* button : dialog.findChildren<QToolButton*> () )
            if ( button->text () == QStringLiteral ( "我的电脑" ) )
                QTest::mouseClick ( button, Qt::LeftButton );
        QCoreApplication::processEvents ();
        QVERIFY ( !tree->isExpanded ( ancestor ) );
        QCOMPARE ( vertical->value (), 0 );
    }
    void extractActions ()
    {
        Options prefs ( temp.filePath ( "extraction.ini" ) );
        Archive a;
        try
        {
            a = Engine ().open ( sample );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        ExtractDialog dialog ( window.get (), prefs, a, { "项目/资料/示例.txt" } );
        dialog.show ();
        dialog.activateWindow ();
        QTRY_VERIFY ( dialog.isActiveWindow () );
        auto* all         = dialog.findChild<QRadioButton*> ( "extractAll" );
        auto* tree        = dialog.findChild<QTreeView*> ( "extractTree" );
        auto* destination = dialog.findChild<QComboBox*> ( "extractPath" );
        auto* after       = dialog.findChild<QComboBox*> ( "extractAfter" );
        auto* enable      = dialog.findChild<QCheckBox*> ( "extractAfterEnabled" );
        auto* go          = dialog.findChild<QPushButton*> ( "extractStart" );
        QVERIFY ( all && tree && destination && after && enable && go );
        QVERIFY ( !all->isChecked () );
        QCOMPARE ( after->currentIndex (), 1 );
        QVERIFY ( !( after->model ()->index ( 0, 0 ).flags () & Qt::ItemIsEnabled ) );
        QVERIFY ( !( after->model ()->index ( 2, 0 ).flags () & Qt::ItemIsEnabled ) );
        all->setChecked ( true );
        QVERIFY ( after->model ()->index ( 0, 0 ).flags () & Qt::ItemIsEnabled );
        tree->setFocus ();
        QTRY_VERIFY ( tree->hasFocus () && tree->currentIndex ().isValid () );
        const auto initial = tree->currentIndex ();
        QTest::keyClick ( tree, Qt::Key_Up );
        QTRY_VERIFY ( tree->currentIndex () != initial );
        const auto expected = tree->currentIndex ().data ( QFileSystemModel::FilePathRole ).toString ();
        QCOMPARE ( QDir::fromNativeSeparators ( destination->currentText () ), expected );
        destination->setEditText ( temp.filePath ( "仅选择目标" ) );
        enable->setChecked ( true );
        after->setCurrentIndex ( 2 );
        bool declined = false;
        auto confirm  = onModal (
            [ & ]
            {
                auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                QVERIFY ( box );
                declined = true;
                box->reject ();
            }
        );
        QTest::mouseClick ( go, Qt::LeftButton );
        QVERIFY ( declined && dialog.isVisible () );
        enable->setChecked ( false );
        QTest::mouseClick ( go, Qt::LeftButton );
        QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
        QVERIFY ( !dialog.recycle && !dialog.quit );
        QVERIFY ( dialog.request.selection.isEmpty () );
        QVERIFY ( QFileInfo::exists ( sample ) );
    }
    void zipxTreeActions ()
    {
        Engine     engine;
        const auto path = temp.filePath ( "课程资料.zipx" );
        try
        {
            engine.create ( { path, { fixture }, "zipx" } );
            window->launch ( { "--browse", path } );
            auto* nav = window->findChild<Navigator*> ();
            auto  act = [ & ] ( const QString& key )
            {
                return window->findChild<QAction*> ( "act-" + key );
            };
            QVERIFY ( nav && act ( "folder" )->isEnabled () );
            auto nameAction = [ & ] ( const QString& key, const QString& name )
            {
                auto prompt = onModal (
                    [ & ]
                    {
                        auto* d = qobject_cast<QInputDialog*> ( QApplication::activeModalWidget () );
                        QVERIFY ( d );
                        QCOMPARE ( d->okButtonText (), key == "folder" ? QString ( "新建" ) : QString ( "重命名" ) );
                        QCOMPARE ( d->cancelButtonText (), QString ( "取消" ) );
                        auto* input = d->findChild<QLineEdit*> ();
                        QVERIFY ( input && input->isVisible () && input->width () >= 336 );
                        auto* actions = d->findChild<QDialogButtonBox*> ();
                        QVERIFY ( actions );
                        auto* primary = actions->button ( QDialogButtonBox::Ok );
                        auto* cancel  = actions->button ( QDialogButtonBox::Cancel );
                        QVERIFY ( primary && cancel && primary->isDefault () );
                        QVERIFY ( primary->height () >= 32 && primary->size () == cancel->size () );
                        for ( auto* b : { primary, cancel } )
                        {
                            const auto pixels = b->icon ().pixmap ( b->iconSize () ).toImage ();
                            const auto color  = b->palette ().buttonText ().color ();
                            int        marks  = 0;
                            for ( int y = 0; y < pixels.height (); ++y )
                                for ( int x = 0; x < pixels.width (); ++x )
                                {
                                    auto p = pixels.pixelColor ( x, y );
                                    if ( p.alpha () < 192 )
                                        continue;
                                    ++marks;
                                    QVERIFY ( qAbs ( p.red () - color.red () ) < 4 );
                                    QVERIFY ( qAbs ( p.green () - color.green () ) < 4 );
                                    QVERIFY ( qAbs ( p.blue () - color.blue () ) < 4 );
                                }
                            QVERIFY ( marks >= 6 );
                        }
                        shot ( d, "name-" + key );
                        d->setTextValue ( name );
                        QTest::keyClick ( d, Qt::Key_Return );
                    }
                );
                act ( key )->trigger ();
                QCOMPARE ( nav->selection (), QStringList{ name } );
                QVERIFY ( window->current ().entry ( name ).folder );
            };
            nameAction ( "folder", "入库" );
            nameAction ( "rename", "待整理" );
            QVERIFY ( !window->current ().index.contains ( "入库" ) );
            shot ( window.get (), "zipx-folder" );
            auto remove = [ & ] ( QMessageBox::ButtonRole role )
            {
                bool asked  = false;
                auto prompt = onModal (
                    [ & ]
                    {
                        auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                        QVERIFY ( box && box->windowTitle () == "删除文件" );
                        for ( auto* b : box->buttons () )
                            if ( box->buttonRole ( b ) == role )
                            {
                                asked = true;
                                b->click ();
                                return;
                            }
                    }
                );
                act ( "remove" )->trigger ();
                QVERIFY ( asked );
            };
            remove ( QMessageBox::RejectRole );
            QVERIFY ( engine.open ( path ).index.contains ( "待整理" ) );
            remove ( QMessageBox::AcceptRole );
            const auto saved = engine.open ( path );
            QVERIFY ( !saved.index.contains ( "待整理" ) );
            QVERIFY ( saved.index.contains ( "项目/资料/示例.txt" ) );
            act ( "close" )->trigger ();
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxPreviewEdit_data ()
    {
        QTest::addColumn<QString> ( "cipher" );
        QTest::newRow ( "plain" ) << QString ();
        QTest::newRow ( "aes" ) << QString ( "AES-256" );
        QTest::newRow ( "legacy" ) << QString ( "ZipCrypto" );
    }
    void zipxPreviewEdit ()
    {
        QFETCH ( QString, cipher );
        const QString member = "项目/资料/示例.txt";
        const auto    path   = temp.filePath ( "中文 归档" + cipher + ".ZiPx" );
        Engine        engine;
        try
        {
            Pack source{ path, { fixture }, "zipx" };
            if ( !cipher.isEmpty () )
                source.password = "temporary-ui-test";
            zipx_fixture::create ( source, cipher == "ZipCrypto" );
            window->launch ( { "--browse", path } );
            auto* nav = window->findChild<Navigator*> ();
            nav->selectPath ( member );
            for ( auto key : { "add", "rename", "remove", "folder", "paste", "commentEdit" } )
                QVERIFY ( window->findChild<QAction*> ( "act-" + QString ( key ) )->isEnabled () );
            const QString           content = QString ( "更新文档内容。" ).repeated ( 2000 );
            bool                    edited  = false;
            int                     prompts = 0;
            std::unique_ptr<QTimer> prompt;
            prompt = onModal (
                [ & ]
                {
                    auto* w = QApplication::activeModalWidget ();
                    if ( w && w->objectName () == "passwordDialog" )
                    {
                        QVERIFY ( !source.password.isEmpty () && prompts == 0 );
                        ++prompts;
                        auto* field = w->findChild<QLineEdit*> ( "password" );
                        QVERIFY ( field && field->text ().isEmpty () );
                        QTest::keyClicks ( field, source.password );
                        QTest::keyClick ( field, Qt::Key_Return );
                        prompt->start ();
                        return;
                    }
                    auto* dialog = modal ( "previewDialog" );
                    if ( !dialog )
                        return;
                    auto* text = dialog->findChild<QPlainTextEdit*> ( "previewText" );
                    QVERIFY ( text && !text->isReadOnly () );
                    text->selectAll ();
                    text->insertPlainText ( content );
                    edited = true;
                    QTest::keyClick ( text, Qt::Key_S, Qt::ControlModifier );
                }
            );
            window->activateWindow ();
            QTRY_VERIFY ( window->isActiveWindow () );
            QTest::keyClick ( window.get (), Qt::Key_F3 );
            QVERIFY ( edited );
            const auto saved = engine.open ( path );
            QCOMPARE ( saved.format, QString ( "zip" ) );
            QCOMPARE ( prompts, source.password.isEmpty () ? 0 : 1 );
            QCOMPARE ( saved.entry ( member ).encrypted, !cipher.isEmpty () );
            if ( !cipher.isEmpty () )
                QVERIFY ( saved.entry ( member ).method.contains ( cipher ) );
            QCOMPARE ( engine.preview ( saved, member, source.password ), content.toUtf8 () );
            QCOMPARE ( nav->selection (), QStringList{ member } );
            window->findChild<QAction*> ( "act-close" )->trigger ();
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void externalEdit_data ()
    {
        QTest::addColumn<QString> ( "action" );
        for (
            auto mode :
            { "decline",
                "unchanged",
                "update",
                "root-docx",
                "zipx-docx",
                "update-zipx",
                "zipx-conflict",
                "repeat-7z",
                "update-tar",
                "save-as",
                "zipx-split",
                "zipx-codepage",
                "zipx-split-update",
                "zipx-codepage-update",
                "zipx-aes-split-codepage-update",
                "zipx-nested",
                "zipx-traditional",
                "zipx-aes",
                "zipx-traditional-update",
                "zipx-aes-update",
                "zipx-traditional-retry",
                "zipx-aes-retry",
                "zipx-traditional-f3-reopen",
                "zipx-aes-f3-reopen",
                "zipx-traditional-direct-cancel",
                "zipx-aes-direct-cancel",
                "zipx-traditional-direct-wrong-cancel",
                "zipx-aes-direct-wrong-cancel",
                "zipx-traditional-direct-retry",
                "zipx-aes-direct-retry",
                "zipx-traditional-direct-reopen",
                "zipx-aes-direct-reopen",
                "zipx-traditional-cross-f3",
                "zipx-aes-cross-f3",
                "zipx-traditional-cross-external",
                "zipx-aes-cross-external",
                "zipx-traditional-session",
                "zipx-aes-session",
                "zipx-traditional-layers",
                "zipx-aes-layers",
                "keep",
                "close-at-save",
                "sibling",
                "conflict",
                "read-only",
                "existing" }
        )
            QTest::newRow ( mode ) << QString::fromLatin1 ( mode );
    }
    void externalEdit ()
    {
        QFETCH ( QString, action );
        QTemporaryDir folder ( temp.filePath ( "外部编辑-XXXXXX" ) );
        QVERIFY ( folder.isValid () );
        const bool office = action == "root-docx" || action == "zipx-docx";
        const bool split = action.contains ( "-split" ), coded = action.contains ( "-codepage" ),
                   nested        = action == "zipx-nested";
        const bool retry         = action == "zipx-traditional-retry" || action == "zipx-aes-retry";
        const bool legacy        = action.startsWith ( "zipx-traditional" );
        const bool encrypted     = legacy || action.startsWith ( "zipx-aes" );
        const bool previewReopen = encrypted && action.endsWith ( "-f3-reopen" );
        const bool direct        = encrypted && action.contains ( "-direct-" );
        const bool reopen        = direct && action.endsWith ( "-reopen" );
        const bool crossPreview  = encrypted && action.endsWith ( "-cross-f3" );
        const bool crossExternal = encrypted && action.endsWith ( "-cross-external" );
        const bool isolation     = encrypted && action.endsWith ( "-session" );
        const bool layers        = encrypted && action.endsWith ( "-layers" );
        const bool restricted    = split || coded || nested || encrypted;
        const bool zipx = restricted || action == "zipx-docx" || action == "update-zipx" || action == "zipx-conflict";
        const bool conflict = action == "conflict" || action == "zipx-conflict";
        const bool replace  = action == "update" || action == "update-zipx" || ( zipx && action.endsWith ( "-update" ) )
                           || office || action == "repeat-7z" || action == "update-tar";
        QString    dir = folder.filePath ( "资料" ), member = office ? "编辑草稿.docx" : "资料/编辑草稿.txt";
        auto       target       = folder.filePath ( "导出副本.txt" );
        QByteArray originalText = "AstraZip fixture v1\n", updatedText = "AstraZip fixture v2\n";
        auto       write = [] ( QString path, QByteArray bytes )
        {
            QFile f ( path );
            return f.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) && f.write ( bytes ) == bytes.size ();
        };
        auto read = [] ( QString path )
        {
            QFile f ( path );
            return f.open ( QIODevice::ReadOnly ) ? f.readAll () : QByteArray{};
        };
        QVERIFY ( QDir ().mkpath ( dir ) );
        if ( office )
        {
            // Create two tiny OOXML documents to exercise a ZIP inside a ZIP.
            auto document = [ & ] ( QString version )
            {
                const auto root = folder.filePath ( "office" + version );
                if ( !QDir ().mkpath ( root + "/_rels" ) || !QDir ().mkpath ( root + "/word" )
                     || !write (
                         root + "/[Content_Types].xml",
                         "<Types xmlns='http://schemas.openxmlformats.org/package/2006/content-types'>"
                         "<Default Extension='rels'"
                         " ContentType='application/vnd.openxmlformats-package.relationships+xml'/>"
                         "<Override PartName='/word/document.xml' "
                         "ContentType='application/"
                         "vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml'/></Types>"
                     )
                     || !write (
                         root + "/_rels/.rels",
                         "<Relationships xmlns='http://schemas.openxmlformats.org/package/2006/relationships'>"
                         "<Relationship Id='rId1'"
                         " Type='http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument' "
                         "Target='word/document.xml'/></Relationships>"
                     )
                     || !write (
                         root + "/word/document.xml",
                         "<w:document "
                         "xmlns:w='http://schemas.openxmlformats.org/wordprocessingml/2006/"
                         "main'><w:body><w:p><w:r><w:t>"
                             + version.toUtf8 () + "</w:t></w:r></w:p></w:body></w:document>"
                     ) )
                    return QByteArray{};
                Pack plan{ root + ".docx", { root } };
                plan.skipRoot = true;
                return read ( Engine ().create ( plan ) );
            };
            try
            {
                originalText = document ( "初稿" );
                updatedText  = document ( "定稿" );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
            QVERIFY ( !originalText.isEmpty () && !updatedText.isEmpty () && originalText != updatedText );
        }
        QVERIFY ( write ( folder.filePath ( member ), originalText ) );
        QVERIFY ( write ( dir + "/other.txt", "intact" ) );
        if ( action == "existing" )
            QVERIFY ( write ( target, "existing" ) );
        const QString type = zipx ? "zipx" : action == "repeat-7z" ? "7z" : action == "update-tar" ? "tar" : "zip";
        Pack          pack{ folder.filePath ( "原件." + type ), { dir }, type };
        if ( office )
            pack.inputs << folder.filePath ( member );
        if ( split )
        {
            const auto filler = folder.filePath ( "padding.bin" );
            QVERIFY ( write ( filler, QByteArray ( 1200000, 'x' ) ) );
            pack.inputs << filler;
            pack.level     = 0;
            pack.volumeMiB = 1;
        }
        if ( encrypted )
            pack.password = "fixture-test";
        else if ( !split && ( type == "zip" || zipx ) )
            pack.comment = "source note";
        Pack       inner;
        QByteArray innerBytes;
        QString    path;
        try
        {
            if ( layers )
            {
                inner          = pack;
                inner.path     = folder.filePath ( "内层.zipx" );
                inner.password = "inner-fixture";
                QVERIFY ( inner.password != pack.password );
                QCOMPARE ( zipx_fixture::create ( inner, !legacy ), inner.path );
                innerBytes = read ( inner.path );
                QVERIFY ( !innerBytes.isEmpty () );
                QVERIFY ( QFile::copy ( inner.path, dir + "/内层.zipx" ) );
            }
            path = zipx_fixture::create ( pack, legacy );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        if ( action == "read-only" )
        {
            const auto alias = folder.filePath ( "只读.cbz" );
            QVERIFY ( QFile::rename ( path, alias ) );
            path = alias;
        }
        auto       expected = read ( path );
        const auto second   = split ? read ( pack.path + ".002" ) : QByteArray{};
        if ( split )
            QVERIFY ( !second.isEmpty () );
        QString    outer;
        QByteArray originalOuter;
        if ( nested )
        {
            outer = folder.filePath ( "外层.zip" );
            try
            {
                Engine ().create ( { outer, { path }, "zip" } );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
            originalOuter = read ( outer );
            window->launch ( { "--browse", outer } );
            auto* table = window->findChild<QTableView*> ( "fileTable" );
            QCOMPARE ( table->model ()->rowCount (), 1 );
            const auto pos = table->visualRect ( table->model ()->index ( 0, 0 ) ).center ();
            QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
            QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
            QVERIFY ( window->windowTitle ().contains ( "外层.zip" ) );
            QCOMPARE ( window->current ().name (), QFileInfo ( path ).fileName () );
            // The actual inner member is materialized separately from the input.
            QVERIFY ( window->current ().path != path );
            QCOMPARE ( read ( window->current ().path ), expected );
        }
        else
            window->launch ( { "--browse", path } );
        if ( coded )
        {
            auto* button = window->findChild<QAbstractButton*> ( "tool-代码页" );
            QVERIFY ( button && button->isEnabled () );
            button->click ();
            auto* menu = qobject_cast<QMenu*> ( QApplication::activePopupWidget () );
            QVERIFY ( menu );
            const int idx = codePages ().indexOf ( 936 );
            QVERIFY ( idx >= 0 && idx < menu->actions ().size () );
            auto* gbk = menu->actions ().at ( idx );
            menu->hide ();
            gbk->trigger ();
            QCOMPARE ( window->current ().codepage, 936 );
        }
        auto* nav = window->findChild<Navigator*> ();
        nav->selectPath ( member );
        if ( restricted )
        {
            const auto& a = window->current ();
            QCOMPARE ( a.format, QString ( "zip" ) );
            if ( split )
                QCOMPARE ( a.volumes, 2 );
            if ( encrypted )
            {
                const auto& item = a.entry ( member );
                QVERIFY ( a.encrypted && item.encrypted );
                QVERIFY2 ( item.method.contains ( legacy ? "ZipCrypto" : "AES-256" ), qPrintable ( item.method ) );
            }
            // With nesting the only reason for read-only is the window's stack.
            QVERIFY ( a.canUpdateDocument ( a.entry ( member ) ) );
        }
        auto readOnly = [ & ]
        {
            return nested || ( layers && pack.path == inner.path );
        };
        // One reply per expected prompt. An empty string means Escape, while
        // an empty list means the operation must not ask for a password.
        const QStringList wrongCancel{ "wrong-fixture", QString () };
        auto              answerPassword = [ & ] ( QWidget* dialog, QStringList& answers, bool& expectError )
        {
            QVERIFY ( dialog && !answers.isEmpty () );
            auto* field = dialog->findChild<QLineEdit*> ( "password" );
            QVERIFY ( field && field->text ().isEmpty () );
            const auto  message = expectError ? "密码错误" : "请输入压缩包密码";
            QStringList labels;
            for ( auto* label : dialog->findChildren<QLabel*> () )
                labels << label->text ();
            const auto description = labels.join ( ' ' );
            QVERIFY2 ( description.contains ( message ), qPrintable ( description ) );
            QCOMPARE ( read ( path ), expected );
            const auto& a = window->current ();
            QVERIFY ( a.canUpdateDocument ( a.entry ( member ) ) );
            const auto answer = answers.takeFirst ();
            expectError       = !answer.isEmpty () && answer != pack.password;
            if ( answer.isEmpty () )
            {
                QTest::keyClick ( field, Qt::Key_Escape );
            }
            else
            {
                QTest::keyClicks ( field, answer );
                QTest::keyClick ( field, Qt::Key_Return );
            }
            QVERIFY ( !dialog->isVisible () );
        };
        auto requestPreview = [ & ] ( QStringList answers )
        {
            const auto&             a         = window->current ();
            const bool              cancelled = !answers.isEmpty () && answers.last ().isEmpty ();
            bool                    seen = false, expectError = false;
            std::unique_ptr<QTimer> preview;
            preview = onModal (
                [ & ]
                {
                    if ( !answers.isEmpty () )
                    {
                        answerPassword ( modal ( "passwordDialog" ), answers, expectError );
                        preview->start ();
                        return;
                    }
                    auto* d = modal ( "previewDialog" );
                    if ( !d )
                        return;
                    auto* text = d->findChild<QPlainTextEdit*> ( "previewText" );
                    QVERIFY ( text );
                    QCOMPARE ( text->isReadOnly (), readOnly () );
                    QCOMPARE ( text->toPlainText ().toUtf8 (), originalText );
                    QCOMPARE ( d->findChild<QPushButton*> ( "previewCommit" ) != nullptr, !readOnly () );
                    if ( readOnly () )
                    {
                        QTest::keyClick ( text, Qt::Key_S, Qt::ControlModifier );
                        QVERIFY ( d->isVisible () );
                    }
                    seen = true;
                }
            );
            window->activateWindow ();
            QTRY_VERIFY ( window->isActiveWindow () );
            QTest::keyClick ( window.get (), Qt::Key_F3 );
            preview->stop ();
            QVERIFY ( answers.isEmpty () && !expectError );
            QCOMPARE ( seen, !cancelled );
            if ( previewReopen || crossPreview || crossExternal || isolation || layers )
            {
                QCOMPARE ( a.path, path );
                QCOMPARE ( nav->selection (), QStringList{ member } );
            }
            QCOMPARE ( read ( path ), expected );
            QVERIFY ( a.canUpdateDocument ( a.entry ( member ) ) );
        };
        if ( restricted && !direct && !crossPreview && !crossExternal && !isolation && !layers )
        {
            if ( retry || previewReopen )
            {
                requestPreview ( { QString () } );
                requestPreview ( wrongCancel );
                QVERIFY ( !QFileInfo::exists ( target ) );
                if ( previewReopen )
                {
                    requestPreview ( { pack.password } );
                    requestPreview ( {} );
                }
                else
                    requestPreview ( { "wrong-fixture", pack.password } );
            }
            else
                requestPreview ( encrypted ? QStringList{ pack.password } : QStringList{} );
        }
        auto* open = window->findChild<QAction*> ( "act-external" );
        QVERIFY ( open && open->isEnabled () );

        // Route file: URLs to this test only. Never invoke the desktop association.
        externalFile.clear ();
        QDesktopServices::setUrlHandler ( "file", this, "openFixture" );
        const bool nativeDisabled = QCoreApplication::testAttribute ( Qt::AA_DontUseNativeDialogs );
        QCoreApplication::setAttribute ( Qt::AA_DontUseNativeDialogs );
        const auto cleanup = qScopeGuard (
            [ & ]
            {
                QDesktopServices::unsetUrlHandler ( "file" );
                QCoreApplication::setAttribute ( Qt::AA_DontUseNativeDialogs, nativeDisabled );
                window->findChild<QAction*> ( "act-close" )->trigger ();
                QDir dir  = QFileInfo ( externalFile ).dir ();
                QDir root = dir;
                if ( externalFile.endsWith ( "/" + QFileInfo ( member ).fileName () )
                     && dir.dirName ().startsWith ( "AstraZip-edit-" ) && root.cdUp ()
                     && root.canonicalPath () == QDir ( QDir::tempPath () ).canonicalPath ()
                     && !QFileInfo ( dir.absolutePath () ).isSymLink ()
                     && ( read ( externalFile ) == updatedText
                          || ( action == "sibling" && read ( externalFile ) == originalText
                               && read ( dir.filePath ( "副稿.txt" ) ) == "second copy" ) ) )
                    dir.removeRecursively ();
            }
        );
        bool        prompt = false, session = false, kept = false, picked = false;
        bool        cancelPassword = false, editError = false;
        QStringList editAnswers;
        QString     warning;
        QTimer      messages;
        connect (
            &messages,
            &QTimer::timeout,
            this,
            [ & ]
            {
                auto* w = QApplication::activeModalWidget ();
                if ( !w || !w->isVisible () )
                    return;
                if ( w->objectName () == "passwordDialog" )
                {
                    const auto dismiss = qScopeGuard (
                        [ & ]
                        {
                            if ( w->isVisible () )
                                w->close ();
                        }
                    );
                    QVERIFY ( prompt && !session && externalFile.isEmpty () );
                    answerPassword ( w, editAnswers, editError );
                    return;
                }
                if ( auto* box = qobject_cast<QMessageBox*> ( w ) )
                {
                    if ( box->windowTitle () == "打开外部文档" )
                    {
                        prompt = true;
                        if ( encrypted )
                            QCOMPARE ( box->text ().contains ( "只读" ), readOnly () );
                        QVERIFY ( externalFile.isEmpty () );
                        if ( action == "decline" )
                        {
                            box->reject ();
                            return;
                        }
                        for ( auto* b : box->buttons () )
                            if ( box->buttonRole ( b ) == QMessageBox::AcceptRole )
                            {
                                b->click ();
                                return;
                            }
                    }
                    warning = box->text ();
                    box->reject ();
                }
                else if ( auto* picker = qobject_cast<QFileDialog*> ( w ) )
                {
                    picker->selectFile ( target );
                    picked = true;
                    static_cast<QDialog*> ( picker )->accept ();
                }
                else if ( w->windowTitle () == "已保留文档副本" )
                {
                    const auto expectedPath =
                        action == "sibling" ? QFileInfo ( externalFile ).absolutePath () : externalFile;
                    kept = w->findChild<QLabel*> ()->text ().contains ( QDir::toNativeSeparators ( expectedPath ) );
                    w->close ();
                }
            }
        );
        QTimer interact;
        connect (
            &interact,
            &QTimer::timeout,
            this,
            [ & ]
            {
                auto* d = QApplication::activeModalWidget ();
                if ( !d || d->objectName () != "externalEdit" || !d->isVisible () )
                    return;
                interact.stop ();
                const auto close = qScopeGuard (
                    [ & ]
                    {
                        if ( d->isVisible () )
                            d->close ();
                    }
                );
                session = true;
                QVERIFY ( !cancelPassword && editAnswers.isEmpty () && !editError );
                QTRY_VERIFY_WITH_TIMEOUT ( !externalFile.isEmpty (), 2000 );
                QVERIFY ( prompt );
                QCOMPARE ( read ( externalFile ), originalText );
                auto* save   = d->findChild<QPushButton*> ( "editSaveAs" );
                auto* update = d->findChild<QPushButton*> ( "editUpdate" );
                auto* cancel = d->findChild<QPushButton*> ( "editCancel" );
                auto* status = d->findChild<QLabel*> ( "editStatus" );
                QTRY_VERIFY_WITH_TIMEOUT ( save->isEnabled (), 3000 );
                QVERIFY ( !update->isEnabled () );
                if ( action == "unchanged" )
                {
                    cancel->click ();
                    return;
                }
                if ( action == "sibling" )
                {
                    QVERIFY ( write ( QFileInfo ( externalFile ).dir ().filePath ( "副稿.txt" ), "second copy" ) );
                    cancel->click ();
                    return;
                }

                QProcess editor;
                auto     env = QProcessEnvironment::systemEnvironment ();
                env.insert ( "ASTRAZIP_FIXTURE_PATH", externalFile );
                if ( office )
                {
                    env.insert ( "ASTRAZIP_OLD_DOCX", QString::fromLatin1 ( originalText.toBase64 () ) );
                    env.insert ( "ASTRAZIP_NEW_DOCX", QString::fromLatin1 ( updatedText.toBase64 () ) );
                }
                editor.setProcessEnvironment ( env );
                auto program = QCoreApplication::applicationDirPath () + "/zip_test_editor";
#ifdef Q_OS_WIN
                program += ".exe";
#endif
                const auto oldTime = QFileInfo ( externalFile ).lastModified ();
                editor.start ( program );
                QVERIFY ( editor.waitForFinished ( 5000 ) );
                QCOMPARE ( editor.exitCode (), 0 );
                QCOMPARE ( read ( externalFile ), updatedText );
                QCOMPARE ( QFileInfo ( externalFile ).lastModified (), oldTime );
                if ( action == "close-at-save" )
                {
                    cancel->click ();
                    return;
                }
                QTRY_VERIFY_WITH_TIMEOUT ( status->text ().contains ( "已修改" ), 5000 );
                if ( action == "repeat-7z" )
                {
                    QFile restore ( externalFile );
                    QVERIFY ( restore.open ( QIODevice::WriteOnly ) );
                    QCOMPARE ( restore.write ( originalText ), originalText.size () );
                    restore.close ();
                    QTRY_VERIFY_WITH_TIMEOUT ( status->text ().contains ( "等待" ), 5000 );
                    QVERIFY ( !update->isEnabled () );
                    editor.start ( program );
                    QVERIFY ( editor.waitForFinished ( 5000 ) );
                    QCOMPARE ( editor.exitCode (), 0 );
                    QTRY_VERIFY_WITH_TIMEOUT ( status->text ().contains ( "已修改" ), 5000 );
                }
                QCOMPARE ( update->isEnabled (), !readOnly () && action != "read-only" );
                if ( readOnly () )
                    QVERIFY ( status->text ().contains ( "只读" ) );
                QCOMPARE ( read ( path ), expected );
                if ( action == "keep" )
                {
                    cancel->click ();
                    return;
                }
                if ( conflict )
                {
                    // Another writer changed the archive, restoring its size and mtime.
                    const auto mtime = QFileInfo ( path ).lastModified ();
                    QVERIFY ( expected.endsWith ( "source note" ) );
                    expected.replace ( "source note", "changed tag" );
                    QFile changed ( path );
                    QVERIFY ( changed.open ( QIODevice::ReadWrite ) );
                    QCOMPARE ( changed.write ( expected ), expected.size () );
                    QVERIFY ( changed.flush () );
                    QVERIFY ( changed.setFileTime ( mtime, QFileDevice::FileModificationTime ) );
                    changed.close ();
                    QCOMPARE ( QFileInfo ( path ).lastModified (), mtime );
                    update->click ();
                    QVERIFY2 ( warning.contains ( "已被其他程序修改" ), qPrintable ( warning ) );
                    QTRY_VERIFY_WITH_TIMEOUT ( save->isEnabled (), 3000 );
                    QVERIFY ( !update->isEnabled () );
                    shot ( d, "external-conflict" );
                }
                if ( replace )
                {
                    if ( action == "update" || office )
                        shot ( d, office ? "external-docx" : "external-edit" );
                    update->click ();
                    QVERIFY2 ( warning.isEmpty (), qPrintable ( warning ) );
                }
                else
                {
                    save->click ();
                    QVERIFY ( picked );
                    if ( action == "existing" )
                    {
                        QVERIFY2 ( warning.contains ( "尚不存在" ), qPrintable ( warning ) );
                        cancel->click ();
                    }
                    else
                        QVERIFY2 ( warning.isEmpty () || conflict, qPrintable ( warning ) );
                }
            }
        );
        auto requestEdit = [ & ] ( QStringList answers )
        {
            if ( reopen || crossPreview || crossExternal || isolation || layers )
            {
                QCOMPARE ( window->current ().path, path );
                QCOMPARE ( nav->selection (), QStringList{ member } );
                QVERIFY ( open->isEnabled () );
            }
            prompt         = false;
            editAnswers    = std::move ( answers );
            cancelPassword = !editAnswers.isEmpty () && editAnswers.last ().isEmpty ();
            // Only observe external dialogs during this action, never during F3.
            messages.start ( 10 );
            interact.start ( 25 );
            open->trigger ();
            interact.stop ();
            messages.stop ();
            QVERIFY ( prompt && editAnswers.isEmpty () && !editError );
            if ( !encrypted )
                return;
            const auto& a = window->current ();
            QVERIFY ( a.canUpdateDocument ( a.entry ( member ) ) );
            if ( !replace )
                QCOMPARE ( read ( path ), expected );
            if ( !cancelPassword )
                return;
            QVERIFY ( !session && !picked && !kept && externalFile.isEmpty () );
            QVERIFY2 ( warning.isEmpty (), qPrintable ( warning ) );
            QVERIFY ( !QFileInfo::exists ( target ) );
        };
        int  copyNumber = 0;
        auto beginEdit  = [ & ]
        {
            // Only reset the test editor's state. Never clear the application's password.
            externalFile.clear ();
            session = picked = kept = false;
            target                  = folder.filePath ( QString ( "另存副本-%1.txt" ).arg ( ++copyNumber ) );
            QVERIFY ( !QFileInfo::exists ( target ) );
        };
        auto checkDocument = [ & ] ( bool externalFirst, QStringList answers )
        {
            if ( QTest::currentTestFailed () )
                return;
            beginEdit ();
            if ( externalFirst )
            {
                requestEdit ( answers );
                if ( QTest::currentTestFailed () )
                    return;
                requestPreview ( {} );
            }
            else
            {
                requestPreview ( answers );
                if ( QTest::currentTestFailed () )
                    return;
                requestEdit ( {} );
            }
            QVERIFY ( session && picked && !kept && warning.isEmpty () );
            QVERIFY ( !externalFile.isEmpty () && !QFileInfo::exists ( externalFile ) );
            QCOMPARE ( read ( target ), updatedText );
        };
        if ( layers )
        {
            const auto  parent      = pack;
            const auto  parentBytes = expected;
            const auto  embedded    = QString ( "资料/内层.zipx" );
            const auto& archive     = window->current ();
            QVERIFY ( archive.entry ( embedded ).encrypted );
            auto* table        = window->findChild<QTableView*> ( "fileTable" );
            auto* closeArchive = window->findChild<QAction*> ( "act-close" );
            QVERIFY ( table && closeArchive );

            auto enter = [ & ] ( QStringList answers )
            {
                if ( QTest::currentTestFailed () )
                    return;
                QCOMPARE ( archive.path, parent.path );
                nav->selectPath ( embedded );
                QCOMPARE ( nav->selection (), QStringList{ embedded } );
                const auto              pos         = table->visualRect ( table->currentIndex () ).center ();
                const bool              cancel      = !answers.isEmpty () && answers.last ().isEmpty ();
                bool                    expectError = false;
                std::unique_ptr<QTimer> observer;
                observer = onModal (
                    [ & ]
                    {
                        answerPassword ( modal ( "passwordDialog" ), answers, expectError );
                        observer->start ();
                    }
                );
                QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                observer->stop ();
                QVERIFY ( answers.isEmpty () && !expectError );
                QCOMPARE ( read ( parent.path ), parentBytes );
                if ( cancel )
                {
                    QCOMPARE ( archive.path, parent.path );
                }
                else
                {
                    QCOMPARE ( archive.name (), QFileInfo ( inner.path ).fileName () );
                    QVERIFY ( archive.path != inner.path );
                    QCOMPARE ( read ( archive.path ), innerBytes );
                    pack             = inner;
                    path             = archive.path;
                    expected         = innerBytes;
                    const auto& item = archive.entry ( member );
                    QVERIFY ( archive.encrypted && item.encrypted && archive.canUpdateDocument ( item ) );
                    QVERIFY2 ( item.method.contains ( legacy ? "AES-256" : "ZipCrypto" ), qPrintable ( item.method ) );
                }
                nav->selectPath ( member );
            };
            auto leave = [ & ]
            {
                if ( QTest::currentTestFailed () )
                    return;
                QCOMPARE ( read ( archive.path ), innerBytes );
                QVERIFY ( closeArchive->isEnabled () );
                closeArchive->trigger ();
                QCOMPARE ( archive.path, parent.path );
                QCOMPARE ( nav->selection (), QStringList{ embedded } );
                QCOMPARE ( read ( parent.path ), parentBytes );
                pack     = parent;
                path     = parent.path;
                expected = parentBytes;
                nav->selectPath ( member );
            };

            auto rejectOuterPassword = [ & ] ( bool externalFirst )
            {
                if ( QTest::currentTestFailed () )
                    return;
                const QStringList rejectParent{ parent.password, QString () };
                if ( externalFirst )
                {
                    beginEdit ();
                    requestEdit ( rejectParent );
                }
                else
                    requestPreview ( rejectParent );
            };

            // Mirror the F3 / external order for the two encryption layouts.
            const bool editorFirst = legacy;
            // The enclosing archive must reject the child's password.
            enter ( { inner.password, QString () } );
            checkDocument ( editorFirst, { parent.password } );

            // Leave immediately after the child rejects the parent's password.
            enter ( {} );
            rejectOuterPassword ( editorFirst );
            leave ();
            checkDocument ( !editorFirst, {} );

            // Cancel via the other action, then unlock the child and return.
            enter ( {} );
            rejectOuterPassword ( !editorFirst );
            checkDocument ( editorFirst, { inner.password } );
            leave ();
            checkDocument ( editorFirst, {} );

            // A new visit to the same child must require its password again.
            enter ( {} );
            checkDocument ( !editorFirst, { inner.password } );
            leave ();
            checkDocument ( !editorFirst, {} );
            if ( QTest::currentTestFailed () )
                return;

            // This time the first double-click supplies the valid parent password.
            closeArchive->trigger ();
            QVERIFY ( archive.path.isEmpty () );
            window->launch ( { "--browse", parent.path } );
            enter ( { parent.password } );
            leave ();
            checkDocument ( editorFirst, {} );
            if ( QTest::currentTestFailed () )
                return;
            QCOMPARE ( read ( inner.path ), innerBytes );
        }
        else if ( isolation )
        {
            // Same archive basename and member path; different containers and passwords.
            const auto first      = pack;
            const auto firstBytes = expected;
            auto       other      = first;
            QVERIFY ( QDir ().mkpath ( folder.filePath ( "另一目录" ) ) );
            other.path     = folder.filePath ( "另一目录/" + QFileInfo ( first.path ).fileName () );
            other.password = "second-fixture";
            QVERIFY ( other.password != first.password );
            try
            {
                QCOMPARE ( zipx_fixture::create ( other, !legacy ), other.path );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
            const auto otherBytes = read ( other.path );
            QVERIFY ( !otherBytes.isEmpty () && otherBytes != firstBytes );

            // Check the on-disk pair independently of the window's session.
            try
            {
                Engine engine;
                for ( const auto& plan : { first, other } )
                {
                    const auto  a     = engine.open ( plan.path );
                    const auto& wrong = plan.path == first.path ? other.password : first.password;
                    try
                    {
                        engine.preview ( a, member, wrong );
                        QFAIL ( "Archive accepted the other fixture's password" );
                    }
                    catch ( const Error& e )
                    {
                        QCOMPARE ( e.type, Error::Password );
                    }
                    engine.test ( a, plan.password );
                }
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }

            auto* closeArchive = window->findChild<QAction*> ( "act-close" );
            QVERIFY ( closeArchive );
            enum class Transition
            {
                Initial,
                CloseAndReopen,
                Switch
            };
            enum class Unlock
            {
                Preview,
                External
            };
            struct Visit
            {
                Transition transition;
                Unlock     unlock;
            };
            const Visit visits[]{
                { Transition::Initial, Unlock::Preview },
                { Transition::CloseAndReopen, Unlock::External },
                { Transition::Switch, Unlock::Preview },
                { Transition::Switch, Unlock::External },
                { Transition::CloseAndReopen, Unlock::Preview }
            };
            for ( const auto [ transition, unlock ] : visits )
            {
                if ( transition == Transition::CloseAndReopen )
                {
                    QVERIFY ( closeArchive->isEnabled () );
                    closeArchive->trigger ();
                    QVERIFY ( window->current ().path.isEmpty () );
                }
                else if ( transition == Transition::Switch )
                {
                    QCOMPARE ( window->current ().path, path );
                    pack     = path == first.path ? other : first;
                    path     = pack.path;
                    expected = path == first.path ? firstBytes : otherBytes;
                }
                if ( transition != Transition::Initial )
                {
                    window->launch ( { "--browse", path } );
                    nav->selectPath ( member );
                }
                const auto& a = window->current ();
                QCOMPARE ( a.path, path );
                const auto& item = a.entry ( member );
                QVERIFY ( a.encrypted && item.encrypted && a.canUpdateDocument ( item ) );
                const bool traditional = path == first.path ? legacy : !legacy;
                QVERIFY2 ( item.method.contains ( traditional ? "ZipCrypto" : "AES-256" ), qPrintable ( item.method ) );

                checkDocument ( unlock == Unlock::External, { pack.password } );
                if ( QTest::currentTestFailed () )
                    return;
                QCOMPARE ( read ( first.path ), firstBytes );
                QCOMPARE ( read ( other.path ), otherBytes );
            }
        }
        else if ( crossPreview )
        {
            // Keep the same archive and selection through both cancelled attempts.
            // The last action must reuse the other entry point's successful password.
            requestPreview ( wrongCancel );
            requestEdit ( wrongCancel );
            requestPreview ( { pack.password } );
            requestEdit ( {} );
        }
        else if ( crossExternal )
        {
            requestEdit ( wrongCancel );
            requestPreview ( wrongCancel );
            requestEdit ( { pack.password } );
            requestPreview ( {} );
        }
        else if ( reopen )
        {
            requestEdit ( { QString () } );
            requestEdit ( wrongCancel );
            requestEdit ( { pack.password } );
        }
        else if ( direct && action.endsWith ( "-cancel" ) )
        {
            requestEdit ( action.endsWith ( "-wrong-cancel" ) ? wrongCancel : QStringList{ QString () } );
            return;
        }
        else if ( direct )
            requestEdit ( { "wrong-fixture", pack.password } );
        else
            requestEdit ( {} );
        QCOMPARE ( session, action != "decline" );
        QCOMPARE ( kept, action == "keep" || action == "existing" || action == "close-at-save" || action == "sibling" );
        if ( action == "sibling" )
        {
            QCOMPARE ( read ( externalFile ), originalText );
            QCOMPARE (
                read ( QFileInfo ( externalFile ).dir ().filePath ( "副稿.txt" ) ),
                QByteArray ( "second copy" )
            );
        }
        else if ( kept )
            QCOMPARE ( read ( externalFile ), updatedText );
        else
            QVERIFY ( !QFileInfo::exists ( externalFile ) );
        if ( !replace )
            QCOMPARE ( read ( path ), expected );
        if ( restricted && !replace )
        {
            QVERIFY ( picked );
            QCOMPARE ( read ( window->current ().path ), expected );
            if ( split )
            {
                QCOMPARE ( read ( pack.path + ".002" ), second );
                QVERIFY ( !QFileInfo::exists ( pack.path ) );
            }
            if ( nested )
            {
                window->findChild<QAction*> ( "act-close" )->trigger ();
                QCOMPARE ( window->current ().path, outer );
                QCOMPARE ( read ( outer ), originalOuter );
                QCOMPARE ( nav->selection (), QStringList{ QFileInfo ( path ).fileName () } );
            }
        }
        if ( picked )
            QCOMPARE ( read ( target ), action == "existing" ? QByteArray ( "existing" ) : updatedText );
        try
        {
            Engine     engine;
            const auto a = engine.open ( path, pack.password, coded ? 936 : 0 );
            engine.test ( a, pack.password );
            if ( zipx )
            {
                QVERIFY ( path.endsWith ( split ? ".zipx.001" : ".zipx" ) );
                QCOMPARE ( a.format, QString ( "zip" ) );
                if ( !split && !encrypted )
                    QVERIFY ( read ( path ).endsWith ( conflict ? "changed tag" : "source note" ) );
            }
            QCOMPARE ( engine.preview ( a, member, pack.password ), replace ? updatedText : originalText );
            QCOMPARE ( engine.preview ( a, "资料/other.txt", pack.password ), QByteArray ( "intact" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        if ( replace )
            QCOMPARE ( nav->selection (), QStringList{ member } );
    }
    void cleanupTestCase ()
    {
        window.reset ();
    }
};
QTEST_MAIN ( InterfaceTest )
#include "ui_test.moc"
