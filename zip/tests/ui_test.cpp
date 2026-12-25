#include "window.h"
#include "dialogs.h"
#include "navigator.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileSystemModel>
#include <QMessageBox>
#include <QRadioButton>
#include <QLineEdit>
#include <QLabel>
#include <QListWidget>
#include <QMenuBar>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <QWindow>

using namespace az;

class InterfaceTest final : public QObject {
    Q_OBJECT
    QTemporaryDir temp;
    QString pictures, sample, fixture;
    QByteArray original="Test data for AstraZip.\n";
    std::unique_ptr<Window> window;
    void shot(QWidget *w,const QString &name) {
        if(pictures.isEmpty())return;
        QTest::qWait(180);
        if (!w->grab().save(pictures+"/"+name+".png"))qWarning("Cannot save UI snapshot");
    }
    // Preview can finish before or after the progress dialog appears. Wait for
    // the real modal and scope its observer to the test owning the captures.
    auto onModal(auto action) {
        auto timer=std::make_unique<QTimer>();
        connect(timer.get(),&QTimer::timeout,this,[t=timer.get(),action] {
            QPointer<QWidget> w=QApplication::activeModalWidget();
            if(!w || w->objectName()=="jobDialog" || !w->isVisible()
               || !w->windowHandle() || !w->windowHandle()->isExposed())return;
            t->stop();
            action();
            if(w && w->isVisible())w->close();
        });
        timer->start(25);
        return timer;
    }
    QWidget *modal(const QString &name) {
        auto *w=QApplication::activeModalWidget();
        if(!w || w->objectName()!=name) {
            qWarning()<<"Expected"<<name<<"got"<<w;
            if(w)w->close();
            return nullptr;
        }
        return w;
    }
private slots:
    void initTestCase() {
        QVERIFY(temp.isValid());
        pictures=qEnvironmentVariable("ASTRAZIP_TEST_SHOTS");
        if(!pictures.isEmpty()) QVERIFY(QDir().mkpath(pictures));
        sample=qEnvironmentVariable("ASTRAZIP_TEST_SAMPLE");
        fixture=temp.filePath("项目");
        QVERIFY(QDir().mkpath(fixture+"/资料"));
        QFile f(fixture+"/资料/示例.txt");
        QVERIFY(f.open(QIODevice::WriteOnly));
        QCOMPARE(f.write(original),original.size());f.close();
        if (sample.isEmpty()) {
            Pack plan;
            plan.path=temp.filePath("样本.zip");
            plan.inputs={fixture};
            try {sample=Engine().create(plan);}
            catch (const Error &e) {QFAIL(qPrintable(e.message+" "+e.detail));}
        }
        installStyle();
        window=std::make_unique<Window>(temp.filePath("prefs.ini"));
        window->show();
        window->activateWindow();
        QTRY_VERIFY(window->isVisible());
        QTRY_VERIFY(window->isActiveWindow());
    }
    void welcome() {
        auto *page=window->findChild<QWidget *>("startPage");
        QVERIFY(page && page->isVisible());
        QVERIFY(page->findChild<QAbstractButton *>("startOpen")->isEnabled());
        shot(window.get(),"home");
        bool seen=false;
        auto welcomeDialog=onModal([&] {
            if(auto *dialog=modal("packDialog")) {
                shot(dialog,"new");
                auto *formats=dialog->findChild<QComboBox *>("packFormat");
                QTest::mouseClick(formats,Qt::LeftButton,Qt::NoModifier,QPoint(formats->width()-10,formats->height()/2));
                QTest::qWait(220);
                const bool popup=formats->view()->isVisible();
                if (popup)shot(formats->view()->window(),"formats");
                formats->hidePopup();
                seen=popup;
                dialog->close();
            }
        });
        QTest::mouseClick(page->findChild<QAbstractButton *>("startNew"),Qt::LeftButton);
        QVERIFY(seen);
    }
    void referenceArchive() {
        window->launch({"--browse",sample});
        QCOMPARE(window->current().name(),QFileInfo(sample).fileName());
        shot(window.get(),"open");
        auto *bar=window->menuBar();
        auto *fileMenu=bar->actions().first();
        auto *file=fileMenu->menu();
        const auto button=bar->actionGeometry(fileMenu);
        QVERIFY(bar->rect().contains(button));
        QTest::mouseClick(bar,Qt::LeftButton,Qt::NoModifier,button.center());
        QVERIFY(file->isVisible());
        shot(file,"menu");
        file->hide();
        bool dialogShown=false;
        auto extractPrompt=onModal([&] {
            if(auto *d=modal("extractDialog")) {
                dialogShown=true;
                shot(d,"extract");
                d->close();
            }
        });
        QTest::mouseClick(window->findChild<QAbstractButton *>("tool-解压"),Qt::LeftButton);
        QVERIFY(dialogShown);
        window->findChild<QAction *>("act-close")->trigger();
    }
    void preferences() {
        bool seen=false;
        auto prefsPrompt=onModal([&]{
            auto *d=modal("settingsDialog");if(!d)return;
            shot(d,"settings");
            auto *menu=d->findChild<QListWidget *>("settingsNav");
            QTest::mouseClick(menu->viewport(),Qt::LeftButton,Qt::NoModifier,menu->visualItemRect(menu->item(3)).center());
            auto *enabled=d->findChild<QCheckBox *>("opt-parallel");
            QVERIFY(enabled->isVisible());
            QVERIFY(enabled->isChecked());
            shot(d,"settings-unpack");
            menu->setCurrentRow(0);
            auto *grid=d->findChild<QCheckBox *>("opt-grid");
            QTest::mouseClick(grid,Qt::LeftButton,Qt::NoModifier,QPoint(12,grid->height()/2));
            seen=true;
            QTest::mouseClick(d->findChild<QPushButton *>("settingsOk"),Qt::LeftButton);
        });
        window->findChild<QAction *>("act-settings")->trigger();
        QVERIFY(seen);
        QVERIFY(window->findChild<QTableView *>("fileTable")->showGrid());
    }
    void createAndBrowse() {
        const auto target=temp.filePath("示例.zip");
        bool seen=false;
        auto createPrompt=onModal([&]{
            auto *d=modal("packDialog");if(!d)return;
            d->findChild<QLineEdit *>("packPath")->setText(target);
            seen=true;
            QTest::mouseClick(d->findChild<QPushButton *>("packStart"),Qt::LeftButton);
        });
        window->launch({"--pack",fixture});
        QVERIFY(seen);
        QVERIFY(QFileInfo::exists(target));
        QCOMPARE(window->current().name(),QString("示例.zip"));
        auto *table=window->findChild<QTableView *>("fileTable");
        QVERIFY(table->isVisible());
        QCOMPARE(table->model()->rowCount(),1);
        auto doubleClick=[&](int row) {
            auto center=table->visualRect(table->model()->index(row,0)).center();
            QTest::mouseClick(table->viewport(),Qt::LeftButton,Qt::NoModifier,center);
            QTest::mouseDClick(table->viewport(),Qt::LeftButton,Qt::NoModifier,center);
        };
        doubleClick(0);
        QCOMPARE(table->model()->index(1,0).data().toString(),QString("资料"));
        doubleClick(1);
        QCOMPARE(table->model()->index(1,0).data().toString(),QString("示例.txt"));
        bool displayed=false;
        auto previewPrompt=onModal([&]{
            auto *d=modal("previewDialog");if(!d)return;
            auto *text=d->findChild<QPlainTextEdit *>("previewText");
            displayed=text && text->toPlainText().toUtf8()==original;
            shot(d,"preview");
            d->close();
        });
        doubleClick(1);
        QVERIFY(displayed);
    }
    void extractAndVerify() {
        const auto output=temp.filePath("输出目录");
        bool seen=false;
        auto extractPrompt=onModal([&] {
            auto *d=modal("extractDialog");if(!d)return;
            d->findChild<QComboBox *>("extractPath")->setEditText(output);
            d->findChild<QCheckBox *>("extractNamed")->setChecked(false);
            seen=true;
            QTest::mouseClick(d->findChild<QPushButton *>("extractStart"),Qt::LeftButton);
        });
        window->findChild<QAction *>("act-extract")->trigger();
        QVERIFY(seen);
        QFile f(output+"/项目/资料/示例.txt");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(),original);
    }
    void menusAndEditing() {
        auto action=[&](QString key){return window->findChild<QAction *>("act-"+key);};
        bool found=false;
        auto findPrompt=onModal([&] {
            auto *d=modal("findDialog");if (!d)return;
            auto *field=d->findChild<QLineEdit *>("findInput");
            field->setText("*.txt");
            QTest::keyClick(field,Qt::Key_Return);
            auto *results=d->findChild<QTreeWidget *>("findResults");
            if (results->topLevelItemCount()==1 && results->topLevelItem(0)->text(0)=="示例.txt") {
                found=true;
                shot(d,"find");
                QTest::mouseClick(d->findChild<QPushButton *>("findGo"),Qt::LeftButton);
            } else d->close();
        });
        action("find")->trigger();
        QVERIFY(found);
        auto *nav=window->findChild<Navigator *>();
        const QString member="项目/资料/示例.txt";
        QCOMPARE(nav->selection(),QStringList{member});
        action("tree")->trigger();action("tree")->trigger();
        action("comment")->trigger();
        QVERIFY(window->findChild<QPlainTextEdit *>("archiveComment")->isVisible());
        action("comment")->trigger();
        QCOMPARE(nav->selection(),QStringList{member});
        action("view3")->trigger();
        QVERIFY(window->findChild<QListView *>("fileIcons")->isVisible());
        action("view0")->trigger();
        QCOMPARE(nav->selection(),QStringList{member});
        action("toolbar1")->trigger();
        auto *toolbar=window->findChild<QWidget *>("archiveToolbar");
        QVERIFY(toolbar->height()<50);
        action("toolbar0")->trigger();
        QVERIFY(toolbar->height()>60);
        bool edit=false;
        auto editPrompt=onModal([&]{
            auto *d=modal("previewDialog");if(!d)return;
            auto *text=d->findChild<QPlainTextEdit *>("previewText");
            if (!text || text->isReadOnly()){d->close();return;}
            text->moveCursor(QTextCursor::End);
            text->insertPlainText("修改内容");
            edit=true;
            QTest::mouseClick(d->findChild<QPushButton *>("previewCommit"),Qt::LeftButton);
        });
        action("preview")->trigger();
        QVERIFY(edit);
        try {
            QCOMPARE(Engine().preview(window->current(),member),original+QByteArray("修改内容"));
        } catch(const Error &e){QFAIL(qPrintable(e.message+" "+e.detail));}
    }
    void shortcutsAndView() {
        auto *tree=window->findChild<QTreeWidget *>("folderTree");
        auto *page=window->findChild<QWidget *>("startPage");
        QVERIFY(tree->isVisible());
        window->activateWindow();
        QTest::qWait(80);
        QTest::keyClick(window.get(),Qt::Key_F7);
        QTRY_VERIFY(!tree->isVisible());
        QTest::keyClick(window.get(),Qt::Key_F7);
        QTRY_VERIFY(tree->isVisible());
        QTest::keyClick(window.get(),Qt::Key_F6);
        QTRY_VERIFY(page->isVisible());
        QTest::keyClick(window.get(),Qt::Key_F6);
        QTRY_VERIFY(!page->isVisible());
        QTest::keyClick(window.get(),Qt::Key_F4);
        QTRY_VERIFY(page->isVisible());
        QVERIFY(window->current().path.isEmpty());
    }
    void shellCommands() {
        const auto dir=temp.filePath("右键集成");
        QVERIFY(QDir().mkpath(dir));
        const auto input=dir+"/文档.txt";
        QVERIFY(QFile::copy(fixture+"/资料/示例.txt",input));
        window->launch({"--quick-zip",input});
        QCOMPARE(window->current().name(),"文档.zip");
        window->launch({"--quick-zip",input});
        QCOMPARE(window->current().name(),"文档 (2).zip");
        const auto zip=dir+"/文档.zip";
        window->launch({"--named",zip});
        QFile named(dir+"/文档/文档.txt");
        QVERIFY(named.open(QIODevice::ReadOnly));
        QCOMPARE(named.readAll(),original);
        named.close();
        QFile changed(input);
        QVERIFY(changed.open(QIODevice::WriteOnly));
        QVERIFY(changed.write("changed")>0);
        changed.close();
        window->launch({"--here",zip});
        QFile unpacked(dir+"/文档 (2).txt");
        QVERIFY(unpacked.open(QIODevice::ReadOnly));
        QCOMPARE(unpacked.readAll(),original);
        unpacked.close();
        QVERIFY(changed.open(QIODevice::ReadOnly));
        QCOMPARE(changed.readAll(),"changed");
        changed.close();
        window->activateWindow();
        QTRY_VERIFY_WITH_TIMEOUT(window->isActiveWindow(),1000);
        QTest::keyClick(window.get(),Qt::Key_S,Qt::ControlModifier|Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(dir+"/文档 (3).txt"),1200);
        window->launch({"--quick-7z",input});
        QCOMPARE(window->current().name(),"文档.7z");
        QVERIFY(!window->findChild<QAbstractButton *>("tool-代码页")->isEnabled());
        window->launch({"--smart",dir+"/文档.7z"});
        QFile smart(dir+"/文档 (4).txt");
        QVERIFY(smart.open(QIODevice::ReadOnly));
        QCOMPARE(smart.readAll(),"changed");
    }
    void checksumAndTheme() {
        bool checked=false;
        auto digestPrompt=onModal([&]{
            auto *d=modal("digestDialog");if(!d)return;
            auto *result=d->findChild<QLabel *>("digestResult");
            auto *input=d->findChild<QLineEdit *>("digestCompare");
            auto *value=d->findChild<QLineEdit *>("digest-SHA-256");
            input->setText("ff00");
            const bool mismatch=result->text()=="校验值不一致";
            input->setText(value->text().toUpper());
            checked=mismatch && result->text()=="SHA-256 一致";
            shot(d,"checksum");d->close();
        });
        window->launch({"--checksum",fixture+"/资料/示例.txt"});
        QVERIFY(checked);
        auto changeTheme=[&](int index){
            auto settingsPrompt=onModal([&,index]{
                auto *d=modal("settingsDialog");if (!d)return;
                d->findChild<QListWidget *>("settingsNav")->setCurrentRow(5);
                d->findChild<QComboBox *>("opt-theme")->setCurrentIndex(index);
                QTest::mouseClick(d->findChild<QPushButton *>("settingsOk"),Qt::LeftButton);
            });
            window->findChild<QAction *>("act-settings")->trigger();
        };
        changeTheme(1);
        QVERIFY(!colors().dark);
        shot(window.get(),"light");
        changeTheme(2);
        QVERIFY(colors().dark);
    }
    void nestedArchiveAndImage() {
        const auto dir=temp.filePath("嵌套");
        QVERIFY(QDir().mkpath(dir));
        const auto picture=temp.filePath("图像.png");
        QImage img(64,36,QImage::Format_RGB32);
        img.fill(QColor("#4478ab"));
        QVERIFY(img.save(picture));
        Pack inner,outer;
        inner.path=temp.filePath("内层.zip");inner.inputs={picture};
        outer.path=dir+"/外层.7z";outer.format="7z";outer.inputs={inner.path};
        try {Engine().create(inner);Engine().create(outer);}
        catch(const Error &e){QFAIL(qPrintable(e.message+" "+e.detail));}
        window->launch({"--browse",outer.path});
        auto *table=window->findChild<QTableView *>("fileTable");
        QCOMPARE(table->model()->rowCount(),1);
        const auto pos=table->visualRect(table->model()->index(0,0)).center();
        QTest::mouseClick(table->viewport(),Qt::LeftButton,Qt::NoModifier,pos);
        QTest::mouseDClick(table->viewport(),Qt::LeftButton,Qt::NoModifier,pos);
        QCOMPARE(window->current().name(),"内层.zip");
        QVERIFY(window->windowTitle().contains("外层.7z"));
        table->selectRow(0);
        auto *image=window->findChild<QLabel *>("sidebarPreview");
        QTRY_VERIFY_WITH_TIMEOUT(image->isVisible(),2000);
        auto *toggle=window->findChild<QAction *>("act-imagePreview");
        toggle->trigger();
        QVERIFY(!image->isVisible());
        toggle->trigger();
        bool seen=false;
        auto extractPrompt=onModal([&]{
            if (auto *dialog=modal("extractDialog")) {
                const auto folder=dialog->findChild<QComboBox *>("extractPath")->currentText();
                seen=QDir::fromNativeSeparators(folder)==dir;
                dialog->close();
            }
        });
        window->findChild<QAction *>("act-extract")->trigger();
        QVERIFY(seen);
        window->findChild<QAction *>("act-same")->trigger();
        QCOMPARE(QImage(dir+"/内层/图像.png").size(),img.size());
        window->findChild<QAction *>("act-close")->trigger();
        QCOMPARE(window->current().name(),"外层.7z");
        QCOMPARE(window->findChild<Navigator *>()->selection(),QStringList{"内层.zip"});
    }
    void batchArchives() {
        const auto dup=temp.filePath("第二份.zip");
        const auto bad=temp.filePath("故障样本.zip");
        const auto root=temp.filePath("批量导出");
        QVERIFY(QFile::copy(sample,dup));
        QFile broken(bad);
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("bad zip");
        broken.close();
        const auto old=window->current().path;
        bool operated=false;
        auto prompt=onModal([&]{
            auto *d=modal("batchDialog");
            QVERIFY(d);
            auto *mode=d->findChild<QComboBox *>("batchMode");
            auto *table=d->findChild<QTreeWidget *>("batchFiles");
            auto *path=d->findChild<QLineEdit *>("batchPath");
            auto *go=d->findChild<QPushButton *>("batchRun");
            QVERIFY(mode && table && path && go);
            QCOMPARE(table->topLevelItemCount(),3);
            QCOMPARE(mode->currentIndex(),3);
            QVERIFY(!path->isEnabled());
            QTest::mouseClick(go,Qt::LeftButton);
            QCOMPARE(table->topLevelItem(0)->text(2),QString("测试通过"));
            QVERIFY(table->topLevelItem(1)->text(2)!="测试通过");
            QCOMPARE(table->topLevelItem(2)->text(2),QString("测试通过"));
            QVERIFY(!QFileInfo::exists(root));
            mode->setCurrentIndex(1);
            QVERIFY(path->isEnabled());
            path->setText(root);
            QTest::mouseClick(go,Qt::LeftButton);
            shot(d,"batch");
            for(auto index:{0,2}) {
                auto *item=table->topLevelItem(index);
                const auto folder=QDir(root).filePath(QFileInfo(item->text(0)).completeBaseName());
                QCOMPARE(item->data(2,Qt::UserRole).toString(),folder);
                QVERIFY(QFileInfo(folder).isDir());
                if(qEnvironmentVariableIsEmpty("ASTRAZIP_TEST_SAMPLE")) {
                    QFile output(folder+"/项目/资料/示例.txt");
                    QVERIFY(output.open(QIODevice::ReadOnly));
                    QCOMPARE(output.readAll(),original);
                }
            }
            QVERIFY(!QFileInfo::exists(root+"/故障样本"));
            operated=true;
            d->close();
        });
        window->launch({"--check",sample,bad,dup,sample});
        QVERIFY(operated);
        QCOMPARE(window->current().path,old);
    }
    void summary() {
        Options options(temp.filePath("summary.ini"));
        options.set("stayExtract",true);
        bool seen=false;
        auto completePrompt=onModal([&]{
            if(auto *dialog=modal("summaryDialog")){
                shot(dialog,"complete");
                seen=true;
                dialog->close();
            }
        });
        showSummary(window.get(),options,true,sample,temp.path(),"解压测试文件完成。",315);
        QVERIFY(seen);
    }
#ifdef Q_OS_WIN
    void createSelfExtracting() {
        const auto target=temp.filePath("离线资料.exe");
        bool seen=false;
        auto prompt=onModal([&]{
            auto *d=modal("packDialog"); if(!d)return;
            auto *formats=d->findChild<QComboBox *>("packFormat");
            auto *volumes=d->findChild<QComboBox *>("packVolume");
            auto *name=d->findChild<QLineEdit *>("packPath");
            formats->setCurrentIndex(formats->findData("7z"));
            volumes->setCurrentIndex(1);
            formats->setCurrentIndex(formats->findData("exe"));
            QCOMPARE(volumes->currentIndex(),0);
            QVERIFY(!volumes->isEnabled());
            QVERIFY(name->text().endsWith(".exe"));
            QVERIFY(d->findChild<QPushButton *>("packPassword")->isEnabled());
            shot(d,"create-sfx");
            name->setText(target);
            seen=true;
            QTest::mouseClick(d->findChild<QPushButton *>("packStart"),Qt::LeftButton);
        });
        window->launch({"--pack",fixture});
        QVERIFY(seen);
        QVERIFY(looksLikeArchive(target));
        QCOMPARE(window->current().name(),QString("离线资料.exe"));
        QCOMPARE(window->current().format,QString("7z"));
        QVERIFY(!window->current().editable());
    }
#endif
    void repairArchive() {
        const auto src=temp.filePath("尾部截断.zip"),out=temp.filePath("修复结果.zip");
        Pack plan;
        plan.path=temp.filePath("待修复原型.zip");
        plan.inputs={fixture+"/资料/示例.txt"};
        try {Engine().create(plan);}
        catch(const Error &e){QFAIL(qPrintable(e.message+" "+e.detail));}
        QFile prototype(plan.path);
        QVERIFY(prototype.open(QIODevice::ReadOnly));
        auto data=prototype.readAll();
        const auto central=data.indexOf("PK\x01\x02");
        QVERIFY(central>0);
        data=data.left(central)+"PK\x03\x04...";
        QFile broken(src);
        QVERIFY(broken.open(QIODevice::WriteOnly));
        QCOMPARE(broken.write(data),data.size());
        broken.close();
        bool completed=false;
        std::unique_ptr<QTimer> summary;
        auto prompt=onModal([&]{
            auto *d=modal("repairDialog");
            QVERIFY(d);
            auto *source=d->findChild<QLineEdit *>("repairSource");
            auto *target=d->findChild<QLineEdit *>("repairTarget");
            auto *go=d->findChild<QPushButton *>("startRepair");
            QVERIFY(source&&target&&go);
            source->setText(src);
            QVERIFY(target->text().endsWith("-repaired.zip"));
            target->setText(src);
            QVERIFY(!go->isEnabled());
            target->setText(plan.path);
            QVERIFY(!go->isEnabled());
            target->setText(out);
            QVERIFY(go->isEnabled());
            shot(d,"repair");
            QTest::mouseClick(go,Qt::LeftButton);
            summary=onModal([&]{
                auto *result=QApplication::activeModalWidget();
                QCOMPARE(result->windowTitle(),QString("修复已完成"));
                const auto report=result->findChild<QLabel *>()->text();
                QVERIFY(report.contains("已恢复 1 项，已跳过 1 项"));
                QVERIFY(report.contains("截断"));
                shot(result,"repair-result");
                completed=true;
                result->close();
            });
        });
        window->findChild<QAction *>("act-repair")->trigger();
        QVERIFY(completed);
        QCOMPARE(window->current().name(),QString("修复结果.zip"));
        QVERIFY(broken.open(QIODevice::ReadOnly));
        QCOMPARE(broken.readAll(),data);
        try {QCOMPARE(Engine().preview(window->current(),"示例.txt"),original);}
        catch(const Error &e){QFAIL(qPrintable(e.message+" "+e.detail));}
    }
    void compressionOptions() {
        Options prefs(temp.filePath("compression.ini"));
        SettingsDialog settings(window.get(),prefs,4);
        settings.show();
        QTRY_VERIFY(settings.isVisible());
        auto *format=settings.findChild<QComboBox *>("opt-format");
        auto *path=settings.findChild<QLineEdit *>("opt-packDirectory");
        auto *more=settings.findChild<QCheckBox *>("opt-morePack");
        QVERIFY(format&&path&&more);
        format->setCurrentIndex(format->findData("7z"));
        const auto base=temp.filePath("压缩目标");
        path->setText(QDir::toNativeSeparators(base));
        more->setChecked(false);
        shot(&settings,"settings-pack");
        QTest::mouseClick(settings.findChild<QPushButton *>("settingsOk"),Qt::LeftButton);
        QCOMPARE(settings.result(),int(QDialog::Accepted));
        QCOMPARE(prefs.get("format").toString(),QString("7z"));
        QCOMPARE(prefs.get("packDirectory").toString(),base);
        PackDialog dialog(window.get(),prefs,{fixture});
        dialog.show();
        QTRY_VERIFY(dialog.isVisible());
        auto *show=dialog.findChild<QCheckBox *>("packMore");
        auto *remove=dialog.findChild<QCheckBox *>("packDiscard");
        auto *verify=dialog.findChild<QCheckBox *>("packVerify");
        auto *each=dialog.findChild<QCheckBox *>("packEach");
        auto *levels=dialog.findChild<QComboBox *>("packLevel");
        auto *formats=dialog.findChild<QComboBox *>("packFormat");
        QVERIFY(show&&remove&&verify&&each&&levels&&formats);
        QCOMPARE(formats->currentData().toString(),QString("7z"));
        QVERIFY(!show->isChecked() && !levels->isVisible());
        show->setChecked(true);
        QVERIFY(levels->isVisible());
        levels->setCurrentIndex(0);
        formats->setCurrentIndex(formats->findData("tgz"));
        QCOMPARE(levels->currentIndex(),1);
        QVERIFY(!(levels->model()->index(0,0).flags()&Qt::ItemIsEnabled));
        formats->setCurrentIndex(formats->findData("7z"));
        QVERIFY(levels->model()->index(0,0).flags()&Qt::ItemIsEnabled);
        remove->setChecked(true);each->setChecked(true);
        QVERIFY(verify->isChecked() && !verify->isEnabled());
        show->setChecked(false);
        QVERIFY(!remove->isChecked() && !each->isChecked());
        QVERIFY(verify->isEnabled());
        QTest::mouseClick(dialog.findChild<QPushButton *>("packStart"),Qt::LeftButton);
        QCOMPARE(dialog.result(),int(QDialog::Accepted));
        QCOMPARE(dialog.plans.size(),1);
        QCOMPARE(dialog.plans.first().path,base+"/项目.7z");
        QVERIFY(!dialog.recycle);
    }
    void extractActions() {
        Options prefs(temp.filePath("extraction.ini"));
        Archive a;
        try {a=Engine().open(sample);}
        catch(const Error &e){QFAIL(qPrintable(e.message+" "+e.detail));}
        ExtractDialog dialog(window.get(),prefs,a,{"项目/资料/示例.txt"});
        dialog.show();
        dialog.activateWindow();
        QTRY_VERIFY(dialog.isActiveWindow());
        auto *all=dialog.findChild<QRadioButton *>("extractAll");
        auto *tree=dialog.findChild<QTreeView *>("extractTree");
        auto *destination=dialog.findChild<QComboBox *>("extractPath");
        auto *after=dialog.findChild<QComboBox *>("extractAfter");
        auto *enable=dialog.findChild<QCheckBox *>("extractAfterEnabled");
        auto *go=dialog.findChild<QPushButton *>("extractStart");
        QVERIFY(all&&tree&&destination&&after&&enable&&go);
        QVERIFY(!all->isChecked());
        QCOMPARE(after->currentIndex(),1);
        QVERIFY(!(after->model()->index(0,0).flags()&Qt::ItemIsEnabled));
        QVERIFY(!(after->model()->index(2,0).flags()&Qt::ItemIsEnabled));
        all->setChecked(true);
        QVERIFY(after->model()->index(0,0).flags()&Qt::ItemIsEnabled);
        tree->setFocus();
        QTRY_VERIFY(tree->hasFocus()&&tree->currentIndex().isValid());
        const auto initial=tree->currentIndex();
        QTest::keyClick(tree,Qt::Key_Up);
        QTRY_VERIFY(tree->currentIndex()!=initial);
        const auto expected=tree->currentIndex().data(QFileSystemModel::FilePathRole).toString();
        QCOMPARE(QDir::fromNativeSeparators(destination->currentText()),expected);
        destination->setEditText(temp.filePath("仅选择目标"));
        enable->setChecked(true);
        after->setCurrentIndex(2);
        bool declined=false;
        auto confirm=onModal([&]{
            auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(box);
            declined=true;
            box->reject();
        });
        QTest::mouseClick(go,Qt::LeftButton);
        QVERIFY(declined&&dialog.isVisible());
        enable->setChecked(false);
        QTest::mouseClick(go,Qt::LeftButton);
        QCOMPARE(dialog.result(),int(QDialog::Accepted));
        QVERIFY(!dialog.recycle&&!dialog.quit);
        QVERIFY(dialog.request.selection.isEmpty());
        QVERIFY(QFileInfo::exists(sample));
    }
    void cleanupTestCase(){window.reset();}
};
QTEST_MAIN(InterfaceTest)
#include "ui_test.moc"
