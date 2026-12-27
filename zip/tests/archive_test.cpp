#include "archive.h"
#include "zipx_fixture.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>
#include <QTest>

using namespace az;
namespace
{
void write ( const QString& path, const QByteArray& data )
{
    QVERIFY ( QDir ().mkpath ( QFileInfo ( path ).absolutePath () ) );
    QFile out ( path );
    QVERIFY ( out.open ( QIODevice::WriteOnly ) );
    QCOMPARE ( out.write ( data ), data.size () );
}
QByteArray bytes ( const QString& path )
{
    QFile f ( path );
    if ( !f.open ( QIODevice::ReadOnly ) )
        return {};
    return f.readAll ();
}
template <class F>
bool fails ( F operation, Error::Type type = Error::General )
{
    try
    {
        operation ();
    }
    catch ( const Error& e )
    {
        return e.type == type;
    }
    return false;
}
} // namespace
class ArchiveTest final : public QObject
{
    Q_OBJECT
    QTemporaryDir dir;
    Engine        engine;
    QString       input, source, other;
    QByteArray    data = QByteArray ( "年度报告 2026\n" ).repeated ( 2048 );
    QString       f ( const QString& name )
    {
        return dir.filePath ( name );
    }
    Pack pack ( QString name )
    {
        Pack p;
        p.path   = f ( name );
        p.inputs = { input };
        p.format = name.section ( '.', 1 );
        return p;
    }
    void verifyDocumentReadOnly ( const Archive& a, const Entry& item )
    {
        QVERIFY ( !a.canUpdateDocument ( item ) );
        const auto file = f ( "替换/" + item.name () );
        write ( file, "replacement" );
        try
        {
            engine.edit ( a, { Edit::Document, { file }, item.parent () } );
            QFAIL ( "Read-only document was updated" );
        }
        catch ( const Error& e )
        {
            QVERIFY2 ( e.message.contains ( "不能回写" ), qPrintable ( e.message ) );
            QCOMPARE ( e.detail, item.path );
        }
    }
private slots:
    void initTestCase ()
    {
        QVERIFY ( dir.isValid () );
        QVERIFY2 ( !Engine::executable ().isEmpty (), "Install 7zz or 7-Zip" );
        input  = f ( "项目" );
        source = "项目/文稿/报告.txt";
        other  = "项目/记录.txt";
        write ( f ( source ), data );
        write ( f ( other ), "abc" );
        write ( f ( "项目/空文件" ), {} );
        QVERIFY ( QDir ().mkpath ( f ( "项目/空目录" ) ) );
    }
    void portableNames ()
    {
        for (
            const auto* name :
            { "",
                "/",
                "C:/a",
                "\\\\server\\p",
                "../tmp",
                "./a",
                "a/../b",
                "x//b",
                "lead/trailing.",
                "abc ",
                "con.txt",
                "NUL",
                "Lpt2.doc",
                "abc:ADS",
                "dir\\file",
                "bad\nname",
                "?wild",
                "a/COM².txt" }
        )
            QVERIFY2 ( !validPath ( name ), name );
        QVERIFY ( validPath ( "作品/报告 (1).doc" ) );
        QVERIFY ( validPath ( "music/.cue" ) );
        QCOMPARE ( compactSelection ( { "abc/a", "abc", "abc", "abc/a/b" } ), QStringList{ "abc" } );
    }
    void formatCases_data ()
    {
        QTest::addColumn<QString> ( "format" );
        for ( auto s : packFormats () )
            QTest::newRow ( s.toLatin1 ().data () ) << s;
    }
    void formatCases ()
    {
        QFETCH ( QString, format );
        auto p = pack ( "roundtrip." + format );
        if ( rawStream ( format ) )
        {
            QVERIFY ( fails (
                [ & ]
                {
                    engine.create ( p );
                }
            ) );
            p.inputs = { f ( source ) };
            p.path   = f ( "报告.txt." + format );
        }
        try
        {
            const auto path = engine.create ( p );
            const auto a    = engine.open ( path );
            QCOMPARE ( a.format, canonicalFormat ( format ) );
            if ( format == "exe" )
            {
                QVERIFY ( path.endsWith ( ".exe" ) );
                QVERIFY ( bytes ( path ).startsWith ( "MZ" ) );
                QVERIFY ( looksLikeArchive ( path ) );
                QVERIFY ( !looksLikeArchive ( Engine::executable () ) );
                QVERIFY ( !a.editable () );
                p.path      = f ( "split.exe" );
                p.volumeMiB = 1;
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.create ( p );
                    }
                ) );
                QVERIFY ( !QFileInfo::exists ( p.path ) );
            }
            if ( rawStream ( format ) )
            {
                QCOMPARE ( a.files, 1 );
                QCOMPARE ( a.folders, 0 );
                const QString key = a.entries.constFirst ().path;
                QCOMPARE ( engine.preview ( a, key ), data );
                engine.test ( a );
                const auto dir    = f ( "单文件-" + format );
                const auto result = engine.extract ( a, { dir, { key } } );
                QCOMPARE ( result.written, 1 );
                QCOMPARE ( bytes ( dir + "/" + key ), data );
                return;
            }
            QCOMPARE ( a.files, 3 );
            QCOMPARE ( a.folders, 3 );
            if ( format == "zip" )
                QVERIFY ( a.nativeZip );
            if ( format == "zipx" )
                QVERIFY ( a.entry ( source ).method.startsWith ( "LZMA" ) );
            QCOMPARE ( a.entry ( source ).size, data.size () );
            QCOMPARE ( a.unpacked, data.size () + 3 );
            QCOMPARE ( a.extractTo (), dir.path () );
            QCOMPARE ( engine.preview ( a, source ), data );
            QCOMPARE ( engine.preview ( a, "项目/空文件" ), QByteArray{} );
            engine.test ( a );
            auto out    = f ( "还原-" + format );
            auto result = engine.extract ( a, { out, {} } );
            QCOMPARE ( result.written, 3 );
            QCOMPARE ( bytes ( out + "/" + source ), data );
            QVERIFY ( QFileInfo ( out + "/项目/空目录" ).isDir () );
            auto chosen = f ( "选区-" + format );
            auto one    = engine.extract ( a, { chosen, { "项目/文稿", source } } );
            QCOMPARE ( one.written, 1 );
            QCOMPARE ( bytes ( chosen + "/" + source ), data );
            QVERIFY ( !QFileInfo::exists ( chosen + "/" + other ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.create ( p );
                }
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void unicodeCommandLine ()
    {
        auto run = [ & ] ( QStringList args, int expected ) -> QJsonObject
        {
            QProcess child;
            child.setWorkingDirectory ( dir.path () );
            child.start ( QCoreApplication::applicationDirPath () + "/AstraZip", args );
            if ( !child.waitForFinished ( 10000 ) || child.exitStatus () != QProcess::NormalExit
                 || child.exitCode () != expected )
                return {};
            return QJsonDocument::fromJson ( child.readAllStandardOutput () ).object ();
        };
        const auto path = f ( "한 글 文件 😺.txt" );
        write ( path, "abc" );
        for (
            auto args :
            { QStringList{ "--hash", path },
                QStringList{ "-platform", "offscreen", "-style", "Fusion", "--hash", "--", path } }
        )
        {
            const auto result = run ( args, 0 );
            QVERIFY ( result[ "ok" ].toBool () );
            QCOMPARE ( result[ "crc32" ].toString ().toUpper (), "352441C2" );
        }
        // Under ACP 936 these names may all match the CRT's "??? ??.txt".
        const QString target = "한국어 🎧.txt";
        write ( f ( target ), "abc" );
        write ( f ( "-한글 🌌.txt" ), "other" );
        write ( f ( "abc zz.txt" ), "wrong" );
        for (
            auto args :
            { QStringList{ "--hash", target },
                QStringList{ "-platform", "offscreen", "-style", "Fusion", "--hash", target },
                QStringList{ "-platform", "offscreen", "--hash", "--", target } }
        )
        {
            const auto result = run ( args, 0 );
            QVERIFY ( result[ "ok" ].toBool () );
            QCOMPARE ( result[ "crc32" ].toString ().toUpper (), "352441C2" );
        }
        const QString absent = "음악실 🎼.txt";
        QCOMPARE ( run ( { "--list", absent }, 2 )[ "detail" ].toString (), absent );
        for ( const auto& missing : QStringList{ "quote \" 한글.txt", "한글\\x\\\"z", "-style" } )
        {
            const auto result = run ( { "--list", "--", missing }, 2 );
            QCOMPARE ( result[ "detail" ].toString (), missing );
        }
    }
    void zpaqStream ()
    {
        // A level-2, unmodelled stream with no dependency on the writer.
        const auto segment = [] ( const QByteArray& name, const QByteArray& data, const QByteArray& attr = "w32" )
        {
            auto block = QByteArray::fromHex ( "376b5374a03183d38cb228b0d37a5051020107000000000000000001" );
            block += name + '\0' + QByteArray::number ( data.size () ) + " 20260102030405 " + attr;
            block += QByteArray ( 2, '\0' );
            const auto size = qToBigEndian ( quint32 ( data.size () + 1 ) );
            block.append ( reinterpret_cast<const char*> ( &size ), 4 );
            block += '\0';
            block += data;
            block += QByteArray::fromHex ( "00000000fd" );
            block += QCryptographicHash::hash ( data, QCryptographicHash::Sha1 );
            block += char ( 255 );
            return block;
        };
        const auto name   = QByteArray ( "资料/笔记 " ) + QByteArray::fromHex ( "eda0bdedb880" ) + ".txt";
        const auto first  = segment ( name, "part one" );
        const auto second = segment ( {}, " and part two" );
        const auto path   = f ( "stream.ZPAQ" );
        write ( path, first + second + segment ( "more.txt", "ok", "u33188" ) );
        try
        {
            const auto a = engine.open ( path );
            QVERIFY ( a.zpaq && !a.editable () );
            QCOMPARE ( a.files, 2 );
            QCOMPARE ( a.folders, 1 );
            const QString item = "资料/笔记 😀.txt";
            QCOMPARE ( engine.preview ( a, item ), QByteArray ( "part one and part two" ) );
            engine.test ( a );
            const auto dest = f ( "stream-out" );
            QCOMPARE ( engine.extract ( a, { dest, { "资料" } } ).written, 1 );
            QCOMPARE ( bytes ( dest + '/' + item ), QByteArray ( "part one and part two" ) );
            QVERIFY ( !QFileInfo::exists ( dest + "/more.txt" ) );
            auto damaged = first + second;
            damaged[ damaged.size () - 2 ] ^= 1;
            write ( path, damaged );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( a );
                }
            ) ); // changed since listing
            const auto broken = engine.open ( path );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( broken );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( broken, { dest, {}, Conflict::Replace } );
                }
            ) );
            QCOMPARE ( bytes ( dest + '/' + item ), QByteArray ( "part one and part two" ) );
            auto tooLarge  = first;
            tooLarge[ 20 ] = 31; // requested model exceeds the configured memory budget
            const QList<QByteArray> invalid{
                tooLarge,
                first.chopped ( 5 ),
                segment ( "../outside", "x" ),
                segment ( "link", "x", "u41471" ),
                segment ( "junction", "x", "w1024" ),
                segment ( "A", "1" ) + segment ( "a", "2" ),
                segment ( QByteArray::fromHex ( "eda0bd" ), "x" )
            };
            for ( const auto& blob : invalid )
            {
                write ( path, blob );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.open ( path );
                    }
                ) );
            }
            QVERIFY ( !QFileInfo::exists ( f ( "outside" ) ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }

    void zpaqJournal ()
    {
        try
        {
            Pack          p    = pack ( "journal.zpaq" );
            const QString name = "测试 🌿.txt";
            p.inputs           = { f ( name ) };
            const auto content = QByteArray ( "AstraZip ZPAQ sample\n" ).repeated ( 72000 );
            write ( p.inputs.constFirst (), content );
            p.level         = 1;
            const auto path = engine.create ( p );
            const auto a    = engine.open ( path );
            QVERIFY ( a.zpaq && a.solid && !a.editable () );
            QVERIFY ( looksLikeArchive ( path ) );
            QCOMPARE ( engine.preview ( a, name ), content );
            Engine limited;
            limited.memoryMiB = 1;
            QVERIFY ( fails (
                [ & ]
                {
                    limited.test ( a );
                }
            ) );
            Engine cancel;
            int    polls     = 0;
            cancel.cancelled = [ & ]
            {
                return ++polls >= 32;
            };
            const auto dest = f ( "interrupted" );
            QVERIFY ( fails (
                [ & ]
                {
                    cancel.extract ( a, { dest, {} } );
                },
                Error::Cancelled
            ) );
            QVERIFY ( !QFileInfo::exists ( dest + '/' + name ) );
            const auto archive = bytes ( path );
            auto       broken  = archive;
            const auto tag     = QByteArray::fromHex ( "376b5374a03183d38cb228b0d37a5051" );
            const auto d = broken.indexOf ( tag, 1 ), h = broken.indexOf ( tag, d + 1 );
            QVERIFY ( d > 0 && h > d + 22 );
            broken[ h - 2 ] ^= 1; // data block checksum
            write ( f ( "bad.zpaq" ), broken );
            const auto bad = engine.open ( f ( "bad.zpaq" ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( bad );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.preview ( bad, name );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( bad, { dest, {} } );
                }
            ) );
            QVERIFY ( !QFileInfo::exists ( dest + '/' + name ) );
            write ( f ( "truncated.zpaq" ), archive.chopped ( 11 ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.open ( f ( "truncated.zpaq" ) );
                }
            ) );
            p.replace        = true;
            polls            = 0;
            cancel.cancelled = [ & ]
            {
                return ++polls >= 8;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    cancel.create ( p );
                },
                Error::Cancelled
            ) );
            QCOMPARE ( bytes ( path ), archive );
            p.volumeMiB = 1;
            QVERIFY ( fails (
                [ & ]
                {
                    engine.create ( p );
                }
            ) );
            p.volumeMiB = 0;
            p.password  = "test";
            QVERIFY ( fails (
                [ & ]
                {
                    engine.create ( p );
                }
            ) );
            QCOMPARE ( bytes ( path ), archive );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void asarReader ()
    {
        const auto       path = f ( "embedded.ASAR" );
        const QByteArray json =
            R"({"files":{"sub":{"files":{"a.txt":{"size":3,"offset":"0","integrity":{"algorithm":"SHA256","hash":"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"}}}}}})";
        const auto  padded = quint32 ( ( json.size () + 3 ) & ~3 );
        QByteArray  raw;
        QDataStream stream ( &raw, QIODevice::WriteOnly );
        stream.setByteOrder ( QDataStream::LittleEndian );
        stream << quint32 ( 4 ) << quint32 ( 8 + padded ) << quint32 ( 4 + padded ) << quint32 ( json.size () );
        raw += json.leftJustified ( padded, '\0' ) + "abc";
        write ( path, raw );
        try
        {
            QVERIFY ( looksLikeArchive ( path ) );
            const auto a = engine.open ( path );
            QCOMPARE ( a.format, "asar" );
            QVERIFY ( !a.editable () );
            QCOMPARE ( engine.preview ( a, "sub/a.txt" ), "abc" );
            engine.test ( a );
            QCOMPARE ( engine.extract ( a, { f ( "asar-out" ), { "sub" } } ).written, 1 );
            QCOMPARE ( bytes ( f ( "asar-out/sub/a.txt" ) ), "abc" );
            Pack out;
            out.path             = f ( "from-asar.zip" );
            const auto converted = engine.open ( engine.convert ( a, out ) );
            QCOMPARE ( engine.preview ( converted, "sub/a.txt" ), "abc" );
            raw.back () = 'd';
            write ( path, raw );
            const auto damaged = engine.open ( path );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( damaged );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.preview ( damaged, "sub/a.txt" );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( damaged, { f ( "asar-out" ), {}, Conflict::Replace } );
                }
            ) );
            QCOMPARE ( bytes ( f ( "asar-out/sub/a.txt" ) ), "abc" );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + e.detail ) );
        }
    }
    void uuReader ()
    {
        const auto path = f ( "mail.uu" );
        write (
            path,
            "begin 644 a b.txt\r\n#04)#\r\n\x60\r\nend\r\n"
            "begin 644 sub/c.txt\n!00  \n \nend\n"
        );
        try
        {
            QVERIFY ( looksLikeArchive ( path ) && looksLikeArchive ( "file.UUE" ) );
            const auto a = engine.open ( path );
            QCOMPARE ( a.format, "uue" );
            QCOMPARE ( a.files, 2 );
            QVERIFY ( !a.editable () );
            engine.test ( a );
            QCOMPARE ( engine.preview ( a, "a b.txt" ), "ABC" );
            QCOMPARE ( engine.preview ( a, "sub/c.txt" ), "A" );
            QCOMPARE ( engine.extract ( a, { f ( "uu-out" ), { "sub" } } ).written, 1 );
            QCOMPARE ( bytes ( f ( "uu-out/sub/c.txt" ) ), "A" );
            QVERIFY ( !QFileInfo::exists ( f ( "uu-out/a b.txt" ) ) );
            Pack out;
            out.path             = f ( "from-uu.zip" );
            const auto converted = engine.open ( engine.convert ( a, out ) );
            QCOMPARE ( engine.preview ( converted, "a b.txt" ), "ABC" );
            write ( path, "begin 644 ../outside\n#04)#\n \nend\n" );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.open ( path );
                }
            ) );
            write ( path, "begin 644 short\n#04)\n \nend\n" );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.open ( path );
                }
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + e.detail ) );
        }
    }
    void alzFiles ()
    {
        // Locally generated raw Deflate for "abc". Include CP949 and UTF-8 names.
        auto sample = [] ( const QByteArray& name, quint8 flags = 0x40 )
        {
            QByteArray  buf;
            QDataStream out ( &buf, QIODevice::WriteOnly );
            out.setByteOrder ( QDataStream::LittleEndian );
            out << quint32 ( 0x015a4c41 ) << quint16 ( 10 ) << quint16 ( 0 ) << quint32 ( 0x015a4c42 )
                << quint16 ( name.size () ) << quint8 ( 32 ) << quint32 ( 0x54ac2c87 ) << flags << quint8 ( 0 )
                << quint16 ( 2 ) << quint32 ( 0x352441c2 ) << quint32 ( 5 ) << quint32 ( 3 );
            out.writeRawData ( name.constData (), name.size () );
            out.writeRawData ( "\x4b\x4c\x4a\x06\x00", 5 );
            out << quint32 ( 0x015a4c43 ) << quint64 ( 0 ) << quint32 ( 0x025a4c43 );
            return buf;
        };
        try
        {
            const auto path   = f ( "测试.alz" );
            const auto legacy = QByteArray::fromHex ( "c7d1b1db2e747874" );
            write ( path, sample ( legacy ) );
            const auto a = engine.open ( path );
            QCOMPARE ( a.format, "alz" );
            QVERIFY ( !a.editable () );
            QVERIFY ( looksLikeArchive ( "TEST.ALZ" ) );
            QCOMPARE ( a.entry ( "한글.txt" ).crc, "352441C2" );
            QCOMPARE ( engine.preview ( a, "한글.txt" ), "abc" );
            engine.test ( a );
            write ( path, sample ( "中文\\文稿.txt" ) );
            const auto b = engine.open ( path );
            QCOMPARE ( engine.extract ( b, { f ( "alz-out" ), { "中文" } } ).written, 1 );
            QCOMPARE ( bytes ( f ( "alz-out/中文/文稿.txt" ) ), "abc" );
            for (
                const auto& bad :
                { sample ( "../file" ), sample ( "a", 0x41 ), sample ( "a", 0x30 ), sample ( "a" ).chopped ( 1 ) }
            )
            {
                write ( path, bad );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.open ( path );
                    }
                ) );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void alzBzip2 ()
    {
        // Independent bz2 compression of "a" and "bc", reframed as two
        // bit-aligned DLZ blocks. No archive or data from a third party.
        const auto data =
            QByteArray::fromHex ( "444c5a0100000002004000400042308d1113168040000000800c0010001080415a2262d010" );
        const auto path   = f ( "legacy.alz" );
        auto       sample = [] ( const QByteArray& payload, quint32 crc = 0x352441c2u )
        {
            QByteArray  buf;
            QDataStream out ( &buf, QIODevice::WriteOnly );
            out.setByteOrder ( QDataStream::LittleEndian );
            out << quint32 ( 0x015a4c41 ) << quint32 ( 10 ) << quint32 ( 0x015a4c42 ) << quint16 ( 5 ) << quint8 ( 32 )
                << quint32 ( 0 ) << quint16 ( 0x40 ) << quint16 ( 1 ) << crc << quint32 ( payload.size () )
                << quint32 ( 3 );
            out.writeRawData ( "v.txt", 5 );
            out.writeRawData ( payload.constData (), payload.size () );
            out << quint32 ( 0x015a4c43 ) << quint64 ( 0 ) << quint32 ( 0x025a4c43 );
            return buf;
        };
        try
        {
            write ( path, sample ( data ) );
            const auto a = engine.open ( path );
            QCOMPARE ( a.entry ( "v.txt" ).method, "ALZ BZip2" );
            engine.test ( a );
            QCOMPARE ( engine.preview ( a, "v.txt" ), "abc" );
            const auto dest = f ( "legacy-out" );
            QCOMPARE ( engine.extract ( a, { dest, { "v.txt" } } ).written, 1 );
            QCOMPARE ( bytes ( dest + "/v.txt" ), "abc" );
            Pack p;
            p.path         = f ( "legacy.zip" );
            const auto zip = engine.open ( engine.convert ( a, p ) );
            QCOMPARE ( engine.preview ( zip, "v.txt" ), "abc" );
            write ( dest + "/v.txt", "keep" );
            for ( const auto& bad : { sample ( data.chopped ( 1 ) ), sample ( data + '\0' ), sample ( data, 0 ) } )
            {
                write ( path, bad );
                const auto damaged = engine.open ( path );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.extract ( damaged, { dest, {}, Conflict::Replace } );
                    }
                ) );
                QCOMPARE ( bytes ( dest + "/v.txt" ), "keep" );
            }
            // A damaged stream can keep adjusting a code length before the
            // first data symbol. It must remain cancellable at this stage.
            const auto prefix = QByteArray::fromHex ( "444c5a0100000080008000400042" );
            write ( path, sample ( prefix + QByteArray ( 16384, char ( 0xbb ) ) ) );
            const auto damaged = engine.open ( path );
            Engine     cancel;
            int        polls = 0;
            cancel.cancelled = [ & ]
            {
                return ++polls >= 8;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    cancel.test ( damaged );
                },
                Error::Cancelled
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }

    void eggAzo ()
    {
        // Self-generated unencrypted EGG. The first two 3-byte payloads
        // encode Q + a distance-1 match and v + history slot 23. The last
        // sub-block stores filtered bytes. Each sub-block resets its state.
        const auto sample = QByteArray::fromHex (
            "45474741000107000000000000002282e208e390850a000000009200000000000000ac91850a000500712e62696e"
            "0b95862c0009000040ba19e05bdb01002282e208130cb5020301920000004b00000020f77e242282e208"
            "310100000065000000030000006651a7290000001a000000030000001976c5d0"
            "00000013000000130000000001e800000000e9ffffffffe80123456700e90a0000000000000000000000002282e208"
        );
        const auto plain = QByteArray ( 101, 'Q' ) + QByteArray ( 26, 'v' )
                         + QByteArray::fromHex ( "01e8ffffffffe9f9ffffffe80123456700e90a" );
        const auto path = f ( "azo.egg" ), dest = f ( "azo-out" );
        try
        {
            write ( path, sample );
            const auto a = engine.open ( path );
            QCOMPARE ( a.entry ( "q.bin" ).method, "AZO" );
            engine.test ( a );
            QCOMPARE ( engine.preview ( a, "q.bin" ), plain );
            QCOMPARE ( engine.extract ( a, { dest, { "q.bin" } } ).written, 1 );
            QCOMPARE ( bytes ( dest + "/q.bin" ), plain );
            Pack p;
            p.path         = f ( "azo.zip" );
            const auto zip = engine.open ( engine.convert ( a, p ) );
            QCOMPARE ( engine.preview ( zip, "q.bin" ), plain );

            write ( dest + "/q.bin", "keep" );
            bool   stop = false;
            Engine cancel;
            cancel.progress = [ & ] ( int percent, const QString& )
            {
                stop = percent > 0;
            };
            cancel.cancelled = [ & ]
            {
                return stop;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    cancel.extract ( a, { dest, {}, Conflict::Replace } );
                },
                Error::Cancelled
            ) );
            QCOMPARE ( bytes ( dest + "/q.bin" ), "keep" );

            // A full MiB leaves no room for the probability model under this
            // budget. Reject the declaration before reading the short stream.
            const auto large = f ( "azo-limit.egg" );
            write (
                large,
                QByteArray::fromHex (
                    "45474741000107000000000000002282e208e390850a000000000000100000000000ac91850a000500712e62696e"
                    "0b95862c0009000040ba19e05bdb01002282e208130cb5020301000010001b000000000000002282e208"
                    "31000010000000000001001000017a0000000000000000000000002282e208"
                )
            );
            Engine limited;
            limited.memoryMiB   = 1;
            const auto oversize = limited.open ( large );
            try
            {
                limited.extract ( oversize, { dest, {}, Conflict::Replace } );
                QFAIL ( "AZO exceeded the decoder budget" );
            }
            catch ( const Error& e )
            {
                QVERIFY ( e.message.contains ( "解码缓存上限" ) );
            }
            QCOMPARE ( bytes ( dest + "/q.bin" ), "keep" );

            // Outer CRC, version, size XOR, match length, end marker.
            const auto start = sample.indexOf ( QByteArray::fromHex ( "310100000065" ) );
            QVERIFY ( start >= 8 );
            for ( const qsizetype offset : { start - 8, start, start + 13, start + 15, sample.size () - 5 } )
            {
                auto bad = sample;
                bad[ offset ] ^= 1;
                write ( path, bad );
                const auto damaged = engine.open ( path );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.test ( damaged );
                    }
                ) );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.extract ( damaged, { dest, {}, Conflict::Replace } );
                    }
                ) );
                QCOMPARE ( bytes ( dest + "/q.bin" ), "keep" );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }

    void eggSolid ()
    {
        // File boundaries are at 3, 32 and 47 bytes. The four raw Deflate
        // records end at 5, 25, 45 and 47. Record three needs record two's
        // history. The other two boundaries have explicit end-of-streams.
        const QByteArray plain = "ABCDEqrstuvwxyz0123456789qrstuvwxyz0123456789xy";
        QByteArray       buf;
        QDataStream      out ( &buf, QIODevice::WriteOnly );
        out.setByteOrder ( QDataStream::LittleEndian );
        constexpr quint32 end = 0x08e28222;
        out << quint32 ( 0x41474745 ) << quint16 ( 0x0100 ) << quint32 ( 7 ) << quint32 ( 0 ) << quint32 ( 0x24e5a060 )
            << quint8 ( 0 ) << quint16 ( 0 ) << end;
        quint32 id     = 0;
        auto    member = [ & ] ( QByteArray name, quint64 n, quint8 attr = 0 )
        {
            out << quint32 ( 0x0a8590e3 ) << id++ << n << quint32 ( 0x0a8591ac ) << quint8 ( 0 )
                << quint16 ( name.size () );
            out.writeRawData ( name.constData (), int ( name.size () ) );
            out << quint32 ( 0x2c86950b ) << quint8 ( 0 ) << quint16 ( 9 ) << quint64 ( 0 ) << attr << end;
        };
        member ( "first.txt", 3 );
        member ( "docs", 0, 128 );
        member ( "docs/body.txt", 29 );
        member ( "docs/empty.txt", 0 );
        member ( "last.txt", 15 );
        member ( "empty", 0, 128 );
        auto record = [ & ] ( quint32 n, quint32 crc, QByteArray data )
        {
            const auto off = buf.size ();
            out << quint32 ( 0x02b50c13 ) << quint8 ( 1 ) << quint8 ( 6 ) << n << quint32 ( data.size () ) << crc
                << end;
            out.writeRawData ( data.constData (), int ( data.size () ) );
            return off;
        };
        const auto first = record ( 5, 0x72d31ad5, QByteArray::fromHex ( "73747276710500" ) );
        record ( 20, 0x93f4343d, QByteArray::fromHex ( "2a2c2a2e292d2bafa8ac3230343236313533b7b004000000ffff" ) );
        const auto linked = record ( 20, 0x93f4343d, QByteArray::fromHex ( "2bc4220600" ) );
        const auto last   = record ( 2, 0x8fe62899, QByteArray::fromHex ( "aba80400" ) );
        out << end;
        const auto    path = f ( "solid.egg" ), dest = f ( "egg-solid" );
        const QString body = "docs/body.txt";
        try
        {
            write ( path, buf );
            const auto a = engine.open ( path );
            QVERIFY ( a.solid && !a.editable () );
            QCOMPARE ( a.method, "Deflate" );
            QCOMPARE ( a.unpacked, plain.size () );
            QCOMPARE ( a.files, 4 );
            QCOMPARE ( a.folders, 2 );
            QCOMPARE ( a.entry ( body ).packed, -1 );
            QVERIFY ( a.entry ( body ).crc.isEmpty () );
            engine.test ( a );
            QCOMPARE ( engine.preview ( a, body ), plain.mid ( 3, 29 ) );
            QCOMPARE ( engine.preview ( a, "last.txt" ), plain.mid ( 32 ) );
            QCOMPARE ( engine.preview ( a, "docs/empty.txt" ), QByteArray{} );
            QCOMPARE ( engine.extract ( a, { dest, { "docs" } } ).written, 2 );
            QCOMPARE ( bytes ( dest + '/' + body ), plain.mid ( 3, 29 ) );
            QVERIFY ( QFileInfo ( dest + "/docs/empty.txt" ).isFile () );
            QVERIFY ( !QFileInfo::exists ( dest + "/first.txt" ) && !QFileInfo::exists ( dest + "/last.txt" ) );
            const auto all = f ( "egg-all" );
            QCOMPARE ( engine.extract ( a, { all } ).written, 4 );
            QCOMPARE ( bytes ( all + "/first.txt" ) + bytes ( all + '/' + body ) + bytes ( all + "/last.txt" ), plain );
            QVERIFY ( QFileInfo ( all + "/empty" ).isDir () );
            Pack p;
            p.path         = f ( "solid-convert.zip" );
            const auto zip = engine.open ( engine.convert ( a, p ) );
            QCOMPARE ( engine.preview ( zip, body ), plain.mid ( 3, 29 ) );

            write ( dest + '/' + body, "keep" );
            const Unpack replace{ dest, { body }, Conflict::Replace };
            bool         stop = false;
            Engine       cancel;
            cancel.progress = [ & ] ( int percent, const QString& )
            {
                stop = percent > 0;
            };
            cancel.cancelled = [ & ]
            {
                return stop;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    cancel.extract ( a, replace );
                },
                Error::Cancelled
            ) );
            QCOMPARE ( bytes ( dest + '/' + body ), "keep" );
            for ( auto offset : { first + 6, linked + 4, last + 10, last + 14 } )
            {
                auto damaged = buf;
                damaged[ offset ] ^= ( offset == linked + 4 ? 3 : 1 );
                write ( path, damaged );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.test ( engine.open ( path ) );
                    }
                ) );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.extract ( engine.open ( path ), replace );
                    }
                ) );
                QCOMPARE ( bytes ( dest + '/' + body ), "keep" );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }

    void eggBlocks ()
    {
        // One EGG member, four independently encoded blocks. No third-party archive.
        QByteArray  buf;
        QDataStream out ( &buf, QIODevice::WriteOnly );
        out.setByteOrder ( QDataStream::LittleEndian );
        const quint32 end = 0x08e28222;
        out << quint32 ( 0x41474745 ) << quint16 ( 0x0100 ) << quint32 ( 7 ) << quint32 ( 0 ) << end
            << quint32 ( 0x0a8590e3 ) << quint32 ( 1 ) << quint64 ( 10 ) << quint32 ( 0x0a8591ac ) << quint8 ( 0 )
            << quint16 ( 5 );
        out.writeRawData ( "a.txt", 5 );
        out << end;
        auto block = [ & ] ( quint8 method, quint32 size, quint32 crc, QByteArray payload )
        {
            out << quint32 ( 0x02b50c13 ) << method << quint8 ( 0 ) << size << quint32 ( payload.size () ) << crc
                << end;
            out.writeRawData ( payload.constData (), payload.size () );
        };
        block ( 0, 3, 0x352441c2, "abc" );
        block ( 1, 3, 0x0cc4e161, QByteArray::fromHex ( "4b494d0300" ) );
        block (
            2,
            1,
            0x8cdc1683,
            QByteArray::fromHex ( "425a6839314159265359774bb01400000000800040200021184682ee48a70a120ee9760280" )
        );
        block ( 4, 3, 0x352441c2, QByteArray::fromHex ( "000000005d0000800000309888a44a8e9ffff6638000" ) );
        out << end;
        try
        {
            const auto path = f ( "多块.egg" );
            write ( path, buf );
            const auto a = engine.open ( path );
            QCOMPARE ( a.format, "egg" );
            QVERIFY ( !a.editable () );
            QVERIFY ( looksLikeArchive ( "a.egg" ) );
            QCOMPARE ( a.unpacked, 10 );
            QCOMPARE ( engine.preview ( a, "a.txt" ), "abcdefxabc" );
            engine.test ( a );
            QCOMPARE ( engine.extract ( a, { f ( "egg-out" ), {} } ).written, 1 );
            QCOMPARE ( bytes ( f ( "egg-out/a.txt" ) ), "abcdefxabc" );
            Engine cancelled;
            bool   stop        = false;
            cancelled.progress = [ & ] ( int p, const QString& )
            {
                if ( p > 0 )
                    stop = true;
            };
            cancelled.cancelled = [ & ]
            {
                return stop;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    cancelled.extract ( a, { f ( "stopped-egg" ), {} } );
                },
                Error::Cancelled
            ) );
            QVERIFY ( !QFileInfo::exists ( f ( "stopped-egg" ) ) );
            buf.replace ( "abc", "xyz" );
            write ( path, buf );
            const auto bad = engine.open ( path );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( bad );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.preview ( bad, "a.txt" );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( bad, { f ( "egg-out" ), {}, Conflict::Replace } );
                }
            ) );
            QCOMPARE ( bytes ( f ( "egg-out/a.txt" ) ), "abcdefxabc" );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void force7z ()
    {
        Engine external;
        external.forceExternal = true;
        try
        {
            auto a = external.open ( f ( "roundtrip.zip" ) );
            QVERIFY ( !a.nativeZip );
            QCOMPARE ( external.extract ( a, { f ( "forced" ), { source } } ).written, 1 );
            QCOMPARE ( bytes ( f ( "forced/" + source ) ), data );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void duplicates ()
    {
        auto a    = engine.open ( f ( "roundtrip.zip" ) );
        auto path = f ( "merge" );
        write ( path + "/" + other, "original" );
        write ( path + "/项目/记录 (2).txt", "second" );
        auto skip = engine.extract ( a, { path, { other }, Conflict::Skip } );
        QCOMPARE ( skip.skipped, 1 );
        QCOMPARE ( bytes ( path + "/" + other ), "original" );
        auto extra = engine.extract ( a, { path, { other }, Conflict::Rename } );
        QCOMPARE ( extra.renamed, 1 );
        QCOMPARE ( bytes ( path + "/项目/记录 (3).txt" ), "abc" );
        QCOMPARE ( bytes ( path + "/项目/记录 (2).txt" ), "second" );
        auto replace = engine.extract ( a, { path, { other }, Conflict::Replace } );
        QCOMPARE ( replace.written, 1 );
        QCOMPARE ( bytes ( path + "/" + other ), "abc" );
        write ( path + "/项目/文稿/报告.txt", "existing" );
        QVERIFY ( QDir ().mkpath ( path + "/项目/空文件" ) );
        QVERIFY ( fails (
            [ & ]
            {
                engine.extract ( a, { path, {}, Conflict::Replace } );
            }
        ) );
        QCOMPARE ( bytes ( path + "/项目/文稿/报告.txt" ), "existing" );
    }
    void encrypted_data ()
    {
        QTest::addColumn<QString> ( "format" );
        QTest::newRow ( "zip" ) << QString ( "zip" );
        QTest::newRow ( "7z" ) << QString ( "7z" );
    }
    void encrypted ()
    {
        QFETCH ( QString, format );
        auto p     = pack ( "private." + format );
        p.password = format == "7z" ? "中文密码+123" : "Example-4321";
        try
        {
            auto path = engine.create ( p );
            if ( format == "7z" )
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.open ( path );
                    },
                    Error::Password
                ) );
            auto a = engine.open ( path, p.password );
            QVERIFY ( a.encrypted );
            QVERIFY ( !a.editable () );
            const auto dst = f ( "密码-" + format );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( a, { dst, {} }, "wrong" );
                },
                Error::Password
            ) );
            QVERIFY ( !QFileInfo::exists ( dst ) );
            QCOMPARE ( engine.preview ( a, source, p.password ), data );
            QCOMPARE ( engine.extract ( a, { dst, {} }, p.password ).written, 3 );
            QCOMPARE ( bytes ( dst + "/" + source ), data );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxDocument_data ()
    {
        QTest::addColumn<QString> ( "method" );
        for ( auto name : { "LZMA", "Deflate", "Store", "Deflate64", "BZip2", "PPMd" } )
            QTest::newRow ( name ) << QString ( name );
    }
    void zipxDocument ()
    {
        QFETCH ( QString, method );
        auto plan = pack ( "writeback-" + method + ".zipx" );
        if ( method == "Store" )
            plan.level = 0;
        else
            plan.method = method;
        plan.comment           = "keep this note";
        const auto replacement = f ( "编辑/报告.txt" );
        const auto fresh       = QByteArray ( "修改后的文档内容。" ).repeated ( 1000 );
        write ( replacement, fresh );
        try
        {
            const auto  path   = engine.create ( plan );
            auto        a      = engine.open ( path );
            const auto  before = bytes ( path );
            const auto& entry  = a.entry ( source );
            QVERIFY2 ( entry.method.startsWith ( method ), qPrintable ( entry.method ) );
            QVERIFY ( a.canUpdateDocument ( entry ) );
            QVERIFY ( !a.editable () );
            const Edit edit{ Edit::Document, { replacement }, entry.parent () };
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( a, { Edit::Add, { replacement }, entry.parent () } );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( a, { Edit::Document, { replacement }, "项目" } );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit (
                        a,
                        edit,
                        [] ( const Archive& )
                        {
                            throw Error{ "取消提交" };
                        }
                    );
                }
            ) );
            QCOMPARE ( bytes ( path ), before );
            engine.edit ( a, edit );
            const auto saved = engine.open ( path );
            QCOMPARE ( saved.format, QString ( "zip" ) );
            QVERIFY2 (
                saved.entry ( source ).method.startsWith ( method ),
                qPrintable ( saved.entry ( source ).method )
            );
            QCOMPARE ( engine.preview ( saved, source ), fresh );
            QCOMPARE ( engine.preview ( saved, other ), QByteArray ( "abc" ) );
            QVERIFY ( bytes ( path ).endsWith ( plan.comment.toUtf8 () ) );
            engine.test ( saved );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxEncryptedReadOnly_data ()
    {
        QTest::addColumn<QString> ( "cipher" );
        for ( auto name : { "ZipCrypto", "AES-256" } )
            QTest::newRow ( name ) << QString ( name );
    }
    void zipxEncryptedReadOnly ()
    {
        QFETCH ( QString, cipher );
        auto plan     = pack ( "protected-" + cipher + ".zipx" );
        plan.password = "sample-test";
        try
        {
            const auto  path   = zipx_fixture::create ( plan, cipher == "ZipCrypto" );
            const auto  before = bytes ( path );
            const auto  locked = engine.open ( path, plan.password );
            const auto& item   = locked.entry ( source );
            QCOMPARE ( locked.format, QString ( "zip" ) );
            QVERIFY ( locked.encrypted && item.encrypted );
            QVERIFY2 ( item.method.contains ( cipher ), qPrintable ( item.method ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.preview ( locked, source );
                },
                Error::Password
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.preview ( locked, source, "wrong-fixture" );
                },
                Error::Password
            ) );
            verifyDocumentReadOnly ( locked, item );
            QCOMPARE ( bytes ( path ), before );
            QCOMPARE ( engine.preview ( locked, source, plan.password ), data );
            verifyDocumentReadOnly ( locked, item );
            QCOMPARE ( bytes ( path ), before );
            const auto saved = engine.open ( path, plan.password );
            engine.test ( saved, plan.password );
            QCOMPARE ( engine.preview ( saved, other, plan.password ), QByteArray ( "abc" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxRestricted ()
    {
        try
        {
            const auto disguised = f ( "wrong-format.zipx" );
            QVERIFY ( QFile::rename ( engine.create ( pack ( "wrong-format.7z" ) ), disguised ) );
            auto wrong = engine.open ( disguised );
            QCOMPARE ( wrong.format, QString ( "7z" ) );
            QVERIFY ( !wrong.canUpdateDocument ( wrong.entry ( source ) ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxSplitReadOnly ()
    {
        try
        {
            auto plan      = pack ( "multiple.zipx" );
            plan.level     = 0;
            plan.volumeMiB = 1;
            write ( f ( "filler.bin" ), QByteArray ( 2200000, 'x' ) );
            plan.inputs << f ( "filler.bin" );
            const auto path = engine.create ( plan );
            QCOMPARE ( path, plan.path + ".001" );
            const QStringList volumes{ path, plan.path + ".002", plan.path + ".003" };
            QList<QByteArray> before;
            for ( const auto& part : volumes )
            {
                before << bytes ( part );
                QVERIFY ( !before.last ().isEmpty () );
            }
            const auto a = engine.open ( path );
            QCOMPARE ( a.volumes, 3 );
            QCOMPARE ( a.format, QString ( "zip" ) );
            const auto& item = a.entry ( source );
            QCOMPARE ( engine.preview ( a, source ), data );
            verifyDocumentReadOnly ( a, item );
            for ( int i = 0; i < volumes.size (); ++i )
                QCOMPARE ( bytes ( volumes[ i ] ), before[ i ] );
            QVERIFY ( !QFileInfo::exists ( plan.path ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxCodepageReadOnly ()
    {
        // Use equal-length names to create a legacy CP936 filename in both
        // ZIP headers, without a Unicode extra field overriding the code page.
        const auto path = f ( "legacy.ZIPX" ), tmp = f ( "name.txt" );
        write ( tmp, data );
        try
        {
            engine.create ( { path, { tmp }, "zipx" } );
            auto raw = bytes ( path );
            QCOMPARE ( raw.count ( "name.txt" ), 2 );
            QVERIFY ( !( qFromLittleEndian<quint16> ( raw.constData () + 6 ) & 0x800 ) );
            raw.replace ( "name.txt", QByteArray::fromHex ( "b1a8b8e6" ) + ".txt" );
            write ( path, raw );
            const auto a = engine.open ( path, {}, 936 );
            QCOMPARE ( a.codepage, 936 );
            QCOMPARE ( a.format, QString ( "zip" ) );
            const auto& item = a.entry ( "报告.txt" );
            QVERIFY ( item.method.startsWith ( "LZMA" ) );
            QCOMPARE ( engine.preview ( a, item.path ), data );
            verifyDocumentReadOnly ( a, item );
            QCOMPARE ( bytes ( path ), raw );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void editing_data ()
    {
        QTest::addColumn<QString> ( "format" );
        for ( const auto* name : { "zip", "7z", "tar" } )
            QTest::newRow ( name ) << QString ( name );
    }
    void editing ()
    {
        QFETCH ( QString, format );
        try
        {
            auto       p    = pack ( "editing." + format );
            const auto path = engine.create ( p );
            auto       a    = engine.open ( path );
            QVERIFY ( a.editable () );
            engine.edit ( a, { Edit::Folder, {}, "项目/新目录" } );
            a = engine.open ( path );
            QVERIFY ( a.entry ( "项目/新目录" ).folder );
            auto add = f ( "补充.txt" );
            write ( add, "next" );
            engine.edit ( a, { Edit::Add, { add }, "项目/新目录" } );
            a = engine.open ( path );
            QCOMPARE ( engine.preview ( a, "项目/新目录/补充.txt" ), "next" );
            engine.edit ( a, { Edit::Rename, { "项目/新目录" }, "项目/归档" } );
            a = engine.open ( path );
            QCOMPARE ( engine.preview ( a, "项目/归档/补充.txt" ), "next" );
            const auto before = bytes ( path );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( a, { Edit::Rename, { other }, "../wrong" } );
                }
            ) );
            QCOMPARE ( bytes ( path ), before );
            engine.edit ( a, { Edit::Delete, { "项目/归档", other } } );
            a = engine.open ( path );
            QVERIFY ( !a.index.contains ( other ) );
            QVERIFY ( !a.index.contains ( "项目/归档/补充.txt" ) );
            QCOMPARE ( engine.preview ( a, source ), data );
            if ( format == "zip" )
            {
                engine.edit ( a, { Edit::Comment, {}, "第一行\n第二行" } );
                QCOMPARE ( engine.open ( path ).comment, QString ( "第一行\n第二行" ) );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void checksum ()
    {
        const auto result = engine.hash ( f ( other ) );
        QCOMPARE ( result.crc32, "352441C2" );
        QCOMPARE ( result.sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" );
    }
    void memberDigests ()
    {
        try
        {
            const auto local = engine.hash ( f ( other ) );
            QCOMPARE (
                local.sha512,
                QString::fromLatin1 ( QCryptographicHash::hash ( "abc", QCryptographicHash::Sha512 ).toHex () )
            );
            const auto archive = engine.open ( engine.create ( pack ( "digests.zip" ) ) );
            QVERIFY ( engine.memberDigests ( archive, {} ).isEmpty () );
            const auto one = engine.memberDigests ( archive, { other } );
            QCOMPARE ( one.size (), 1 );
            QCOMPARE ( one.front ().path, other );
            QCOMPARE ( one.front ().size, 3 );
            QCOMPARE ( one.front ().values.crc32, "352441c2" );
            QCOMPARE ( one.front ().values.sha1, "a9993e364706816aba3e25717850c26c9cd0d89d" );
            QCOMPARE ( one.front ().values.sha256, local.sha256 );
            QCOMPARE ( one.front ().values.md5, "900150983cd24fb0d6963f7d28e17f72" );
            const auto rows = engine.memberDigests ( archive, { "项目", source, other, other } );
            QCOMPARE ( rows.size (), archive.entries.size () );
            QHash<QString, MemberDigest> byPath;
            for ( const auto& row : rows )
                byPath.insert ( row.path, row );
            QCOMPARE ( byPath.size (), rows.size () );
            QVERIFY ( byPath.contains ( "项目/空目录/" ) );
            QCOMPARE ( byPath.value ( "项目/空目录/" ).size, -1 );
            QCOMPARE ( byPath.value ( "项目/空文件" ).values.crc32, "00000000" );
            QCOMPARE ( byPath.value ( source ).values.sha256, engine.hash ( f ( source ) ).sha256 );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.memberDigests ( archive, { "../outside" } );
                }
            ) );

            Engine cancelled;
            bool   stop         = false;
            cancelled.cancelled = [ & ]
            {
                return stop;
            };
            cancelled.progress = [ & ] ( int value, const QString& )
            {
                stop = value > 50;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    cancelled.memberDigests ( archive, { "项目" } );
                },
                Error::Cancelled
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void conversionAndSplit ()
    {
        try
        {
            auto zip = engine.open ( f ( "roundtrip.zip" ) );
            Pack as;
            as.path        = f ( "converted.7z" );
            as.format      = "7z";
            auto converted = engine.open ( engine.convert ( zip, as ) );
            QCOMPARE ( engine.preview ( converted, source ), data );
            auto p      = pack ( "split.7z" );
            p.volumeMiB = 1;
            p.level     = 0;
            write ( f ( "large.bin" ), QByteArray ( 2400000, '1' ) );
            p.inputs << f ( "large.bin" );
            auto result = engine.create ( p );
            QVERIFY ( result.endsWith ( ".001" ) );
            auto split = engine.open ( result );
            QVERIFY ( split.volumes >= 3 );
            QVERIFY ( !split.editable () );
            QCOMPARE ( engine.extract ( split, { f ( "split-result" ), { "large.bin" } } ).written, 1 );
            QCOMPARE ( bytes ( f ( "split-result/large.bin" ) ), bytes ( f ( "large.bin" ) ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void mixedSizeZip ()
    {
        try
        {
            // The first two members cannot be decoded together within 1 MiB.
            // The remaining files fit into the spare memory in several groups.
            auto p = pack ( "mixed.zip" );
            p.inputs.clear ();
            for ( int kib : { 768, 640, 256, 96, 53, 48, 32, 24, 16, 8, 2 } )
            {
                const auto path = f ( QString ( "mixed/文档%1.bin" ).arg ( kib ) );
                write ( path, QByteArray ( kib * 1024, char ( kib % 127 + 1 ) ) );
                p.inputs.append ( path );
            }
            const auto a = engine.open ( engine.create ( p ) );
            QVERIFY ( a.nativeZip );
            Engine low;
            low.memoryMiB    = 1;
            low.threads      = 4;
            const auto out   = f ( "mixed-complete" );
            auto       stats = low.extract ( a, { out, {} } );
            QCOMPARE ( stats.written, p.inputs.size () );
            for ( const auto& inputPath : std::as_const ( p.inputs ) )
            {
                const auto name = QFileInfo ( inputPath ).fileName ();
                QVERIFY ( a.entry ( name ).deflated );
                QCOMPARE ( bytes ( out + '/' + name ), bytes ( inputPath ) );
            }
            // Failure in either group must leave the entire old output alone.
            for ( const auto& name : { QString ( "文档640.bin" ), QString ( "文档16.bin" ) } )
            {
                auto damaged = a;
                damaged.entries[ damaged.index.value ( name ) ].dataCrc ^= 1;
                const auto dest = f ( "mixed-rollback" );
                write ( dest + "/文档768.bin", "existing" );
                QVERIFY ( fails (
                    [ & ]
                    {
                        low.extract ( damaged, { dest, {}, Conflict::Replace } );
                    }
                ) );
                QCOMPARE ( bytes ( dest + "/文档768.bin" ), QByteArray ( "existing" ) );
                QCOMPARE ( QDir ( dest ).entryList ( QDir::Files ).size (), 1 );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void streamOutsideMemoryBudget ()
    {
        try
        {
            Engine low;
            low.memoryMiB     = 1;
            const auto source = f ( "stream.bin" );
            auto       raw    = QByteArray ( "按块解压 ABC3214 xyz " ).repeated ( 180000 );
            write ( source, raw );
            for ( int level : { 0, 3 } )
            {
                auto p   = pack ( QString ( "stream-%1.zip" ).arg ( level ) );
                p.inputs = { source };
                p.level  = level;
                auto a   = low.open ( engine.create ( p ) );
                QVERIFY ( a.nativeZip );
                QCOMPARE ( a.entry ( "stream.bin" ).deflated, level != 0 );
                const auto out   = f ( QString ( "stream-%1" ).arg ( level ) );
                auto       stats = low.extract ( a, { out, {} } );
                QCOMPARE ( stats.streamedDeflate, level ? 1 : 0 );
                QCOMPARE ( bytes ( out + "/stream.bin" ), raw );
                // A CRC mismatch must prevent a partly written file being published.
                auto corrupt = a;
                corrupt.entries[ corrupt.index.value ( "stream.bin" ) ].dataCrc ^= 1;
                QVERIFY ( fails (
                    [ & ]
                    {
                        low.extract ( corrupt, { out + "-crc", {} } );
                    }
                ) );
                QVERIFY ( !QFileInfo::exists ( out + "-crc" ) );
                bool stop    = false;
                low.progress = [ & ] ( int value, const QString& path )
                {
                    if ( path == "stream.bin" && value > 0 && value < 100 )
                        stop = true;
                };
                low.cancelled = [ & ]
                {
                    return stop;
                };
                QVERIFY ( fails (
                    [ & ]
                    {
                        low.extract ( a, { out + "-cancel", {} } );
                    },
                    Error::Cancelled
                ) );
                QVERIFY ( !QFileInfo::exists ( out + "-cancel" ) );
                low.progress  = {};
                low.cancelled = {};
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void standardZipVolumes ()
    {
        try
        {
            constexpr int MiB   = 1024 * 1024;
            auto          plain = pack ( "合影.2026.zip" );
            plain.format        = "zip";
            plain.inputs        = { f ( "A.bin" ), f ( "B.bin" ), f ( "C.bin" ) };
            plain.level         = 0;
            plain.volumeMiB     = 1;
            write ( plain.inputs[ 0 ], QByteArray ( MiB - 54, 'A' ) );
            write ( plain.inputs[ 1 ], QByteArray ( 2 * MiB + 319, 'B' ) );
            write ( plain.inputs[ 2 ], QByteArray ( "结尾" ) );
            auto last = engine.create ( plain );
            QCOMPARE ( last, plain.path );
            const auto first = f ( "合影.2026.z01" );
            QVERIFY ( looksLikeArchive ( first ) );
            QVERIFY ( bytes ( first ).startsWith ( "PK\x07\x08" ) );
            // The second local header cannot straddle the end of the first part.
            QVERIFY ( bytes ( f ( "合影.2026.z02" ) ).startsWith ( "PK\x03\x04" ) );
            QCOMPARE ( QFileInfo ( f ( "合影.2026.z02" ) ).size (), MiB );
            QVERIFY ( QFileInfo ( first ).size () <= MiB );
            auto opened = engine.open ( last );
            QCOMPARE ( opened.volumes, 4 );
            QVERIFY ( !opened.editable () );
            engine.test ( opened );
            QCOMPARE ( engine.preview ( opened, "C.bin" ), QByteArray ( "结尾" ) );
            auto begin = engine.open ( first );
            QCOMPARE ( begin.volumes, 4 );
            QCOMPARE ( engine.extract ( begin, { f ( "from-parts" ), {} } ).written, 3 );
            for ( const auto& path : plain.inputs )
                QCOMPARE ( bytes ( f ( "from-parts/" + QFileInfo ( path ).fileName () ) ), bytes ( path ) );

            auto secure     = plain;
            secure.path     = f ( "sealed.zip" );
            secure.password = "local-archive-example";
            auto output     = engine.create ( secure );
            auto sealed     = engine.open ( output, secure.password );
            QVERIFY ( sealed.encrypted );
            engine.test ( sealed, secure.password );
            QCOMPARE ( engine.preview ( sealed, "C.bin", secure.password ), QByteArray ( "结尾" ) );

            auto blocked = plain;
            blocked.path = f ( "keep.zip" );
            write ( f ( "keep.z02" ), "old file" );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.create ( blocked );
                }
            ) );
            QVERIFY ( !QFileInfo::exists ( blocked.path ) );
            QVERIFY ( !QFileInfo::exists ( f ( "keep.z01" ) ) );
            QCOMPARE ( bytes ( f ( "keep.z02" ) ), QByteArray ( "old file" ) );
            auto small   = plain;
            small.path   = f ( "one.zip" );
            small.inputs = { plain.inputs.last () };
            QCOMPARE ( engine.create ( small ), small.path );
            QVERIFY ( !QFileInfo::exists ( f ( "one.z01" ) ) );
            QCOMPARE ( engine.open ( small.path ).volumes, 1 );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void malformedAndCancellation ()
    {
        auto a                  = engine.open ( f ( "roundtrip.zip" ) );
        auto zip                = bytes ( a.path );
        auto entry              = a.entry ( source );
        zip[ entry.dataOffset ] = char ( uchar ( zip[ entry.dataOffset ] ) ^ 1 );
        write ( f ( "bad.zip" ), zip );
        auto damaged = engine.open ( f ( "bad.zip" ) );
        QVERIFY ( fails (
            [ & ]
            {
                engine.extract ( damaged, { f ( "broken" ), {} } );
            }
        ) );
        QVERIFY ( !QFileInfo::exists ( f ( "broken" ) ) );
        QVERIFY ( fails (
            [ & ]
            {
                engine.preview ( damaged, source );
            }
        ) );
        Engine cancel;
        cancel.cancelled = []
        {
            return true;
        };
        QVERIFY ( fails (
            [ & ]
            {
                cancel.extract ( a, { f ( "cancelled" ), {} } );
            },
            Error::Cancelled
        ) );
        QVERIFY ( !QFileInfo::exists ( f ( "cancelled" ) ) );
        auto duplicate = pack ( "repeated.zip" );
        duplicate.inputs << input;
        QVERIFY ( fails (
            [ & ]
            {
                engine.create ( duplicate );
            }
        ) );
        auto intoSelf = pack ( "bad-output.zip" );
        intoSelf.path = input + "/bad.zip";
        QVERIFY ( fails (
            [ & ]
            {
                engine.create ( intoSelf );
            }
        ) );
        QVERIFY ( !QFileInfo::exists ( intoSelf.path ) );
    }
    void zip64Index ()
    {
        // A streamed Store member. ZIP64 sizes start at zero in its local header.
        // Include all four fields in the central extra block and a real comment.
        const auto       path = f ( "wide.zip" );
        const QByteArray name ( "资料/记录.txt" );
        QByteArray       raw;
        QDataStream      out ( &raw, QIODevice::WriteOnly );
        out.setByteOrder ( QDataStream::LittleEndian );
        const quint16 length = quint16 ( name.size () ), flags = 0x0808, max16 = UINT16_MAX;
        const quint32 crc = 0x352441c2, max32 = UINT32_MAX;
        out << 0x04034b50u << quint16 ( 45 ) << flags << quint16 ( 0 ) << 0u << 0u << max32 << max32 << length
            << quint16 ( 20 );
        out.writeRawData ( name.constData (), name.size () );
        out << quint16 ( 1 ) << quint16 ( 16 ) << quint64 ( 0 ) << quint64 ( 0 );
        const auto payload = raw.size ();
        out.writeRawData ( "abc", 3 );
        out << 0x08074b50u << crc << quint64 ( 3 ) << quint64 ( 3 );
        const auto central = raw.size ();
        out << 0x02014b50u << quint16 ( 45 ) << quint16 ( 45 ) << flags << quint16 ( 0 ) << 0u << crc << max32 << max32
            << length << quint16 ( 32 ) << quint16 ( 0 ) << max16 << quint16 ( 0 ) << 0u << max32;
        out.writeRawData ( name.constData (), name.size () );
        const auto extra = raw.size ();
        out << quint16 ( 1 ) << quint16 ( 28 ) << quint64 ( 3 ) << quint64 ( 3 ) << quint64 ( 0 ) << 0u;
        const auto end64 = raw.size ();
        out << 0x06064b50u << quint64 ( 44 ) << quint16 ( 45 ) << quint16 ( 45 ) << 0u << 0u << quint64 ( 1 )
            << quint64 ( 1 ) << quint64 ( end64 - central ) << quint64 ( central );
        const auto locator = raw.size ();
        out << 0x07064b50u << 0u << quint64 ( end64 ) << 1u;
        out << 0x06054b50u << 0u << max16 << max16 << max32 << max32 << quint16 ( 5 );
        out.writeRawData ( "notes", 5 );
        write ( path, raw );
        try
        {
            const QString key = QString::fromUtf8 ( name );
            const auto    a   = engine.open ( path );
            QVERIFY ( a.nativeZip );
            QCOMPARE ( a.comment, "notes" );
            QCOMPARE ( engine.preview ( a, key ), "abc" );
            QCOMPARE ( engine.extract ( a, { f ( "wide-out" ), { "资料" } } ).written, 1 );
            QCOMPARE ( bytes ( f ( "wide-out/" ) + key ), "abc" );
            engine.edit ( a, { Edit::Comment, {}, "更新注释" } );
            const auto b = engine.open ( path );
            QCOMPARE ( b.comment, "更新注释" );
            QCOMPARE ( engine.preview ( b, key ), "abc" );
            auto corrupt       = raw;
            corrupt[ payload ] = 'z';
            write ( path, corrupt );
            const auto bad = engine.open ( path );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( bad, { f ( "wide-crc" ), {} } );
                }
            ) );
            QVERIFY ( !QFileInfo::exists ( f ( "wide-crc" ) ) );
            for (
                const auto pos :
                { locator + 8,
                    end64 + 4,
                    end64 + 32,
                    end64 + 40,
                    end64 + 48,
                    extra + 4,
                    extra + 12,
                    extra + 20,
                    central - 8 }
            )
            {
                corrupt = raw;
                qToLittleEndian<quint64> ( UINT64_MAX, corrupt.data () + pos );
                write ( path, corrupt );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.open ( path );
                    }
                ) );
            }
            corrupt = raw;
            qToLittleEndian<quint16> ( 4, corrupt.data () + extra + 2 );
            write ( path, corrupt );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.open ( path );
                }
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void rejectInvalidZipDirectory ()
    {
        auto p   = pack ( "metadata.zip" );
        p.inputs = { f ( "legal.txt" ) };
        write ( p.inputs.first (), "metadata" );
        try
        {
            const auto raw = bytes ( engine.create ( p ) );
            QCOMPARE ( raw.count ( "legal.txt" ), 2 );
            auto bad = raw;
            bad.replace ( "legal.txt", "../up.txt" );
            write ( f ( "unsafe.zip" ), bad );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.open ( f ( "unsafe.zip" ) );
                }
            ) );
            const auto eocd = raw.lastIndexOf ( "PK\x05\x06" );
            QVERIFY ( eocd > 0 );
            const auto central = qFromLittleEndian<quint32> ( raw.constData () + eocd + 16 );
            QVERIFY ( central < eocd );
            const auto record = raw.mid ( central, eocd - central );
            auto       end    = raw.mid ( eocd );
            qToLittleEndian<quint16> ( 2, end.data () + 8 );
            qToLittleEndian<quint16> ( 2, end.data () + 10 );
            qToLittleEndian<quint32> ( quint32 ( record.size () * 2 ), end.data () + 12 );
            write ( f ( "overlap.zip" ), raw.left ( eocd ) + record + end );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.open ( f ( "overlap.zip" ) );
                }
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
#ifdef Q_OS_WIN
    void originAfterEditAndExtraction ()
    {
        auto p = pack ( "origin.zip" );
        try
        {
            const auto path = engine.create ( p );
            QFile      zone ( path + ":Zone.Identifier" );
            if ( !zone.open ( QIODevice::WriteOnly ) )
                QSKIP ( "Volume does not support alternate streams" );
            const QByteArray marker = "[ZoneTransfer]\r\nZoneId=3\r\n";
            QCOMPARE ( zone.write ( marker ), marker.size () );
            zone.close ();
            engine.edit ( engine.open ( path ), { Edit::Comment, {}, "保留来源" } );
            QCOMPARE ( bytes ( zone.fileName () ), marker );
            const auto to = f ( "来源检查" );
            engine.extract ( engine.open ( path ), { to, { source } } );
            QCOMPARE ( bytes ( to + "/" + source + ":Zone.Identifier" ), marker );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
#endif
    void repairCentralDirectory ()
    {
        const auto a      = engine.open ( f ( "roundtrip.zip" ) );
        auto       raw    = bytes ( a.path );
        auto       offset = raw.indexOf ( "PK\x01\x02" );
        QVERIFY ( offset > 0 );
        raw.truncate ( offset );
        const auto source = f ( "partial.zip" ), destination = f ( "repaired.zip" );
        write ( source, raw );
        try
        {
            QVERIFY ( engine.repair ( source, destination ).recovered >= a.files );
            QCOMPARE ( bytes ( source ), raw );
            QCOMPARE ( engine.preview ( engine.open ( destination ), this->source ), data );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.repair ( source, destination );
                }
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void repairDescriptorsAndDamage ()
    {
        // Independent local records for "abc" (CRC32 352441C2), no central
        // directory. Include every descriptor width and signature combination.
        auto record = [] ( QByteArray name, bool wide = false, bool sig = true, bool deflate = false )
        {
            const auto  payload = deflate ? QByteArray::fromHex ( "4b4c4a0600" ) : QByteArray ( "abc" );
            QByteArray  raw;
            QDataStream out ( &raw, QIODevice::WriteOnly );
            out.setByteOrder ( QDataStream::LittleEndian );
            out << quint32 ( 0x04034b50 ) << quint16 ( wide ? 45 : 20 ) << quint16 ( 0x808 )
                << quint16 ( deflate ? 8 : 0 ) << quint32 ( 0x5c410000 ) << quint32 ( 0 )
                << quint32 ( wide ? UINT32_MAX : 0 ) << quint32 ( wide ? UINT32_MAX : 0 ) << quint16 ( name.size () )
                << quint16 ( wide ? 20 : 0 );
            out.writeRawData ( name.data (), name.size () );
            if ( wide )
                out << quint16 ( 1 ) << quint16 ( 16 ) << quint64 ( 0 ) << quint64 ( 0 );
            out.writeRawData ( payload.data (), payload.size () );
            if ( sig )
                out << quint32 ( 0x08074b50 );
            out << quint32 ( 0x352441c2 );
            if ( wide )
                out << quint64 ( payload.size () ) << quint64 ( 3 );
            else
                out << quint32 ( payload.size () ) << quint32 ( 3 );
            return raw;
        };
        const auto src = f ( "损坏 64.zip" ), out = f ( "独立结果.zip" );
        auto       damaged = record ( "坏校验" );
        damaged[ damaged.size () - 12 ] ^= 1;
        auto unsupported = record ( "其他方法" );
        unsupported[ 8 ] = 12;
        auto truncated   = record ( "截断", true, true, true );
        truncated.chop ( 5 );
        const auto raw = record ( "资料/A.txt" ) + damaged + record ( "资料/a.txt" ) + record ( "../outside" )
                       + record ( "B.txt", false, false, true ) + unsupported + record ( "C.txt", true, true, true )
                       + record ( "资料" ) + record ( "D.txt", true, false ) + truncated;
        write ( src, raw );
        try
        {
            const auto report = engine.repair ( src, out );
            QCOMPARE ( report.recovered, 4 );
            QCOMPARE ( report.skipped, 6 );
            QCOMPARE ( report.issues.size (), 5 );
            QVERIFY ( report.unknownTail );
            QVERIFY ( report.summary ().contains ( "另有 1 项" ) );
            QVERIFY ( bytes ( out ).contains ( "PK\x06\x06" ) );
            const auto a = engine.open ( out );
            QCOMPARE ( a.files, 4 );
            for ( auto* name : { "资料/A.txt", "B.txt", "C.txt", "D.txt" } )
                QCOMPARE ( engine.preview ( a, name ), QByteArray ( "abc" ) );
            QVERIFY ( !QFileInfo::exists ( f ( "outside" ) ) );
            QCOMPARE ( bytes ( src ), raw );
            const auto existing = bytes ( out );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.repair ( src, out );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.repair ( src, src );
                }
            ) );
            QCOMPARE ( bytes ( src ), raw );
            QCOMPARE ( bytes ( out ), existing );
            auto secret = record ( "secret" );
            secret[ 6 ] |= 1;
            const auto rejected = f ( "不得新建.zip" );
            for ( const auto& bad : { record ( "A" ) + secret, damaged, truncated, record ( "../unsafe" ) } )
            {
                write ( src, bad );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.repair ( src, rejected );
                    }
                ) );
                QVERIFY ( !QFileInfo::exists ( rejected ) );
                QCOMPARE ( bytes ( src ), bad );
            }
            auto stream = record ( "stream", true, true, true );
            // The unseekable writer learned the final width only at the end.
            stream.replace ( 18, 8, QByteArray ( 8, '\0' ) );
            stream.replace ( 28, 2, QByteArray ( 2, '\0' ) );
            stream.remove ( 36, 20 );
            write ( src, stream + "broken central directory" );
            const auto partial = engine.repair ( src, f ( "unmarked-stream.zip" ) );
            QCOMPARE ( partial.recovered, 1 );
            QCOMPARE ( partial.skipped, 0 );
            QVERIFY ( partial.unknownTail );
            QCOMPARE ( engine.preview ( engine.open ( f ( "unmarked-stream.zip" ) ), "stream" ), QByteArray ( "abc" ) );
            write ( src, raw );
            Engine stop;
            bool   cancelled = false;
            stop.cancelled   = [ & ]
            {
                return cancelled;
            };
            stop.progress = [ & ] ( int percent, const QString& )
            {
                if ( percent > 0 )
                    cancelled = true;
            };
            QVERIFY ( fails (
                [ & ]
                {
                    stop.repair ( src, rejected );
                },
                Error::Cancelled
            ) );
            QVERIFY ( !QFileInfo::exists ( rejected ) );
            QCOMPARE ( bytes ( src ), raw );
            Engine late;
            late.progress = [ & ] ( int percent, const QString& )
            {
                if ( percent >= 96 && !QFileInfo::exists ( rejected ) )
                    write ( rejected, "keep" );
            };
            QVERIFY ( fails (
                [ & ]
                {
                    late.repair ( src, rejected );
                }
            ) );
            QCOMPARE ( bytes ( rejected ), QByteArray ( "keep" ) );
            QCOMPARE ( bytes ( src ), raw );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void conditionsOnSetup ()
    {
        auto raw     = pack ( "中文密码.zip" );
        raw.password = "测试口令";
        QVERIFY ( fails (
            [ & ]
            {
                engine.create ( raw );
            }
        ) );
        auto special     = pack ( "advanced.zip" );
        special.skipRoot = true;
        special.comment  = "压缩注释";
        special.method   = "Deflate";
        special.threads  = 2;
        try
        {
            auto a = engine.open ( engine.create ( special ) );
            QCOMPARE ( a.comment, special.comment );
            QVERIFY ( !a.index.contains ( "项目" ) );
            QCOMPARE ( engine.preview ( a, "文稿/报告.txt" ), data );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void implicitFoldersAndConflicts ()
    {
        Archive a;
        Entry   e;
        e.path   = "top/sub/file";
        e.size   = 100;
        e.packed = 65;
        a.entries.append ( e );
        detail::indexEntries ( a );
        QCOMPARE ( a.folders, 2 );
        QCOMPARE ( a.entry ( "top" ).size, 100 );
        QCOMPARE ( a.entry ( "top/sub" ).packed, 65 );
        for ( const auto* bad : { "../outside", "top/SUB/file", "top/sub/file/child", "D:/a", "top/sub/aux" } )
        {
            Archive candidate;
            Entry   b         = e;
            b.path            = bad;
            candidate.entries = { e, b };
            QVERIFY ( fails (
                [ & ]
                {
                    detail::indexEntries ( candidate );
                }
            ) );
        }
    }
};
QTEST_GUILESS_MAIN ( ArchiveTest )
#include "archive_test.moc"
