#include "dialogs.h"
#include "jobs.h"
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
#include <QCryptographicHash>
#include <QDateEdit>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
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
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSemaphore>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QUuid>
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
    QStringList             oldFiles;
    static void             answer ( QMessageBox* box, bool allow )
    {
        QVERIFY ( box && box->defaultButton () );
        QCOMPARE ( box->buttonRole ( box->defaultButton () ), QMessageBox::RejectRole );
        if ( !allow )
        {
            box->defaultButton ()->click ();
            return;
        }
        for ( auto* action : box->buttons () )
            if ( box->buttonRole ( action ) == QMessageBox::AcceptRole )
            {
                action->click ();
                return;
            }
        QFAIL ( "Missing affirmative button" );
    }
    QString          externalFile;
    Q_INVOKABLE void openFixture ( QUrl url )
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
        window = std::make_unique<Window> (
            temp.filePath ( "prefs.ini" ),
            QString{},
            [ this ] ( const QString& file, bool permanent )
            {
                if ( permanent || !file.startsWith ( temp.path () + "/" ) || !file.endsWith ( ".old" ) )
                    return false;
                oldFiles.append ( file );
                return true;
            }
        );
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
    void compactStartPage ()
    {
        const auto path = temp.filePath ( "compact-start.ini" );
        {
            Options prefs ( path );
            prefs.set ( "history", false );
            prefs.set ( "theme", 1 );
            QVERIFY ( prefs.sync () );
        }
        Window session ( path );
        session.resize ( session.minimumSize () );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        auto* page = session.findChild<QWidget*> ( "startPage" );
        auto* hint = session.findChild<QWidget*> ( "startDropZone" );
        auto* settings = session.findChild<QPushButton*> ( "startSettings" );
        auto* recent = session.findChild<QPushButton*> ( "startHistory" );
        QVERIFY ( page && hint && settings && recent );
        QVERIFY ( hint->isVisible () && !recent->isVisible () );
        const QRect drop ( hint->mapTo ( page, QPoint{} ), hint->size () );
        QRect previous;
        for ( auto name : { "startOpen", "startNew", "startBatch", "startSettings" } )
        {
            auto* action = page->findChild<QAbstractButton*> ( name );
            QVERIFY2 ( action && action->isVisible () && action->isEnabled (), name );
            const QRect bounds ( action->mapTo ( page, QPoint{} ), action->size () );
            QVERIFY2 ( page->rect ().contains ( bounds ) && !drop.intersects ( bounds ), name );
            QVERIFY2 ( !previous.intersects ( bounds ), name );
            previous = bounds;
        }
        bool seen = false;
        auto prompt = onModal (
            [ & ]
            {
                if ( auto* dialog = modal ( "settingsDialog" ) )
                {
                    seen = true;
                    QTest::keyClick ( dialog, Qt::Key_Escape );
                }
            }
        );
        QTest::mouseClick ( settings, Qt::LeftButton );
        QVERIFY ( seen );
        session.close ();
        applyTheme ( Options ( temp.filePath ( "prefs.ini" ) ) );
        window->activateWindow ();
        QTRY_VERIFY ( window->isActiveWindow () );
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
#ifdef Q_OS_LINUX
        Archive archive;
        archive.path = "旅行.zip";
        archive.children[ {} ].append ( 0 );
        archive.index.insert ( "计划.txt", 0 );
        archive.entries.append ( Entry{ .path = "计划.txt", .modified = "2027-01-01 15:58:20" } );
#endif
        {
            Options   prefs ( file );
            Navigator nav ( prefs );
            nav.show ();
            auto* table  = nav.findChild<QTableView*> ( "fileTable" );
            auto* header = table->horizontalHeader ();
#ifdef Q_OS_LINUX
            nav.display ( &archive );
            const auto stamp = table->model ()->index ( 0, 4 );
            QVERIFY ( stamp.isValid () && !stamp.data ().toString ().isEmpty () );
            QVERIFY ( table->sizeHintForIndex ( stamp ).width () <= table->columnWidth ( 4 ) );
            header->resizeSection ( 4, 123 );
#endif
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
#ifdef Q_OS_LINUX
            QCOMPARE ( header->sectionSize ( 4 ), 123 );
            auto larger = table->font ();
            larger.setPixelSize ( 21 );
            prefs.set ( "fontCustom", true );
            prefs.set ( "fileFont", larger.toString () );
            nav.applyOptions ();
            QCOMPARE ( header->sectionSize ( 4 ), 123 );
#endif
            QVERIFY ( table->isColumnHidden ( 3 ) );
            QMenu menu;
            nav.fillColumnMenu ( &menu );
            auto* reset = menu.findChild<QAction*> ( "resetColumns" );
            QVERIFY ( reset );
            reset->trigger ();
            QCOMPARE ( header->logicalIndex ( 1 ), 1 );
            QCOMPARE ( header->sectionSize ( 2 ), 100 );
#ifdef Q_OS_LINUX
            nav.display ( &archive );
            const auto stamp = table->model ()->index ( 0, 4 );
            QVERIFY ( stamp.isValid () && table->sizeHintForIndex ( stamp ).width () > 155 );
            QVERIFY ( table->sizeHintForIndex ( stamp ).width () <= table->columnWidth ( 4 ) );
#endif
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
    void codecPreferences ()
    {
        const auto file = temp.filePath ( "codecs.ini" );
        {
            Options        prefs ( file );
            SettingsDialog dialog ( window.get (), prefs, 0 );
            auto*          value = dialog.findChild<QSpinBox*> ( "opt-maxDictionaryGiB" );
            QVERIFY ( value );
            QCOMPARE ( value->value (), 12 );
            value->setValue ( 5 );
            auto* skip = dialog.findChild<QCheckBox*> ( "opt-skipIncompressible" );
            QVERIFY ( skip && skip->isChecked () );
            skip->click ();
            auto* combine = dialog.findChild<QCheckBox*> ( "opt-combineTar" );
            auto* big     = dialog.findChild<QCheckBox*> ( "opt-combineLargeTar" );
            QVERIFY ( combine && big && combine->isChecked () && big->isChecked () && big->isEnabled () );
            big->click ();
            combine->click ();
            QVERIFY ( !big->isEnabled () );
#ifdef Q_OS_WIN
            for ( auto key : { "opt-tarUtf8", "opt-sharedSources", "opt-fastDrag" } )
            {
                auto* toggle = dialog.findChild<QCheckBox*> ( key );
                QVERIFY ( toggle && toggle->isChecked () );
                toggle->click ();
            }
#endif
            dialog.findChild<QPushButton*> ( "settingsOk" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
        }
        Options saved ( file );
        Engine  configured;
        configure ( configured, saved );
        QCOMPARE ( configured.maxDictionaryGiB, 5 );
        QCOMPARE ( configured.memoryMiB, 384 );
        QVERIFY ( !configured.combineTar && !configured.combineLargeTar );
        QVERIFY ( !saved.enabled ( "skipIncompressible", true ) );
#ifdef Q_OS_WIN
        QVERIFY ( !configured.sharedSources && !configured.tarUtf8 );
        QVERIFY ( !saved.enabled ( "fastDrag", true ) );
#endif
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
        QVERIFY ( window->findChild<QTextEdit*> ( "archiveComment" )->isVisible () );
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
            QCOMPARE ( action ( "deletePermanent" )->isVisible (), enable );
            QCOMPARE ( action ( "deletePermanent" )->shortcut ().isEmpty (), !enable );
#ifdef Q_OS_WIN
            QCOMPARE ( action ( "adminWindow" )->isVisible (), enable );
            QCOMPARE ( action ( "adminWindow" )->shortcut ().isEmpty (), !enable );
#endif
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
    void bandizipNavigation ()
    {
        const auto ini = temp.filePath ( "folder-history.ini" );
        Options    options ( ini );
        options.set ( "bandizipShortcuts", true );
        QVERIFY ( options.sync () );
        Window session ( ini );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        Pack plan{ temp.filePath ( "folders.zip" ), { fixture } };
        try
        {
            session.launch ( { "--browse", Engine ().create ( plan ) } );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        auto* nav   = session.findChild<Navigator*> ();
        auto* icons = session.findChild<QListView*> ( "fileIcons" );
        QVERIFY ( nav && icons );
        nav->changeDirectory ( "项目" );
        nav->changeDirectory ( "项目/资料" );
        QTest::keyClick ( session.focusWidget (), Qt::Key_Left, Qt::AltModifier );
        QCOMPARE ( nav->directory (), "项目" );
        QTest::keyClick ( session.focusWidget (), Qt::Key_Right, Qt::AltModifier );
        QCOMPARE ( nav->directory (), "项目/资料" );
        QTest::keyClick ( session.focusWidget (), Qt::Key_Left, Qt::AltModifier );
        nav->changeDirectory ( {} );
        QTest::keyClick ( session.focusWidget (), Qt::Key_Right, Qt::AltModifier );
        QVERIFY ( nav->directory ().isEmpty () );
        const auto step = [ & ] ( Qt::Key key, int expected )
        {
            QTest::keyClick ( session.focusWidget (), key, Qt::ControlModifier | Qt::KeypadModifier );
            const auto name = "act-view" + QString::number ( expected );
            QVERIFY ( session.findChild<QAction*> ( name )->isChecked () );
        };
        for ( int mode : { 1, 2, 3 } )
            step ( Qt::Key_Plus, mode );
        QCOMPARE ( icons->iconSize (), QSize ( 128, 128 ) );
        step ( Qt::Key_Plus, 3 );
        QCOMPARE ( icons->iconSize (), QSize ( 144, 144 ) );
        for ( int size = 128; size >= 64; size -= 16 )
        {
            step ( Qt::Key_Minus, 3 );
            QCOMPARE ( icons->iconSize (), QSize ( size, size ) );
        }
        for ( int mode : { 2, 1, 0, 0 } )
            step ( Qt::Key_Minus, mode );
    }
    void bandizipArchiveActions ()
    {
        const auto ini = temp.filePath ( "archive-actions.ini" );
        Options    options ( ini );
        options.set ( "bandizipShortcuts", true );
        QVERIFY ( options.sync () );
        QString removed;
        Window  session (
            ini,
            {},
            [ & ] ( const QString& name, bool discard )
            {
                if ( discard )
                    removed = name;
                return discard;
            }
        );
        auto* permanent = session.findChild<QAction*> ( "act-deletePermanent" );
        QVERIFY ( permanent && !permanent->isEnabled () );
        session.show ();
        session.activateWindow ();
        QTRY_VERIFY ( session.isActiveWindow () );
        const auto path = temp.filePath ( "disposable.zip" );
        QVERIFY ( QFile::copy ( sample, path ) );
        session.launch ( { "--browse", path } );
        QVERIFY ( permanent->isEnabled () );
        auto press = [ & ] ( Qt::Key key, Qt::KeyboardModifiers modifiers, const QString& title, bool accept = false )
        {
            session.activateWindow ();
            QTRY_VERIFY ( session.isActiveWindow () );
            bool handled = false;
            auto watch   = onModal (
                [ & ]
                {
                    auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                    QVERIFY ( box && box->defaultButton () );
                    QCOMPARE ( box->windowTitle (), title );
                    QCOMPARE ( box->buttonRole ( box->defaultButton () ), QMessageBox::RejectRole );
                    if ( key == Qt::Key_Delete )
                        QVERIFY ( box->text ().contains ( QDir::toNativeSeparators ( path ) ) );
                    handled = true;
                    if ( accept )
                        for ( auto* button : box->buttons () )
                            if ( box->buttonRole ( button ) == QMessageBox::AcceptRole )
                            {
                                button->click ();
                                break;
                            }
                }
            );
            QTest::keyClick ( &session, key, modifiers );
            QVERIFY ( handled );
        };
#ifdef Q_OS_WIN
        press ( Qt::Key_N, Qt::ControlModifier | Qt::AltModifier, "新建管理员窗口" );
#endif
        press ( Qt::Key_Delete, Qt::ControlModifier, "删除压缩文件" );
        press ( Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier, "永久删除压缩文件" );
        QVERIFY ( QFileInfo::exists ( path ) );
        QCOMPARE ( session.current ().path, path );
        press ( Qt::Key_Delete, Qt::ControlModifier | Qt::ShiftModifier, "永久删除压缩文件", true );
        QCOMPARE ( removed, path );
        QVERIFY ( QFileInfo::exists ( path ) );
        QVERIFY ( QFileInfo::exists ( sample ) );
        QVERIFY ( session.current ().path.isEmpty () && !permanent->isEnabled () );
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
    void iconGrid ()
    {
        // A short item at either end used to determine every caption's width.
        Archive archive;
        archive.path            = "旅行.zip";
        const QString itinerary = "行程安排";
        const QString routes    = "Citywalk 旅行计划与城市漫步参考路线（修订版）";
        const QString longFile  = QString ( "travel-itinerary-" ).repeated ( 5 ) + "2026.pdf";
        for ( const auto& name : QStringList{ itinerary, routes, longFile, "a.md" } )
        {
            const auto n = int ( archive.entries.size () );
            archive.children[ {} ].append ( n );
            archive.index.insert ( name, n );
            archive.entries.append ( Entry{ .path = name, .folder = n < 2, .encrypted = n == 3 } );
        }
        Options    prefs ( temp.filePath ( "grid.ini" ) );
        const int  previous = colors ().dark ? 2 : 1;
        const auto restore  = qScopeGuard (
            [ & ]
            {
                prefs.set ( "theme", previous );
                applyTheme ( prefs );
            }
        );
        prefs.set ( "tree", false );
        prefs.set ( "previewSize", 80 );
        for ( int theme : { 2, 1 } )
        {
            prefs.set ( "theme", theme );
            applyTheme ( prefs );
            Navigator nav ( prefs );
            nav.resize ( 660, 360 );
            nav.show ();
            nav.activateWindow ();
            nav.display ( &archive );
            auto* grid = nav.findChild<QListView*> ( "fileIcons" );
            QVERIFY ( grid );
            for ( int mode : { 2, 3 } )
            {
                nav.setView ( mode );
                nav.selectPath ( routes );
                QTRY_VERIFY ( grid->isVisible () );
                QTRY_COMPARE ( nav.selection (), QStringList{ routes } );
                const auto index = grid->currentIndex ();
                QCOMPARE ( index.data ().toString (), routes );
                QVERIFY ( index.data ( Qt::ToolTipRole ).toString ().contains ( routes ) );
                const auto box  = grid->visualRect ( index );
                const int  line = grid->fontMetrics ().height ();
                QVERIFY ( box.height () >= grid->iconSize ().height () + 2 * line );
                const auto other = grid->visualRect ( grid->model ()->index ( index.row () ^ 1, 0 ) );
                QVERIFY ( !other.intersects ( box ) );
                // Check both painted caption lines, not just the model text.
                for ( int i : { 0, 1 } )
                {
                    QRect label ( box.left () + 9, box.bottom () - 8 - ( 2 - i ) * line, box.width () - 18, line );
                    QCOMPARE ( grid->indexAt ( label.center () ), index );
                    const QImage pixels = grid->viewport ()->grab ( label ).toImage ();
                    int          ink    = 0;
                    for ( int y = 0; y < pixels.height (); ++y )
                        for ( int x = 0; x < pixels.width (); ++x )
                        {
                            const int grey = qGray ( pixels.pixel ( x, y ) );
                            if ( theme == 2 ? grey > 165 : grey < 110 )
                                ++ink;
                        }
                    QVERIFY ( ink > 10 );
                }
                const auto stem = QString ( "grid-%1-%2" ).arg ( theme ).arg ( mode );
                shot ( grid, stem );
                QTest::mouseClick ( grid->viewport (), Qt::LeftButton, Qt::NoModifier, other.center () );
                QCOMPARE ( nav.selection (), QStringList{ itinerary } );
                nav.selectCurrentFolder ();
                QCOMPARE ( nav.directory (), itinerary );
                nav.up ();
                QVERIFY ( nav.directory ().isEmpty () );
                nav.selectPath ( longFile );
                const auto  fileIndex = grid->currentIndex ();
                const auto  fileBox   = grid->visualRect ( fileIndex );
                const QRect tail ( fileBox.left () + 9, fileBox.bottom () - 8 - line, fileBox.width () - 18, line );
                // A change only to the extension must reach the last line.
                const auto before = grid->viewport ()->grab ( tail ).toImage ();
                auto&      entry  = archive.entries[ archive.index.value ( longFile ) ];
                entry.path.replace ( ".pdf", ".txt" );
                const auto after = grid->viewport ()->grab ( tail ).toImage ();
                entry.path       = longFile;
                QVERIFY ( after != before );
                auto* model = qobject_cast<Listing*> ( grid->model () );
                QVERIFY ( model );
                QImage preview ( 64, 64, QImage::Format_RGB32 );
                preview.fill ( QColor ( "#007777" ) );
                model->setThumb ( fileIndex.row (), preview );
                const auto center =
                    QPoint ( fileBox.center ().x (), fileBox.top () + 6 + grid->iconSize ().height () / 2 );
                const auto sample = grid->viewport ()->grab ( QRect ( center, QSize ( 1, 1 ) ) ).toImage ();
                QCOMPARE ( sample.pixelColor ( 0, 0 ), QColor ( "#007777" ) );
                nav.setView ( 1 );
                QCOMPARE ( nav.selection (), QStringList{ longFile } );
            }
        }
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
    void formatProfiles ()
    {
        const auto ini = temp.filePath ( "profiles.ini" );
        // Seed saved profiles so 2 and 3 remain selectable on a single-core host.
        constexpr int initialThreads[]{ 2, 3, 6 };
        {
            Options prefs ( ini );
            prefs.set ( "threads", initialThreads[ 2 ] );
            prefs.set ( "packThreads-zip", initialThreads[ 0 ] );
            prefs.set ( "packThreads-zipx", initialThreads[ 1 ] );
            prefs.set ( "bandizipShortcuts", true );
            prefs.set ( "privateShortcut", "Alt+Shift+F12" );
            prefs.set ( "nonDefaultColumn", 47 );
            prefs.set ( "legacyPreset", "do-not-erase" );
            SettingsDialog settings ( window.get (), prefs, 4 );
            settings.show ();
            auto* exclude  = settings.findChild<QCheckBox*> ( "opt-excludeFiles" );
            auto* patterns = settings.findChild<QLineEdit*> ( "opt-excludedTypes" );
            QVERIFY ( exclude && patterns && !exclude->isChecked () && !patterns->isEnabled () );
            exclude->click ();
            QVERIFY ( patterns->isEnabled () );
            patterns->setText ( "*.tmp; *.bak" );
            settings.findChild<QCheckBox*> ( "opt-forceZip64" )->click ();
            shot ( &settings, "filter-settings" );
            settings.findChild<QPushButton*> ( "settingsOk" )->click ();
            QCOMPARE ( settings.result (), int ( QDialog::Accepted ) );
        }
        const QStringList formats{ "zip", "zipx", "7z" };
        const QStringList methods{ "Deflate", "LZMA", "LZMA2" };
        const auto        source  = temp.filePath ( "compressible.txt" );
        const QByteArray  content = original.repeated ( 32768 );
        QFile             input ( source );
        QVERIFY ( input.open ( QIODevice::WriteOnly ) );
        QCOMPARE ( input.write ( content ), content.size () );
        input.close ();
        for ( int pass = 0; pass < 3; ++pass )
        {
            Options    prefs ( ini );
            PackDialog dialog ( window.get (), prefs, { fixture } );
            dialog.show ();
            auto* format = dialog.findChild<QComboBox*> ( "packFormat" );
            auto* more   = dialog.findChild<QCheckBox*> ( "packMore" );
            more->setChecked ( true );
            for ( int i = 0; i < formats.size (); ++i )
            {
                format->setCurrentIndex ( format->findData ( formats.at ( i ) ) );
                auto* advanced = dialog.findChild<QWidget*> ( "packAdvancedPane" );
                QVERIFY ( advanced );
                if ( !advanced->isVisible () )
                    dialog.findChild<QPushButton*> ( "packAdvanced" )->click ();
                QVERIFY ( advanced->isVisible () && advanced->window () == &dialog );
                auto* method   = advanced->findChild<QComboBox*> ( "packMethod" );
                auto* threads  = advanced->findChild<QComboBox*> ( "packThreads" );
                auto* include  = advanced->findChild<QCheckBox*> ( "packUseComment" );
                auto* remember = advanced->findChild<QCheckBox*> ( "packSaveComment" );
                auto* comment  = advanced->findChild<QTextEdit*> ( "packComment" );
                QVERIFY ( method && threads && include && remember && comment );
                QCOMPARE ( method->currentData ().toString (), pass ? methods.at ( i ) : QString{} );
                QCOMPARE ( threads->currentData ().toInt (), pass ? i + 1 : initialThreads[ i ] );
                QCOMPARE ( comment->isVisible (), i < 2 );
                if ( !pass )
                {
                    method->setCurrentIndex ( method->findData ( methods.at ( i ) ) );
                    const int index = threads->findData ( i + 1 );
                    QVERIFY ( index >= 0 );
                    threads->setCurrentIndex ( index );
                    if ( i == 0 )
                    {
                        QVERIFY ( !comment->isEnabled () && !include->isChecked () && !remember->isChecked () );
                        include->click ();
                        QVERIFY ( comment->isEnabled () && remember->isEnabled () );
                        comment->setPlainText ( "示例注释" );
                        remember->click ();
                        shot ( &dialog, "zip-advanced" );
                    }
                }
                else if ( i == 0 )
                {
                    QCOMPARE ( comment->toPlainText (), QString ( "示例注释" ) );
                    QVERIFY ( include->isChecked () && remember->isChecked () );
                }
            }
            const int profile = ( pass + 2 ) % 3;
            format->setCurrentIndex ( format->findData ( formats.at ( profile ) ) );
            dialog.findChild<QPushButton*> ( "packStart" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
            auto plan = dialog.plans.constFirst ();
            QCOMPARE ( plan.format, formats.at ( profile ) );
            QCOMPARE ( plan.method, methods.at ( profile ) );
            QCOMPARE ( plan.threads, profile + 1 );
            QVERIFY ( plan.independentThreads );
            QCOMPARE ( plan.forceZip64, profile == 0 );
            QCOMPARE ( plan.comment, pass ? "示例注释" : "" );
            QCOMPARE ( plan.excludedSuffixes, QStringList ( { ".tmp", ".bak" } ) );
            plan.path   = temp.filePath ( "profile." + plan.format );
            plan.inputs = { source };
            try
            {
                Engine engine;
                configure ( engine, prefs );
                const auto path = engine.create ( plan );
                Engine     independent;
                independent.forceExternal = true;
                const auto opened         = independent.open ( path );
                const auto stored         = opened.entry ( "compressible.txt" ).method;
                QVERIFY2 ( stored.startsWith ( plan.method, Qt::CaseInsensitive ), qPrintable ( stored ) );
                QCOMPARE ( independent.preview ( opened, "compressible.txt" ), content );
                if ( profile == 0 )
                    QCOMPARE ( engine.open ( path ).comment, plan.comment );
            }
            catch ( const Error& err )
            {
                QFAIL ( qPrintable ( err.message + " " + err.detail ) );
            }
        }
        QSettings saved ( ini, QSettings::IniFormat );
        QCOMPARE ( saved.value ( "threads" ).toInt (), 6 );
        QCOMPARE ( saved.value ( "bandizipShortcuts" ).toBool (), true );
        QCOMPARE ( saved.value ( "privateShortcut" ).toString (), "Alt+Shift+F12" );
        QCOMPARE ( saved.value ( "nonDefaultColumn" ).toInt (), 47 );
        QCOMPARE ( saved.value ( "legacyPreset" ).toString (), "do-not-erase" );
    }
    void digestPreferences ()
    {
        const auto        ini     = temp.filePath ( "digest.ini" );
        const auto        archive = Engine ().open ( sample );
        QString           password;
        const QStringList selected{ "项目/资料/示例.txt" };
        for ( int pass = 0; pass < 2; ++pass )
        {
            Options prefs ( ini );
            auto    prompt = onModal (
                [ & ]
                {
                    auto* d = modal ( "memberDigestDialog" );
                    QVERIFY ( d );
                    auto* table = d->findChild<QTableView*> ( "memberDigests" );
                    auto* upper = d->findChild<QCheckBox*> ( "digestUppercase" );
                    auto* size  = d->findChild<QCheckBox*> ( "digestShowSize" );
                    auto* md5   = d->findChild<QCheckBox*> ( "digest-MD5" );
                    QVERIFY ( table && upper && size && md5 );
                    QCOMPARE ( table->isColumnHidden ( 1 ), !pass );
                    QCOMPARE ( table->isColumnHidden ( 5 ), bool ( pass ) );
                    QCOMPARE ( upper->isChecked (), bool ( pass ) );
                    if ( !pass )
                    {
                        size->click ();
                        md5->click ();
                        upper->click ();
                    }
                    const auto value = table->model ()->index ( 0, 4 ).data ().toString ();
                    QCOMPARE ( value.size (), 64 );
                    QCOMPARE ( value, value.toUpper () );
                    if ( pass )
                        shot ( d, "digest-options" );
                }
            );
            showMemberDigests ( window.get (), prefs, archive, selected, password );
        }
        Options prefs ( ini );
        auto    prompt = onModal (
            [ & ]
            {
                auto* d = modal ( "digestDialog" );
                QVERIFY ( d );
                auto* upper = d->findChild<QCheckBox*> ( "digestUppercase" );
                auto* size  = d->findChild<QCheckBox*> ( "digestShowSize" );
                QVERIFY ( upper->isChecked () && size->isChecked () );
                const auto* hash    = d->findChild<QLineEdit*> ( "digest-SHA-256" );
                const auto  current = hash->text ();
                QCOMPARE ( current, current.toUpper () );
                upper->click ();
                size->click ();
                QCOMPARE ( hash->text (), current.toLower () );
                QVERIFY ( !d->findChild<QLabel*> ( "digestSizeLabel" )->isVisible () );
            }
        );
        showDigest ( window.get (), prefs, fixture + "/资料/示例.txt" );
        QVERIFY ( !prefs.enabled ( "digestUppercase" ) && !prefs.enabled ( "digestShowSize" ) );
    }
    void progressScope ()
    {
        Options prefs ( temp.filePath ( "progress.ini" ) );
        for ( bool modal : { false, true } )
        {
            prefs.set ( "modalProgress", modal );
            QSemaphore release;
            bool       seen = false;
            QTimer::singleShot (
                350,
                this,
                [ & ]
                {
                    auto* progress = window->findChild<QDialog*> ( "jobDialog" );
                    seen           = progress && progress->isVisible ()
                                  && progress->windowModality () == ( modal ? Qt::ApplicationModal : Qt::WindowModal );
                    release.release ();
                }
            );
            QVERIFY ( runJob (
                window.get (),
                prefs,
                "等待测试",
                [ & ] ( Engine& )
                {
                    release.tryAcquire ( 1, 3000 );
                }
            ) );
            QVERIFY ( seen );
        }
    }
    void panelPreferences ()
    {
        const auto ini = temp.filePath ( "panels.ini" );
        const auto png = temp.filePath ( "竖向.png" );
        QImage     image ( 100, 300, QImage::Format_RGB32 );
        image.fill ( QColor ( "#3773d0" ) );
        QVERIFY ( image.save ( png ) );
        Pack plan{ temp.filePath ( "panels.zip" ), { png, fixture + "/资料/示例.txt" } };
        plan.comment = "长度与排序";
        Engine     codec;
        const auto archive = codec.open ( codec.create ( plan ) );
        QFont      custom  = window->font ();
        custom.setItalic ( true );
        for ( int pass = 0; pass < 2; ++pass )
        {
            Options prefs ( ini );
            if ( !pass )
            {
                prefs.set ( "comment", true );
                prefs.set ( "commentFontCustom", true );
                prefs.set ( "commentFont", custom.toString () );
                prefs.set ( "column10", true );
                prefs.set ( "column11", true );
                prefs.set ( "width10", 179 );
                prefs.set ( "width11", 83 );
            }
            Navigator nav ( prefs );
            nav.resize ( 880, 550 );
            nav.display ( &archive );
            nav.show ();
            auto* table   = nav.findChild<QTableView*> ( "fileTable" );
            auto* comment = nav.findChild<QTextEdit*> ( "archiveComment" );
            auto* preview = nav.findChild<QLabel*> ( "sidebarPreview" );
            auto* main    = nav.findChild<QSplitter*> ( "commentSplit" );
            auto* side    = nav.findChild<QSplitter*> ( "previewSplit" );
            QVERIFY ( table && main && side && comment && preview );
            QTRY_VERIFY ( table->isVisible () );
            QCOMPARE ( comment->toPlainText (), plan.comment );
            QVERIFY ( comment->font ().italic () );
            QCOMPARE ( table->columnWidth ( 10 ), 179 );
            QCOMPARE ( table->columnWidth ( 11 ), 83 );
            QCOMPARE ( table->horizontalHeader ()->sortIndicatorSection (), pass ? 2 : 0 );
            QCOMPARE (
                table->horizontalHeader ()->sortIndicatorOrder (),
                pass ? Qt::DescendingOrder : Qt::AscendingOrder
            );
            table->sortByColumn ( 2, Qt::DescendingOrder );
            for ( int row = 0; row < 2; ++row )
                if ( table->model ()->index ( row, 0 ).data ().toString () == "竖向.png" )
                {
                    QCOMPARE ( table->model ()->index ( row, 11 ).data ().toString (), QString ( "png" ) );
                    table->selectRow ( row );
                }
            QTRY_VERIFY ( preview->isVisible () );
            QCOMPARE ( comment->height (), pass ? 133 : 100 );
            QCOMPARE ( preview->height (), pass ? 145 : 100 );
            QVERIFY ( preview->pixmap ().deviceIndependentSize ().height () <= preview->height () + 1 );
            if ( !pass )
            {
                main->setSizes ( { main->height () - main->handleWidth () - 133, 133 } );
                side->setSizes ( { side->height () - side->handleWidth () - 145, 145 } );
                main->splitterMoved ( main->sizes ().first (), 1 );
                side->splitterMoved ( side->sizes ().first (), 1 );
            }
            else
                shot ( &nav, "panels-restored" );
            bool seen   = false;
            auto prompt = onModal (
                [ & ]
                {
                    auto* d = modal ( "findDialog" );
                    QVERIFY ( d );
                    auto* results = d->findChild<QTableView*> ( "findResults" );
                    QCOMPARE ( results->columnWidth ( 0 ), pass ? 327 : 300 );
                    results->setColumnWidth ( 0, 327 );
                    seen = true;
                }
            );
            findEntries ( &nav, archive, {}, false, {}, &prefs );
            QVERIFY ( seen );
        }
        for ( int pass = 0; pass < 2; ++pass )
        {
            Window session ( ini );
            session.show ();
            auto* top = session.findChild<QAction*> ( "act-top" );
            QCOMPARE ( top->isChecked (), bool ( pass ) );
            QCOMPARE ( session.windowHandle ()->flags ().testFlag ( Qt::WindowStaysOnTopHint ), bool ( pass ) );
            top->trigger ();
        }
    }
    void repeatedConflicts ()
    {
        const auto  ini = temp.filePath ( "collision.ini" );
        QStringList sourceFiles;
        auto        write = [] ( const QString& path, const QByteArray& bytes )
        {
            QFile f ( path );
            return f.open ( QIODevice::WriteOnly ) && f.write ( bytes ) == bytes.size ();
        };
        auto read = [] ( const QString& path )
        {
            QFile f ( path );
            return f.open ( QIODevice::ReadOnly ) ? f.readAll () : QByteArray{};
        };
        for ( const QString name : { "alpha.txt", "beta.txt" } )
        {
            sourceFiles << temp.filePath ( name );
            QVERIFY ( write ( sourceFiles.last (), "new" ) );
        }
        const auto path = Engine ().create ( { temp.filePath ( "conflict-dialog.zip" ), sourceFiles } );
        Window     session ( ini );
        session.show ();
        session.launch ( { "--browse", path } );
        for ( int pass = 0; pass < 4; ++pass )
        {
            const auto target = temp.filePath ( "conflict-pass-" + QString::number ( pass ) );
            QVERIFY ( QDir ().mkpath ( target ) );
            QVERIFY ( write ( target + "/unrelated.txt", "old" ) );
            if ( pass )
            {
                QVERIFY ( write ( target + "/alpha.txt", "old" ) );
                QVERIFY ( write ( target + "/beta.txt", "old" ) );
            }
            auto extract = onModal (
                [ & ]
                {
                    auto* d = modal ( "extractDialog" );
                    QVERIFY ( d );
                    d->findChild<QComboBox*> ( "extractPath" )->setEditText ( target );
                    d->findChild<QCheckBox*> ( "extractNamed" )->setChecked ( false );
                    d->findChild<QCheckBox*> ( "extractRemember" )->setChecked ( true );
                    auto* policy = d->findChild<QComboBox*> ( "extractConflict" );
                    QCOMPARE ( policy->currentIndex (), pass ? 2 : 0 );
                    policy->setCurrentIndex ( 2 );
                    if ( pass == 1 )
                        shot ( d, "resolve-files" );
                    d->findChild<QPushButton*> ( "extractStart" )->click ();
                }
            );
            QTimer reply;
            int    prompts = 0;
            connect (
                &reply,
                &QTimer::timeout,
                this,
                [ & ]
                {
                    auto* d = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                    if ( !d || !d->isVisible () || d->objectName () != "fileConflict" )
                        return;
                    ++prompts;
                    auto* all = d->findChild<QCheckBox*> ( "applyConflict" );
                    if ( !all )
                    {
                        d->reject ();
                        QFAIL ( "Missing apply-to-all control" );
                    }
                    all->setChecked ( pass == 1 );
                    const bool    alpha  = d->text ().contains ( "alpha.txt" );
                    const QString choice = pass == 1    ? "跳过"
                                         : pass == 2    ? ( alpha ? "覆盖" : "重命名" )
                                         : prompts == 1 ? "覆盖"
                                                        : "取消";
                    if ( pass == 1 && prompts == 1 )
                        shot ( d, "resolve-prompt" );
                    for ( auto* button : d->buttons () )
                        if ( button->text () == choice )
                        {
                            button->click ();
                            return;
                        }
                    d->reject ();
                    QFAIL ( "Conflict action not found" );
                }
            );
            reply.start ( 20 );
            session.findChild<QAction*> ( "act-extract" )->trigger ();
            reply.stop ();
            QCOMPARE ( prompts, pass < 2 ? pass : 2 );
            QCOMPARE ( read ( target + "/alpha.txt" ), pass == 0 || pass == 2 ? "new" : "old" );
            QCOMPARE ( read ( target + "/beta.txt" ), pass == 0 ? "new" : "old" );
            QCOMPARE ( read ( target + "/unrelated.txt" ), "old" );
            QCOMPARE ( QDir ( target ).entryList ( QDir::Files ).size (), pass == 2 ? 4 : 3 );
        }
    }
    void workingFolderAndTypes ()
    {
        const auto ini    = temp.filePath ( "working-folder.ini" );
        const auto cache  = temp.filePath ( "缓存 01" );
        const auto custom = temp.filePath ( "测试.PACK.Ear" );
        QVERIFY ( QDir ().mkpath ( cache ) );
        QVERIFY ( QFile::copy ( sample, custom ) );
        Pack plan;
        plan.path   = temp.filePath ( "outer-types.zip" );
        plan.inputs = { custom };
        try
        {
            Engine ().create ( plan );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        for ( int pass : { 0, 1 } )
        {
            const bool enable = !pass;
            {
                Options prefs ( ini );
                if ( !pass )
                {
                    prefs.set ( "extensions", "cbt;pak" );
                    prefs.set ( "bandizipShortcuts", true );
                }
                SettingsDialog settings ( window.get (), prefs, 7 );
                settings.show ();
                auto* customTypes = settings.findChild<QCheckBox*> ( "opt-customExtensions" );
                auto* list        = settings.findChild<QLineEdit*> ( "opt-extensions" );
                auto* useFolder   = settings.findChild<QCheckBox*> ( "opt-customTemp" );
                auto* folder      = settings.findChild<QLineEdit*> ( "opt-temporaryRoot" );
                auto* hash        = settings.findChild<QCheckBox*> ( "opt-checksumArchiveFiles" );
                QVERIFY ( customTypes && list && useFolder && folder && hash );
                QVERIFY ( customTypes->isChecked () && list->isEnabled () );
                QCOMPARE ( useFolder->isChecked (), bool ( pass ) );
                QCOMPARE ( folder->isEnabled (), bool ( pass ) );
                QCOMPARE ( hash->isChecked (), bool ( pass ) );
                if ( enable )
                {
                    QCOMPARE ( list->text (), QString ( "cbt;pak" ) );
                    list->setText ( "*.pack.ear; *.cbt; pak" );
                }
                else
                    customTypes->click ();
                hash->click ();
                useFolder->click ();
                QCOMPARE ( folder->isEnabled (), enable );
                if ( enable )
                    folder->setText ( QDir::toNativeSeparators ( cache ) );
#ifdef Q_OS_WIN
                auto* reserve = settings.findChild<QCheckBox*> ( "opt-preallocate" );
                QVERIFY ( reserve && reserve->isChecked () == enable );
                reserve->click ();
#endif
                if ( enable )
                    shot ( &settings, "working-folder" );
                settings.findChild<QPushButton*> ( "settingsOk" )->click ();
                QCOMPARE ( settings.result (), int ( QDialog::Accepted ) );
                Engine engine;
                configure ( engine, prefs );
                QCOMPARE ( engine.temporaryRoot, enable ? cache : QString{} );
#ifdef Q_OS_WIN
                QCOMPARE ( engine.preallocate, !enable );
#endif
                QCOMPARE ( prefs.get ( "extensions" ).toString (), "*.pack.ear; *.cbt; pak" );
                QCOMPARE ( prefs.get ( "temporaryRoot" ).toString (), cache );
                QVERIFY ( prefs.enabled ( "bandizipShortcuts" ) );
            }
            Window session ( ini );
            session.show ();
            QVERIFY ( QTest::qWaitForWindowExposed ( &session ) );
            bool packed = false;
            auto prompt = onModal (
                [ & ]
                {
                    packed = modal ( "packDialog" ) != nullptr;
                }
            );
            QMimeData mime;
            mime.setUrls ( { QUrl::fromLocalFile ( custom ) } );
            QDragEnterEvent enter ( { 60, 100 }, Qt::CopyAction, &mime, Qt::LeftButton, {} );
            QApplication::sendEvent ( &session, &enter );
            QVERIFY ( enter.isAccepted () );
            QDropEvent drop ( { 60, 100 }, Qt::CopyAction, &mime, Qt::LeftButton, {} );
            QApplication::sendEvent ( &session, &drop );
            QVERIFY ( drop.isAccepted () );
            prompt.reset ();
            QCOMPARE ( packed, !enable );
            if ( enable )
                QCOMPARE ( session.current ().path, custom );
            else
                QVERIFY ( session.current ().path.isEmpty () );
            session.launch ( { "--browse", plan.path } );
            QCOMPARE ( session.current ().path, plan.path );
            bool digested = false;
            auto hash     = onModal (
                [ & ]
                {
                    auto* d = modal ( "memberDigestDialog" );
                    QVERIFY ( d );
                    auto* table   = d->findChild<QTableView*> ( "memberDigests" );
                    auto* include = d->findChild<QCheckBox*> ( "checksumArchiveFiles" );
                    QVERIFY ( table && include );
                    QCOMPARE ( include->isChecked (), enable );
                    QCOMPARE ( table->model ()->rowCount (), enable ? 2 : 1 );
                    QCOMPARE (
                        table->model ()->index ( enable ? 1 : 0, 0 ).data ().toString (),
                        QFileInfo ( custom ).fileName ()
                    );
                    digested = true;
                }
            );
            session.findChild<QAction*> ( "act-hash" )->trigger ();
            QVERIFY ( digested );
            if ( enable )
            {
                auto* table = session.findChild<QTableView*> ( "fileTable" );
                QVERIFY ( table && table->isVisible () );
                const auto pos = table->visualRect ( table->model ()->index ( 0, 0 ) ).center ();
                QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                QCOMPARE ( session.current ().name (), QFileInfo ( custom ).fileName () );
                QVERIFY ( session.current ().path.startsWith ( cache + "/AstraZip-" ) );
                QFile copy ( session.current ().path ), expected ( sample );
                QVERIFY ( copy.open ( QIODevice::ReadOnly ) && expected.open ( QIODevice::ReadOnly ) );
                QCOMPARE ( copy.readAll (), expected.readAll () );
                copy.close ();
                const auto first = session.current ().path;
                session.findChild<QAction*> ( "act-close" )->trigger ();
                QCOMPARE ( session.current ().path, plan.path );
                QVERIFY ( !QFileInfo::exists ( first ) );
                QVERIFY ( QDir ( cache ).isEmpty () );
                QFile marker ( cache + "/保留.txt" );
                QVERIFY ( marker.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) );
                QCOMPARE ( marker.write ( "keep" ), 4 );
                marker.close ();
                QTest::mouseClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                QTest::mouseDClick ( table->viewport (), Qt::LeftButton, Qt::NoModifier, pos );
                const auto second = session.current ().path;
                QVERIFY ( second.startsWith ( cache + "/AstraZip-" ) && QFileInfo::exists ( second ) );
                QVERIFY ( session.close () );
                QVERIFY ( !QFileInfo::exists ( second ) && QFileInfo::exists ( plan.path ) );
                QCOMPARE (
                    QDir ( cache ).entryList ( QDir::AllEntries | QDir::NoDotAndDotDot ),
                    QStringList{ "保留.txt" }
                );
                QVERIFY ( marker.open ( QIODevice::ReadOnly ) );
                QCOMPARE ( marker.readAll (), QByteArray ( "keep" ) );
            }
        }
    }
    void defaultMethodsAndVolumes ()
    {
        const auto ini = temp.filePath ( "methods.ini" );
        Options    prefs ( ini );
        const auto source = temp.filePath ( "profile-source.txt" );
        QFile      input ( source );
        const auto content = original.repeated ( 25000 );
        QVERIFY ( input.open ( QIODevice::WriteOnly ) );
        QCOMPARE ( input.write ( content ), content.size () );
        input.close ();
        const QStringList suffixes{ "zip", "7z", "zipx" };
        const QStringList methods{ "Deflate", "LZMA2", "xz" };
        for ( int i = 0; i < suffixes.size (); ++i )
        {
            const auto fmt = suffixes.at ( i );
            PackDialog dialog ( window.get (), prefs, { source } );
            auto*      combo   = dialog.findChild<QComboBox*> ( "packFormat" );
            auto*      volumes = dialog.findChild<QComboBox*> ( "packVolume" );
            auto*      more    = dialog.findChild<QCheckBox*> ( "packMore" );
            QVERIFY ( combo && volumes && more );
            if ( !i )
            {
                QCOMPARE ( combo->currentData ().toString (), "zip" );
                QVERIFY ( more->isChecked () );
            }
            combo->setCurrentIndex ( combo->findData ( fmt ) );
            QCOMPARE ( volumes->currentIndex (), 0 );
            dialog.findChild<QPushButton*> ( "packStart" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
            auto pack = dialog.plans.constFirst ();
            QCOMPARE ( pack.format, fmt );
            QCOMPARE ( pack.threads, 0 );
            QCOMPARE ( pack.volumeMiB, 0 );
            pack.path = temp.filePath ( "matched." + fmt );
            try
            {
                Engine engine;
                configure ( engine, prefs );
                const auto result = engine.create ( pack );
                Engine     external;
                external.forceExternal = true;
                const auto archive     = external.open ( result );
                const auto method      = archive.entry ( "profile-source.txt" ).method;
                QVERIFY2 ( method.startsWith ( methods.at ( i ), Qt::CaseInsensitive ), qPrintable ( method ) );
                QCOMPARE ( external.preview ( archive, "profile-source.txt" ), content );
                qInfo () << "GUI format" << fmt << "method" << method;
                if ( !pictures.isEmpty () )
                    QVERIFY ( QFile::copy ( result, QDir ( pictures ).filePath ( "matched." + fmt ) ) );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
        }
        // Existing custom selections remain authoritative after changing the automatic ZIPX method.
        prefs.set ( "packMethod-zipx", "LZMA" );
        PackDialog customized ( window.get (), prefs, { source } );
        customized.findChild<QPushButton*> ( "packStart" )->click ();
        QCOMPARE ( customized.result (), int ( QDialog::Accepted ) );
        QCOMPARE ( customized.plans.constFirst ().method, "LZMA" );
        const QList<QPair<QString, int>> presets{
            { "3 MB", 3 },
            { "4 MB", 4 },
            { "5 MB", 5 },
            { "10 MB", 10 },
            { "20 MB", 20 },
            { "25 MB (Gmail)", 25 },
            { "100 MB", 100 },
            { "300 MB", 300 },
            { "650 MB (CD)", 650 },
            { "700 MB (CD)", 700 },
            { "1 GB", 1024 },
            { "2 GB", 2048 },
            { "2000 MB", 2000 },
            { "4000 MB", 4000 },
            { "4 GB (FAT32)", 4096 },
            { "4.7 GB (DVD)", 4482 },
            { "9 MiB", 9 }
        };
        for ( const auto& [ name, size ] : presets )
        {
            PackDialog dialog ( window.get (), prefs, { source } );
            auto*      format  = dialog.findChild<QComboBox*> ( "packFormat" );
            auto*      volumes = dialog.findChild<QComboBox*> ( "packVolume" );
            format->setCurrentIndex ( format->findData ( "7z" ) );
            if ( name == "9 MiB" )
                volumes->setEditText ( name );
            else
            {
                const int index = volumes->findText ( name );
                QVERIFY ( index > 0 );
                volumes->setCurrentIndex ( index );
            }
            dialog.findChild<QPushButton*> ( "packStart" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
            QCOMPARE ( dialog.plans.constFirst ().volumeMiB, size );
        }
    }
    void singleFileDefaults ()
    {
        const auto    ini   = temp.filePath ( "single-folder.ini" );
        const auto    input = fixture + "/资料/示例.txt";
        Pack          pack{ temp.filePath ( "one-file.zip" ), { input } };
        Engine        engine;
        const auto    archive = engine.open ( engine.create ( pack ) );
        const auto    target  = temp.filePath ( "single-file-target" );
        Options       prefs ( ini );
        ExtractDialog dialog ( window.get (), prefs, archive, {} );
        dialog.show ();
        auto* named    = dialog.findChild<QCheckBox*> ( "extractNamed" );
        auto* remember = dialog.findChild<QCheckBox*> ( "extractRemember" );
        auto* after    = dialog.findChild<QComboBox*> ( "extractAfter" );
        auto* enable   = dialog.findChild<QCheckBox*> ( "extractAfterEnabled" );
        QVERIFY ( named && remember && after && enable );
        QVERIFY ( named->isChecked () && !remember->isChecked () );
        QVERIFY ( !after->isEnabled () && !enable->isChecked () );
        QCOMPARE ( after->currentIndex (), 0 );
        QCOMPARE ( after->itemText ( 0 ), "删除压缩文件" );
        QCOMPARE ( after->itemText ( 1 ), "退出程序" );
        QCOMPARE ( after->itemText ( 2 ), "删除压缩文件并退出" );
        dialog.findChild<QComboBox*> ( "extractPath" )->setEditText ( target );
        shot ( &dialog, "single-destination" );
        dialog.findChild<QPushButton*> ( "extractStart" )->click ();
        QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
        QVERIFY ( !dialog.recycle && !dialog.quit );
        QCOMPARE ( dialog.request.destination, target + "/one-file" );
        QCOMPARE ( engine.extract ( archive, dialog.request ).written, 1 );
        QFile result ( target + "/one-file/示例.txt" );
        QVERIFY ( result.open ( QIODevice::ReadOnly ) );
        QCOMPARE ( result.readAll (), original );
        QVERIFY ( QFileInfo::exists ( pack.path ) );
    }
    void zipMetadataColumn ()
    {
        const auto ini = temp.filePath ( "extra-column.ini" );
        Pack       pack{ temp.filePath ( "extra-column.zip" ), { fixture + "/资料/示例.txt" } };
        pack.forceZip64   = true;
        pack.unicodeExtra = true;
        Engine     engine;
        const auto archive = engine.open ( engine.create ( pack ) );
        for ( int pass : { 0, 1 } )
        {
            Options   prefs ( ini );
            Navigator nav ( prefs );
            nav.resize ( 820, 420 );
            nav.display ( &archive );
            nav.show ();
            auto* table = nav.findChild<QTableView*> ( "fileTable" );
            QVERIFY ( table && table->model ()->columnCount () == 13 );
            QTRY_VERIFY ( table->isVisible () );
            auto* m = table->model ();
            QCOMPARE ( m->headerData ( 12, Qt::Horizontal ).toString (), "附加信息" );
            QCOMPARE ( m->headerData ( 11, Qt::Horizontal ).toString (), "扩展名" );
            QCOMPARE ( table->isColumnHidden ( 12 ), !pass );
            if ( !pass )
            {
                QMenu menu;
                nav.fillColumnMenu ( &menu );
                for ( auto* entry : menu.actions () )
                    if ( entry->text () == "附加信息" )
                        entry->trigger ();
            }
            QVERIFY ( !table->isColumnHidden ( 12 ) && table->isColumnHidden ( 11 ) );
            QCOMPARE ( table->columnWidth ( 12 ), pass ? 243 : 100 );
            table->setColumnWidth ( 12, 243 );
            const auto info = m->index ( 0, 12 ).data ().toString ();
            QVERIFY2 (
                info.contains ( "ZIP64" ) && info.contains ( "NTFS" ) && info.contains ( "UTF-8" ),
                qPrintable ( info )
            );
            if ( pass )
            {
                table->horizontalScrollBar ()->setValue ( table->horizontalScrollBar ()->maximum () );
                shot ( &nav, "additional-info" );
            }
        }
    }
#ifdef Q_OS_WIN
    void readSharingAndComment ()
    {
        const auto ini     = temp.filePath ( "read-share.ini" );
        const auto archive = temp.filePath ( "share-comment.zip" );
        QVERIFY ( QFile::copy ( sample, archive ) );
        auto mayDelete = [ & ]
        {
            // Query access only. Do not mark the file for deletion or move it.
            const auto path = QDir::toNativeSeparators ( archive );
            const auto h    = CreateFileW (
                reinterpret_cast<LPCWSTR> ( path.utf16 () ),
                DELETE,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            if ( h == INVALID_HANDLE_VALUE )
                return GetLastError () == ERROR_SHARING_VIOLATION ? 0 : -1;
            CloseHandle ( h );
            return 1;
        };
        QCOMPARE ( mayDelete (), 1 );
        Options prefs ( ini );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "legacyUnrelated", 21 );
        prefs.sync ();
        Window session ( ini );
        session.show ();
        session.launch ( { "--browse", archive } );
        QCOMPARE ( session.current ().path, archive );
        QCOMPARE ( mayDelete (), 0 );
        for ( bool unicode : { true, false } )
        {
            bool          seen   = false;
            const QString value  = unicode ? "编码测试" : "本地文本";
            auto          prompt = onModal (
                [ & ]
                {
                    auto* d = modal ( "archiveCommentEditor" );
                    QVERIFY ( d );
                    auto* text    = d->findChild<QTextEdit*> ( "commentText" );
                    auto* enabled = d->findChild<QCheckBox*> ( "commentUtf8" );
                    QVERIFY ( text && enabled );
                    QCOMPARE ( enabled->isChecked (), !unicode );
                    enabled->click ();
                    text->setPlainText ( value );
                    if ( unicode )
                        shot ( d, "comment-encoding" );
                    seen = true;
                    d->findChild<QPushButton*> ( "saveComment" )->click ();
                }
            );
            session.findChild<QAction*> ( "act-commentEdit" )->trigger ();
            QVERIFY ( seen );
            QCOMPARE ( session.current ().comment, value );
            QCOMPARE ( mayDelete (), 0 );
            QFile f ( archive );
            QVERIFY ( f.open ( QIODevice::ReadOnly ) );
            const auto local  = value.toLocal8Bit ();
            const auto system = QString::fromLocal8Bit ( local ) == value && !local.isValidUtf8 ();
            QVERIFY ( f.readAll ().endsWith ( unicode || !system ? value.toUtf8 () : local ) );
        }
        for ( bool allow : { true, false } )
        {
            bool visited = false;
            auto prompt  = onModal (
                [ & ]
                {
                    auto* d = modal ( "settingsDialog" );
                    QVERIFY ( d );
                    d->findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 7 );
                    auto* share = d->findChild<QCheckBox*> ( "opt-shareDelete" );
                    auto* paths = d->findChild<QCheckBox*> ( "opt-longPaths" );
                    QVERIFY ( share && paths );
                    QCOMPARE ( share->isChecked (), !allow );
                    QCOMPARE ( paths->isChecked (), allow );
                    share->click ();
                    paths->click ();
                    if ( allow )
                        shot ( d, "open-archive-sharing" );
                    visited = true;
                    d->findChild<QPushButton*> ( "settingsOk" )->click ();
                }
            );
            session.findChild<QAction*> ( "act-settings" )->trigger ();
            QVERIFY ( visited );
            QCOMPARE ( mayDelete (), allow ? 1 : 0 );
            prefs.sync ();
            Engine reader;
            configure ( reader, prefs );
            QCOMPARE ( reader.longPaths, !allow );
            QCOMPARE ( prefs.number ( "legacyUnrelated" ), 21 );
            QVERIFY ( prefs.enabled ( "bandizipShortcuts" ) );
        }
        session.findChild<QAction*> ( "act-close" )->trigger ();
        QCOMPARE ( mayDelete (), 1 );
        QVERIFY ( QFile::exists ( archive ) );
    }
    void taskPriority ()
    {
        Options    prefs ( temp.filePath ( "priority.ini" ) );
        const auto original = GetPriorityClass ( GetCurrentProcess () );
        QVERIFY ( original != 0 );
        for ( bool click : { true, false } )
        {
            QSemaphore release;
            bool       seen = false;
            QTimer::singleShot (
                370,
                this,
                [ & ]
                {
                    auto* d   = window->findChild<QDialog*> ( "jobDialog" );
                    auto* low = d ? d->findChild<QCheckBox*> ( "jobLowPriority" ) : nullptr;
                    if ( !d || !d->isVisible () || !low )
                    {
                        release.release ();
                        return;
                    }
                    const auto active =
                        original == NORMAL_PRIORITY_CLASS ? DWORD ( BELOW_NORMAL_PRIORITY_CLASS ) : original;
                    const auto initial = GetPriorityClass ( GetCurrentProcess () );
                    seen               = low->isChecked () == !click && initial == ( click ? original : active );
                    if ( click )
                        low->click ();
                    const auto current = GetPriorityClass ( GetCurrentProcess () );
                    qInfo () << "Priority at start" << original << "before click" << initial << "during job" << current;
                    seen = seen && current == active;
                    if ( click )
                        shot ( d, "task-priority" );
                    release.release ();
                }
            );
            QVERIFY ( runJob (
                window.get (),
                prefs,
                "正在解压",
                [ & ] ( Engine& )
                {
                    release.tryAcquire ( 1, 4000 );
                }
            ) );
            QVERIFY ( seen && prefs.enabled ( "lowProcessPriority" ) );
            QCOMPARE ( GetPriorityClass ( GetCurrentProcess () ), original );
        }
    }
#endif
    void cancelProtectedActions ()
    {
        const auto ini   = temp.filePath ( "guard.ini" );
        const auto cache = temp.filePath ( "guard cache" );
        QVERIFY ( QDir ().mkpath ( cache ) );
        Options prefs ( ini );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "customTemp", true );
        prefs.set ( "temporaryRoot", cache );
        QVERIFY ( prefs.sync () );
        Pack plan;
        plan.path = temp.filePath ( "仅取消.zip" );
        for ( const auto* name : { "note.txt", "media.mp4", "inactive.exe" } )
        {
            QFile placeholder ( temp.filePath ( name ) );
            QVERIFY ( placeholder.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) );
            QCOMPARE ( placeholder.write ( original ), original.size () );
            plan.inputs.append ( placeholder.fileName () );
        }
        try
        {
            Engine ().create ( plan );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        QFile input ( plan.path );
        QVERIFY ( input.open ( QIODevice::ReadOnly ) );
        const auto before = input.readAll ();
        input.close ();
        externalFile.clear ();
        QDesktopServices::setUrlHandler ( "file", this, "openFixture" );
        const auto cleanup = qScopeGuard (
            []
            {
                QDesktopServices::unsetUrlHandler ( "file" );
            }
        );
        Window session ( ini );
        session.show ();
        session.launch ( { "--browse", plan.path } );
        QCOMPARE ( session.current ().path, plan.path );
        auto* nav      = session.findChild<Navigator*> ();
        auto* external = session.findChild<QAction*> ( "act-external" );
        QVERIFY ( nav && external );
        auto cancel = [ & ] (
                          const QString&        title,
                          const QString&        text,
                          const QString&        command,
                          const QString&        picture,
                          Qt::KeyboardModifiers mods = {}
                      )
        {
            session.activateWindow ();
            QTRY_VERIFY ( session.isActiveWindow () );
            bool seen  = false;
            auto watch = onModal (
                [ & ]
                {
                    auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                    QVERIFY ( box && box->defaultButton () );
                    QCOMPARE ( box->windowTitle (), title );
                    QCOMPARE ( box->buttonRole ( box->defaultButton () ), QMessageBox::RejectRole );
                    QVERIFY ( box->text ().contains ( text ) );
                    if ( mods.testFlag ( Qt::ControlModifier ) )
                        QVERIFY ( box->text ().contains ( QDir::toNativeSeparators ( plan.path ) ) );
                    bool found = false;
                    for ( auto* b : box->buttons () )
                        if ( box->buttonRole ( b ) == QMessageBox::AcceptRole && b->text () == command )
                            found = true;
                    QVERIFY ( found );
                    QVERIFY ( externalFile.isEmpty () && QDir ( cache ).isEmpty () );
                    shot ( box, picture );
                    seen = true;
                    QTest::mouseClick ( box->defaultButton (), Qt::LeftButton );
                }
            );
            if ( picture.startsWith ( "view-" ) )
                external->trigger ();
            else
                QTest::keyClick ( &session, Qt::Key_Delete, mods );
            QVERIFY ( seen );
            QCOMPARE ( session.current ().path, plan.path );
            QVERIFY ( externalFile.isEmpty () && QDir ( cache ).isEmpty () );
            QVERIFY ( input.open ( QIODevice::ReadOnly ) );
            QCOMPARE ( input.readAll (), before );
            input.close ();
        };
        cancel ( "删除压缩文件", "移至回收站", "移至回收站", "trash-cancel", Qt::ControlModifier );
        cancel (
            "永久删除压缩文件",
            "不经过回收站",
            "永久删除",
            "delete-cancel",
            Qt::ControlModifier | Qt::ShiftModifier
        );
        nav->selectPath ( "note.txt" );
        QCOMPARE ( nav->selection (), QStringList{ "note.txt" } );
        cancel ( "删除文件", "删除 1 个项目", "删除", "member-cancel" );
        QVERIFY ( external->isEnabled () );
        cancel ( "打开外部文档", "note.txt", "打开副本", "view-document" );
        nav->selectPath ( "media.mp4" );
        QVERIFY ( external->isEnabled () );
        cancel ( "打开文件", "media.mp4", "打开", "view-media" );
        nav->selectPath ( "inactive.exe" );
        QCOMPARE ( nav->selection (), QStringList{ "inactive.exe" } );
        QVERIFY ( !external->isEnabled () );
        QVERIFY ( externalFile.isEmpty () && QDir ( cache ).isEmpty () );
        QCOMPARE ( session.current ().files, 3 );
    }
    void commentCodepages ()
    {
        const auto ini = temp.filePath ( "comment-pages.ini" );
        Options    prefs ( ini );
        prefs.set ( "comment", true );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "codeIndex", codePages ().indexOf ( 936 ) );
        QVERIFY ( prefs.sync () );
        const auto comment = QByteArray::fromHex ( "8381838282c693fa967b8cea" ) + "\nsecond line";
        const auto source  = temp.filePath ( "page.txt" );
        QVERIFY ( QFile::copy ( fixture + "/资料/示例.txt", source ) );
        Pack plan{ temp.filePath ( "comment-test.zip" ), { source } };
        plan.comment = QString ( comment.size (), QChar ( 'a' ) );
        try
        {
            Engine ().create ( plan );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
        QFile output ( plan.path );
        QVERIFY ( output.open ( QIODevice::ReadWrite ) && output.seek ( output.size () - comment.size () ) );
        QCOMPARE ( output.write ( comment ), comment.size () );
        output.close ();
        Window session ( ini );
        session.show ();
        session.launch ( { "--browse", plan.path } );
        auto*  note  = session.findChild<QTextEdit*> ( "archiveComment" );
        QMenu* pages = nullptr;
        for ( auto* menu : session.findChildren<QMenu*> () )
            if ( menu->title () == "代码页" )
                pages = menu;
        QVERIFY ( pages && note && note->isVisible () );
        QCOMPARE ( session.current ().codepage, 936 );
        const auto    old      = note->toPlainText ();
        const QString expected = "メモと日本語\nsecond line";
        QVERIFY ( old != expected && old.endsWith ( "second line" ) );
        for ( int cp : { 932, 936, 932 } )
        {
            pages->aboutToShow ();
            auto* action = pages->actions ().value ( codePages ().indexOf ( cp ) );
            QVERIFY ( action );
            action->trigger ();
            QCOMPARE ( session.current ().codepage, cp );
            QCOMPARE ( note->toPlainText (), cp == 932 ? expected : old );
            QCOMPARE ( session.current ().entry ( "page.txt" ).size, original.size () );
        }
        shot ( &session, "comment-read" );
        QCOMPARE ( prefs.number ( "codeIndex" ), codePages ().indexOf ( 936 ) );
    }
    void suggestedArchiveFolder ()
    {
        const auto dir = temp.filePath ( "源目录 带空格" );
        QVERIFY ( QDir ().mkpath ( dir ) );
        const auto input = dir + "/资料.txt";
        QVERIFY ( QFile::copy ( fixture + "/资料/示例.txt", input ) );
        const auto ini = temp.filePath ( "auto-destination.ini" );
        {
            Options options ( ini );
            options.set ( "rememberPackFolder", true );
            options.set ( "lastPackFolder", QCoreApplication::applicationDirPath () );
            options.set ( "format", "zip" );
        }
        Window session ( ini );
        session.show ();
        bool checked = false;
        auto prompt  = onModal (
            [ & ]
            {
                auto* dialog = modal ( "packDialog" );
                QVERIFY ( dialog );
                auto* path = dialog->findChild<QLineEdit*> ( "packPath" );
                QVERIFY ( path );
                QCOMPARE ( QDir::fromNativeSeparators ( path->text () ), dir + "/资料.zip" );
                path->selectAll ();
                QTest::keyClicks ( path, "renamed" );
                checked = true;
                QTest::mouseClick ( dialog->findChild<QPushButton*> ( "packStart" ), Qt::LeftButton );
            }
        );
        session.launch ( { "--pack", input } );
        QVERIFY ( checked );
        QCOMPARE ( session.current ().path, dir + "/renamed.zip" );
        QVERIFY ( QFileInfo::exists ( dir + "/renamed.zip" ) );
        QCOMPARE ( session.current ().entries.size (), 1 );
        QCOMPARE ( session.current ().entries.first ().name (), "资料.txt" );
    }

    void typedArchiveDestination ()
    {
        const auto dir = temp.filePath ( "归档目标" );
        QVERIFY ( QDir ().mkpath ( dir ) );
        const auto input = fixture + "/资料/示例.txt";
        Options    options ( temp.filePath ( "typed-destination.ini" ) );
        options.set ( "format", "zip" );
        options.set ( "rememberPackFolder", true );
        for ( int mode = 0; mode < 5; ++mode )
        {
            options.set ( "lastPackFolder", mode == 2 ? dir : QString () );
            options.set ( "packDirectory", mode == 3 ? dir : QString () );
            PackDialog dialog ( window.get (), options );
            dialog.show ();
            auto* path = dialog.findChild<QLineEdit*> ( "packPath" );
            auto* fmt  = dialog.findChild<QComboBox*> ( "packFormat" );
            auto* ok   = dialog.findChild<QPushButton*> ( "packStart" );
            QVERIFY ( path && fmt && ok );
            QMimeData data;
            data.setUrls ( { QUrl::fromLocalFile ( input ) } );
            QDragEnterEvent enter ( QPoint ( 6, 6 ), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier );
            QApplication::sendEvent ( &dialog, &enter );
            QVERIFY ( enter.isAccepted () );
            QDropEvent drop ( QPointF ( 6, 6 ), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier );
            QApplication::sendEvent ( &dialog, &drop );
            QVERIFY ( drop.isAccepted () );
            const auto file = mode == 1 ? QStringLiteral ( "子目录/自定义" ) : QStringLiteral ( "自定义" );
            path->setText ( QDir::toNativeSeparators ( mode == 4 ? dir + "/" + file : file ) );
            path->textEdited ( path->text () );
            fmt->setCurrentIndex ( fmt->findData ( "7z" ) );
            ok->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
            QCOMPARE ( dialog.plans.size (), 1 );
            const auto expected = mode < 2 ? QFileInfo ( input ).absolutePath () : dir;
            QCOMPARE ( dialog.plans.first ().path, expected + "/" + file + ".7z" );
        }
    }

    void splitAndEncryptedDestinations ()
    {
        const auto ini = temp.filePath ( "pack-folders.ini" );
        Options    prefs ( ini );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "legacyUnrelated", 42 );
        prefs.set ( "level", 0 );
        const QStringList roots{
            temp.filePath ( "普通 目录" ),
            temp.filePath ( "分卷 目录" ),
            temp.filePath ( "加密 目录" ),
            temp.filePath ( "手选 目录" )
        };
        for ( const auto& root : roots )
            QVERIFY ( QDir ().mkpath ( root ) );
        const auto payload = original.repeated ( 96000 );
        const auto secret  = QUuid::createUuid ().toString ( QUuid::WithoutBraces );
        for ( int mode = 0; mode != 6; ++mode )
        {
            const bool split     = mode == 0 || mode == 2 || mode >= 4;
            const bool encrypted = mode == 0 || mode >= 3;
            const int  dest      = mode < 2 ? 0 : ( mode == 2 ? 1 : ( mode == 5 ? 3 : 2 ) );
            if ( mode <= 1 )
            {
                SettingsDialog settings ( window.get (), prefs, 4 );
                settings.show ();
                auto* standard = settings.findChild<QLineEdit*> ( "opt-packDirectory" );
                auto* multi    = settings.findChild<QLineEdit*> ( "opt-packSplitDirectory" );
                auto* secured  = settings.findChild<QLineEdit*> ( "opt-packEncryptedDirectory" );
                QVERIFY ( standard && multi && secured && multi->text ().isEmpty () && secured->text ().isEmpty () );
                standard->setText ( roots.first () );
                if ( mode )
                {
                    multi->setText ( roots[ 1 ] );
                    secured->setText ( roots[ 2 ] );
                    secured->setFocus ();
                    QTRY_VERIFY ( secured->isVisible () );
                    for ( auto* pane : settings.findChildren<QScrollArea*> () )
                        if ( pane->isAncestorOf ( secured ) )
                            pane->verticalScrollBar ()->setValue ( pane->verticalScrollBar ()->maximum () );
                    shot ( &settings, "pack-directories" );
                }
                settings.findChild<QPushButton*> ( "settingsOk" )->click ();
                QCOMPARE ( settings.result (), int ( QDialog::Accepted ) );
            }
            const auto src = temp.filePath ( QString ( "source-%1.bin" ).arg ( mode ) );
            QFile      file ( src );
            QVERIFY ( file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) );
            QCOMPARE ( file.write ( payload ), payload.size () );
            file.close ();
            PackDialog dialog ( window.get (), prefs, { src } );
            dialog.show ();
            auto* output   = dialog.findChild<QLineEdit*> ( "packPath" );
            auto* volume   = dialog.findChild<QComboBox*> ( "packVolume" );
            auto* password = dialog.findChild<QPushButton*> ( "packPassword" );
            QVERIFY ( output && volume && password );
            const auto folder = [ output ]
            {
                return QFileInfo ( QDir::fromNativeSeparators ( output->text () ) ).absolutePath ();
            };
            QCOMPARE ( folder (), roots.first () );
            if ( mode == 5 )
            {
                const auto path = QDir ( roots[ 3 ] ).filePath ( "manual.zip" );
                output->setText ( QDir::toNativeSeparators ( path ) );
                output->textEdited ( output->text () );
            }
            if ( split )
            {
                volume->setCurrentIndex ( volume->findText ( "1 MB" ) );
                if ( mode == 2 )
                {
                    QCOMPARE ( folder (), roots[ 1 ] );
                    volume->setCurrentIndex ( 0 );
                    QCOMPARE ( folder (), roots.first () );
                    volume->setEditText ( "1 MiB" );
                }
            }
            if ( encrypted )
            {
                bool entered = false;
                auto answer  = onModal (
                    [ & ]
                    {
                        auto* prompt = modal ( "passwordDialog" );
                        QVERIFY ( prompt );
                        prompt->findChild<QLineEdit*> ( "password" )->setText ( secret );
                        prompt->findChild<QLineEdit*> ( "confirmPassword" )->setText ( secret );
                        for ( auto* ok : prompt->findChildren<QPushButton*> () )
                            if ( ok->text () == "确定" )
                            {
                                entered = true;
                                ok->click ();
                                return;
                            }
                    }
                );
                password->click ();
                QVERIFY ( entered );
            }
            QCOMPARE ( folder (), roots[ dest ] );
            dialog.findChild<QPushButton*> ( "packStart" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
            const auto plan = dialog.plans.constFirst ();
            QCOMPARE ( QFileInfo ( plan.path ).absolutePath (), roots[ dest ] );
            QCOMPARE ( !plan.password.isEmpty (), encrypted );
            QCOMPARE ( plan.volumeMiB, int ( split ) );
            try
            {
                Engine engine;
                configure ( engine, prefs );
                const auto archive = engine.open ( engine.create ( plan ), plan.password );
                QCOMPARE ( QFileInfo ( archive.path ).absolutePath (), roots[ dest ] );
                QCOMPARE ( archive.encrypted, encrypted );
                QCOMPARE ( archive.volumes > 1, split );
                QCOMPARE ( engine.preview ( archive, QFileInfo ( src ).fileName (), plan.password ), payload );
                qInfo () << "verified destination" << dest << "split" << archive.volumes << "encrypted"
                         << archive.encrypted;
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
            QVERIFY ( file.open ( QIODevice::ReadOnly ) );
            QCOMPARE ( file.readAll (), payload );
        }
        QVERIFY ( prefs.sync () );
        Options restored ( ini );
        QCOMPARE ( restored.get ( "packDirectory" ).toString (), roots[ 0 ] );
        QCOMPARE ( restored.get ( "packSplitDirectory" ).toString (), roots[ 1 ] );
        QCOMPARE ( restored.get ( "packEncryptedDirectory" ).toString (), roots[ 2 ] );
        QCOMPARE ( restored.number ( "legacyUnrelated" ), 42 );
        QVERIFY ( restored.enabled ( "bandizipShortcuts" ) );
        QFile file ( ini );
        QVERIFY ( file.open ( QIODevice::ReadOnly ) && !file.readAll ().contains ( secret.toUtf8 () ) );
    }
#ifdef Q_OS_WIN
    void childExitCleanup ()
    {
        const auto editor = QCoreApplication::applicationDirPath () + "/zip_test_editor.exe";
        QVERIFY ( QFileInfo::exists ( editor ) );
        for ( int mode : { 0, 1, 2 } )
        {
            const bool changed = mode == 1, early = mode == 2;
            const auto name  = early   ? QString ( "提前关闭.txt" )
                             : changed ? QString ( "修改副本.txt" )
                                       : QString ( "查看副本.txt" );
            const auto cache = temp.filePath ( "单独进程 " + name );
            const auto ini   = temp.filePath ( name + ".ini" );
            QVERIFY ( QDir ().mkpath ( cache ) );
            Options prefs ( ini );
            prefs.set ( "bandizipShortcuts", true );
            prefs.set ( "customTemp", true );
            prefs.set ( "temporaryRoot", cache );
            {
                SettingsDialog settings ( window.get (), prefs, 7 );
                settings.show ();
                auto* option = settings.findChild<QCheckBox*> ( "opt-deleteTempOnExit" );
                QVERIFY ( option && !option->isChecked () );
                option->click ();
                settings.findChild<QPushButton*> ( "settingsOk" )->click ();
                QCOMPARE ( settings.result (), int ( QDialog::Accepted ) );
            }
            QVERIFY ( Options ( ini ).enabled ( "deleteTempOnExit" ) );
            const QByteArray original = "AstraZip fixture v1\n";
            QFile            input ( temp.filePath ( name ) );
            QVERIFY ( input.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) );
            QCOMPARE ( input.write ( original ), original.size () );
            input.close ();
            Pack plan{ temp.filePath ( name + ".zip" ), { input.fileName () } };
            try
            {
                Engine ().create ( plan );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
            QVERIFY ( qputenv ( "ASTRAZIP_TEST_VIEWER_ROOT", cache.toUtf8 ().toHex () ) );
            const auto reset = qScopeGuard (
                []
                {
                    qunsetenv ( "ASTRAZIP_TEST_VIEWER_ROOT" );
                }
            );
            Window session ( ini, editor );
            session.show ();
            session.launch ( { "--browse", plan.path } );
            session.findChild<Navigator*> ()->selectPath ( name );
            auto* open = session.findChild<QAction*> ( "act-external" );
            QVERIFY ( open && open->isEnabled () );
            bool          consent = false, held = false, sawUpdate = false, kept = false, timedOut = false;
            QString       copy;
            QElapsedTimer clock;
            clock.start ();
            QTimer observe;
            connect (
                &observe,
                &QTimer::timeout,
                this,
                [ & ]
                {
                    auto* w = QApplication::activeModalWidget ();
                    if ( !w || !w->isVisible () || w->objectName () == "jobDialog" )
                        return;
                    if ( clock.elapsed () > 11000 )
                    {
                        timedOut = true;
                        w->close ();
                        return;
                    }
                    if ( auto* box = qobject_cast<QMessageBox*> ( w ) )
                    {
                        if ( box->windowTitle () != "打开外部文档" || consent )
                        {
                            box->reject ();
                            return;
                        }
                        for ( auto* action : box->buttons () )
                            if ( box->buttonRole ( action ) == QMessageBox::AcceptRole
                                 && action->text () == "打开副本" )
                            {
                                consent = true;
                                action->click ();
                                return;
                            }
                        box->reject ();
                        return;
                    }
                    if ( w->windowTitle () == "已保留文档副本" )
                    {
                        kept = true;
                        if ( early )
                        {
                            QVERIFY ( QFileInfo::exists ( copy ) && !QFileInfo::exists ( cache + "/finished" ) );
                            QFile resume ( cache + "/release" );
                            QVERIFY ( resume.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) );
                        }
                        w->close ();
                        return;
                    }
                    if ( w->objectName () != "externalEdit" )
                        return;
                    if ( !held && QFileInfo::exists ( cache + "/started" ) )
                    {
                        const auto folders =
                            QDir ( cache ).entryList ( { "AstraZip-*" }, QDir::Dirs | QDir::NoDotAndDotDot );
                        QCOMPARE ( folders.size (), 1 );
                        copy = cache + "/" + folders.first () + "/" + name;
                        QFile current ( copy );
                        QVERIFY ( current.open ( QIODevice::ReadOnly ) );
                        QCOMPARE ( current.readAll (), original );
                        current.close ();
                        held = true;
                        if ( early )
                        {
                            w->findChild<QPushButton*> ( "editCancel" )->click ();
                            return;
                        }
                        if ( !changed )
                            shot ( w, "child-alive" );
                        QFile resume ( cache + "/release" );
                        QVERIFY ( resume.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) );
                    }
                    if ( changed && held && QFileInfo::exists ( cache + "/finished" )
                         && w->findChild<QPushButton*> ( "editUpdate" )->isEnabled () )
                    {
                        sawUpdate = true;
                        shot ( w, "child-changed" );
                        w->findChild<QPushButton*> ( "editCancel" )->click ();
                    }
                }
            );
            observe.start ( 35 );
            open->trigger ();
            observe.stop ();
            QVERIFY ( !timedOut );
            QVERIFY ( consent );
            QVERIFY ( held );
            QTRY_VERIFY_WITH_TIMEOUT ( QFileInfo::exists ( cache + "/finished" ), 2000 );
            QCOMPARE ( changed, sawUpdate );
            QCOMPARE ( changed || early, kept );
            QCOMPARE ( QFileInfo::exists ( copy ), changed || early );
            if ( changed || early )
            {
                QFile retained ( copy );
                QVERIFY ( retained.open ( QIODevice::ReadOnly ) );
                QCOMPARE ( retained.readAll (), early ? original : QByteArray ( "AstraZip fixture v2\n" ) );
            }
            else
                QVERIFY ( !QFileInfo ( copy ).dir ().exists () );
            QCOMPARE ( Engine ().preview ( session.current (), name ), original );
            QVERIFY ( input.open ( QIODevice::ReadOnly ) );
            QCOMPARE ( input.readAll (), original );
            QVERIFY ( Options ( ini ).enabled ( "bandizipShortcuts" ) );
            qInfo () << "child exit, changed" << changed << "early close" << early << "copy retained" << kept
                     << "elapsed ms" << clock.elapsed ();
        }
    }
#endif
    void commentRendering ()
    {
        const auto ini  = temp.filePath ( "render-comment.ini" );
        const auto path = temp.filePath ( "render-comment.zip" );
        QVERIFY ( QFile::copy ( sample, path ) );
        Options prefs ( ini );
        prefs.set ( "comment", true );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "legacyUnrelated", 52 );
        QVERIFY ( prefs.sync () );
        Window session ( ini );
        session.show ();
        session.launch ( { "--browse", path } );
        QString saved;
        for ( int pass = 0; pass < 3; ++pass )
        {
            const bool plain = pass == 1;
            if ( pass )
            {
                bool toggled = false;
                auto prompt  = onModal (
                    [ & ]
                    {
                        auto* d = modal ( "settingsDialog" );
                        QVERIFY ( d );
                        d->findChild<QListWidget*> ( "settingsNav" )->setCurrentRow ( 7 );
                        auto* option = d->findChild<QCheckBox*> ( "opt-disableRichEdit" );
                        QVERIFY ( option && option->isChecked () != plain );
                        option->click ();
                        if ( plain )
                        {
                            for ( auto* pane : d->findChildren<QScrollArea*> () )
                                if ( pane->isAncestorOf ( option ) )
                                    pane->ensureWidgetVisible ( option );
                            shot ( d, "disable-rich" );
                        }
                        toggled = true;
                        d->findChild<QPushButton*> ( "settingsOk" )->click ();
                    }
                );
                session.findChild<QAction*> ( "act-settings" )->trigger ();
                QVERIFY ( toggled );
            }
            auto* simple = session.findChild<QPlainTextEdit*> ( "archiveComment" );
            auto* rich   = session.findChild<QTextEdit*> ( "archiveComment" );
            QCOMPARE ( bool ( simple ), plain );
            QCOMPARE ( bool ( rich ), !plain );
            auto displayed = [ & ]
            {
                return plain ? simple->toPlainText () : rich->toPlainText ();
            };
            QCOMPARE ( displayed (), saved );
            const QString value  = QString ( "<b>原样保留</b> & # %1\n第二行 🙂" ).arg ( pass );
            bool          edited = false;
            auto          prompt = onModal (
                [ & ]
                {
                    auto* d = modal ( "archiveCommentEditor" );
                    QVERIFY ( d );
                    auto* editor    = d->findChild<QPlainTextEdit*> ( "commentText" );
                    auto* formatted = d->findChild<QTextEdit*> ( "commentText" );
                    QCOMPARE ( bool ( editor ), plain );
                    QCOMPARE ( bool ( formatted ), !plain );
                    if ( plain )
                        editor->setPlainText ( value );
                    else
                        formatted->setPlainText ( value );
                    edited = true;
                    d->findChild<QPushButton*> ( "saveComment" )->click ();
                }
            );
            session.findChild<QAction*> ( "act-commentEdit" )->trigger ();
            QVERIFY ( edited );
            QCOMPARE ( displayed (), value );
            saved = value;
            QCOMPARE ( Engine ().open ( path ).comment, saved );
            QCOMPARE ( Options ( ini ).enabled ( "disableRichEdit" ), plain );
            qInfo () << "comment panel and editor" << ( plain ? "QPlainTextEdit" : "QTextEdit" );
        }
        QCOMPARE ( Options ( ini ).number ( "legacyUnrelated" ), 52 );
        QVERIFY ( Options ( ini ).enabled ( "bandizipShortcuts" ) );
    }
    void checksumFiles ()
    {
        const auto ini = temp.filePath ( "digest-list.ini" );
        Window     session ( ini );
        session.show ();
        const auto        note = fixture + "/资料/示例.txt";
        const QStringList paths{ sample, note };
        for ( const bool dropped : { true, false } )
        {
            bool checked = false;
            auto prompt  = onModal (
                [ & ]
                {
                    auto* d = modal ( "fileDigestDialog" );
                    QVERIFY ( d );
                    auto* table  = d->findChild<QTableView*> ( "fileDigests" );
                    auto* find   = d->findChild<QLineEdit*> ( "digestFind" );
                    auto* status = d->findChild<QLabel*> ( "digestStatus" );
                    QVERIFY ( table && find && status );
                    auto* model = table->model ();
                    QVERIFY ( model && table->isColumnHidden ( 1 ) );
                    if ( dropped )
                    {
                        QCOMPARE ( model->rowCount (), 0 );
                        QVERIFY ( status->text ().contains ( "拖入" ) );
                        shot ( d, "empty-checksum" );
                        QMimeData data;
                        data.setUrls ( { QUrl::fromLocalFile ( sample ), QUrl::fromLocalFile ( note ) } );
                        QDragEnterEvent enter ( { 50, 102 }, Qt::CopyAction, &data, Qt::LeftButton, {} );
                        QApplication::sendEvent ( d, &enter );
                        QVERIFY ( enter.isAccepted () );
                        QDropEvent drop ( { 50, 102 }, Qt::CopyAction, &data, Qt::LeftButton, {} );
                        QApplication::sendEvent ( d, &drop );
                        QVERIFY ( drop.isAccepted () );
                    }
                    QCOMPARE ( model->rowCount (), 2 );
                    const QStringList fields{ "CRC32", "SHA-1", "SHA-256", "MD5" };
                    for ( int col = 2; col < 6; ++col )
                    {
                        QCOMPARE ( model->headerData ( col, Qt::Horizontal ).toString (), fields[ col - 2 ] );
                        QVERIFY ( !table->isColumnHidden ( col ) );
                    }
                    QSet<QString> seen;
                    for ( int row = 0; row < 2; ++row )
                    {
                        auto cell = [ & ] ( int c )
                        {
                            return model->index ( row, c ).data ().toString ();
                        };
                        const auto file = QDir::fromNativeSeparators ( cell ( 0 ) );
                        QVERIFY ( paths.contains ( file ) && !seen.contains ( file ) );
                        seen.insert ( file );
                        QFile raw ( file );
                        QVERIFY ( raw.open ( QIODevice::ReadOnly ) );
                        QCOMPARE ( cell ( 1 ).toLongLong (), raw.size () );
                        const auto bytes = raw.readAll ();
                        QCOMPARE ( cell ( 2 ), Engine ().hash ( file ).crc32.toLower () );
                        QCOMPARE (
                            cell ( 3 ),
                            QString::fromLatin1 (
                                QCryptographicHash::hash ( bytes, QCryptographicHash::Sha1 ).toHex ()
                            )
                        );
                        QCOMPARE (
                            cell ( 4 ),
                            QString::fromLatin1 (
                                QCryptographicHash::hash ( bytes, QCryptographicHash::Sha256 ).toHex ()
                            )
                        );
                        QCOMPARE (
                            cell ( 5 ),
                            QString::fromLatin1 ( QCryptographicHash::hash ( bytes, QCryptographicHash::Md5 ).toHex () )
                        );
                    }
                    find->setText ( "示例.txt" );
                    QCOMPARE ( model->rowCount (), 1 );
                    find->clear ();
                    QCOMPARE ( model->rowCount (), 2 );
                    if ( dropped )
                    {
                        QMimeData single;
                        single.setUrls ( { QUrl::fromLocalFile ( sample ) } );
                        QDragEnterEvent enter ( { 50, 102 }, Qt::CopyAction, &single, Qt::LeftButton, {} );
                        QApplication::sendEvent ( d, &enter );
                        QVERIFY ( enter.isAccepted () );
                        QDropEvent drop ( { 50, 102 }, Qt::CopyAction, &single, Qt::LeftButton, {} );
                        QApplication::sendEvent ( d, &drop );
                        QVERIFY ( drop.isAccepted () );
                        QCOMPARE ( model->rowCount (), 1 );
                        QCOMPARE ( QDir::fromNativeSeparators ( model->index ( 0, 0 ).data ().toString () ), sample );
                    }
                    else
                        shot ( d, "selected-files-checksum" );
                    checked = true;
                }
            );
            if ( dropped )
                session.findChild<QAction*> ( "act-hash" )->trigger ();
            else
                session.launch ( { "--checksum", sample, note } );
            QVERIFY ( checked );
        }
    }
    void visibleFormatChoices ()
    {
        const auto ini = temp.filePath ( "visible-formats.ini" );
        Options    prefs ( ini );
        prefs.set ( "compressionFormat", 3 );
        prefs.set ( "compressionFormat2", 0 );
        prefs.set ( "bandizipShortcuts", true );
        const auto        text = fixture + "/资料/示例.txt";
        const QStringList names{
            "zip",
            "7z",
            "zipx",
#ifdef Q_OS_WIN
            "exe",
#endif
            "tar",
            "tgz",
            "gz",
            "xz",
            "zpaq"
        };
        for ( const auto& suffix : names )
        {
            if ( suffix == "exe" )
                continue;
            PackDialog newArchive ( window.get (), prefs, { text } );
            auto*      format = newArchive.findChild<QComboBox*> ( "packFormat" );
            QVERIFY ( format );
            if ( suffix == "zip" )
            {
                QCOMPARE ( format->currentData ().toString (), suffix );
                for ( int i = 0; i < names.size (); ++i )
                    QCOMPARE ( format->itemData ( i ).toString (), names.at ( i ) );
            }
            format->setCurrentIndex ( format->findData ( suffix ) );
            newArchive.findChild<QPushButton*> ( "packStart" )->click ();
            QCOMPARE ( newArchive.result (), int ( QDialog::Accepted ) );
            QCOMPARE ( newArchive.plans.constFirst ().format, suffix );
            QVERIFY ( newArchive.plans.constFirst ().path.endsWith ( "." + suffix ) );
            PackDialog reopened ( window.get (), prefs, { text } );
            QCOMPARE ( reopened.findChild<QComboBox*> ( "packFormat" )->currentData ().toString (), suffix );
            SettingsDialog settings ( window.get (), prefs, 4 );
            QCOMPARE ( settings.findChild<QComboBox*> ( "opt-format" )->currentData ().toString (), suffix );
        }
        PackDialog custom ( window.get (), prefs, { text } );
        auto*      output = custom.findChild<QLineEdit*> ( "packPath" );
        auto*      format = custom.findChild<QComboBox*> ( "packFormat" );
        const auto stem   = temp.filePath ( "保留名字" );
        for ( const auto* compound : { "tar.gz", "tar.xz", "tar.bz2" } )
        {
            const auto path = QDir::toNativeSeparators ( stem + "." + compound );
            format->setCurrentIndex ( format->findData ( compound ) );
            output->setText ( path );
            output->textEdited ( path );
            format->setCurrentIndex ( format->findData ( "zip" ) );
            QCOMPARE ( QDir::fromNativeSeparators ( output->text () ), stem + ".zip" );
        }
        QCOMPARE ( prefs.number ( "compressionFormat" ), 3 );
        QCOMPARE ( prefs.number ( "compressionFormat2" ), 0 );
        QVERIFY ( prefs.enabled ( "bandizipShortcuts" ) );
    }
    void archiveChecksumScope ()
    {
        const auto ini = temp.filePath ( "archive-checksum.ini" );
        Window     session ( ini );
        session.show ();
        session.launch ( { "--browse", sample } );
        const auto& archive = session.current ();
        QCOMPARE ( archive.path, sample );
        QList<Entry> stored;
        QString      selected;
        for ( const auto& entry : archive.entries )
        {
            if ( !entry.synthetic )
                stored.append ( entry );
            if ( selected.isEmpty () && !entry.folder )
                selected = entry.path;
        }
        QVERIFY ( !selected.isEmpty () && stored.size () > 1 );
        auto* nav = session.findChild<Navigator*> ();
        QVERIFY ( nav );
        nav->selectPath ( selected );
        QCOMPARE ( nav->selection (), QStringList{ selected } );
        QFile file ( sample );
        QVERIFY ( file.open ( QIODevice::ReadOnly ) );
        const auto bytes = file.readAll ();
        file.close ();
        for ( int pass : { 0, 1 } )
        {
            bool seen  = false;
            auto watch = onModal (
                [ & ]
                {
                    auto* d = modal ( "memberDigestDialog" );
                    QVERIFY ( d );
                    auto* check  = d->findChild<QCheckBox*> ( "checksumArchiveFiles" );
                    auto* table  = d->findChild<QTableView*> ( "memberDigests" );
                    auto* filter = d->findChild<QLineEdit*> ( "digestFind" );
                    QVERIFY ( check && table && filter );
                    QCOMPARE ( check->isChecked (), bool ( pass ) );
                    auto* model = table->model ();
                    auto  cell  = [ & ] ( int row, int col )
                    {
                        return model->index ( row, col ).data ().toString ();
                    };
                    auto verify = [ & ] ( int row, const QByteArray& raw, const QString& crc )
                    {
                        QCOMPARE ( cell ( row, 1 ).toLongLong (), raw.size () );
                        QCOMPARE ( cell ( row, 2 ), crc.toLower () );
                        int i = 3;
                        for (
                            auto algo :
                            { QCryptographicHash::Sha1, QCryptographicHash::Sha256, QCryptographicHash::Md5 }
                        )
                            QCOMPARE (
                                cell ( row, i++ ),
                                QString::fromLatin1 ( QCryptographicHash::hash ( raw, algo ).toHex () )
                            );
                    };
                    QCOMPARE ( model->rowCount (), stored.size () + pass );
                    for ( int i = 0; i < stored.size (); ++i )
                    {
                        const auto& entry = stored[ i ];
                        const auto  path  = entry.path + ( entry.folder ? "/" : "" );
                        QCOMPARE ( QDir::fromNativeSeparators ( cell ( i + pass, 0 ) ), path );
                        if ( entry.folder )
                            QCOMPARE ( cell ( i + pass, 2 ), QString ( "-" ) );
                        else
                            verify ( i + pass, Engine ().preview ( archive, entry.path ), entry.crc );
                    }
                    if ( !pass )
                    {
                        shot ( d, "archive-members" );
                        check->click ();
                    }
                    QCOMPARE ( model->rowCount (), stored.size () + 1 );
                    QCOMPARE ( QDir::fromNativeSeparators ( cell ( 0, 0 ) ), sample );
                    verify ( 0, bytes, Engine ().hash ( sample ).crc32 );
                    if ( pass )
                    {
                        shot ( d, "archive-included" );
                        filter->setText ( QFileInfo ( sample ).fileName () );
                        QCOMPARE ( model->rowCount (), 1 );
                        check->click ();
                        QCOMPARE ( model->rowCount (), 0 );
                        filter->clear ();
                        QCOMPARE ( model->rowCount (), stored.size () );
                    }
                    seen = true;
                }
            );
            session.findChild<QAction*> ( "act-hash" )->trigger ();
            QVERIFY ( seen );
            watch.reset ();
            Options prefs ( ini );
            QCOMPARE ( prefs.enabled ( "checksumArchiveFiles" ), !pass );
            if ( !pass )
            {
                auto context = onModal (
                    [ & ]
                    {
                        auto* d = modal ( "memberDigestDialog" );
                        QVERIFY ( d && !d->findChild<QCheckBox*> ( "checksumArchiveFiles" ) );
                        auto* model = d->findChild<QTableView*> ( "memberDigests" )->model ();
                        QCOMPARE ( model->rowCount (), 1 );
                        QCOMPARE ( QDir::fromNativeSeparators ( model->index ( 0, 0 ).data ().toString () ), selected );
                        shot ( d, "archive-one-member" );
                    }
                );
                QString secret;
                showMemberDigests ( &session, prefs, archive, nav->selection (), secret );
            }
        }
        // A folder selection must include its children, even with a different file selected earlier.
        for ( const auto& child : stored )
        {
            const auto folder = child.parent ();
            if ( child.folder || folder.isEmpty () || archive.children.value ( folder ).size () != 1 )
                continue;
            nav->selectPath ( folder );
            QCOMPARE ( nav->selection (), QStringList{ folder } );
            bool shown   = false;
            auto context = onModal (
                [ & ]
                {
                    auto* d = modal ( "memberDigestDialog" );
                    QVERIFY ( d && !d->findChild<QCheckBox*> ( "checksumArchiveFiles" ) );
                    auto* table = d->findChild<QTableView*> ( "memberDigests" );
                    QVERIFY ( table && table->isColumnHidden ( 1 ) );
                    auto* model = table->model ();
                    QCOMPARE ( model->rowCount (), 2 );
                    QCOMPARE ( QDir::fromNativeSeparators ( model->index ( 0, 0 ).data ().toString () ), folder + "/" );
                    QCOMPARE ( model->index ( 0, 2 ).data ().toString (), QString ( "-" ) );
                    QCOMPARE ( QDir::fromNativeSeparators ( model->index ( 1, 0 ).data ().toString () ), child.path );
                    QCOMPARE ( model->index ( 1, 2 ).data ().toString (), child.crc.toLower () );
                    shot ( d, "archive-folder" );
                    shown = true;
                }
            );
            QTimer::singleShot (
                25,
                &session,
                [ & ]
                {
                    auto* popup = qobject_cast<QMenu*> ( QApplication::activePopupWidget () );
                    if ( !popup )
                        return;
                    for ( auto* action : popup->actions () )
                        if ( action->text () == "校验和信息..." && action->isEnabled () )
                        {
                            popup->setActiveAction ( action );
                            QTest::keyClick ( popup, Qt::Key_Return );
                            return;
                        }
                    popup->close ();
                }
            );
            nav->contextRequested ( session.mapToGlobal ( session.rect ().center () ) );
            QVERIFY ( shown );
            break;
        }
    }
    void trashProtection ()
    {
        const auto ini  = temp.filePath ( "trash.ini" );
        const auto path = temp.filePath ( "模拟删除.zip" );
        QVERIFY ( QFile::copy ( sample, path ) );
        QFile source ( path );
        QVERIFY ( source.open ( QIODevice::ReadOnly ) );
        const auto before = source.readAll ();
        source.close ();
        Options prefs ( ini );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "privateShortcut", "Alt+Shift+F12" );
        QVERIFY ( prefs.sync () );
        auto change = [ & ] ( bool enable, bool proceed )
        {
            SettingsDialog settings ( window.get (), prefs, 7 );
            settings.show ();
            auto* field = settings.findChild<QCheckBox*> ( "opt-useTrashWhenDelete" );
            QVERIFY ( field );
            QCOMPARE ( field->isChecked (), !enable );
            for ( auto* area : settings.findChildren<QScrollArea*> () )
                if ( area->isAncestorOf ( field ) )
                    area->ensureWidgetVisible ( field );
            field->click ();
            if ( !enable && proceed )
                shot ( &settings, "trash-preference" );
            bool asked   = false;
            auto warning = onModal (
                [ & ]
                {
                    auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                    QVERIFY ( box && box->windowTitle () == "关闭回收站保护" );
                    QVERIFY ( box->text ().contains ( "永久删除" ) );
                    if ( !proceed )
                        shot ( box, "trash-disable-cancel" );
                    asked = true;
                    answer ( box, proceed );
                }
            );
            settings.findChild<QPushButton*> ( "settingsOk" )->click ();
            QCOMPARE ( asked, !enable );
            QCOMPARE ( settings.result () == QDialog::Accepted, proceed );
            QCOMPARE ( field->isChecked (), enable || !proceed );
            QCOMPARE ( Options ( ini ).enabled ( "useTrashWhenDelete", true ), enable || !proceed );
            QCOMPARE ( Options ( ini ).get ( "privateShortcut" ).toString (), QString ( "Alt+Shift+F12" ) );
        };
        change ( false, false );
        for ( int step : { 0, 1, 2 } )
        {
            if ( step )
                change ( step == 2, true );
            QList<QPair<QString, bool>> calls;
            Window                      session (
                ini,
                {},
                [ & ] ( const QString& name, bool permanent )
                {
                    calls.append ( { name, permanent } );
                    return true;
                }
            );
            session.show ();
            session.launch ( { "--browse", path } );
            for ( bool allow : { false, true } )
            {
                bool asked = false;
                auto watch = onModal (
                    [ & ]
                    {
                        auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                        QVERIFY ( box && box->text ().contains ( QDir::toNativeSeparators ( path ) ) );
                        QCOMPARE (
                            box->windowTitle (),
                            step == 1 ? QString ( "永久删除压缩文件" ) : QString ( "删除压缩文件" )
                        );
                        if ( !allow && step < 2 )
                            shot ( box, step ? "manual-permanent" : "manual-recycle" );
                        asked = true;
                        answer ( box, allow );
                    }
                );
                session.activateWindow ();
                QTRY_VERIFY ( session.isActiveWindow () );
                QTest::keyClick ( &session, Qt::Key_Delete, Qt::ControlModifier );
                QVERIFY ( asked );
                QCOMPARE ( session.current ().path.isEmpty (), allow );
                QCOMPARE ( calls.size (), allow ? 1 : 0 );
                if ( allow )
                {
                    QCOMPARE ( calls.first ().first, path );
                    QCOMPARE ( calls.first ().second, step == 1 );
                }
                QVERIFY ( source.open ( QIODevice::ReadOnly ) );
                QCOMPARE ( source.readAll (), before );
                source.close ();
            }
        }
    }
    void trashAfterExtraction ()
    {
        const auto path = temp.filePath ( "解压后删除.zip" );
        QVERIFY ( QFile::copy ( sample, path ) );
        const auto old = Engine ().hash ( path ).sha256;
        for ( int pass : { 0, 1, 2, 3 } )
        {
            const bool recycle = pass == 0 || pass == 3;
            const bool cancel  = pass == 1;
            const bool skip    = pass == 3;
            const auto ini     = temp.filePath ( QString ( "post-%1.ini" ).arg ( pass ) );
            const auto target  = temp.filePath ( QString ( "extract-guard-%1" ).arg ( pass ) );
            const auto output  = target + "/项目/资料/示例.txt";
            if ( skip )
            {
                QVERIFY ( QDir ().mkpath ( QFileInfo ( output ).absolutePath () ) );
                QFile sentinel ( output );
                QVERIFY ( sentinel.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) );
                QVERIFY ( sentinel.write ( "keep" ) == 4 );
            }
            Options prefs ( ini );
            prefs.set ( "useTrashWhenDelete", recycle );
            prefs.set ( "afterEnabled", true );
            prefs.set ( "after", 0 );
            prefs.set ( "conflict", skip ? 1 : 0 );
            QVERIFY ( prefs.sync () );
            QList<QPair<QString, bool>> calls;
            Window                      session (
                ini,
                {},
                [ & ] ( const QString& name, bool permanent )
                {
                    calls.append ( { name, permanent } );
                    return true;
                }
            );
            session.show ();
            session.launch ( { "--browse", path } );
            bool before  = false;
            auto extract = onModal (
                [ & ]
                {
                    auto* dialog = modal ( "extractDialog" );
                    QVERIFY ( dialog && dialog->findChild<QCheckBox*> ( "extractAfterEnabled" )->isChecked () );
                    dialog->findChild<QComboBox*> ( "extractPath" )->setEditText ( target );
                    dialog->findChild<QCheckBox*> ( "extractNamed" )->setChecked ( false );
                    auto warning = onModal (
                        [ & ]
                        {
                            auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                            QVERIFY (
                                box && box->text ().contains ( recycle ? "移至回收站" : "再次询问是否永久删除" )
                            );
                            QVERIFY ( calls.isEmpty () );
                            if ( pass < 2 )
                                shot ( box, recycle ? "extract-recycle" : "extract-before-permanent" );
                            before = true;
                            answer ( box, true );
                        }
                    );
                    dialog->findChild<QPushButton*> ( "extractStart" )->click ();
                }
            );
            QTimer second;
            bool   after = false;
            connect (
                &second,
                &QTimer::timeout,
                this,
                [ & ]
                {
                    auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                    if ( !box || box->windowTitle () != "永久删除压缩文件" )
                        return;
                    second.stop ();
                    QVERIFY ( before && calls.isEmpty () && QFileInfo::exists ( output ) );
                    QVERIFY ( box->text ().contains ( QDir::toNativeSeparators ( path ) ) );
                    if ( cancel )
                        shot ( box, "extract-after-permanent" );
                    after = true;
                    answer ( box, !cancel );
                }
            );
            second.start ( 25 );
            session.findChild<QAction*> ( "act-extract" )->trigger ();
            second.stop ();
            QVERIFY ( before );
            QCOMPARE ( after, !recycle );
            QCOMPARE ( calls.size (), cancel || skip ? 0 : 1 );
            if ( !calls.isEmpty () )
            {
                QCOMPARE ( calls.first ().first, path );
                QCOMPARE ( calls.first ().second, !recycle );
            }
            QFile extracted ( output );
            QVERIFY ( extracted.open ( QIODevice::ReadOnly ) );
            QCOMPARE ( extracted.readAll (), skip ? QByteArray ( "keep" ) : original );
            QCOMPARE ( Engine ().hash ( path ).sha256, old );
            QCOMPARE ( session.current ().path.isEmpty (), !cancel && !skip );
        }
    }
    void trashWhenAdding ()
    {
        const auto added = temp.filePath ( "新增内容.txt" );
        QFile      note ( added );
        QVERIFY ( note.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) );
        QCOMPARE ( note.write ( original ), original.size () );
        note.close ();
        for ( int pass : { 0, 1, 2, 3, 4 } )
        {
            // 253 characters fit in a path component on NTFS. Adding ".old"
            // fails, exercising the one-edit prompt without changing disks.
            const bool cannotLink = pass >= 3;
            const auto path       = temp.filePath (
                cannotLink ? QString ( 248, 'a' ) + QString::number ( pass ) + ".zip"
                           : QString ( "编辑副本-%1.zip" ).arg ( pass )
            );
            const auto ini = temp.filePath ( QString ( "trash-add-%1.ini" ).arg ( pass ) );
            QVERIFY ( QFile::copy ( sample, path ) );
            const auto before = Engine ().hash ( path ).sha256;
            Options    prefs ( ini );
            prefs.set ( "useTrashWhenDelete", pass == 0 || cannotLink );
            QVERIFY ( prefs.sync () );
            QStringList sent;
            Window      session (
                ini,
                {},
                [ & ] ( const QString& file, bool permanent )
                {
                    sent.append ( permanent ? "unexpected direct deletion" : file );
                    return false; // Simulate a full or unavailable recycle bin.
                }
            );
            session.show ();
            session.launch ( { "--browse", path } );
            bool noticed = false;
            auto prompt  = onModal (
                [ & ]
                {
                    auto* box = qobject_cast<QMessageBox*> ( QApplication::activeModalWidget () );
                    QVERIFY ( box );
                    if ( !pass )
                    {
                        QCOMPARE ( box->windowTitle (), QString ( "修改已保存" ) );
                        QVERIFY ( box->detailedText ().contains ( QDir::toNativeSeparators ( path + ".old" ) ) );
                        shot ( box, "edit-recycle-unavailable" );
                        box->accept ();
                    }
                    else
                    {
                        QCOMPARE (
                            box->windowTitle (),
                            cannotLink ? QString ( "无法保留旧版本" ) : QString ( "不保留旧版本" )
                        );
                        QVERIFY ( box->text ().remove ( '\n' ).endsWith ( QDir::toNativeSeparators ( path ) ) );
                        if ( pass % 2 )
                            shot ( box, cannotLink ? "edit-no-link" : "edit-no-recycle" );
                        answer ( box, pass % 2 == 0 );
                    }
                    noticed = true;
                }
            );
            QTimer menu;
            connect (
                &menu,
                &QTimer::timeout,
                this,
                [ & ]
                {
                    auto* popup = qobject_cast<QMenu*> ( QApplication::activePopupWidget () );
                    if ( !popup || !popup->isVisible () )
                        return;
                    menu.stop ();
                    for ( auto* action : popup->actions () )
                        if ( action->text ().contains ( "添加到当前压缩包" ) )
                        {
                            popup->setActiveAction ( action );
                            QTest::keyClick ( popup, Qt::Key_Return );
                            return;
                        }
                    popup->close ();
                    QFAIL ( "Missing add action" );
                }
            );
            QMimeData files;
            files.setUrls ( { QUrl::fromLocalFile ( added ) } );
            QDragEnterEvent enter ( { 50, 110 }, Qt::CopyAction, &files, Qt::LeftButton, {} );
            QApplication::sendEvent ( &session, &enter );
            QVERIFY ( enter.isAccepted () );
            menu.start ( 20 );
            QDropEvent drop ( { 50, 110 }, Qt::CopyAction, &files, Qt::LeftButton, {} );
            QApplication::sendEvent ( &session, &drop );
            QVERIFY ( drop.isAccepted () && noticed );
            QCOMPARE ( session.current ().index.contains ( QFileInfo ( added ).fileName () ), pass % 2 == 0 );
            QCOMPARE ( Engine ().hash ( path ).sha256 == before, pass % 2 != 0 );
            QCOMPARE ( Options ( ini ).enabled ( "useTrashWhenDelete", true ), pass == 0 || cannotLink );
            QCOMPARE ( QFileInfo::exists ( path + ".old" ), pass == 0 );
            if ( pass )
                QVERIFY ( sent.isEmpty () );
            else
            {
                QCOMPARE ( sent, QStringList{ path + ".old" } );
                QCOMPARE ( Engine ().hash ( sent.first () ).sha256, before );
            }
        }
    }
    void inlinePackLayout ()
    {
        const auto ini = temp.filePath ( "pack-layout.ini" );
        Options    prefs ( ini );
        prefs.set ( "bandizipShortcuts", true );
        prefs.set ( "disableRichEdit", true );
        PackDialog dialog ( window.get (), prefs, { fixture } );
        dialog.show ();
        QTRY_VERIFY ( dialog.isVisible () );
        auto* advanced = dialog.findChild<QPushButton*> ( "packAdvanced" );
        auto* more     = dialog.findChild<QCheckBox*> ( "packMore" );
        auto* pane     = dialog.findChild<QWidget*> ( "packAdvancedPane" );
        auto* format   = dialog.findChild<QComboBox*> ( "packFormat" );
        auto* volumes  = dialog.findChild<QComboBox*> ( "packVolume" );
        auto* use      = dialog.findChild<QCheckBox*> ( "packUseComment" );
        auto* note     = dialog.findChild<QPlainTextEdit*> ( "packComment" );
        auto* group    = dialog.findChild<QComboBox*> ( "solidBlockMiB" );
        auto* links    = dialog.findChild<QCheckBox*> ( "packTarHardLinks" );
        QVERIFY ( pane && advanced && format && volumes && use && note && group && links && more );
        QVERIFY ( more->isChecked () && !pane->isVisible () );
        const auto originalSize = dialog.size ();
        shot ( &dialog, "collapsed" );
        QTest::mouseClick ( advanced, Qt::LeftButton );
        QTRY_VERIFY ( pane->isVisible () && pane->window () == &dialog );
        QCOMPARE ( dialog.height (), originalSize.height () );
        if ( dialog.screen ()->availableGeometry ().width () > originalSize.width () + 20 )
            QVERIFY ( dialog.width () > originalSize.width () );
        else
            QCOMPARE ( dialog.width (), originalSize.width () );
        for ( auto name : { "packVerify", "packDiscard", "packEach" } )
        {
            auto* check = dialog.findChild<QCheckBox*> ( name );
            QVERIFY ( check && check->isVisible () );
            QVERIFY2 ( check->width () >= check->minimumSizeHint ().width (), name );
        }
        QVERIFY ( format->width () >= format->minimumSizeHint ().width () );
        QVERIFY ( volumes->width () >= volumes->minimumSizeHint ().width () );
        auto* files = dialog.findChild<QTreeWidget*> ( "packSources" );
        QVERIFY ( files );
        const int pathWidth = files->viewport ()->width () - files->header ()->sectionViewportPosition ( 2 );
        QVERIFY ( pathWidth >= files->fontMetrics ().horizontalAdvance ( files->headerItem ()->text ( 2 ) ) );
        QVERIFY ( advanced->text ().startsWith ( "«" ) && prefs.enabled ( "packAdvancedVisible" ) );
        QVERIFY ( use->isVisible () && !group->isVisible () && !links->isVisible () );
        shot ( &dialog, "expanded-zip" );
        use->click ();
        note->setPlainText ( "保存前的说明" );
        volumes->setCurrentIndex ( 2 );
        QVERIFY ( !note->isEnabled () && use->isEnabled () );
        volumes->setCurrentIndex ( 0 );
        QVERIFY ( note->isEnabled () );
        format->setCurrentIndex ( format->findData ( "7z" ) );
        QVERIFY ( group->isVisible () && !use->isVisible () );
        QCOMPARE ( group->currentData ().toInt (), 512 );
        group->setCurrentIndex ( group->findData ( 4096 ) );
        shot ( &dialog, "expanded-7z" );
        auto* levels = dialog.findChild<QComboBox*> ( "packLevel" );
        levels->setCurrentIndex ( 3 );
        format->setCurrentIndex ( format->findData ( "iso" ) );
        QVERIFY ( format->currentIndex () >= 0 && !levels->isEnabled () && !volumes->isEnabled () );
        QCOMPARE ( levels->currentIndex (), 0 );
        QVERIFY ( !pane->isVisible () && !advanced->isEnabled () );
        QVERIFY ( !dialog.findChild<QPushButton*> ( "packPassword" )->isEnabled () );
        QVERIFY ( dialog.findChild<QLineEdit*> ( "packPath" )->text ().endsWith ( ".iso" ) );
        QVERIFY ( dialog.findChild<QPushButton*> ( "packStart" )->text ().startsWith ( "创建映像" ) );
        shot ( &dialog, "data-disc" );
        format->setCurrentIndex ( format->findData ( "zip" ) );
        QCOMPARE ( levels->currentIndex (), 3 );
        QVERIFY ( levels->isEnabled () );
        format->setCurrentIndex ( format->findData ( "tar" ) );
        QVERIFY ( links->isVisible () && !links->isChecked () && !group->isVisible () );
        links->click ();
        shot ( &dialog, "expanded-tar" );
        format->setCurrentIndex ( format->findData ( "gz" ) );
        QVERIFY ( !pane->isVisible () && !advanced->isEnabled () );
        format->setCurrentIndex ( format->findData ( "zipx" ) );
        QVERIFY ( pane->isVisible () && note->isVisible () && use->isChecked () );
        QCOMPARE ( note->toPlainText (), QString ( "保存前的说明" ) );
        shot ( &dialog, "expanded-zipx" );
        QTest::mouseClick ( more, Qt::LeftButton );
        QVERIFY ( !pane->isVisible () && !advanced->isVisible () );
        QVERIFY ( dialog.height () < originalSize.height () );
        shot ( &dialog, "simple" );
        QTest::mouseClick ( more, Qt::LeftButton );
        QVERIFY ( !pane->isVisible () && advanced->isVisible () );
        QCOMPARE ( dialog.size (), originalSize );
        advanced->click ();
        dialog.reject ();
        QVERIFY ( prefs.enabled ( "packAdvancedVisible" ) && !prefs.enabled ( "useZipComment" ) );
        QVERIFY ( !prefs.enabled ( "tarHardLinks" ) && prefs.number ( "solidBlockMiB", 512 ) == 512 );
        PackDialog again ( window.get (), prefs, { fixture } );
        again.show ();
        QVERIFY ( again.findChild<QWidget*> ( "packAdvancedPane" )->isVisible () );
        auto* nextFormat = again.findChild<QComboBox*> ( "packFormat" );
        nextFormat->setCurrentIndex ( nextFormat->findData ( "tar" ) );
        again.findChild<QCheckBox*> ( "packTarHardLinks" )->click ();
        again.findChild<QPushButton*> ( "packStart" )->click ();
        QCOMPARE ( again.result (), int ( QDialog::Accepted ) );
        QVERIFY ( again.plans.constFirst ().storeHardLinks && prefs.enabled ( "tarHardLinks" ) );
        PackDialog independent ( window.get (), prefs, { fixture } );
        auto*      next = independent.findChild<QComboBox*> ( "packFormat" );
        next->setCurrentIndex ( next->findData ( "zip" ) );
        independent.findChild<QPushButton*> ( "packStart" )->click ();
        QCOMPARE ( independent.result (), int ( QDialog::Accepted ) );
        QVERIFY ( !independent.plans.constFirst ().storeHardLinks && prefs.enabled ( "tarHardLinks" ) );
    }
    void solidGroupPreference ()
    {
        Options prefs ( temp.filePath ( "solid-group.ini" ) );
        prefs.set ( "format", "7z" );
        prefs.set ( "skipIncompressible", false );
        int previous = 512;
        for ( const int size : { 64, -1, 0, 2048, 4096, 512 } )
        {
            PackDialog dialog ( window.get (), prefs, { fixture } );
            dialog.show ();
            auto* group = dialog.findChild<QComboBox*> ( "solidBlockMiB" );
            QVERIFY ( group );
            if ( !group->isVisible () )
                dialog.findChild<QPushButton*> ( "packAdvanced" )->click ();
            QVERIFY ( group->isVisible () );
            QCOMPARE ( group->count (), 15 );
            QCOMPARE ( group->currentData ().toInt (), previous );
            if ( previous == 512 )
                shot ( &dialog, "solid-default" );
            group->setCurrentIndex ( group->findData ( size ) );
            dialog.findChild<QPushButton*> ( "packStart" )->click ();
            QCOMPARE ( dialog.result (), int ( QDialog::Accepted ) );
            QCOMPARE ( dialog.plans.size (), 1 );
            const auto& plan = dialog.plans.first ();
            QCOMPARE ( plan.solid, size != -1 );
            QCOMPARE ( plan.solidMiB, std::max ( 0, size ) );
            QVERIFY ( !plan.skipIncompressible );
            QCOMPARE ( prefs.number ( "solidBlockMiB", 512 ), size );
            previous = size;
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
            const auto ini = dir.filePath ( "find-edit.ini" );
            Options    editPrefs ( ini );
            editPrefs.set ( "shareDelete", true );
            editPrefs.sync ();
            Window session ( ini );
            session.show ();
            session.launch ( { "--browse", path } );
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
                                if ( !QFile::rename ( moved, path ) )
                                {
                                    box->accept ();
                                    QFAIL ( "Unable to restore moved archive" );
                                }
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
                                    if ( !QFile::rename ( path, moved ) )
                                    {
                                        view->close ();
                                        QFAIL ( "Unable to move open archive with shareDelete=true" );
                                    }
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
            session.findChild<QAction*> ( "act-find" )->trigger ();
            QCOMPARE ( visits, conflict ? 2 : 1 );
            QCOMPARE ( warning, conflict );
            QCOMPARE ( session.findChild<Navigator*> ()->selection (), QStringList{ member } );
            QCOMPARE ( engine.preview ( engine.open ( path ), member ), content.toUtf8 () );
            session.findChild<QAction*> ( "act-close" )->trigger ();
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
            oldFiles.clear ();
            QFile existing ( path + ".old" );
            QVERIFY ( existing.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) );
            QCOMPARE ( existing.write ( "unrelated" ), 9 );
            existing.close ();
            const auto initial = engine.hash ( path ).sha256;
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
            QCOMPARE ( oldFiles.size (), 1 );
            QCOMPARE ( oldFiles.first (), path + " (2).old" );
            QCOMPARE ( engine.hash ( oldFiles.first () ).sha256, initial );
            const auto added = engine.hash ( path ).sha256;
            nameAction ( "rename", "待整理" );
            QCOMPARE ( oldFiles.size (), 2 );
            QCOMPARE ( engine.hash ( oldFiles.last () ).sha256, added );
            const auto renamed = engine.hash ( path ).sha256;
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
            QCOMPARE ( oldFiles.size (), 2 );
            QVERIFY ( engine.open ( path ).index.contains ( "待整理" ) );
            remove ( QMessageBox::AcceptRole );
            QCOMPARE ( oldFiles.size (), 3 );
            QCOMPARE ( engine.hash ( oldFiles.last () ).sha256, renamed );
            QVERIFY ( existing.open ( QIODevice::ReadOnly ) );
            QCOMPARE ( existing.readAll (), QByteArray ( "unrelated" ) );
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
    void parallelBatchExecution ()
    {
        QTemporaryDir dir;
        QVERIFY ( dir.isValid () );
        QStringList                archives;
        QHash<QString, QByteArray> expected;
        for ( int i = 0; i < 4; ++i )
        {
            const QString srcDir = dir.filePath ( QString ( "src_%1" ).arg ( i ) );
            QVERIFY ( QDir ().mkpath ( srcDir ) );
            const QString    filePath = srcDir + QString ( "/data_%1.txt" ).arg ( i );
            const QByteArray payload =
                QByteArray ( QString ( "AstraZip parallel payload %1\n" ).arg ( i ).toUtf8 () ).repeated ( 256 );
            QFile f ( filePath );
            QVERIFY ( f.open ( QIODevice::WriteOnly ) );
            QCOMPARE ( f.write ( payload ), payload.size () );
            f.close ();
            const QString zipPath = dir.filePath ( QString ( "batch_%1.zip" ).arg ( i ) );
            Engine ().create ( { zipPath, { filePath }, "zip" } );
            archives.append ( zipPath );
            expected.insert ( QString ( "batch_%1/data_%1.txt" ).arg ( i ), payload );
        }
        const QString outDir = dir.filePath ( "out" );
        QVERIFY ( QDir ().mkpath ( outDir ) );
        bool ranExtract = false;
        auto extPrompt  = onModal (
            [ & ]
            {
                auto* d = modal ( "batchDialog" );
                if ( !d )
                    return;
                d->findChild<QComboBox*> ( "batchMode" )->setCurrentIndex ( 1 );
                d->findChild<QLineEdit*> ( "batchPath" )->setText ( QDir::toNativeSeparators ( outDir ) );
                d->findChild<QPushButton*> ( "batchRun" )->click ();
                ranExtract = true;
                d->close ();
            }
        );
        QStringList launchArgs{ "--named" };
        launchArgs.append ( archives );
        window->launch ( launchArgs );
        QVERIFY ( ranExtract );
        for ( auto it = expected.cbegin (); it != expected.cend (); ++it )
        {
            QFile f ( outDir + "/" + it.key () );
            QVERIFY2 ( f.open ( QIODevice::ReadOnly ), qPrintable ( f.fileName () ) );
            QCOMPARE ( f.readAll (), it.value () );
        }
        bool ranCheck  = false;
        auto chkPrompt = onModal (
            [ & ]
            {
                auto* d = modal ( "batchDialog" );
                if ( !d )
                    return;
                d->findChild<QComboBox*> ( "batchMode" )->setCurrentIndex ( 3 );
                d->findChild<QPushButton*> ( "batchRun" )->click ();
                auto* list = d->findChild<QTreeWidget*> ( "batchFiles" );
                QVERIFY ( list && list->topLevelItemCount () == 4 );
                for ( int i = 0; i < 4; ++i )
                    QCOMPARE ( list->topLevelItem ( i )->text ( 2 ), QString ( "测试通过" ) );
                ranCheck = true;
                d->close ();
            }
        );
        QStringList checkArgs{ "--check" };
        checkArgs.append ( archives );
        window->launch ( checkArgs );
        QVERIFY ( ranCheck );
    }
    void cleanupTestCase ()
    {
        window.reset ();
    }
};
QTEST_MAIN ( InterfaceTest )
#include "ui_test.moc"
