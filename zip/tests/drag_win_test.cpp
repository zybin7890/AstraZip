#include "drag_win.h"

#include <QElapsedTimer>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
// clang-format off
#include <qt_windows.h>
#include <shlobj.h>
// clang-format on

using namespace az;
namespace
{
struct Release
{
    template <typename T>
    void operator() ( T* object ) const
    {
        object->Release ();
    }
};
template <typename T>
using Owned = std::unique_ptr<T, Release>;

void writeFile ( const QString& path, const QByteArray& content )
{
    QFile file ( path );
    QVERIFY ( file.open ( QIODevice::WriteOnly ) );
    QCOMPARE ( file.write ( content ), content.size () );
}
QByteArray readFile ( const QString& path )
{
    QFile f ( path );
    if ( !f.open ( QIODevice::ReadOnly ) )
        return {};
    return f.readAll ();
}

void dropOnFolder ( const QString& path, IDataObject* files )
{
    QVERIFY ( QDir ().mkpath ( path ) );
    IShellItem* item = nullptr;
    QCOMPARE (
        SHCreateItemFromParsingName (
            qUtf16Printable ( QDir::toNativeSeparators ( path ) ),
            nullptr,
            IID_PPV_ARGS ( &item )
        ),
        S_OK
    );
    const Owned<IShellItem> folder ( item );
    IDropTarget*            target = nullptr;
    QCOMPARE ( folder->BindToHandler ( nullptr, BHID_SFUIObject, IID_PPV_ARGS ( &target ) ), S_OK );
    const Owned<IDropTarget> release ( target );
    DWORD                    effect = DROPEFFECT_COPY;
    POINTL                   point{};
    QCOMPARE ( target->DragEnter ( files, MK_LBUTTON, point, &effect ), S_OK );
    QCOMPARE ( effect, DWORD ( DROPEFFECT_COPY ) );
    QCOMPARE ( target->Drop ( files, 0, point, &effect ), S_OK );
    QCOMPARE ( effect, DWORD ( DROPEFFECT_COPY ) );
}
} // namespace

class DragTest final : public QObject
{
    Q_OBJECT
    QTemporaryDir    dir;
    const QString    large = "拖放-📁.bin", small = "数据.txt";
    const QByteArray content = QByteArray ( "1234567890123456" ).repeated ( 1200000 ) + '!';
    const QByteArray text    = "第二个文件。";
    FORMATETC        descriptor{
        CLIPFORMAT ( RegisterClipboardFormatW ( L"FileGroupDescriptorW" ) ),
        nullptr,
        DVASPECT_CONTENT,
        -1,
        TYMED_HGLOBAL
    };
    FORMATETC contents{
        CLIPFORMAT ( RegisterClipboardFormatW ( L"FileContents" ) ),
        nullptr,
        DVASPECT_CONTENT,
        0,
        TYMED_ISTREAM
    };

private slots:
    void initTestCase ()
    {
        QVERIFY ( dir.isValid () );
        QVERIFY ( SUCCEEDED ( OleInitialize ( nullptr ) ) );
        writeFile ( dir.filePath ( large ), content );
        writeFile ( dir.filePath ( small ), text );
    }
    void cleanupTestCase ()
    {
        OleUninitialize ();
    }
    void stream_data ()
    {
        QTest::addColumn<QString> ( "method" );
        QTest::newRow ( "stored" ) << QString ( "Store" );
        QTest::newRow ( "deflated" ) << QString ( "Deflate" );
    }
    void stream ()
    {
        QFETCH ( QString, method );
        const QStringList names{ large, small };
        Pack              plan{ dir.filePath ( method + ".zip" ), { dir.filePath ( large ), dir.filePath ( small ) } };
        plan.method = method;
        Engine engine;
        auto   archive = engine.open ( engine.create ( plan ) );
        QVERIFY ( archive.nativeZip );
        QCOMPARE ( archive.entry ( large ).deflated, method == "Deflate" );
        QVERIFY ( !detail::zipDragData ( archive, { small } ) );
        QVERIFY ( !detail::zipDragData ( archive, { large, large } ) );
        {
            QElapsedTimer timer;
            timer.start ();
            Owned<IDataObject> files ( detail::zipDragData ( archive, names ) );
            QVERIFY ( files );
            qInfo () << method << "bytes" << content.size () << "ready us" << timer.nsecsElapsed () / 1000;
            STGMEDIUM desc{};
            QCOMPARE ( files->GetData ( &descriptor, &desc ), S_OK );
            const auto freeDescriptor = qScopeGuard (
                [ & ]
                {
                    ReleaseStgMedium ( &desc );
                }
            );
            auto* group = static_cast<FILEGROUPDESCRIPTORW*> ( GlobalLock ( desc.hGlobal ) );
            QVERIFY ( group );
            QCOMPARE ( group->cItems, 2u );
            QCOMPARE ( QString::fromWCharArray ( group->fgd[ 0 ].cFileName ), large );
            QCOMPARE ( group->fgd[ 0 ].nFileSizeLow, DWORD ( content.size () ) );
            QCOMPARE ( QString::fromWCharArray ( group->fgd[ 1 ].cFileName ), small );
            GlobalUnlock ( desc.hGlobal );
            STGMEDIUM medium{};
            contents.lindex = 2;
            QCOMPARE ( files->GetData ( &contents, &medium ), DV_E_LINDEX );
            contents.lindex = 0;
            QCOMPARE ( files->GetData ( &contents, &medium ), S_OK );
            const auto freeStream = qScopeGuard (
                [ & ]
                {
                    ReleaseStgMedium ( &medium );
                }
            );
            auto*   reader = medium.pstm;
            STATSTG info{};
            QCOMPARE ( reader->Stat ( &info, STATFLAG_DEFAULT ), S_OK );
            QVERIFY ( info.pwcsName );
            QCOMPARE ( QString::fromWCharArray ( info.pwcsName ), large );
            CoTaskMemFree ( info.pwcsName );
            info = {};
            QCOMPARE ( reader->Stat ( &info, STATFLAG_NONAME ), S_OK );
            QCOMPARE ( info.cbSize.QuadPart, quint64 ( content.size () ) );
            LARGE_INTEGER badOrigin{};
            QCOMPARE ( reader->Seek ( badOrigin, 99, nullptr ), STG_E_INVALIDFUNCTION );
            LARGE_INTEGER tooFar{};
            tooFar.QuadPart = content.size () + 1;
            QCOMPARE ( reader->Seek ( tooFar, STREAM_SEEK_SET, nullptr ), STG_E_INVALIDFUNCTION );
            ULONG written = 0;
            QCOMPARE ( reader->Write ( "x", 1, &written ), STG_E_ACCESSDENIED );
            QCOMPARE ( reader->SetSize ( {} ), STG_E_ACCESSDENIED );
            FORMATETC badFmt = descriptor;
            badFmt.dwAspect  = DVASPECT_THUMBNAIL;
            QCOMPARE ( files->QueryGetData ( &badFmt ), DV_E_DVASPECT );
            badFmt       = descriptor;
            badFmt.tymed = TYMED_ISTREAM;
            QCOMPARE ( files->QueryGetData ( &badFmt ), DV_E_TYMED );
            badFmt          = descriptor;
            badFmt.cfFormat = CF_UNICODETEXT;
            QCOMPARE ( files->QueryGetData ( &badFmt ), DV_E_FORMATETC );
            LARGE_INTEGER offset{};
            offset.QuadPart = -7;
            QCOMPARE ( reader->Seek ( offset, STREAM_SEEK_END, nullptr ), S_OK );
            ULONG got = 0;
            char  tail[ 11 ]{};
            QCOMPARE ( reader->Read ( tail, 11, &got ), S_FALSE );
            QCOMPARE ( got, 7u );
            QCOMPARE ( QByteArray ( tail, 7 ), content.last ( 7 ) );
            QCOMPARE ( reader->Seek ( {}, STREAM_SEEK_SET, nullptr ), S_OK );
            IStream* sink = nullptr;
            QCOMPARE ( CreateStreamOnHGlobal ( nullptr, TRUE, &sink ), S_OK );
            QVERIFY ( sink );
            const Owned<IStream> freeSink ( sink );
            ULARGE_INTEGER       copiedIn{}, copiedOut{}, req{};
            req.QuadPart = quint64 ( content.size () ) + 1024;
            QCOMPARE ( reader->CopyTo ( sink, req, &copiedIn, &copiedOut ), S_OK );
            QCOMPARE ( copiedIn.QuadPart, quint64 ( content.size () ) );
            QCOMPARE ( copiedOut.QuadPart, quint64 ( content.size () ) );
            QCOMPARE ( reader->Seek ( {}, STREAM_SEEK_SET, nullptr ), S_OK );
            IStream* copy = nullptr;
            QCOMPARE ( reader->Clone ( &copy ), S_OK );
            const Owned<IStream> clone ( copy );
            QCOMPARE ( copy->Read ( tail, 11, &got ), S_OK );
            QCOMPARE ( QByteArray ( tail, 11 ), content.first ( 11 ) );
            if ( qEnvironmentVariableIsSet ( "ASTRAZIP_TEST_SHELL_DROP" ) )
            {
                const auto target = dir.filePath ( method + "-drop" );
                timer.restart ();
                dropOnFolder ( target, files.get () );
                QTRY_COMPARE ( QFileInfo ( target + "/" + large ).size (), content.size () );
                QCOMPARE ( readFile ( target + "/" + large ), content );
                QCOMPARE ( readFile ( target + "/" + small ), text );
                qInfo () << method << "Windows shell drop + readback ms" << timer.elapsed ();
            }
            files.reset ();
            QByteArray actual ( content.size (), Qt::Uninitialized );
            for ( ULONG pos = 0; pos < actual.size (); pos += got )
            {
                const auto chunk = ULONG ( std::min<qsizetype> ( 11003, actual.size () - pos ) );
                QCOMPARE ( reader->Read ( actual.data () + pos, chunk, &got ), S_OK );
                QCOMPARE ( got, chunk );
            }
            QCOMPARE ( actual, content );
            QCOMPARE ( reader->Read ( tail, 11, &got ), S_FALSE );
            QCOMPARE ( got, 0u );
        }
        {
            auto bad = archive;
            bad.entries[ bad.index.value ( large ) ].dataCrc ^= 1;
            Owned<IDataObject> files ( detail::zipDragData ( bad, names ) );
            QVERIFY ( files );
            STGMEDIUM medium{};
            QCOMPARE ( files->GetData ( &contents, &medium ), S_OK );
            const auto release = qScopeGuard (
                [ & ]
                {
                    ReleaseStgMedium ( &medium );
                }
            );
            QByteArray result ( content.size (), Qt::Uninitialized );
            QCOMPARE ( medium.pstm->Read ( result.data (), ULONG ( result.size () ), nullptr ), STG_E_READFAULT );
        }
        {
            auto badTime                                                = archive;
            badTime.entries[ badTime.index.value ( large ) ].modifiedMs = -999999999999999LL;
            Owned<IDataObject> files ( detail::zipDragData ( badTime, names ) );
            QVERIFY ( files );
            STGMEDIUM desc{};
            QCOMPARE ( files->GetData ( &descriptor, &desc ), S_OK );
            const auto freeDesc = qScopeGuard (
                [ & ]
                {
                    ReleaseStgMedium ( &desc );
                }
            );
            auto* group = static_cast<FILEGROUPDESCRIPTORW*> ( GlobalLock ( desc.hGlobal ) );
            QVERIFY ( group );
            QVERIFY ( !( group->fgd[ 0 ].dwFlags & FD_WRITESTIME ) );
            GlobalUnlock ( desc.hGlobal );
        }
        writeFile ( plan.path + ":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n" );
        archive = engine.open ( plan.path );
        QVERIFY ( !detail::zipDragData ( archive, names ) );
    }
};

QTEST_GUILESS_MAIN ( DragTest )
#include "drag_win_test.moc"
