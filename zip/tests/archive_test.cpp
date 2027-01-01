#include "adaptive.h"
#include "archive.h"
#include "zip_restart.h"
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
#include "lzma_tune.h"
#include "third_party/libdeflate/libdeflate.h"
#include "third_party/lzma/Alloc.h"
#include "third_party/lzma/Lzma2Enc.h"
#include <zlib.h>
#endif
#include "zipx_fixture.h"
#include "zipx_parts.h"

#include <atomic>
#include <filesystem>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QProcess>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtEndian>
#include <QTest>
#include <QThread>
#include <thread>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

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
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    void verifyStoredPages ( const QByteArray& raw, const QByteArray& packed, Byte property )
    {
        // One-file 7z envelope around exactly the stream produced above.
        // A 0xff integer prefix selects the full 8-byte little-endian size.
        auto put = [] ( QByteArray& dst, auto value )
        {
            const auto le = qToLittleEndian ( value );
            dst.append ( reinterpret_cast<const char*> ( &le ), sizeof ( le ) );
        };
        auto crc = [] ( const QByteArray& a )
        {
            return quint32 ( libdeflate_crc32 ( 0, a.constData (), a.size () ) );
        };
        auto header = QByteArray::fromHex ( "010406000109ff" ); // Header, PackInfo, size
        put ( header, quint64 ( packed.size () ) );
        header += QByteArray::fromHex ( "00070b010001212101" ); // One LZMA2 coder
        header += char ( property );
        header += QByteArray::fromHex ( "0cff" );
        put ( header, quint64 ( raw.size () ) );
        header += QByteArray::fromHex ( "00080a01" ); // Single stream CRC
        put ( header, crc ( raw ) );
        header += QByteArray::fromHex ( "00000501110500780000000000" ); // UTF-16LE name "x"
        QByteArray start;
        put ( start, quint64 ( packed.size () ) );
        put ( start, quint64 ( header.size () ) );
        put ( start, crc ( header ) );
        auto signature = QByteArray::fromHex ( "377abcaf271c0004" );
        put ( signature, crc ( start ) );
        const auto path = f ( "planned-copy.7z" );
        write ( path, signature + start + packed + header );
        QProcess seven;
        seven.start ( Engine::executable (), { "x", "-so", "-y", "--", path } );
        QVERIFY ( seven.waitForFinished ( 30000 ) );
        QCOMPARE ( seven.exitStatus (), QProcess::NormalExit );
        QVERIFY2 ( seven.exitCode () == 0, seven.readAllStandardError ().constData () );
        QCOMPARE ( seven.readAllStandardOutput (), raw );
    }
#endif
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
    void isoDataDisc ()
    {
        const auto root = f ( "光盘素材" );
        auto p = pack ( "data.iso" );
        p.inputs = { root };
        p.skipRoot = true;
        p.skipThumbs = true;
        p.excludedSuffixes = { ".tmp" };
        const QString longest = QString ( 60, QChar ( 0x4e2d ) ) + ".txt";
        const QByteArray odd ( 2049, 'q' );
        write ( root + "/" + longest, odd );
        write ( root + "/Thumbs.db", "skip" );
        write ( root + "/编号/忽略.tmp", "skip" );
        for ( int i = 0; i < 93; ++i )
            write ( root + "/编号/重复短文件名-" + QString::number ( i ) + ".txt", QByteArray::number ( i ) );
        QString encoder;
        try
        {
            engine.create ( p, &encoder );
            QCOMPARE ( encoder, QString ( "astrazip-iso" ) );
            const auto raw = bytes ( p.path );
            QCOMPARE ( raw.size () % 2048, 0 );
            QCOMPARE ( raw.mid ( 16 * 2048 + 1, 5 ), QByteArray ( "CD001" ) );
            QCOMPARE ( raw.mid ( 17 * 2048 + 88, 3 ), QByteArray ( "%/E" ) );
            QCOMPARE ( raw.count ( odd ), 1 );
            const auto* length = raw.constData () + 16 * 2048 + 80;
            QCOMPARE ( qFromLittleEndian<quint32> ( length ), quint32 ( raw.size () / 2048 ) );
            QCOMPARE ( qFromBigEndian<quint32> ( length + 4 ), quint32 ( raw.size () / 2048 ) );
            Engine reader;
            reader.forceExternal = true;
            const auto a = reader.open ( p.path );
            QCOMPARE ( a.files, 94 );
            QCOMPARE ( a.folders, 1 );
            QCOMPARE ( reader.preview ( a, longest ), odd );
            QCOMPARE ( reader.preview ( a, "编号/重复短文件名-92.txt" ), QByteArray ( "92" ) );
            QVERIFY ( !a.editable () );

            p.replace = true;
            Engine interrupted;
            bool stop = false;
            interrupted.progress = [ & ] ( int percent, const QString& ) { stop = percent >= 0; };
            interrupted.cancelled = [ & ] { return stop; };
            QVERIFY ( fails ( [ & ] { interrupted.create ( p ); }, Error::Cancelled ) );
            QCOMPARE ( bytes ( p.path ), raw );
            QVERIFY ( fails ( [ & ] { reader.create ( p ); } ) );
            const auto extended = "x" + longest;
            write ( root + "/" + extended, "wide" );
            write ( root + "/空文件", {} );
            p.path = f ( "extended.iso" );
            engine.create ( p, &encoder );
            QCOMPARE ( encoder, QString ( "astrazip-udf" ) );
            const auto udf = reader.open ( p.path );
            QCOMPARE ( udf.format, QString ( "udf" ) );
            QCOMPARE ( udf.files, 96 );
            QCOMPARE ( udf.folders, 1 );
            QCOMPARE ( reader.preview ( udf, extended ), QByteArray ( "wide" ) );
            QCOMPARE ( reader.preview ( udf, "编号/重复短文件名-89.txt" ), QByteArray ( "89" ) );
            QCOMPARE ( reader.preview ( udf, "空文件" ), QByteArray () );
            reader.test ( udf );
            const auto out = f ( "data-disc" );
            QCOMPARE ( engine.extract ( udf, { out, {} } ).written, 96 );
            QCOMPARE ( bytes ( out + "/" + longest ), odd );
            const auto before = bytes ( p.path );
            write ( root + "/长" + QString ( 127, 'a' ), "too long" );
            QVERIFY ( fails ( [ & ] { engine.create ( p ); } ) );
            QCOMPARE ( bytes ( p.path ), before );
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
            QString encoder;
            auto    a = external.open ( external.create ( pack ( "forced.zip" ), &encoder ) );
            QCOMPARE ( encoder, QString ( "7z" ) );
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
        for ( auto name : { "LZMA", "XZ", "Deflate", "Store", "Deflate64", "BZip2", "PPMd" } )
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
            QVERIFY2 ( entry.method.startsWith ( method, Qt::CaseInsensitive ), qPrintable ( entry.method ) );
            QVERIFY ( a.canUpdateDocument ( entry ) );
            QVERIFY ( a.editable () );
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
                saved.entry ( source ).method.startsWith ( method, Qt::CaseInsensitive ),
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
    void zipUnixMacNames ()
    {
        const QString rawName = "Cafe\u0301-中文.txt";
        const QString nfcName = "Café-中文.txt";
        const auto    src     = f ( rawName );
        write ( src, "sample" );
        try
        {
            auto       raw     = bytes ( engine.create ( { f ( "source-nfd.zip" ), { src } } ) );
            const auto central = raw.lastIndexOf ( "PK\x01\x02" );
            QVERIFY ( central > 0 && raw.size () >= central + 46 );
            qToLittleEndian<quint16> ( 0, raw.data () + 6 );
            qToLittleEndian<quint16> ( 0, raw.data () + central + 8 );
            raw[ central + 5 ] = 3; // Unix, UTF-8 without bit 11
            const auto path    = f ( "unix-names.zip" );
            write ( path, raw );
            Engine reader;
            reader.zipUnixUtf8 = true;
            const auto unixZip = reader.open ( path );
            QVERIFY ( unixZip.nativeZip && !unixZip.macNames );
            QCOMPARE ( reader.preview ( unixZip, rawName ), "sample" );
            const auto dir     = f ( "mac-normalized" );
            const auto unixDir = f ( "unix-original" );
            reader.extract ( unixZip, { unixDir, { rawName }, Conflict::Skip, false, true } );
            QCOMPARE ( bytes ( unixDir + "/" + rawName ), "sample" );
            raw[ central + 5 ] = 19; // Darwin
            const auto macPath = f ( "mac-names.zip" );
            write ( macPath, raw );
            const auto mac = reader.open ( macPath );
            QVERIFY ( mac.nativeZip && mac.macNames );
            const auto keep = f ( "mac-original" );
            reader.extract ( mac, { keep, { rawName } } );
            QCOMPARE ( bytes ( keep + "/" + rawName ), "sample" );
            Unpack     output{ dir, { rawName }, Conflict::Rename, false, true };
            const auto done = reader.extract ( mac, output );
            QCOMPARE ( done.roots, QStringList{ dir + "/" + nfcName } );
            QCOMPARE ( bytes ( done.roots.first () ), "sample" );
            write ( done.roots.first (), "existing" );
            QCOMPARE ( reader.extract ( mac, output ).renamed, 1 );
            QCOMPARE ( bytes ( dir + "/Café-中文 (2).txt" ), "sample" );
            output.conflict = Conflict::Skip;
            QCOMPARE ( reader.extract ( mac, output ).skipped, 1 );
            QCOMPARE ( bytes ( done.roots.first () ), "existing" );
            QCOMPARE ( reader.preview ( mac, rawName ), "sample" );
            output.selection = { nfcName };
            QVERIFY ( fails (
                [ & ]
                {
                    reader.extract ( mac, output );
                }
            ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
#ifdef Q_OS_WIN
    void stagedDirectoryBusy ()
    {
        QTemporaryDir dir;
        QVERIFY ( dir.isValid () );
        const auto input = dir.filePath ( "entry.txt" );
        write ( input, "content" );
        Engine     writer;
        const auto a = writer.open ( writer.create ( { dir.filePath ( "sample.7z" ), { input }, "7z" } ) );
        enum Scenario
        {
            Unlocked,
            LateArrival,
            Cancel
        };
        for ( const auto scenario : { Unlocked, LateArrival, Cancel } )
        {
            const auto target = dir.filePath ( "unpacked-" + QString::number ( scenario ) );
            Engine     reader;
            HANDLE     file    = INVALID_HANDLE_VALUE;
            auto       release = qScopeGuard (
                [ & ]
                {
                    if ( file != INVALID_HANDLE_VALUE )
                        CloseHandle ( file );
                }
            );
            bool busy       = false;
            reader.progress = [ & ] ( int, const QString& message )
            {
                if ( message != "正在保存到目标文件夹" )
                    return;
                const auto folders = QDir ( dir.path () ).entryList ( { ".astrazip-*" }, QDir::Hidden | QDir::Dirs );
                QCOMPARE ( folders.size (), 1 );
                const auto path = QDir::toNativeSeparators ( dir.filePath ( folders.first () + "/entry.txt" ) );
                file            = CreateFileW (
                    reinterpret_cast<LPCWSTR> ( path.utf16 () ),
                    GENERIC_READ,
                    FILE_SHARE_READ,
                    nullptr,
                    OPEN_EXISTING,
                    0,
                    nullptr
                );
                QVERIFY ( file != INVALID_HANDLE_VALUE );
            };
            // Keep a real non-delete-sharing handle open through the first
            // move, and release it when the caller next polls cancellation.
            reader.cancelled = [ & ]
            {
                if ( file == INVALID_HANDLE_VALUE )
                    return false;
                busy = true;
                CloseHandle ( file );
                file = INVALID_HANDLE_VALUE;
                if ( scenario == LateArrival )
                    write ( target + "/existing", "keep" );
                return scenario == Cancel;
            };
            if ( scenario == Unlocked )
            {
                QCOMPARE ( reader.extract ( a, { target, { } } ).written, 1 );
                QCOMPARE ( bytes ( target + "/entry.txt" ), QByteArray ( "content" ) );
            }
            else
            {
                QVERIFY ( fails (
                    [ & ]
                    {
                        reader.extract ( a, { target, { } } );
                    },
                    scenario == Cancel ? Error::Cancelled : Error::General
                ) );
                QVERIFY ( !QFileInfo::exists ( target + "/entry.txt" ) );
                if ( scenario == LateArrival )
                    QCOMPARE ( bytes ( target + "/existing" ), QByteArray ( "keep" ) );
                else
                    QVERIFY ( !QFileInfo::exists ( target ) );
            }
            QVERIFY ( busy );
        }
    }
    void preallocation ()
    {
        constexpr qint64 memberSize = 64 * 1024 * 1024;
        QFile            out ( f ( "reserved.bin" ) );
        QVERIFY ( out.open ( QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered ) );
        const auto name   = QDir::toNativeSeparators ( out.fileName () );
        const auto handle = CreateFileW (
            reinterpret_cast<LPCWSTR> ( name.utf16 () ),
            FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr
        );
        QVERIFY ( handle != INVALID_HANDLE_VALUE );
        auto close = qScopeGuard (
            [ handle ]
            {
                CloseHandle ( handle );
            }
        );
        FILE_STANDARD_INFO info{};
        detail::reserveOutput ( out, memberSize - 1 );
        QVERIFY ( GetFileInformationByHandleEx ( handle, FileStandardInfo, &info, sizeof info ) );
        QCOMPARE ( info.AllocationSize.QuadPart, 0 );
        detail::reserveOutput ( out, memberSize );
        QVERIFY ( GetFileInformationByHandleEx ( handle, FileStandardInfo, &info, sizeof info ) );
        QCOMPARE ( info.EndOfFile.QuadPart, 0 );
        QVERIFY ( info.AllocationSize.QuadPart >= memberSize );
        qInfo () << "Reserved bytes" << info.AllocationSize.QuadPart << "logical file size" << info.EndOfFile.QuadPart;
        CloseHandle ( handle );
        close.dismiss ();
        const auto block = QByteArray ( "AstraZip" ).repeated ( 128 * 1024 );
        for ( int i = 0; i < 64; ++i )
            QCOMPARE ( out.write ( block ), block.size () );
        out.close ();
        try
        {
            const auto expected = engine.hash ( out.fileName () ).sha256;
            for ( const QString format : { "zip", "7z" } )
            {
                Pack plan;
                plan.inputs       = { out.fileName () };
                plan.path         = f ( "reserved." + format );
                plan.format       = format;
                plan.method       = format == "7z" ? "LZMA2" : "Deflate";
                plan.threads      = 1;
                plan.level        = 1;
                const auto opened = engine.open ( engine.create ( plan ) );
                QVERIFY ( format == "zip" ? opened.nativeZip : opened.nativeSeven );
                for ( int mode : { 0, 1, 2 } )
                {
                    if ( format == "7z" && mode == 2 )
                        break;
                    Engine reader;
                    reader.memoryMiB   = mode == 1 ? 32 : 192;
                    reader.preallocate = mode != 0;
                    const auto folder  = f ( "output-" + format + QString::number ( mode ) );
                    QCOMPARE ( reader.extract ( opened, { folder, { } } ).written, 1 );
                    QCOMPARE ( reader.hash ( folder + "/reserved.bin" ).sha256, expected );
                }
            }
        }
        catch ( const Error& error )
        {
            QFAIL ( qPrintable ( error.message + " " + error.detail ) );
        }
    }
#endif
#ifdef Q_OS_WIN
    void outputPathLimit ()
    {
        const auto root    = f ( "long-output" );
        const auto content = QString ( "nested" ).repeated ( 10 ) + '/';
        const auto local   = "tree/" + content.repeated ( 4 ) + "report.txt";
        write ( f ( local ), data );
        const auto file      = f ( "boundaries.zip" );
        const auto extracted = root + '/' + local;
        QVERIFY ( extracted.size () > 260 );
        try
        {
            Engine     reader;
            const auto archive = reader.open ( reader.create ( { file, { f ( "tree" ) } } ) );
            reader.longPaths   = false;
            bool rejected      = false;
            try
            {
                reader.extract ( archive, { root, { } } );
            }
            catch ( const Error& e )
            {
                rejected = e.message.contains ( "260" );
            }
            QVERIFY ( rejected && !QFile::exists ( extracted ) );
            reader.longPaths = true;
            QCOMPARE ( reader.extract ( archive, { root, { } } ).written, 1 );
            QCOMPARE ( bytes ( extracted ), data );
            qInfo () << "Restored path characters" << extracted.size ();
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
#endif
    void extensionFilters ()
    {
        const auto root = f ( "过滤源" );
        write ( root + "/文档.txt", "read" );
        write ( root + "/a.TMP", "no" );
        write ( root + "/thumbs.db", "no" );
        write ( root + "/一.bak/留存.tmp1", "keep" );
        write ( root + "/一.bak/略过.bak", "no" );
        write ( root + "/一.bak/归档.tar.Gz", "no" );
        const auto suffixes = Pack::parseSuffixes ( "*.tmp；.bak, TAR.gz; Tmp" );
        QCOMPARE ( suffixes, QStringList ( { ".tmp", ".bak", ".tar.gz" } ) );
        for ( const auto& bad : { "../txt", "*", "a/b", "*.t?t" } )
            QVERIFY ( fails (
                [ & ]
                {
                    Pack::parseSuffixes ( bad );
                }
            ) );
        for ( const QString format : { "zip", "7z", "zipx", "tar.gz", "zpaq", "zip-external" } )
            for ( const bool skipRoot : { true, false } )
            {
                Engine codec;
                codec.forceExternal = format == "zip-external";
                const auto kind     = codec.forceExternal ? QString ( "zip" ) : format;
                const auto key      = format + ( skipRoot ? "-flat" : "-root" );
                Pack       plan{ f ( key + "." + kind ), { root }, kind };
                plan.skipThumbs       = true;
                plan.skipRoot         = skipRoot;
                plan.excludedSuffixes = suffixes;
                try
                {
                    const auto a    = codec.open ( codec.create ( plan ) );
                    const auto base = skipRoot ? QString{} : QStringLiteral ( "过滤源/" );
                    QVERIFY2 ( a.files == 2, qPrintable ( key + ": " + a.index.keys ().join ( ',' ) ) );
                    QVERIFY ( a.index.contains ( base + "文档.txt" ) );
                    QVERIFY ( a.index.contains ( base + "一.bak/留存.tmp1" ) );
                    QCOMPARE ( codec.preview ( a, base + "文档.txt" ), QByteArray ( "read" ) );
                    QCOMPARE ( codec.preview ( a, base + "一.bak/留存.tmp1" ), QByteArray ( "keep" ) );
                }
                catch ( const Error& e )
                {
                    QFAIL ( qPrintable ( key + " " + e.message + " " + e.detail ) );
                }
            }
        Pack all{ f ( "omit-all.zip" ), { root + "/a.TMP" } };
        all.excludedSuffixes = suffixes;
        QVERIFY ( fails (
            [ & ]
            {
                engine.create ( all );
            }
        ) );
        QVERIFY ( !QFileInfo::exists ( all.path ) );
        QCOMPARE ( bytes ( root + "/a.TMP" ), QByteArray ( "no" ) );
    }
    void forceZip64 ()
    {
        Pack plan       = pack ( "small-zip64.zip" );
        plan.forceZip64 = true;
        try
        {
            const auto path = engine.create ( plan );
            const auto raw  = bytes ( path );
            QCOMPARE ( qFromLittleEndian<quint32> ( raw.constData () + 18 ), UINT32_MAX );
            QCOMPARE ( qFromLittleEndian<quint32> ( raw.constData () + 22 ), UINT32_MAX );
            QVERIFY ( raw.contains ( "PK\x06\x06" ) && raw.contains ( "PK\x06\x07" ) );
            for ( const bool external : { false, true } )
            {
                Engine codec;
                codec.forceExternal = external;
                auto a              = codec.open ( path );
                QCOMPARE ( a.files, 3 );
                codec.test ( a );
                QCOMPARE ( codec.preview ( a, source ), data );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxMemberComment ()
    {
        const auto input = f ( "comment-source.txt" );
        write ( input, data );
        Pack plan{ f ( "comment-member.zipx" ), { input }, "zipx" };
        plan.method           = "LZMA";
        const QString note    = "中文 한글 🙂\nsecond line";
        const auto    encoded = note.toUtf8 ();
        try
        {
            const auto path = engine.create ( plan );
            auto       raw  = bytes ( path );
            const auto end  = raw.size () - 22;
            QVERIFY ( end > 46 && raw.mid ( end, 4 ) == QByteArray ( "PK\x05\x06" ) );
            const auto first = qFromLittleEndian<quint32> ( raw.constData () + end + 16 );
            QVERIFY ( first + 46 < end && raw.mid ( first, 4 ) == QByteArray ( "PK\x01\x02" ) );
            QCOMPARE ( qFromLittleEndian<quint16> ( raw.constData () + first + 32 ), 0 );
            // An ASCII name does not require bit 11. Its comment can still be UTF-8.
            raw[ 7 ]         = char ( uchar ( raw[ 7 ] ) & ~8u );
            raw[ first + 9 ] = char ( uchar ( raw[ first + 9 ] ) & ~8u );
            qToLittleEndian<quint16> ( quint16 ( encoded.size () ), raw.data () + first + 32 );
            qToLittleEndian<quint32> ( quint32 ( end - first + encoded.size () ), raw.data () + end + 12 );
            raw.insert ( end, encoded );
            write ( path, raw );
            for ( bool external : { false, true } )
            {
                Engine reader;
                reader.forceExternal = external;
                const auto archive   = reader.open ( path );
                QCOMPARE ( archive.entry ( "comment-source.txt" ).comment, note );
                QCOMPARE ( reader.preview ( archive, "comment-source.txt" ), data );
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipCommentEncoding ()
    {
        for ( bool utf8 : { false, true } )
        {
            Engine codec;
            codec.utf8Comment = utf8;
            Pack plan         = pack ( utf8 ? "utf8-comment.zip" : "local-comment.zip" );
            plan.comment      = "中文注释";
            try
            {
                const auto path    = codec.create ( plan );
                auto       archive = codec.open ( path );
                QCOMPARE ( archive.comment, plan.comment );
                const auto local   = plan.comment.toLocal8Bit ();
                const bool localOk = QString::fromLocal8Bit ( local ) == plan.comment && !local.isValidUtf8 ();
                QVERIFY ( bytes ( path ).endsWith ( !utf8 && localOk ? local : plan.comment.toUtf8 () ) );
                const QString unicode = "注释 🙂 한글";
                codec.edit ( archive, { Edit::Comment, {}, unicode } );
                archive = codec.open ( path );
                QCOMPARE ( archive.comment, unicode );
                QCOMPARE ( codec.preview ( archive, source ), data );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
        }
    }
    void conflictDecisions ()
    {
        const auto archive = engine.open ( engine.create ( pack ( "collisions.zip" ) ) );
        const auto target  = f ( "existing-target" );
        write ( target + '/' + source, "old report" );
        write ( target + '/' + other, "old record" );
        Unpack plan{ target, {} };
        int    count         = 0;
        plan.resolveConflict = [ & ] ( const QString&, bool, bool ) -> std::optional<Conflict>
        {
            if ( ++count == 1 )
                return Conflict::Replace;
            return std::nullopt;
        };
        QVERIFY ( fails (
            [ & ]
            {
                engine.extract ( archive, plan );
            },
            Error::Cancelled
        ) );
        QCOMPARE ( count, 2 );
        QCOMPARE ( bytes ( target + '/' + source ), QByteArray ( "old report" ) );
        QCOMPARE ( bytes ( target + '/' + other ), QByteArray ( "old record" ) );
        QVERIFY ( !QFileInfo::exists ( target + "/项目/空文件" ) );
        count                = 0;
        plan.resolveConflict = [ & ] ( const QString& dst, bool skip, bool replace ) -> std::optional<Conflict>
        {
            if ( !skip || !replace )
                return std::nullopt;
            ++count;
            return dst.endsWith ( source ) ? Conflict::Replace : Conflict::Skip;
        };
        const auto result = engine.extract ( archive, plan );
        QCOMPARE ( count, 2 );
        QCOMPARE ( result.skipped, 1 );
        QCOMPARE ( bytes ( target + '/' + source ), data );
        QCOMPARE ( bytes ( target + '/' + other ), QByteArray ( "old record" ) );
    }
    void plainTar ()
    {
        try
        {
            const QString base = "普通TAR", dirName = base + '/' + QString ( 70, 'a' );
            const auto nested = dirName + '/' + QString ( 20, QChar ( u'图' ) ) + ".dat";
            write ( f ( nested ), QByteArray ( 513, 'a' ) );
            write ( f ( base + "/empty" ), {} );
            write ( f ( base + "/skip.tmp" ), "ignored" );
            write ( f ( base + "/aligned" ), QByteArray ( 512, 'b' ) );
            write ( f ( base + "/large" ), QByteArray ( 9 * 1024 * 1024 + 1, 'c' ) );
            QVERIFY ( QDir ().mkpath ( f ( base + "/folder" ) ) );
            Pack p{ f ( "ordinary.tar" ), { f ( base ) }, "tar" };
            p.excludedSuffixes = { ".tmp" };
            QString encoder;
            const auto a = engine.open ( engine.create ( p, &encoder ) );
            QCOMPARE ( encoder, QString ( "astrazip-tar" ) );
            QVERIFY ( a.nativeTar && !a.nativeZip && !a.nativeSeven && !a.tarHardLinks );
            QCOMPARE ( a.files, 4 );
            QCOMPARE ( a.folders, 3 );
            QCOMPARE ( a.size, 7 * 512LL + 1024 + 512 + 9 * 1024 * 1024 + 512 + 1024 );
            QCOMPARE ( engine.preview ( a, nested ), bytes ( f ( nested ) ) );
            Engine external;
            external.forceExternal = true;
            const auto cross = external.open ( p.path );
            QVERIFY ( !cross.nativeTar );
            QCOMPARE ( external.preview ( cross, nested ), bytes ( f ( nested ) ) );
            external.test ( cross );
            const auto dest = f ( "tar-output" );
            QCOMPARE ( engine.extract ( a, { dest, { nested } } ).written, 1 );
            QCOMPARE ( bytes ( dest + '/' + nested ), bytes ( f ( nested ) ) );
            QCOMPARE ( engine.extract ( a, { dest, {}, Conflict::Replace } ).written, 4 );
            QCOMPARE ( bytes ( dest + '/' + base + "/large" ), bytes ( f ( base + "/large" ) ) );
            QVERIFY ( QFileInfo ( dest + '/' + base + "/folder" ).isDir () );

            auto stale = a;
            ++stale.entries[ a.index.value ( nested ) ].dataOffset;
            write ( dest + '/' + nested, "old" );
            QVERIFY ( fails ( [ & ] { engine.extract ( stale, { dest, {}, Conflict::Replace } ); } ) );
            QCOMPARE ( bytes ( dest + '/' + nested ), QByteArray ( "old" ) );
            Engine limited;
            limited.memoryMiB = 1;
            limited.threads = 1;
            bool stop = false;
            limited.progress = [ & ] ( int value, const QString& name )
            {
                if ( name.endsWith ( "/large" ) && value > 0 && value < 100 )
                    stop = true;
            };
            limited.cancelled = [ & ] { return stop; };
            QVERIFY ( fails ( [ & ] { limited.extract ( a, { dest, {}, Conflict::Replace } ); }, Error::Cancelled ) );
            QCOMPARE ( bytes ( dest + '/' + nested ), QByteArray ( "old" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void plainTarMetadata ()
    {
        // Exact field lengths in UTF-8, including a directory whose trailing
        // slash would otherwise overflow the 100-byte name field.
        const auto root = QString ( 33, QChar ( u'界' ) ) + '1';
        const auto prefix = root + '/' + QString ( 18, QChar ( u'路' ) );
        const auto leaf = QString ( 33, QChar ( u'文' ) ) + 'x';
        const auto name = prefix + '/' + leaf;
        write ( f ( name ), "data" );
        const auto path = f ( "metadata.tar" );
        try
        {
            const auto a = engine.open ( engine.create ( { path, { f ( root ) }, "tar" } ) );
            QVERIFY ( a.nativeTar );
            const auto contents = bytes ( path );
            QCOMPARE ( contents.size (), 3072 );
            QCOMPARE ( contents.left ( 100 ), root.toUtf8 () );
            QCOMPARE ( contents.mid ( 1024, 100 ), leaf.toUtf8 () );
            QCOMPARE ( contents.mid ( 1024 + 345, 155 ), prefix.toUtf8 () );
            const auto dest = f ( "restore-times" );
            QCOMPARE ( engine.extract ( a, { dest, {} } ).written, 1 );
            for ( const auto& entry : { root, prefix, name } )
            {
                QCOMPARE (
                    QFileInfo ( dest + '/' + entry ).lastModified ().toSecsSinceEpoch (),
                    QFileInfo ( f ( entry ) ).lastModified ().toSecsSinceEpoch ()
                );
            }
            QCOMPARE ( bytes ( dest + '/' + name ), QByteArray ( "data" ) );
            // A single component over 100 bytes cannot be split across the
            // USTAR fields. Verify the existing GNU encoder fallback as well.
            const auto tooLong = QString ( 35, QChar ( u'书' ) ) + ".txt";
            write ( f ( tooLong ), "long member" );
            QString encoder;
            const auto gnu = engine.open ( engine.create ( { f ( "gnu.tar" ), { f ( tooLong ) }, "tar" }, &encoder ) );
            QCOMPARE ( encoder, QString ( "7z" ) );
            QCOMPARE ( engine.preview ( gnu, tooLong ), QByteArray ( "long member" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void tarHardLinks ()
    {
        const QString root   = "硬链接";
        const QString prefix = root + '/' + QString ( 36, QChar ( u'长' ) );
        const QString first = prefix + "/a.txt", second = prefix + "/b.txt", otherFile = prefix + "/c.txt";
        write ( f ( first ), data );
        write ( f ( otherFile ), data );
        std::error_code error;
        std::filesystem::create_hard_link (
            QFileInfo ( f ( first ) ).filesystemFilePath (),
            QFileInfo ( f ( second ) ).filesystemFilePath (),
            error
        );
        QVERIFY2 ( !error, error.message ().c_str () );
        try
        {
            Pack pack{ f ( "independent.tar" ), { f ( root ) }, "tar" };
            QVERIFY ( !pack.storeHardLinks );
            const auto plain = engine.open ( engine.create ( pack ) );
            QVERIFY ( !plain.tarHardLinks );
            QCOMPARE ( plain.files, 3 );
            for ( const auto& name : { first, second, otherFile } )
            {
                QVERIFY ( plain.entry ( name ).packed > 0 );
                QCOMPARE ( engine.preview ( plain, name ), data );
            }
            pack.storeHardLinks = true;
            for ( QString format : { "tar", "tgz", "tbz", "txz" } )
            {
                pack.path       = f ( "preserved." + format );
                pack.format     = format;
                const auto path = engine.create ( pack );
                for ( bool external : { false, true } )
                {
                    Engine reader;
                    reader.forceExternal = external;
                    const auto a         = reader.open ( path );
                    QVERIFY ( a.tarHardLinks );
                    QVERIFY ( !a.editable () );
                    QCOMPARE ( a.files, 3 );
                    QCOMPARE ( a.unpacked, 3 * data.size () );
                    const auto alias   = a.entry ( first ).packed ? second : first;
                    const auto regular = alias == first ? second : first;
                    QCOMPARE ( a.entry ( alias ).packed, 0 );
                    QCOMPARE ( a.entry ( alias ).size, data.size () );
                    QVERIFY ( a.entry ( regular ).packed > 0 );
                    QVERIFY ( a.entry ( otherFile ).packed > 0 );
                    QCOMPARE ( reader.preview ( a, alias ), data );
                    reader.test ( a );
                    const auto out = f ( "restore-" + format + ( external ? "-ext" : "-native" ) );
                    QCOMPARE ( reader.extract ( a, { out, { alias } } ).written, 1 );
                    QCOMPARE ( bytes ( out + '/' + alias ), data );
                    QVERIFY ( !QFileInfo::exists ( out + '/' + regular ) );
                    QCOMPARE ( reader.extract ( a, { out, {}, Conflict::Replace } ).written, 3 );
                    QCOMPARE ( bytes ( out + '/' + alias ), data );
                    write ( out + '/' + alias, "new" );
                    QCOMPARE ( bytes ( out + '/' + regular ), data );
                    QCOMPARE ( bytes ( out + '/' + otherFile ), data );
                }
            }
#ifdef Q_OS_WIN
            if ( GetACP () == 936 )
            {
                Engine legacy;
                legacy.tarUtf8   = false;
                pack.format      = "tgz";
                pack.path        = f ( "legacy-links.tgz" );
                const auto local = legacy.open ( legacy.create ( pack ) );
                QVERIFY ( local.tarHardLinks );
                QCOMPARE ( local.readCodepage (), 936 );
                QCOMPARE ( legacy.preview ( local, second ), data );
                QCOMPARE ( legacy.extract ( local, { f ( "legacy-links" ), { second } } ).written, 1 );
                QCOMPARE ( bytes ( f ( "legacy-links/" + second ) ), data );
            }
#endif
            pack.format         = "tar";
            pack.path           = f ( "filtered-hardlinks.tar" );
            pack.inputs         = { f ( first ), f ( otherFile ) };
            const auto filtered = engine.open ( engine.create ( pack ) );
            QVERIFY ( !filtered.tarHardLinks );
            QCOMPARE ( filtered.files, 2 );
            pack.format    = "zip";
            pack.inputs    = { f ( first ), f ( second ) };
            pack.path      = f ( "independent.zip" );
            const auto zip = engine.open ( engine.create ( pack ) );
            QCOMPARE ( engine.preview ( zip, "b.txt" ), data );
            QVERIFY ( !zip.tarHardLinks );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void tarLinkPaths ()
    {
        const auto real = f ( "ordinary" ), alias = f ( "redirect" );
        write ( real + "/source.txt", "payload" );
#ifdef Q_OS_WIN
        constexpr DWORD allowUnprivilegedCreate = 0x2;
        if ( !CreateSymbolicLinkW (
                 qUtf16Printable ( QDir::toNativeSeparators ( alias ) ),
                 qUtf16Printable ( QDir::toNativeSeparators ( real ) ),
                 SYMBOLIC_LINK_FLAG_DIRECTORY | allowUnprivilegedCreate
             ) )
            QSKIP ( "Creating unprivileged symlinks is unavailable." );
#else
        std::error_code error;
        std::filesystem::create_directory_symlink (
            QFileInfo ( real ).filesystemFilePath (),
            QFileInfo ( alias ).filesystemFilePath (),
            error
        );
        if ( error )
            QSKIP ( "Creating unprivileged symlinks is unavailable." );
#endif
        Pack pack{ f ( "unsafe-source.tar" ), { alias + "/source.txt" }, "tar" };
        pack.storeHardLinks = true;
        QVERIFY ( fails (
            [ & ]
            {
                engine.create ( pack );
            }
        ) );
        QVERIFY ( !QFileInfo::exists ( pack.path ) );
        pack.inputs = { real };
        pack.path   = alias + "/unsafe-target.tar";
        QVERIFY ( fails (
            [ & ]
            {
                engine.create ( pack );
            }
        ) );
        QVERIFY ( !QFileInfo::exists ( real + "/unsafe-target.tar" ) );
    }
    void tarInvalidLinks ()
    {
        const auto record = [] ( QByteArray path, char type, QByteArray target = {}, QByteArray content = {} )
        {
            QByteArray h ( 512, '\0' );
            h.replace ( 0, path.size (), path );
            h.replace ( 100, 7, "0000644" );
            h.replace ( 108, 7, "0000000" );
            h.replace ( 116, 7, "0000000" );
            h.replace ( 124, 11, QByteArray::number ( content.size (), 8 ).rightJustified ( 11, '0' ) );
            h.replace ( 136, 11, "00000000000" );
            h.replace ( 148, 8, "        " );
            h[ 156 ] = type;
            h.replace ( 157, target.size (), target );
            h.replace ( 257, 7, "ustar  " );
            int sum = 0;
            for ( auto byte : h )
                sum += quint8 ( byte );
            h.replace ( 148, 7, QByteArray::number ( sum, 8 ).rightJustified ( 6, '0' ) + '\0' );
            return h + content.leftJustified ( ( content.size () + 511 ) / 512 * 512, '\0' );
        };
        const auto       file = record ( "source", '0', {}, "data" );
        const auto       link = record ( "alias", '1', "source" );
        const auto       dir  = record ( "folder/", '5' );
        const auto       path = f ( "check-links.tar" );
        const QByteArray end ( 1024, '\0' );
        for ( bool external : { false, true } )
        {
            Engine reader;
            reader.forceExternal = external;
            write ( path, file + link + end );
            try
            {
                const auto a = reader.open ( path );
                QCOMPARE ( reader.preview ( a, "alias" ), QByteArray ( "data" ) );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
            for (
                const auto& name :
                { "",
                    "../source",
                    "/source",
                    "C:/source",
                    "missing",
                    "alias",
                    "folder",
                    "SOURCE",
                    "source:stream",
                    "a/../source",
                    "source\\.." }
            )
            {
                write ( path, dir + file + record ( "alias", '1', name ) + end );
                QVERIFY2 (
                    fails (
                        [ & ]
                        {
                            reader.open ( path );
                        }
                    ),
                    name
                );
            }
            for (
                const auto& invalid :
                { link + file,
                    file + link + record ( "chain", '1', "alias" ),
                    file + link + record ( "symbolic", '2', "source" ),
                    file + link + record ( "device", '3' ),
                    file + record ( "alias", '1', "source", "payload" ),
                    file + record ( "../alias", '1', "source" ) }
            )
            {
                write ( path, invalid + end );
                QVERIFY ( fails (
                    [ & ]
                    {
                        reader.open ( path );
                    }
                ) );
            }
        }
    }
    void tarUnicodeNames ()
    {
        const QString name = "中文-日本-한글-💌.txt";
        write ( f ( name ), data );
        for ( QString format : { "tar", "tar.gz", "tar.xz", "tar.bz2" } )
        {
            try
            {
                const Pack plan{ f ( "unicode." + format ), { f ( name ) }, format };
                const auto path = engine.create ( plan );
                if ( format == "tar" )
                    QVERIFY ( bytes ( path ).startsWith ( name.toUtf8 () ) );
                const auto archive = engine.open ( path );
                QVERIFY ( archive.index.contains ( name ) );
                Engine separate;
                separate.combineTar = false;
                const auto outer    = separate.open ( path );
                if ( format == "tar.gz" || format == "tar.bz2" )
                {
                    QCOMPARE ( outer.format, format == "tar.gz" ? QString ( "gzip" ) : QString ( "bzip2" ) );
                    QCOMPARE ( outer.files, 1 );
                    const auto split  = f ( "separate-" + format );
                    const auto result = separate.extract ( outer, { split, {} } );
                    QCOMPARE ( result.roots.size (), 1 );
                    QVERIFY ( bytes ( result.roots.first () ).startsWith ( name.toUtf8 () ) );
                }
                else
                    QVERIFY ( outer.index.contains ( name ) );
                const auto target = f ( "unpacked-" + format );
                QCOMPARE ( engine.extract ( archive, { target, {} } ).written, 1 );
                QCOMPARE ( bytes ( target + "/" + name ), data );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( format + " " + e.message + " " + e.detail ) );
            }
        }
    }
#ifdef Q_OS_WIN
    void tarNativeCodePage ()
    {
        if ( GetACP () != 936 )
            return;
        const QString name = "仅中文.txt";
        write ( f ( name ), "local" );
        Engine native;
        native.tarUtf8 = false;
        for ( QString format : { "tar", "tar.gz" } )
        {
            try
            {
                const auto path = native.create ( { f ( "legacy." + format ), { f ( name ) }, format } );
                if ( format == "tar" )
                    QVERIFY ( bytes ( path ).startsWith ( QByteArray::fromHex ( "bdf6d6d0cec42e747874" ) ) );
                const auto archive = engine.open ( path );
                QCOMPARE ( archive.readCodepage (), 936 );
                QCOMPARE ( engine.preview ( archive, name ), QByteArray ( "local" ) );
                const auto target = f ( "legacy-output-" + format );
                QCOMPARE ( engine.extract ( archive, { target, { } } ).written, 1 );
                QCOMPARE ( bytes ( target + "/" + name ), QByteArray ( "local" ) );
            }
            catch ( const Error& err )
            {
                QFAIL ( qPrintable ( format + " " + err.message + " " + err.detail ) );
            }
        }
    }
    void sharedSources ()
    {
        const auto src     = f ( "writer-open.txt" );
        const auto content = data.repeated ( 100 );
        write ( src, content );
        for ( const bool allowRead : { true, false } )
        {
            const HANDLE writer = CreateFileW (
                qUtf16Printable ( src ),
                GENERIC_WRITE,
                allowRead ? FILE_SHARE_READ | FILE_SHARE_WRITE : 0,
                nullptr,
                OPEN_EXISTING,
                0,
                nullptr
            );
            QVERIFY ( writer != INVALID_HANDLE_VALUE );
            const auto close = qScopeGuard (
                [ writer ]
                {
                    CloseHandle ( writer );
                }
            );
            for ( QString format : { "zip", "7z", "tar.gz" } )
            {
                Engine     local;
                const Pack plan{ f ( ( allowRead ? "shared." : "exclusive." ) + format ), { src }, format };
                if ( !allowRead )
                {
                    QVERIFY ( fails (
                        [ & ]
                        {
                            local.create ( plan );
                        }
                    ) );
                    QVERIFY ( !QFileInfo::exists ( plan.path ) );
                    continue;
                }
                local.sharedSources = false;
                QVERIFY ( fails (
                    [ & ]
                    {
                        local.create ( plan );
                    }
                ) );
                QVERIFY ( !QFileInfo::exists ( plan.path ) );
                local.sharedSources = true;
                try
                {
                    const auto archive = local.open ( local.create ( plan ) );
                    QCOMPARE ( local.preview ( archive, "writer-open.txt" ), content );
                }
                catch ( const Error& e )
                {
                    QFAIL ( qPrintable ( format + " " + e.message + " " + e.detail ) );
                }
            }
        }
    }
#endif
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    void xzIndependentChecks ()
    {
        // Two liblzma LZMA2 blocks without optional header lengths. Their
        // dictionaries differ, and each has an independent CRC64/XZ.
        const auto sample = QByteArray::fromHex (
            "fd377a585a000004e6d6b446"
            "020021010c0000008f98419c01000831323334353637383900000000fa3919dfbbc95d99"
            "020021010e000000045048360100057365636f6e6400000038e888c5c630b474"
            "000221091e060000bc261687b1c467fb020000000004595a"
        );
        const auto path = f ( "independent.bin.xz" );
        write ( path, sample );
        Engine reader;
        reader.threads = 2;
        try
        {
            const auto archive = reader.open ( path );
            int blocks = -1;
            reader.test ( archive, {}, &blocks );
            QCOMPARE ( blocks, 2 );
            const auto target = f ( "xz-independent" );
            QCOMPARE ( reader.extract ( archive, { target } ).lzma2Blocks, 2 );
            QCOMPARE ( bytes ( target + "/independent.bin" ), QByteArray ( "123456789second" ) );

            Engine single;
            single.threads = 1;
            single.test ( archive, {}, &blocks );
            QCOMPARE ( blocks, 0 );
            single.threads = 2;
            single.memoryMiB = 1;
            single.test ( archive, {}, &blocks );
            QCOMPARE ( blocks, 0 );

            // Corrupt block padding and each data check separately. No part
            // of the staged output may be visible in the destination.
            for ( const int index : { 37, 47, 79 } )
            {
                auto corrupt = sample;
                corrupt[ index ] ^= 1;
                const auto bad = f ( QString ( "broken-%1.xz" ).arg ( index ) );
                write ( bad, corrupt );
                const auto destination = f ( QString ( "xz-broken-%1" ).arg ( index ) );
                QVERIFY ( fails ( [ & ] { reader.test ( reader.open ( bad ) ); } ) );
                QVERIFY ( fails ( [ & ] { reader.extract ( reader.open ( bad ), { destination } ); } ) );
                QVERIFY ( !QFileInfo::exists ( destination ) );
            }
            // Advertise a 4 GiB dictionary on the second block only. Clear
            // handler summaries so the independent block inspection is tested.
            auto oversized = sample;
            oversized[ 52 ] = 40;
            qToLittleEndian<quint32> (
                libdeflate_crc32 ( 0, oversized.constData () + 48, 8 ), oversized.data () + 56
            );
            const auto huge = f ( "xz-second-dictionary.xz" );
            write ( huge, oversized );
            auto limited = reader.open ( huge );
            limited.method.clear ();
            limited.entries.first ().method.clear ();
            reader.maxDictionaryGiB = 1;
            QVERIFY ( fails ( [ & ] { reader.test ( limited ); } ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void xzBlocksAndTarStream ()
    {
        try
        {
            const QString file = f ( "xz-input.bin" );
            QByteArray raw ( 17 * 1024 * 1024 + 7, 'X' );
            for ( qsizetype at = 0; at < raw.size (); at += 4093 )
                raw[ at ] = char ( at >> 8 );
            write ( file, raw );
            Pack cfg{ f ( "xz-input.bin.xz" ), { file }, "xz" };
            cfg.level = 1;
            cfg.threads = 2;
            Engine codec;
            QString encoder;
            const auto packed = codec.create ( cfg, &encoder );
            const auto stream = bytes ( packed );
            if ( encoder == "astrazip-xz" )
            {
                QCOMPARE ( stream.first ( 8 ), QByteArray::fromHex ( "fd377a585a000001" ) );
                QCOMPARE ( uchar ( stream.at ( 13 ) ), 0xc0 );
                const auto backward = qFromLittleEndian<quint32> ( stream.constData () + stream.size () - 8 );
                const auto index = stream.size () - 12 - 4 * ( qsizetype ( backward ) + 1 );
                QVERIFY ( index >= 12 && index + 2 < stream.size () );
                QCOMPARE ( stream.mid ( index, 2 ), QByteArray::fromHex ( "0002" ) );
            }
            const auto output = f ( "xz-unpacked" );
            QCOMPARE ( codec.extract ( codec.open ( packed ), { output } ).written, 1 );
            QCOMPARE ( bytes ( output + "/xz-input.bin" ), raw );
            Engine external;
            external.forceExternal = true;
            external.test ( external.open ( packed ) );
            auto damaged = stream;
            damaged[ stream.size () / 2 ] ^= 1;
            const auto bad = f ( "xz-corrupt.xz" );
            write ( bad, damaged );
            QVERIFY ( fails ( [ & ] { codec.test ( codec.open ( bad ) ); } ) );

            const auto tree = f ( "xz-tree" );
            write ( tree + "/Thumbs.db", "ignored" );
            write ( tree + "/子目录/item.txt", data );
            write ( tree + "/empty", {} );
            Pack tar{ f ( "xz-stream.txz" ), { tree }, "txz" };
            tar.skipThumbs = true;
            bool stagedTar = false;
            codec.progress = [ & ] ( int, const QString& )
            {
                const auto entries = QDir ( dir.path () ).entryList (
                    { ".astrazip-*" }, QDir::Hidden | QDir::Dirs | QDir::NoDotAndDotDot
                );
                for ( const auto& stage : entries )
                    stagedTar |= QFileInfo::exists ( f ( stage + "/archive.tar" ) );
            };
            const auto txz = codec.create ( tar, &encoder );
            codec.progress = {};
            if ( encoder == "astrazip-xz" )
                QVERIFY ( !stagedTar );
            const auto wrapped = codec.open ( txz );
            QCOMPARE ( wrapped.files, 2 );
            QCOMPARE ( codec.preview ( wrapped, "xz-tree/子目录/item.txt" ), data );
            QCOMPARE ( wrapped.entry ( "xz-tree/empty" ).size, 0 );
            bool cancel = false;
            codec.cancelled = [ & ] { return cancel; };
            codec.progress = [ & ] ( int pct, const QString& ) { cancel |= pct >= 0; };
            tar.path = f ( "xz-cancel.txz" );
            QVERIFY ( fails ( [ & ] { codec.create ( tar ); }, Error::Cancelled ) );
            QVERIFY ( !QFileInfo::exists ( tar.path ) );
        }
        catch ( const Error& error )
        {
            QFAIL ( qPrintable ( error.message + " " + error.detail ) );
        }
    }
#endif

    void dictionaryLimit ()
    {
        // A valid single-block XZ containing 80 bytes. Only its advertised
        // dictionary and block-header checksum differ from an 8 MiB stream.
        const auto src = f ( "large-dictionary.xz" );
        write (
            src,
            QByteArray::fromHex (
                "fd377a585a000004e6d6b4460200210126000000d5d7ce53e0004f00105d00399b4847cfa7c41ea9"
                "7769ada724e00000f1fd94bf6dc2d1e700012c50718fdc721fb6f37d010000000004595a"
            )
        );
        for ( bool external : { false, true } )
        {
            Engine limited;
            limited.forceExternal    = external;
            limited.maxDictionaryGiB = 1;
            const auto archive       = limited.open ( src );
            QCOMPARE ( archive.files, 1 );
            const auto target  = f ( "dictionary-destination" );
            auto       blocked = [] ( auto&& operation )
            {
                try
                {
                    operation ();
                }
                catch ( const Error& err )
                {
                    return err.message.contains ( "字典" );
                }
                return false;
            };
            QVERIFY ( blocked (
                [ & ]
                {
                    limited.test ( archive );
                }
            ) );
            QVERIFY ( blocked (
                [ & ]
                {
                    limited.preview ( archive, archive.entries.first ().path );
                }
            ) );
            QVERIFY ( blocked (
                [ & ]
                {
                    limited.extract ( archive, { target, {} } );
                }
            ) );
            QVERIFY ( !QFileInfo::exists ( target ) );
            auto metadata            = archive;
            metadata.format          = "rar5";
            metadata.method          = "v6:512M:m3 v7:13G:m4";
            limited.maxDictionaryGiB = 12;
            QVERIFY ( blocked (
                [ & ]
                {
                    limited.test ( metadata );
                }
            ) );
            metadata.method = "v6:512M:m3 v7:12G:m4";
            // Select a missing member to verify equality without decoding or
            // allocating the declared RAR dictionary.
            QVERIFY ( !blocked (
                [ & ]
                {
                    limited.preview ( metadata, "missing" );
                }
            ) );
        }
    }
    void zipUnicodeExtra ()
    {
        const QString name = "文档-图🖼.txt";
        const auto    utf8 = name.toUtf8 ();
        const auto    src  = f ( name );
        write ( src, "original" );
        for ( bool enabled : { false, true } )
        {
            Pack plan{ f ( enabled ? "unicode-extra.zip" : "unicode-plain.zip" ), { src } };
            plan.unicodeExtra = enabled;
            try
            {
                const auto path    = engine.create ( plan );
                const auto raw     = bytes ( path );
                const auto central = raw.lastIndexOf ( "PK\x01\x02" );
                QVERIFY ( central > 0 );
                for ( auto start : { qsizetype ( 0 ), central } )
                {
                    const auto  fixed = start ? 46 : 30;
                    const auto* b     = raw.constData () + start;
                    QVERIFY ( raw.size () >= start + fixed + utf8.size () );
                    QCOMPARE ( raw.mid ( start + fixed, utf8.size () ), utf8 );
                    QVERIFY ( qFromLittleEndian<quint16> ( b + ( start ? 8 : 6 ) ) & 0x800 );
                    const auto size  = qFromLittleEndian<quint16> ( b + ( start ? 30 : 28 ) );
                    const auto extra = raw.mid ( start + fixed + utf8.size (), size );
                    QCOMPARE ( extra.size (), ( start ? 36 : 0 ) + ( enabled ? 9 + utf8.size () : 0 ) );
                    if ( !enabled )
                        continue;
                    const auto* field = extra.constData () + ( start ? 36 : 0 );
                    QCOMPARE ( qFromLittleEndian<quint16> ( field ), 0x7075 );
                    QCOMPARE ( qFromLittleEndian<quint16> ( field + 2 ), 5 + utf8.size () );
                    QCOMPARE ( field[ 4 ], char ( 1 ) );
                    QCOMPARE ( qFromLittleEndian<quint32> ( field + 5 ), 0xeac659a3u );
                    QCOMPARE ( QByteArray ( field + 9, utf8.size () ), utf8 );
                }
                QCOMPARE ( engine.preview ( engine.open ( path ), name ), "original" );
                if ( enabled )
                {
                    const auto plain = f ( "ascii-name.txt" );
                    write ( plain, "plain" );
                    plan.path         = f ( "unicode-ascii.zip" );
                    plan.inputs       = { plain };
                    const auto ascii  = bytes ( engine.create ( plan ) );
                    const auto center = ascii.lastIndexOf ( "PK\x01\x02" );
                    QVERIFY ( center > 0 && ascii.size () >= center + 46 );
                    QCOMPARE ( qFromLittleEndian<quint16> ( ascii.constData () + 28 ), 0 );
                    QCOMPARE ( qFromLittleEndian<quint16> ( ascii.constData () + center + 30 ), 36 );
                    QCOMPARE ( ascii.count ( "ascii-name.txt" ), 2 );
                }
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
        }
    }
    void zipxEncryptedEdit_data ()
    {
        QTest::addColumn<QString> ( "cipher" );
        for ( auto name : { "ZipCrypto", "AES-256" } )
            QTest::newRow ( name ) << QString ( name );
    }
    void zipxEncryptedEdit ()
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
            QVERIFY ( locked.editable () && locked.canUpdateDocument ( item ) );
            const auto replacement = f ( "修改/" + item.name () );
            const auto content     = QByteArray ( "Updated inside a protected archive.\n" ).repeated ( 450 );
            write ( replacement, content );
            const Edit edit{ Edit::Document, { replacement }, item.parent () };
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( locked, edit );
                },
                Error::Password
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( locked, edit, {}, "wrong-fixture" );
                },
                Error::Password
            ) );
            const Edit removeAll{ Edit::Delete, { "项目" } };
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( locked, removeAll, {}, "wrong-fixture" );
                },
                Error::Password
            ) );
            QCOMPARE ( bytes ( path ), before );
            QCOMPARE ( engine.preview ( locked, source, plan.password ), data );
            engine.edit ( locked, edit, {}, plan.password );
            auto saved = engine.open ( path );
            engine.test ( saved, plan.password );
            QVERIFY ( saved.encrypted && saved.entry ( source ).encrypted );
            QVERIFY ( saved.entry ( source ).method.contains ( cipher ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.preview ( saved, source );
                },
                Error::Password
            ) );
            QCOMPARE ( engine.preview ( saved, source, plan.password ), content );
            QCOMPARE ( engine.preview ( saved, other, plan.password ), QByteArray ( "abc" ) );
            const auto extra = f ( "附件.txt" );
            write ( extra, content );
            engine.edit ( saved, { Edit::Add, { extra } }, {}, plan.password );
            saved            = engine.open ( path );
            const auto added = saved.entry ( "附件.txt" );
            QVERIFY ( added.encrypted && added.method.contains ( cipher ) );
            QCOMPARE ( engine.preview ( saved, added.path, plan.password ), content );
            engine.edit ( saved, { Edit::Rename, { added.path }, "备份.txt" }, {}, plan.password );
            saved = engine.open ( path );
            QCOMPARE ( engine.preview ( saved, "备份.txt", plan.password ), content );
            engine.edit ( saved, { Edit::Delete, { "备份.txt" } }, {}, plan.password );
            saved = engine.open ( path );
            QVERIFY ( !saved.index.contains ( "备份.txt" ) );
            QCOMPARE ( engine.preview ( saved, source, plan.password ), content );
            QCOMPARE ( engine.preview ( saved, other, plan.password ), QByteArray ( "abc" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxTreeEdit ()
    {
        try
        {
            auto plan       = pack ( "tree.zipx" );
            plan.method     = "BZip2";
            plan.comment    = "unchanged";
            auto       a    = engine.open ( engine.create ( plan ) );
            const auto old  = a.entry ( source );
            const auto path = a.path;
            write ( f ( "补充/说明.txt" ), data );
            QVERIFY ( QDir ().mkpath ( f ( "补充/空目录" ) ) );
            const auto original = bytes ( path );
            const Edit add{ Edit::Add, { f ( "补充" ) } };
            bool       checked = false;
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit (
                        a,
                        add,
                        [ & ] ( const Archive& )
                        {
                            checked = true;
                            throw Error{ "取消提交" };
                        }
                    );
                }
            ) );
            QVERIFY ( checked );
            QCOMPARE ( bytes ( path ), original );
            engine.edit ( a, add );
            a = engine.open ( path );
            QCOMPARE ( engine.preview ( a, "补充/说明.txt" ), data );
            QVERIFY ( a.entry ( "补充/说明.txt" ).method.startsWith ( "LZMA" ) );
            QVERIFY ( a.entry ( "补充/空目录" ).folder );
            const auto saved = bytes ( path );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( a, add );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit ( a, { Edit::Rename, { "补充" }, "项目" } );
                }
            ) );
            QCOMPARE ( bytes ( path ), saved );
            engine.edit ( a, { Edit::Rename, { "补充/说明.txt" }, "补充/资料.txt" } );
            a = engine.open ( path );
            QCOMPARE ( engine.preview ( a, "补充/资料.txt" ), data );
            QVERIFY ( !a.index.contains ( "补充/说明.txt" ) );
            engine.edit ( a, { Edit::Delete, { "补充", "补充/资料.txt" } } );
            a = engine.open ( path );
            QVERIFY ( !a.index.contains ( "补充" ) );
            QCOMPARE ( a.entry ( source ).method, old.method );
            QCOMPARE ( a.entry ( source ).packed, old.packed );
            QCOMPARE ( a.entry ( source ).crc, old.crc );
            QCOMPARE ( engine.preview ( a, source ), data );
            QCOMPARE ( a.comment, plan.comment );
            engine.test ( a );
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
    void zipxSplitEdit_data ()
    {
        QTest::addColumn<bool> ( "numeric" );
        QTest::addColumn<int> ( "page" );
        QTest::newRow ( "numeric" ) << true << 0;
        QTest::newRow ( "disk-relative" ) << false << 0;
        QTest::newRow ( "numeric-aes-gbk" ) << true << 936;
        QTest::newRow ( "disk-relative-aes-gbk" ) << false << 936;
    }
    void zipxSplitEdit ()
    {
        QFETCH ( bool, numeric );
        QFETCH ( int, page );
        try
        {
            QTemporaryDir files;
            QVERIFY ( files.isValid () );
            const auto        prefix = files.filePath ( "测试" );
            const auto        base   = prefix + ".zipx";
            const auto        entry  = numeric ? base + ".001" : base;
            const auto        first  = numeric ? entry : prefix + ".z01";
            const QStringList parts{
                first,
                numeric ? base + ".002" : prefix + ".z02",
                numeric ? base + ".003" : entry
            };
            const auto inputFile = files.filePath ( "name.txt" ), padding = files.filePath ( "padding.bin" );
            const auto member = page ? QString ( "报告.txt" ) : QString ( "name.txt" );
            const auto legacy = QByteArray::fromHex ( "b1a8b8e6" ) + ".txt";
            write ( inputFile, data );
            write ( padding, QByteArray ( 2200000, 'x' ) );
            Pack plan{ numeric ? base : files.filePath ( "single.zip" ), { inputFile, padding }, "zipx" };
            plan.level     = 0;
            plan.volumeMiB = numeric ? 1 : 0;
            if ( page )
                plan.password = "temporary-test";
            const auto created = engine.create ( plan );
            if ( !numeric )
            {
                const auto files = detail::splitZip ( created, prefix, 1024 * 1024, engine );
                QCOMPARE ( files.size (), 3 );
                QVERIFY ( QFile::rename ( files.last (), entry ) );
            }
            QList<QByteArray> before;
            int               replaced = 0;
            for ( const auto& part : parts )
            {
                auto contents = bytes ( part );
                QVERIFY ( !contents.isEmpty () );
                if ( page && contents.contains ( "name.txt" ) )
                {
                    replaced += contents.count ( "name.txt" );
                    contents.replace ( "name.txt", legacy );
                    write ( part, contents );
                }
                before.append ( contents );
            }
            QCOMPARE ( replaced, page ? 2 : 0 );
#ifdef Q_OS_WIN
            const QByteArray marker = "[ZoneTransfer]\r\nZoneId=3\r\n";
            QFile            zone ( entry + ":Zone.Identifier" );
            const bool       streams = zone.open ( QIODevice::WriteOnly );
            if ( streams )
            {
                QCOMPARE ( zone.write ( marker ), marker.size () );
                zone.close ();
            }
#endif
            auto reopen = [ & ]
            {
                return engine.open ( entry, plan.password, page );
            };
            {
                Engine custom;
                custom.temporaryRoot = files.filePath ( "自定义 目录" );
                QVERIFY ( QDir ().mkpath ( custom.temporaryRoot ) );
                {
                    auto copy = custom.open ( first, {}, page );
                    QCOMPARE ( copy.path, entry );
                    if ( page || !numeric )
                    {
                        QVERIFY ( copy.zipxView );
                        QVERIFY ( copy.zipxView->path ().startsWith ( custom.temporaryRoot + "/AstraZip-" ) );
                        QVERIFY ( QFileInfo::exists ( copy.source () ) );
                    }
                    QCOMPARE ( custom.preview ( copy, member, plan.password ), data );
                }
                QVERIFY ( QDir ( custom.temporaryRoot ).isEmpty () );
            }
            auto a = engine.open ( first, {}, page );
            QCOMPARE ( a.path, entry );
            QCOMPARE ( a.volumes, 3 );
            QCOMPARE ( a.codepage, page );
            QVERIFY ( a.editable () && a.canUpdateDocument ( a.entry ( member ) ) );
            QCOMPARE ( engine.preview ( a, member, plan.password ), data );
            const auto replacement = files.filePath ( "replace/" + member );
            write ( replacement, "changed contents" );
            const Edit op{ Edit::Document, { replacement } };
            if ( page )
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.edit ( a, op, {}, "incorrect-fixture" );
                    },
                    Error::Password
                ) );
            bool checked = false;
            QVERIFY ( fails (
                [ & ]
                {
                    engine.edit (
                        a,
                        op,
                        [ & ] ( const Archive& candidate )
                        {
                            checked = engine.preview ( candidate, member, plan.password ) == "changed contents";
                            throw Error{ "取消保存", {}, Error::Cancelled };
                        },
                        plan.password
                    );
                },
                Error::Cancelled
            ) );
            QVERIFY ( checked );
            for ( int i = 0; i < parts.size (); ++i )
                QCOMPARE ( bytes ( parts.at ( i ) ), before.at ( i ) );
            engine.edit ( a, op, {}, plan.password );
            a = reopen ();
            QCOMPARE ( a.volumes, 3 );
            QCOMPARE ( engine.preview ( a, member, plan.password ), "changed contents" );
            QCOMPARE ( a.entry ( member ).encrypted, bool ( page ) );
            if ( page )
            {
                QVERIFY ( a.entry ( member ).method.contains ( "AES-256" ) );
                // Updating may move the local file header behind the padding.
                const auto raw = bytes ( first ) + bytes ( parts[ 1 ] ) + bytes ( parts.last () );
                QCOMPARE ( raw.count ( legacy ), 2 );
                QVERIFY ( raw.indexOf ( legacy ) >= 30 && raw.lastIndexOf ( legacy ) >= 46 );
                QCOMPARE ( qFromLittleEndian<quint32> ( raw.constData () + raw.indexOf ( legacy ) - 30 ), 0x04034b50u );
                QCOMPARE (
                    qFromLittleEndian<quint32> ( raw.constData () + raw.lastIndexOf ( legacy ) - 46 ),
                    0x02014b50u
                );
            }
            engine.edit ( a, { Edit::Folder, {}, "附件" }, {}, plan.password );
            a = reopen ();
            QVERIFY ( a.entry ( "附件" ).folder );
            engine.edit ( a, { Edit::Add, { replacement }, "附件" }, {}, plan.password );
            a = reopen ();
            QCOMPARE ( engine.preview ( a, "附件/" + member, plan.password ), "changed contents" );
            QCOMPARE ( a.entry ( "附件/" + member ).encrypted, bool ( page ) );
            engine.edit ( a, { Edit::Rename, { "附件" }, "存档" }, {}, plan.password );
            a = reopen ();
            QCOMPARE ( engine.preview ( a, "存档/" + member, plan.password ), "changed contents" );
            engine.edit ( a, { Edit::Comment, {}, "ZIPX note" }, {}, plan.password );
            a = reopen ();
            QCOMPARE ( a.comment, "ZIPX note" );
            engine.edit ( a, { Edit::Delete, { "padding.bin", "存档" } }, {}, plan.password );
            a = reopen ();
            engine.test ( a, plan.password );
            QCOMPARE ( a.volumes, 1 );
            QCOMPARE ( a.files, 1 );
#ifdef Q_OS_WIN
            if ( streams )
                QCOMPARE ( bytes ( zone.fileName () ), marker );
#endif
            QCOMPARE ( engine.preview ( a, member, plan.password ), "changed contents" );
            for ( const auto& part : parts )
                if ( part != entry )
                    QVERIFY ( !QFileInfo::exists ( part ) );
            if ( numeric )
                QVERIFY ( !QFileInfo::exists ( base ) );
            engine.edit ( a, { Edit::Delete, { member } }, {}, plan.password );
            a = reopen ();
            QCOMPARE ( a.files, 0 );
            QVERIFY ( a.editable () );
            engine.test ( a );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void zipxCodepageEdit_data ()
    {
        QTest::addColumn<int> ( "cp" );
        QTest::addColumn<QString> ( "oldName" );
        QTest::addColumn<QByteArray> ( "legacy" );
        QTest::addColumn<QByteArray> ( "renamed" );
        QTest::newRow ( "gbk" ) << 936 << QString ( "报告.txt" ) << QByteArray::fromHex ( "b1a8b8e6" )
                                << QByteArray::fromHex ( "b8c4c3fb" );
        // In CP932 the second byte of 表 is 0x5c, not a path separator.
        QTest::newRow ( "sjis" ) << 932 << QString ( "表紙.txt" ) << QByteArray::fromHex ( "955c8e86" )
                                 << QByteArray::fromHex ( "89fc96bc" );
        QTest::newRow ( "big5" ) << 950 << QString ( "報告.txt" ) << QByteArray::fromHex ( "b3f8a769" )
                                 << QByteArray::fromHex ( "a7efa657" );
    }
    void zipxCodepageEdit ()
    {
        QFETCH ( int, cp );
        QFETCH ( QString, oldName );
        QFETCH ( QByteArray, legacy );
        QFETCH ( QByteArray, renamed );
        legacy += ".txt";
        renamed += ".txt";
        const auto    dirName   = QString ( "mixed-%1/" ).arg ( cp );
        const auto    path      = f ( dirName + "mixed.zipx" );
        const auto    first     = f ( dirName + "name.txt" );
        const QString otherName = "新增.txt", foreignName = "file🎻.txt";
        const auto    second = f ( dirName + otherName ), added = f ( dirName + foreignName );
        write ( first, "legacy contents" );
        write ( second, "original UTF8" );
        write ( added, "outside codepage" );
        const auto verify = [] ( const QByteArray& raw, const QByteArray& name, bool utf8 )
        {
            QCOMPARE ( raw.count ( name ), 2 );
            const auto local   = raw.indexOf ( name ) - 30;
            const auto central = raw.lastIndexOf ( name ) - 46;
            QVERIFY ( local >= 0 && central > local );
            const auto* b = raw.constData ();
            QCOMPARE ( qFromLittleEndian<quint32> ( b + local ), 0x04034b50u );
            QCOMPARE ( qFromLittleEndian<quint32> ( b + central ), 0x02014b50u );
            QCOMPARE ( bool ( qFromLittleEndian<quint16> ( b + local + 6 ) & 0x800 ), utf8 );
            QCOMPARE ( bool ( qFromLittleEndian<quint16> ( b + central + 8 ) & 0x800 ), utf8 );
        };
        try
        {
            Pack plan{ path, { first, second }, "zipx" };
            plan.comment = "preserved";
            engine.create ( plan );
            auto raw = bytes ( path );
            verify ( raw, "name.txt", false );
            verify ( raw, otherName.toUtf8 (), true );
            raw.replace ( "name.txt", legacy );
            write ( path, raw );
#ifdef Q_OS_LINUX
            const auto mode = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
            QVERIFY ( QFile::setPermissions ( path, mode ) );
#endif
            auto open = [ & ]
            {
                return engine.open ( path, {}, cp );
            };
            auto a = open ();
            QCOMPARE ( engine.preview ( a, oldName ), "legacy contents" );
            QCOMPARE ( engine.preview ( a, otherName ), "original UTF8" );
            // Both are representable. Updating an existing UTF-8 name must not clear EFS.
            write ( second, "rewritten UTF8 contents" );
            engine.edit ( a, { Edit::Document, { second } } );
            a = open ();
            QCOMPARE ( engine.preview ( a, otherName ), "rewritten UTF8 contents" );
            verify ( bytes ( path ), legacy, false );
            verify ( bytes ( path ), otherName.toUtf8 (), true );
            engine.edit ( a, { Edit::Rename, { oldName }, "改名.txt" } );
            a = open ();
            engine.edit ( a, { Edit::Add, { added } } );
            a = open ();
            verify ( bytes ( path ), renamed, false );
            verify ( bytes ( path ), otherName.toUtf8 (), true );
            verify ( bytes ( path ), foreignName.toUtf8 (), true );
            engine.test ( a );
            const auto dst = f ( dirName + "output" );
            QCOMPARE ( engine.extract ( a, { dst, {} } ).written, 3 );
            QCOMPARE ( bytes ( dst + "/改名.txt" ), "legacy contents" );
            QCOMPARE ( bytes ( dst + "/" + otherName ), "rewritten UTF8 contents" );
            QCOMPARE ( bytes ( dst + "/" + foreignName ), "outside codepage" );
            engine.edit ( a, { Edit::Delete, { foreignName } } );
            a = open ();
            QVERIFY ( !a.index.contains ( foreignName ) );
            QCOMPARE ( engine.preview ( a, "改名.txt" ), "legacy contents" );
            verify ( bytes ( path ), renamed, false );
            verify ( bytes ( path ), otherName.toUtf8 (), true );
            QVERIFY ( bytes ( path ).endsWith ( plan.comment.toUtf8 () ) );
#ifdef Q_OS_LINUX
            const auto publicBits =
                QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther;
            QVERIFY ( !( QFileInfo ( path ).permissions () & publicBits ) );
#endif
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }

    void zipxPartsTransactions_data ()
    {
        QTest::addColumn<bool> ( "raw" );
        QTest::newRow ( "continuous" ) << true;
        QTest::newRow ( "disk-relative" ) << false;
    }
    void zipxPartsTransactions ()
    {
        QFETCH ( bool, raw );
        try
        {
            QTemporaryDir files;
            QVERIFY ( files.isValid () );
            const auto        payload = files.filePath ( "body.txt" );
            const auto        stem    = files.filePath ( "分卷 [1]" );
            const auto        entry   = stem + ( raw ? ".zipx.001" : ".zipx" );
            const QStringList disks{
                stem + ( raw ? ".zipx.001" : ".z01" ),
                stem + ( raw ? ".zipx.002" : ".z02" ),
                stem + ( raw ? ".zipx.003" : ".zipx" )
            };
            write ( payload, QByteArray ( 2200000, 'x' ) );
            Pack plan;
            plan.path          = raw ? stem + ".zipx" : files.filePath ( "single.zip" );
            plan.inputs        = { payload };
            plan.format        = "zipx";
            plan.level         = 0;
            plan.volumeMiB     = raw ? 1 : 0;
            const auto created = engine.create ( plan );
            if ( !raw )
            {
                const auto parts = detail::splitZip ( created, stem, 1024 * 1024, engine );
                QCOMPARE ( parts.size (), 3 );
                QVERIFY ( QFile::rename ( parts.last (), entry ) );
            }
            QList<QByteArray> originals;
            for ( const auto& disk : disks )
                originals.append ( bytes ( disk ) );
            for ( int run = 0; run < 4; ++run )
            {
                const auto direct = detail::zipxInput ( disks.first (), true, engine );
                QCOMPARE ( direct.volumes, 3 );
                QCOMPARE ( direct.last, entry );
                QVERIFY ( !direct.alias );
                auto alias = detail::zipxInput ( disks.first (), false, engine ).alias;
                QCOMPARE ( bool ( alias ), !raw );
                auto inputArchive = engine.open ( alias ? alias->filePath ( "part.zip" ) : entry );
                engine.test ( inputArchive );
                QCOMPARE ( inputArchive.volumes, 3 );
                inputArchive.path     = entry;
                inputArchive.modified = QFileInfo ( entry ).lastModified ();
                inputArchive.size     = QFileInfo ( entry ).size ();
                detail::ZipxParts transaction ( inputArchive );
                QVERIFY ( transaction.writable () );
                QTemporaryDir scratch ( files.filePath ( ".astrazip-XXXXXX" ) );
                QVERIFY ( scratch.isValid () );
                const auto single = scratch.filePath ( "editing.zip" );
                transaction.join ( single, engine );
                const auto replacement = scratch.filePath ( "body.txt" );
                write ( replacement, "saved text" );
                engine.edit ( engine.open ( single ), { Edit::Document, { replacement } } );
                const auto staged = transaction.stage ( single, engine );
                engine.test ( engine.open ( staged ) );
                if ( run == 0 )
                {
                    QTemporaryDir systemCopy;
                    QVERIFY ( systemCopy.isValid () );
                    const auto reading = systemCopy.filePath ( "reading.zip" );
                    transaction.readSingle ( reading, engine );
                    engine.test ( engine.open ( reading ) );
                    QCOMPARE ( engine.preview ( engine.open ( reading ), "body.txt" ).size (), 2200000 );
                    QVERIFY ( fails (
                        [ & ]
                        {
                            transaction.readSingle ( reading, engine );
                        }
                    ) );

                    write ( staged, "damaged" );
                    QVERIFY ( fails (
                        [ & ]
                        {
                            transaction.commit ( staged, engine );
                        }
                    ) );
                }
                else if ( run == 1 )
                {
                    const auto conflict = stem + ( raw ? ".zipx.004" : ".z03" );
                    write ( conflict, "kept" );
                    QVERIFY ( fails (
                        [ & ]
                        {
                            transaction.commit ( staged, engine );
                        }
                    ) );
                    QCOMPARE ( bytes ( conflict ), QByteArray ( "kept" ) );
                    QVERIFY ( QFile::remove ( conflict ) );
                }
                else if ( run == 2 )
                {
                    Engine interrupted;
                    interrupted.cancelled = [ & ]
                    {
                        return !QFileInfo::exists ( entry );
                    };
                    QVERIFY ( fails (
                        [ & ]
                        {
                            transaction.commit ( staged, interrupted );
                        },
                        Error::Cancelled
                    ) );
                }
                else
                {
                    transaction.commit ( staged, engine );
                    break;
                }
                for ( int i = 0; i < disks.size (); ++i )
                    QCOMPARE ( bytes ( disks[ i ] ), originals[ i ] );
            }
            const auto result = engine.open ( entry );
            engine.test ( result );
            QCOMPARE ( result.volumes, 1 );
            QCOMPARE ( engine.preview ( result, "body.txt" ), QByteArray ( "saved text" ) );
            for ( const auto& path : disks )
                if ( path != entry )
                    QVERIFY ( !QFileInfo::exists ( path ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }

    void editing_data ()
    {
        QTest::addColumn<QString> ( "format" );
        for ( const auto* name : { "zip", "zipx", "7z", "tar" } )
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
            if ( format == "zip" || format == "zipx" )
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
    void smallBinaryGroups ()
    {
        QHash<qint64, QStringList> samples;
        QRandomGenerator           random ( 719 );
        for ( int n = 4096; n < 4112; ++n )
        {
            for ( int copy = 0; copy < 2; ++copy )
            {
                const auto path = f ( QString ( "group-%1-%2.bin" ).arg ( n ).arg ( copy ) );
                QByteArray block ( n, Qt::Uninitialized );
                for ( char& c : block )
                    c = char ( random.generate () & 255 );
                write ( path, block );
                samples[ n ].append ( path );
            }
        }
        constexpr qint64 MiB    = 1024 * 1024;
        const auto       solid  = QStringLiteral ( "LZMA2:mc=8" );
        const auto       method = [ & ]
        {
            return detail::documentMethod ( samples, 16 * MiB, 4000 );
        };
        QCOMPARE ( method (), QStringLiteral ( "LZMA2:c=1m:d=1m:mc=8" ) );
        QCOMPARE ( detail::documentMethod ( samples, 16 * MiB, 1024 ), solid );
        QCOMPARE ( detail::documentMethod ( samples, 6 * MiB, 4000 ), solid );
        QCOMPARE ( detail::documentMethod ( samples, 80 * MiB, 4000 ), solid );
        const auto pair = samples.take ( 4096 );
        QCOMPARE ( method (), solid );
        samples.insert ( 4096, pair );
        const auto first = bytes ( pair.first () );
        write ( pair.last (), first );
        QCOMPARE ( method (), solid );
        write ( pair.last (), first.mid ( 37 ) + first.left ( 37 ) );
        QCOMPARE ( method (), solid );
        write ( pair.last (), QByteArray ( 4096, 'a' ) );
        QCOMPARE ( method (), solid );
        write ( pair.last (), QByteArray ( 4096, char ( 0xff ) ) );
        QCOMPARE ( method (), solid );
        for ( auto it = samples.cbegin (); it != samples.cend (); ++it )
        {
            write ( it.value ().first (), QByteArray ( it.key (), 'a' ) );
            write ( it.value ().last (), QByteArray ( it.key (), 'b' ) );
        }
        QCOMPARE ( method (), QStringLiteral ( "LZMA2:c=2m:d=2m:mc=16:fb=128:pb=0:lc=4" ) );
        // One duplicated full header among many different files can
        // share a block without serializing the whole source tree.
        write ( pair.last (), bytes ( pair.first () ) );
        QCOMPARE ( method (), QStringLiteral ( "LZMA2:c=8m:d=8m:mc=48:fb=128:pb=0:lc=4" ) );
        write ( pair.last (), QByteArray ( 4096, 'b' ) );
        // Equal forwarding headers should not serialize an entire SDK.
        const auto small = samples.take ( 4100 );
        for ( const auto& path : small )
            write ( path, QByteArray ( 64, 'x' ) );
        samples.insert ( 64, small );
        QCOMPARE ( method (), QStringLiteral ( "LZMA2:c=6m:d=6m:mc=48:fb=128:pb=0:lc=4" ) );
        QCOMPARE ( detail::documentMethod ( samples, 8 * MiB, 1024 ),
                   QStringLiteral ( "LZMA2:c=4m:d=4m:mc=64:fb=128:pb=0:lc=4" ) );
        write ( pair.last (), bytes ( pair.first () ) );
        QCOMPARE ( method (), QStringLiteral ( "LZMA2:mc=8:fb=128:pb=0:lc=4:mf=bt3" ) );
        QVERIFY ( QFile::remove ( pair.last () ) );
        QCOMPARE ( method (), solid );
    }
    void repeatedSnapshotDictionary ()
    {
        try
        {
            QRandomGenerator random ( 817 );
            constexpr int    count = 512;
            constexpr int    size  = 9216;
            for ( int i = 0; i < count; ++i )
            {
                QByteArray block ( size, Qt::Uninitialized );
                for ( auto& c : block )
                    c = char ( random.generate () & 255 );
                for ( const auto& copy : { "first", "second" } )
                    write ( f ( QString ( "snapshots/%1/%2.bin" ).arg ( copy ).arg ( i ) ), block );
            }
            // Empty entries have no stream. Their names and attributes must
            // stay aligned with the file list in the compressed 7z header.
            const auto emptyFile = QStringLiteral ( "snapshots/目录/空白 🗂.txt" );
            const auto emptyDir  = QStringLiteral ( "snapshots/目录/空文件夹" );
            QVERIFY ( QDir ().mkpath ( f ( emptyDir ) ) );
            write ( f ( emptyFile ), {} );
            auto p   = pack ( "snapshots.7z" );
            p.inputs = { f ( "snapshots" ) };
            p.level  = 5;
            p.solid  = true;
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
            // Cancel during a many-file solid creation, then reuse the inputs.
            Engine interrupted;
            std::atomic_bool stop{ false };
            interrupted.progress = [ & ] ( int value, const QString& )
            {
                if ( value > 0 && value < 100 )
                    stop = true;
            };
            interrupted.cancelled = [ & ] { return stop.load (); };
            QVERIFY ( fails ( [ & ] { interrupted.create ( p ); }, Error::Cancelled ) );
            QVERIFY ( !QFileInfo::exists ( p.path ) );
#endif
#ifdef Q_OS_WIN
            {
                // A worker must propagate the open error and join the other
                // readers without leaving a partial destination behind.
                const auto locked = f ( "snapshots/first/37.bin" );
                const auto handle = CreateFileW ( qUtf16Printable ( locked ), GENERIC_READ, 0, nullptr,
                                                  OPEN_EXISTING, 0, nullptr );
                QVERIFY ( handle != INVALID_HANDLE_VALUE );
                const auto close = qScopeGuard ( [ & ] { CloseHandle ( handle ); } );
                QVERIFY ( fails ( [ & ] { engine.create ( p ); } ) );
                QVERIFY ( !QFileInfo::exists ( p.path ) );
            }
#endif
            QString    encoder;
            const auto a = engine.open ( engine.create ( p, &encoder ) );
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
            QCOMPARE ( encoder, QStringLiteral ( "astrazip-7z" ) );
#endif
            QCOMPARE ( a.files, 2 * count + 1 );
            QVERIFY ( a.entry ( emptyDir ).folder );
            QVERIFY ( !a.entry ( emptyFile ).folder );
            QCOMPARE ( a.entry ( emptyFile ).size, 0 );
            // Dictionary resets between snapshots nearly double this incompressible payload.
            QVERIFY ( a.size < 2 * count * size * 6 / 10 );
            engine.test ( a );
            const auto dest = f ( "snapshots-check" );
            QCOMPARE ( engine.extract ( a, { dest, {} } ).written, 2 * count + 1 );
            QVERIFY ( QFileInfo ( dest + "/" + emptyDir ).isDir () );
            QVERIFY ( QFileInfo ( dest + "/" + emptyFile ).isFile () );
            QCOMPARE ( QFileInfo ( dest + "/" + emptyFile ).size (), 0 );
            for ( int i = 0; i < count; ++i )
                for ( const auto& copy : { "first", "second" } )
                {
                    const auto name = QString ( "snapshots/%1/%2.bin" ).arg ( copy ).arg ( i );
                    QCOMPARE ( bytes ( dest + '/' + name ), bytes ( f ( name ) ) );
                }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message ) );
        }
    }
    void adaptiveCompression ()
    {
        try
        {
            // Repeat a fixed 8 KiB log page across many independently encoded segments.
            QByteArray page;
            for ( int i = 0; i < 64; ++i )
                page += ( QByteArray ( "event=" ) + QByteArray::number ( i )
                            + " category=archive group=" + QByteArray::number ( i % 8 ) )
                            .leftJustified ( 127, ' ' )
                      + '\n';
            const auto    raw  = page.repeated ( 4096 );
            const QString name = "合成日志 归档.txt";
            QCOMPARE ( raw.size (), 32 * 1024 * 1024 );
            write ( f ( name ), raw );
            for ( const auto& format : QStringList{ "zip", "7z" } )
            {
                auto p   = pack ( "adaptive." + format );
                p.inputs = { f ( name ) };
                QString    usedEncoder;
                const auto created = engine.create ( p, &usedEncoder );
                QVERIFY2 ( !usedEncoder.startsWith ( "adaptive-" ), qPrintable ( usedEncoder ) );
                const auto a = engine.open ( created );
                // v2 strictly produces single-layer standard archives, never AstraZip-L2-v1 wrappers.
                QVERIFY ( !a.adaptive );
                QCOMPARE ( a.path, p.path );
                QCOMPARE ( a.size, QFileInfo ( p.path ).size () );
                QCOMPARE ( a.format, format );
                QCOMPARE ( a.files, 1 );
                QCOMPARE ( a.entry ( name ).size, raw.size () );
                QVERIFY ( !a.entries.constFirst ().path.startsWith ( "AstraZip-L2-v1-" ) );
                engine.test ( a );
                const auto dest = f ( "adaptive-out-" + format );
                QCOMPARE ( engine.extract ( a, { dest, {} } ).written, 1 );
                const auto visible = QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot;
                QCOMPARE ( QDir ( dest ).entryList ( visible ), QStringList{ name } );
                QCOMPARE ( bytes ( dest + '/' + name ), raw );

                // Verify external 7-Zip extracts the single-layer archive in one step.
                const auto extDest = f ( "single-layer-7z-" + format );
                QProcess   seven;
                seven.start ( Engine::executable (), { "x", "-y", "-o" + extDest, "--", created } );
                QVERIFY ( seven.waitForFinished ( 60000 ) && seven.exitCode () == 0 );
                QCOMPARE ( QDir ( extDest ).entryList ( visible ), QStringList{ name } );
                QCOMPARE ( bytes ( extDest + '/' + name ), raw );
            }

            // The desktop preset skips Thumbs.db. It must still use native single-layer ZIP.
            const auto dir = f ( "照片" );
            QVERIFY ( QDir ().mkpath ( dir ) );
            write ( dir + "/" + name, raw );
            write ( dir + "/Thumbs.db", "skip" );
            auto desktop       = pack ( "desktop.zip" );
            desktop.inputs     = { dir };
            desktop.level      = 9;
            desktop.skipThumbs = true;
            const auto tree    = engine.open ( engine.create ( desktop ) );
            QVERIFY ( !tree.adaptive && tree.nativeZip );
            QCOMPARE ( tree.files, 1 );
            QCOMPARE ( tree.entry ( "照片/" + name ).size, raw.size () );
            QCOMPARE ( engine.preview ( tree, "照片/" + name ), raw );

            // Synthesize a legacy AstraZip-L2-v1 wrapper to verify read-only backwards compatibility.
            const auto innerZipPath = f ( "legacy-inner.zip" );
            Pack       innerPack    = pack ( "legacy-inner.zip" );
            innerPack.inputs        = { f ( name ) };
            innerPack.path          = innerZipPath;
            engine.create ( innerPack );
            const auto innerHash = QString::fromLatin1 (
                QCryptographicHash::hash ( bytes ( innerZipPath ), QCryptographicHash::Sha256 ).toHex ()
            );
            const auto legacyName = "AstraZip-L2-v1-" + innerHash + ".zip";
            const auto legacySrc  = f ( legacyName );
            QVERIFY ( QFile::copy ( innerZipPath, legacySrc ) );
            auto legacyOuterPack   = pack ( "legacy-outer.zip" );
            legacyOuterPack.inputs = { legacySrc };
            const auto legacyPath  = engine.create ( legacyOuterPack );
            const auto legacyOpen  = engine.open ( legacyPath );
            QVERIFY ( legacyOpen.adaptive && legacyOpen.nativeZip );
            QCOMPARE ( legacyOpen.files, 1 );
            QCOMPARE ( legacyOpen.entry ( name ).size, raw.size () );
            engine.test ( legacyOpen );
            const auto legacyOut = f ( "legacy-out" );
            QCOMPARE ( engine.extract ( legacyOpen, { legacyOut, {} } ).written, 1 );
            QCOMPARE ( bytes ( legacyOut + '/' + name ), raw );

            // Bind the corruption to the physical outer legacy ZIP, never the unpacked view.
            Archive outer;
            outer.path = legacyPath;
            outer.size = QFileInfo ( outer.path ).size ();
            QVERIFY ( detail::readZip ( outer, engine ) );
            const Entry* payload = nullptr;
            for ( const auto& item : std::as_const ( outer.entries ) )
                if ( !item.folder && item.packed > 0 && ( !payload || item.packed > payload->packed ) )
                    payload = &item;
            QVERIFY ( payload && payload->path == legacyName );
            auto       damaged = bytes ( outer.path );
            const auto at      = qsizetype ( payload->dataOffset );
            QVERIFY ( at >= 0 && at < damaged.size () );
            damaged[ at ]   = char ( uchar ( damaged[ at ] ) ^ 1 );
            const auto bad  = f ( "adaptive-corrupt.zip" );
            const auto dest = f ( "adaptive-rejected" );
            write ( bad, damaged );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( engine.open ( bad ) );
                }
            ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( engine.open ( bad ), { dest, {} } );
                }
            ) );
            QVERIFY ( !QFileInfo::exists ( dest ) );

            // A user-created ZIP containing another ZIP must preserve that member verbatim.
            Engine external;
            external.forceExternal = true;
            auto tiny              = pack ( "tiny.zip" );
            tiny.inputs            = { f ( other ) };
            auto nested            = pack ( "ordinary.zip" );
            nested.inputs          = { external.create ( tiny ) };
            const auto manual      = engine.open ( external.create ( nested ) );
            QVERIFY ( !manual.adaptive );
            QCOMPARE ( manual.files, 1 );
            const auto plain = f ( "ordinary-out" );
            QCOMPARE ( engine.extract ( manual, { plain, {} } ).written, 1 );
            QCOMPARE ( bytes ( plain + "/tiny.zip" ), bytes ( tiny.path ) );

            for ( const auto& method : QStringList{ "Deflate", "Store" } )
            {
                auto p       = pack ( "explicit-" + method + ".zip" );
                p.inputs     = { f ( name ) };
                p.method     = method;
                const auto a = engine.open ( engine.create ( p ) );
                QVERIFY ( !a.adaptive );
                QCOMPARE ( a.entry ( name ).method, method );
            }
            auto small   = pack ( "below-threshold.zip" );
            small.inputs = { f ( "small-log.txt" ) };
            write ( small.inputs.first (), raw.left ( 16 * 1024 * 1024 - 1 ) );
            QVERIFY ( !engine.open ( engine.create ( small ) ).adaptive );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void largeTgz ()
    {
        const auto src = f ( "large-item.dat" );
        QFile      file ( src );
        QVERIFY ( file.open ( QIODevice::WriteOnly ) );
        QVERIFY ( file.resize ( 128 * 1024 * 1024 + 1 ) );
        file.close ();
        Pack plan{ f ( "large.tgz" ), { src }, "tgz" };
        plan.level = 1;
        try
        {
            const auto path = engine.create ( plan );
            Engine     separate;
            separate.combineLargeTar = false;
            const auto outer         = separate.open ( path );
            QCOMPARE ( outer.format, QString ( "gzip" ) );
            QVERIFY ( outer.unpacked > 128 * 1024 * 1024 );
            const auto combined = engine.open ( path );
            QCOMPARE ( combined.format, QString ( "tar.gz" ) );
            QCOMPARE ( combined.entry ( "large-item.dat" ).size, 128 * 1024 * 1024 + 1 );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void solidGroupSize ()
    {
        // Keep the regular CI fixture small. On the desktop, verify either
        // 512 / 1024 MiB or 2048 / 4096 MiB across the actual group boundary.
        const int         limit    = qEnvironmentVariableIsSet ( "ASTRAZIP_TEST_2G_SOLID" )   ? 2048
                                   : qEnvironmentVariableIsSet ( "ASTRAZIP_TEST_512M_SOLID" ) ? 512
                                                                                              : 1;
        const qint64      fileSize = qint64 ( limit ) * 512 * 1024 + 1;
        const QStringList inputs{ f ( "solid-one.dat" ), f ( "solid-two.dat" ) };
        for ( const auto& name : inputs )
        {
            QFile file ( name );
            QVERIFY ( file.open ( QIODevice::WriteOnly ) );
            QVERIFY ( file.resize ( fileSize ) );
        }
        for ( int size : { limit, limit * 2 } )
        {
            Pack plan{ f ( QString ( "group-%1.7z" ).arg ( size ) ), inputs, "7z" };
            plan.level    = 1;
            plan.threads  = 2;
            plan.solidMiB = size;
            try
            {
                const auto archive = engine.open ( engine.create ( plan ) );
                QCOMPARE ( archive.files, 2 );
                QCOMPARE ( archive.unpacked, 2 * fileSize );
                qInfo () << "solid MiB" << size << "bytes" << archive.unpacked << "shared block" << archive.solid;
                QCOMPARE ( archive.solid, size > limit );
            }
            catch ( const Error& e )
            {
                QFAIL ( qPrintable ( e.message + " " + e.detail ) );
            }
        }
    }
    void skipIncompressible ()
    {
        QRandomGenerator rng ( 20261228 );
        QByteArray       noisy ( 512 * 1024, Qt::Uninitialized );
        for ( char& c : noisy )
            c = char ( rng.generate () );
        const auto path = f ( "noise.dat" );
        write ( path, noisy );
        for ( const bool skip : { true, false } )
        {
            Pack plan{ f ( skip ? "store.zip" : "force-deflate.zip" ), { path } };
            plan.skipIncompressible = skip;
            plan.level              = 9;
            const auto archive      = engine.open ( engine.create ( plan ) );
            QVERIFY ( archive.nativeZip );
            QCOMPARE ( archive.entry ( "noise.dat" ).deflated, !skip );
            QCOMPARE ( engine.preview ( archive, "noise.dat" ), noisy );
        }
    }
    void largeSevenVerification ()
    {
        // Use a private source so a failed integrity check can also exercise
        // replacement of an existing destination. No damaged file may escape.
        QTemporaryDir temp;
        QVERIFY ( temp.isValid () );
        Pack p{ temp.filePath ( "verified.7z" ), { temp.filePath ( "large.dat" ) }, "7z" };
        p.replace = true;
        QFile sourceFile ( p.inputs.first () );
        QVERIFY ( sourceFile.open ( QIODevice::WriteOnly ) );
        QRandomGenerator   rng ( 77341 );
        QByteArray         page ( 8192, Qt::Uninitialized );
        QCryptographicHash original ( QCryptographicHash::Sha256 );
        for ( int i = 0; i < 8192; ++i )
        {
            rng.fillRange ( reinterpret_cast<quint32*> ( page.data () ), page.size () / 4 );
            for ( int copy = 0; copy < 2; ++copy )
            {
                QCOMPARE ( sourceFile.write ( page ), page.size () );
                original.addData ( page );
            }
        }
        sourceFile.close ();
        try
        {
            Engine     local;
            const auto archive = local.open ( local.create ( p ) );
            QVERIFY ( !archive.adaptive && archive.method.startsWith ( "LZMA2" ) );
            QCOMPARE ( archive.unpacked, 128LL << 20 );
            const auto out   = temp.filePath ( "restored" );
            const auto stats = local.extract ( archive, { out, {} } );
            QCOMPARE ( stats.written, 1 );
            QFile result ( out + "/large.dat" );
            QVERIFY ( result.open ( QIODevice::ReadOnly ) );
            QCryptographicHash restored ( QCryptographicHash::Sha256 );
            QVERIFY ( restored.addData ( &result ) );
            QCOMPARE ( restored.result (), original.result () );
            qInfo () << "128 MiB single member" << archive.method << "blocks" << stats.lzma2Blocks;

            if ( !qEnvironmentVariableIsSet ( "ASTRAZIP_TEST_7Z_VERIFY" ) )
                return;
            // Keep too little scratch space for two entire reset blocks.
            // Decoding with a rolling dictionary must still reproduce every byte.
            Engine limited;
            limited.memoryMiB = 16;
            limited.test ( archive );
            const auto folder  = temp.filePath ( "low-memory" );
            const auto bounded = limited.extract ( archive, { folder, {} } );
            QCOMPARE ( bounded.written, 1 );
            QCOMPARE (
                limited.hash ( folder + "/large.dat" ).sha256,
                QString::fromLatin1 ( original.result ().toHex () )
            );
            qInfo () << "16 MiB decoder budget, blocks" << bounded.lzma2Blocks;

            const auto before  = local.hash ( p.path ).sha256;
            bool       damaged = false;
            local.progress     = [ & ] ( int, const QString& message )
            {
                if ( damaged || message != "正在验证新压缩包" )
                    return;
                const auto folders = QDir ( temp.path () ).entryList ( { ".astrazip-*" }, QDir::Hidden | QDir::Dirs );
                QCOMPARE ( folders.size (), 1 );
                QFile staged ( temp.filePath ( folders.first () + "/archive.7z" ) );
                QVERIFY ( staged.open ( QIODevice::ReadWrite ) );
                QVERIFY ( staged.seek ( 65536 ) );
                char value;
                QVERIFY ( staged.getChar ( &value ) );
                QVERIFY ( staged.seek ( 65536 ) && staged.putChar ( char ( value ^ 1 ) ) );
                QVERIFY ( staged.flush () );
                damaged = true;
            };
            p.level = 9;
            QVERIFY ( fails (
                [ & ]
                {
                    local.create ( p );
                }
            ) );
            QVERIFY ( damaged );
            QCOMPARE ( local.hash ( p.path ).sha256, before );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void distantSevenMatches ()
    {
        // A high-entropy sample is misleading here. The repeats are several
        // MiB apart, with different alignment at each sample boundary.
        QTemporaryDir temp;
        QVERIFY ( temp.isValid () );
        const auto sourcePath = temp.filePath ( "snapshots.bin" );
        QFile      dataFile ( sourcePath );
        QVERIFY ( dataFile.open ( QIODevice::WriteOnly ) );
        QByteArray       extent ( 6 * 1024 * 1024 + 173 * 1024, Qt::Uninitialized );
        QRandomGenerator rng ( 87921 );
        rng.fillRange ( reinterpret_cast<quint32*> ( extent.data () ), extent.size () / 4 );
        for ( int i = 0; i < 21; ++i )
            QCOMPARE ( dataFile.write ( extent ), extent.size () );
        dataFile.close ();
        try
        {
            Engine     enc;
            Pack       p{ temp.filePath ( "snapshots.7z" ), { sourcePath }, "7z" };
            const auto a = enc.open ( enc.create ( p ) );
            QVERIFY ( !a.adaptive && a.method.startsWith ( "LZMA2" ) );
            QCOMPARE ( a.unpacked, QFileInfo ( sourcePath ).size () );
            QVERIFY ( a.size < a.unpacked / 2 );
            const auto folder = temp.filePath ( "check" );
            QCOMPARE ( enc.extract ( a, { folder, {} } ).written, 1 );
            QCOMPARE ( enc.hash ( folder + "/snapshots.bin" ).sha256, enc.hash ( sourcePath ).sha256 );
            qInfo () << "Unaligned repeats" << a.method << a.size << "bytes out of" << a.unpacked;

            p.path            = temp.filePath ( "stored.7z" );
            p.method          = "Copy";
            const auto stored = enc.open ( enc.create ( p ) );
            QVERIFY ( stored.size >= a.unpacked );
            QCOMPARE ( stored.unpacked, a.unpacked );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    void structuredMemoryTiers ()
    {
        constexpr qint64 unit = 1 << 20;
        const auto seven = [ & ] ( int budget, int workers = 8, int limit = 12 )
        {
            return detail::wideLzmaPlan (
                workers, budget * unit, limit * 1024 * unit, 530 * unit, 262 * unit
            );
        };
        // Check the five- and four-worker plans, including budgets that
        // used to drop directly from 152 MiB to 48 MiB of history.
        QCOMPARE ( seven ( 12288 ).dictionary, 192 * unit );
        QCOMPARE ( seven ( 12288 ).workers, 5 );
        QCOMPARE ( seven ( 10240 ).dictionary, 128 * unit );
        QCOMPARE ( seven ( 10240, 4 ).dictionary, 192 * unit );
        QCOMPARE ( seven ( 8192 ).dictionary, 128 * unit );
        QCOMPARE ( seven ( 8192 ).workers, 4 );
        QCOMPARE ( seven ( 7168 ).dictionary, 128 * unit );
        QCOMPARE ( seven ( 6144 ).dictionary, 128 * unit );
        QCOMPARE ( seven ( 6144 ).workers, 3 );
        QCOMPARE ( seven ( 5120 ).dictionary, 96 * unit );
        QCOMPARE ( seven ( 4096 ).dictionary, 64 * unit );
        for ( int budget = 2 * 1024; budget < 12 * 1024; budget += 32 )
            QVERIFY ( seven ( budget + 32 ).dictionary >= seven ( budget ).dictionary );
        QCOMPARE ( seven ( 8192, 8, 1 ).dictionary, 96 * unit );
        QCOMPARE ( seven ( 2473 ).workers, 0 );
        QCOMPARE ( seven ( 2474 ).workers, 2 );
        QCOMPARE ( seven ( 12288, 1 ).workers, 0 );

        // XZ needs an extra pair of buffers, including the encoded
        // bound. Crossing this threshold must also limit the job count.
        const qint64 pair = 520 * unit + 65536;
        const auto xz = [ & ] ( qint64 budget )
        {
            return detail::wideLzmaPlan ( 12, budget, 12288 * unit, pair + 32 * unit, pair + unit );
        };
        QCOMPARE ( xz ( 12288 * unit ).dictionary, 192 * unit );
        QCOMPARE ( xz ( 12288 * unit ).workers, 5 );
        QCOMPARE ( xz ( 12160 * unit ).dictionary, 152 * unit );
        QCOMPARE ( xz ( 8900 * unit ).workers, 4 );
        QCOMPARE ( xz ( 2560 * unit ).workers, 0 );
    }

    void shiftingLiteralCodes ()
    {
        // Alternate two disjoint alphabets with identical high bits and
        // parity. A single codebook would charge an extra bit per symbol.
        QByteArray raw ( 512 * 1024 + 17, Qt::Uninitialized );
        QRandomGenerator rng ( 776655 );
        for ( qsizetype i = 0; i < raw.size (); ++i )
        {
            const unsigned symbol = rng.generate () & 0x7du;
            raw[ i ] = char ( symbol | ( ( i / 32768 % 2 ) << 1 ) );
        }

        auto* encoder = libdeflate_alloc_compressor ( 12 );
        QVERIFY ( encoder );
        const auto release = qScopeGuard ( [ & ] { libdeflate_free_compressor ( encoder ); } );
        QByteArray encoded ( raw.size () + 256, Qt::Uninitialized );
        const size_t packed = libdeflate_deflate_compress (
            encoder, raw.constData (), raw.size (), encoded.data (), encoded.size ()
        );
        QVERIFY ( packed && packed * 100 < size_t ( raw.size () ) * 82 );
        z_stream stream{};
        QCOMPARE ( inflateInit2 ( &stream, -15 ), Z_OK );
        const auto close = qScopeGuard ( [ & ] { inflateEnd ( &stream ); } );
        QByteArray decoded ( raw.size (), Qt::Uninitialized );
        stream.next_in   = reinterpret_cast<Bytef*> ( encoded.data () );
        stream.avail_in  = uInt ( packed );
        stream.next_out  = reinterpret_cast<Bytef*> ( decoded.data () );
        stream.avail_out = uInt ( decoded.size () );
        QCOMPARE ( inflate ( &stream, Z_FINISH ), Z_STREAM_END );
        QCOMPARE ( stream.avail_in, 0U );
        QCOMPARE ( stream.avail_out, 0U );
        QCOMPARE ( decoded, raw );

        // Neither half of a split block may write past the caller's limit.
        for ( size_t limit : { size_t ( 12000 ), packed - 1 } )
        {
            encoded.fill ( char ( 0x5a ) );
            QCOMPARE ( libdeflate_deflate_compress ( encoder, raw.constData (), raw.size (), encoded.data (), limit ),
                       size_t ( 0 ) );
            const QByteArray sentinel ( encoded.size () - qsizetype ( limit ), char ( 0x5a ) );
            QCOMPARE ( encoded.mid ( qsizetype ( limit ) ), sentinel );
        }
    }

    void independentDeflateChunks ()
    {
        // Read a pair of independently compressed chunks as one raw Deflate
        // stream with zlib. Vary match lengths and literal distributions
        // across the boundary and include a short final chunk.
        constexpr int chunk = 512 * 1024 + 13;
        QByteArray raw ( chunk + 32769, 'a' );
        QRandomGenerator random ( 6127 );
        for ( qsizetype i = 0; i < raw.size (); ++i )
        {
            if ( i % 32768 < 1031 )
                raw[ i ] = char ( random.generate () );
            else if ( i % 32768 < 16384 )
                raw[ i ] = char ( ( i / 257 + i % 11 ) & 255 );
        }
        for ( int level : { 8, 10, 11, 12 } )
        {
            auto* encoder = libdeflate_alloc_compressor ( level );
            QVERIFY ( encoder );
            const auto release = qScopeGuard ( [ & ] { libdeflate_free_compressor ( encoder ); } );
            QByteArray encoded ( 2 * raw.size (), Qt::Uninitialized );
            const size_t first = level == 8
                ? libdeflate_deflate_compress_local ( encoder, raw.constData (), chunk, encoded.data (), encoded.size (), 0 )
                : libdeflate_deflate_compress_sync ( encoder, raw.constData (), chunk, encoded.data (), encoded.size () );
            QVERIFY ( first > 0 );
            const size_t last = libdeflate_deflate_compress (
                encoder, raw.constData () + chunk, raw.size () - chunk, encoded.data () + first, encoded.size () - first
            );
            QVERIFY ( last > 0 );
            QByteArray restored ( raw.size () + 1, Qt::Uninitialized );
            z_stream stream{};
            QCOMPARE ( inflateInit2 ( &stream, -15 ), Z_OK );
            const auto close = qScopeGuard ( [ & ] { inflateEnd ( &stream ); } );
            stream.next_in   = reinterpret_cast<Bytef*> ( encoded.data () );
            stream.avail_in  = uInt ( first + last );
            stream.next_out  = reinterpret_cast<Bytef*> ( restored.data () );
            stream.avail_out = uInt ( restored.size () );
            QCOMPARE ( inflate ( &stream, Z_FINISH ), Z_STREAM_END );
            QCOMPARE ( stream.avail_in, 0U );
            QCOMPARE ( stream.avail_out, 1U );
            restored.chop ( 1 );
            QCOMPARE ( restored, raw );
        }
    }
    void plannedCopyBoundaries_data ()
    {
        QTest::addColumn<int> ( "tail" );
        QTest::addColumn<int> ( "threads" );
        QTest::addColumn<bool> ( "hc" );
        QTest::newRow ( "bt4-one-byte" ) << 1 << 1 << false;
        QTest::newRow ( "hc4-before-1k" ) << 1023 << 1 << true;
        QTest::newRow ( "hc4-after-1k" ) << 1025 << 1 << true;
        QTest::newRow ( "hc4-before-2k" ) << 2047 << 1 << true;
        QTest::newRow ( "hc4-after-2k" ) << 2049 << 1 << true;
        QTest::newRow ( "bt4-parallel" ) << 4095 << 2 << false;
        QTest::newRow ( "hc4-wrap" ) << 4097 << 1 << true;
        QTest::newRow ( "hc4-one-short" ) << 65535 << 1 << true;
        QTest::newRow ( "hc4-copy-only" ) << 65536 << 2 << true;
        QTest::newRow ( "hc4-copy-plus-tail" ) << 65537 << 2 << true;
    }
    void plannedCopyBoundaries ()
    {
        QFETCH ( int, tail );
        QFETCH ( int, threads );
        QFETCH ( bool, hc );
        // Two independently reset blocks. Rotate the repeated spans to make
        // their matches cross both page boundaries and sparse hash-chain strides.
        constexpr int    chunk = 65536;
        QByteArray       raw;
        QRandomGenerator rng ( 20261230 );
        auto             noise = [ & ] ( int length )
        {
            QByteArray result ( length, Qt::Uninitialized );
            for ( auto& byte : result )
                byte = char ( rng.generate () );
            return result;
        };
        for ( int n = 0; n < 2; ++n )
        {
            const auto first = noise ( chunk );
            const auto next  = noise ( 3 * chunk );
            raw += first + first.mid ( 17 ) + first.left ( 17 ) + next;
            raw += next.right ( chunk - 31 ) + next.mid ( 2 * chunk, 31 );
        }
        raw += noise ( tail );

        CLzma2EncProps props;
        Lzma2EncProps_Init ( &props );
        props.blockSize              = 6 * chunk;
        props.lzmaProps.dictSize     = 2 * chunk;
        props.lzmaProps.algo         = 1;
        props.lzmaProps.btMode       = hc ? 0 : 1;
        props.lzmaProps.numHashBytes = 4;
        props.lzmaProps.numThreads   = hc ? 1 : threads;
        props.numBlockThreads_Max    = threads;
        props.numTotalThreads        = threads * props.lzmaProps.numThreads;
        // Drive the SDK directly without relying on the large-file heuristic.
        // The first and middle runs are random. Preserve the two rotated runs.
        static std::atomic_int plans;
        plans          = 0;
        props.planCopy = [] ( const Byte*, size_t size, Byte* pages, size_t pageSize )
        {
            ++plans;
            for ( size_t i = 0; i < size / pageSize; ++i )
            {
                const auto begin = i * pageSize;
                const auto end   = begin + pageSize;
                pages[ i ]       = end <= chunk || ( begin >= 2 * chunk && end <= 5 * chunk );
            }
        };
        auto enc = Lzma2Enc_Create ( &g_Alloc, &g_Alloc );
        QVERIFY ( enc );
        const auto cleanup = qScopeGuard (
            [ & ]
            {
                Lzma2Enc_Destroy ( enc );
            }
        );
        QCOMPARE ( Lzma2Enc_SetProps ( enc, &props ), SZ_OK );
        Lzma2Enc_SetDataSize ( enc, raw.size () );
        const Byte property = Lzma2Enc_WriteProperties ( enc );
        QByteArray packed ( raw.size () + chunk, Qt::Uninitialized );
        size_t     size = size_t ( packed.size () );
        QCOMPARE (
            Lzma2Enc_Encode2 (
                enc,
                nullptr,
                reinterpret_cast<Byte*> ( packed.data () ),
                &size,
                nullptr,
                reinterpret_cast<const Byte*> ( raw.constData () ),
                raw.size (),
                nullptr
            ),
            SZ_OK
        );
        QCOMPARE ( plans.load (), tail < chunk ? 2 : 3 );
        packed.resize ( qsizetype ( size ) );
        // A real 64 KiB COPY with a dictionary reset, then compressed data
        // using that dictionary. Raw fallback on the entire input must fail.
        constexpr int compressed = chunk + 3;
        QVERIFY ( packed.size () > compressed + 6 && packed.size () < raw.size () - 3 * chunk );
        QVERIFY ( packed.startsWith ( QByteArray::fromHex ( "01ffff" ) ) );
        QCOMPARE ( packed.mid ( 3, chunk ), raw.left ( chunk ) );
        // Stop the rotated match exactly at the next COPY run. A full decode
        // alone also succeeds when the encoder misses this planned boundary.
        QCOMPARE ( packed.mid ( compressed, 3 ), QByteArray::fromHex ( "c0ffff" ) );
        const int encoded = 1 + qFromBigEndian<quint16> ( packed.constData () + compressed + 3 );
        const int stored  = compressed + 6 + encoded;
        QCOMPARE ( packed.mid ( stored, 3 ), QByteArray::fromHex ( "02ffff" ) );
        QCOMPARE ( packed.mid ( stored + 3, chunk ), raw.mid ( 2 * chunk, chunk ) );

        verifyStoredPages ( raw, packed, property );
    }
    void plannedCopyWorkerCapacity ()
    {
        // Two stored pages followed by one incompressible page make LZMA2
        // emit two COPY headers per triplet. At 1 KiB per page this exceeds
        // the default per-worker reserve, even with ample caller space.
        constexpr int    block = 3 * 131072;
        QByteArray       raw ( 2 * block, Qt::Uninitialized );
        QRandomGenerator rng ( 20261230 );
        for ( auto& byte : raw )
            byte = char ( rng.generate () );

        CLzma2EncProps props;
        Lzma2EncProps_Init ( &props );
        props.blockSize              = block;
        props.lzmaProps.dictSize     = 131072;
        props.lzmaProps.algo         = 1;
        props.lzmaProps.btMode       = 0;
        props.lzmaProps.numHashBytes = 4;
        props.lzmaProps.numThreads   = 1;
        props.numBlockThreads_Max    = 2;
        props.numTotalThreads        = 2;
        static std::atomic_int plans;
        plans          = 0;
        props.planCopy = [] ( const Byte*, size_t size, Byte* pages, size_t pageSize )
        {
            ++plans;
            for ( size_t i = 0; i < size / pageSize; ++i )
                pages[ i ] = i % 3 != 2;
        };

        auto enc = Lzma2Enc_Create ( &g_Alloc, &g_Alloc );
        QVERIFY ( enc );
        const auto cleanup = qScopeGuard (
            [ & ]
            {
                Lzma2Enc_Destroy ( enc );
            }
        );
        QCOMPARE ( Lzma2Enc_SetProps ( enc, &props ), SZ_OK );
        Lzma2Enc_SetDataSize ( enc, raw.size () );
        const Byte property = Lzma2Enc_WriteProperties ( enc );
        QByteArray packed ( raw.size () + raw.size () / 8, Qt::Uninitialized );
        size_t     size = size_t ( packed.size () );
        QCOMPARE (
            Lzma2Enc_Encode2 (
                enc,
                nullptr,
                reinterpret_cast<Byte*> ( packed.data () ),
                &size,
                nullptr,
                reinterpret_cast<const Byte*> ( raw.constData () ),
                raw.size (),
                nullptr
            ),
            SZ_OK
        );
        QCOMPARE ( plans.load (), 2 );
        QVERIFY ( size > size_t ( raw.size () ) );

        packed.resize ( qsizetype ( size ) );
        verifyStoredPages ( raw, packed, property );
    }
#endif
    void solidLzma2Blocks ()
    {
        try
        {
            // The first file ends inside a block. The next spans that boundary,
            // a whole incompressible block and a short, compressible tail.
            constexpr int    MiB = 1024 * 1024;
            const QByteArray first ( 5 * MiB - 127, 'A' );
            QByteArray       second ( 4 * MiB + 227, 'B' );
            QRandomGenerator random ( 20261228 );
            for ( int i = MiB; i < 3 * MiB + 256; ++i )
                second[ i ] = char ( random.generate () );
            auto p    = pack ( "solid-blocks.7z" );
            p.inputs  = { f ( "block-a.bin" ), f ( "block-b.bin" ) };
            p.method  = "LZMA2:c=2m";
            p.level   = 3;
            p.threads = 2;
            write ( p.inputs[ 0 ], first );
            write ( p.inputs[ 1 ], second );
            const auto a = engine.open ( engine.create ( p ) );
            QVERIFY ( a.solid && a.method.startsWith ( "LZMA2" ) );
            engine.test ( a );
            const auto out   = f ( "restored-blocks" );
            const auto stats = engine.extract ( a, { out, {} } );
            QCOMPARE ( stats.written, 2 );
            // Single-core hosts and builds without the optional decoder can use 7-Zip directly.
            QVERIFY ( stats.lzma2Blocks == 0 || stats.lzma2Blocks >= 2 );
            QCOMPARE ( bytes ( out + "/block-a.bin" ), first );
            QCOMPARE ( bytes ( out + "/block-b.bin" ), second );

            // Flip literal data in a stored LZMA2 chunk, leaving both headers,
            // all block lengths and the original per-file CRCs intact.
            auto       packed = bytes ( a.path );
            const auto marker = packed.indexOf ( second.mid ( 2 * MiB, 64 ) );
            QVERIFY ( marker >= 32 );
            packed[ marker ] = char ( uchar ( packed[ marker ] ) ^ 1 );
            write ( f ( "bad-block.7z" ), packed );
            const auto broken = engine.open ( f ( "bad-block.7z" ) );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( broken );
                }
            ) );
            const auto dest = f ( "blocks-rollback" );
            write ( dest + "/block-a.bin", "existing" );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.extract ( broken, { dest, {}, Conflict::Replace } );
                }
            ) );
            QCOMPARE ( bytes ( dest + "/block-a.bin" ), QByteArray ( "existing" ) );
            QVERIFY ( !QFileInfo::exists ( dest + "/block-b.bin" ) );
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void indexedDeflate_data ()
    {
        QTest::addColumn<int> ( "level" );
        QTest::newRow ( "standard" ) << 5;
        QTest::newRow ( "maximum" ) << 9;
    }
    void indexedDeflate ()
    {
        QFETCH ( int, level );
        try
        {
            // All three quick probes hit noise. A mixed file still has to
            // compress, and a short final segment must finish the same stream.
            constexpr int MiB = 1024 * 1024;
            QByteArray raw ( 16 * MiB + 513, 'A' );
            QRandomGenerator random ( 497 );
            constexpr int sample = 64 * 1024;
            for ( int i = 0; i < 3; ++i )
            {
                const auto offset = i * ( ( raw.size () - sample ) / 2 );
                for ( int j = 0; j < sample; ++j )
                    raw[ offset + j ] = char ( random.generate () );
            }
            const auto path = f ( "segments.bin" );
            write ( path, raw );
            Pack plan{ f ( QString ( "segments-%1.zip" ).arg ( level ) ), { path } };
            plan.level = level;
            plan.threads = 4;
            Engine reader;
            reader.threads = 4;
            reader.memoryMiB = 64;
            const auto archive = reader.open ( reader.create ( plan ) );
            QVERIFY ( archive.nativeZip && archive.size < MiB );
            const auto& item = archive.entry ( "segments.bin" );
            QVERIFY ( item.deflated );
            QCOMPARE ( archive.zipRestarts.value ( item.dataOffset ).size (), 12 );
            for ( int workers : { 1, 4 } )
            {
                reader.threads = workers;
                const auto out = f ( QString ( "segments-%1-%2" ).arg ( level ).arg ( workers ) );
                const auto stats = reader.extract ( archive, { out, {} } );
                QCOMPARE ( stats.written, 1 );
                QCOMPARE ( stats.deflateSegments, workers > 1 && QThread::idealThreadCount () > 1 ? 3 : 0 );
                QCOMPARE ( bytes ( out + "/segments.bin" ), raw );
            }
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
            low.memoryMiB = 1;
            low.threads   = 4;
            QCOMPARE ( low.test ( a ), 0 );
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
            low.memoryMiB    = 1;
            const auto large = f ( "stream.bin" );
            auto       raw   = QByteArray ( "按块解压 ABC3214 xyz " ).repeated ( 180000 );
            write ( large, raw );
            for ( int level : { 0, 3 } )
            {
                auto p   = pack ( QString ( "stream-%1.zip" ).arg ( level ) );
                p.inputs = { large, input };
                p.level  = level;
                QString encoder;
                auto    a = low.open ( engine.create ( p, &encoder ) );
                QCOMPARE ( encoder, QString ( "astrazip" ) );
                QVERIFY ( a.nativeZip );
                QCOMPARE ( a.entry ( "stream.bin" ).deflated, level != 0 );
                QCOMPARE ( low.test ( a ), level ? 1 : 0 );
                const auto out   = f ( QString ( "stream-%1" ).arg ( level ) );
                auto       stats = low.extract ( a, { out, {} } );
                QCOMPARE ( stats.streamedDeflate, level ? 1 : 0 );
                QCOMPARE ( bytes ( out + "/stream.bin" ), raw );
                // Verify the concatenated Deflate blocks and the neighbouring
                // Store, UTF-8 and empty entries with an independent decoder.
                Engine external;
                external.forceExternal = true;
                const auto original    = external.open ( p.path );
                const auto cross       = out + "-7z";
                QVERIFY ( !original.nativeZip );
                QCOMPARE ( external.extract ( original, { cross, {} } ).written, 4 );
                QCOMPARE ( bytes ( cross + "/stream.bin" ), raw );
                QCOMPARE ( bytes ( cross + '/' + source ), data );
                QCOMPARE ( bytes ( cross + '/' + other ), QByteArray ( "abc" ) );
                QVERIFY ( QFileInfo ( cross + "/项目/空目录" ).isDir () );
                const QFileInfo empty ( cross + "/项目/空文件" );
                QVERIFY ( empty.isFile () && !empty.size () );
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
                std::atomic_bool stop{ false };
                low.progress = [ & ] ( int value, const QString& path )
                {
                    if ( path == "stream.bin" && value > 0 && value < 100 )
                        stop = true;
                };
                low.cancelled = [ & ]
                {
                    return stop.load ();
                };
                QVERIFY ( fails (
                    [ & ]
                    {
                        low.extract ( a, { out + "-cancel", {} } );
                    },
                    Error::Cancelled
                ) );
                QVERIFY ( !QFileInfo::exists ( out + "-cancel" ) );
                stop = false;
                QVERIFY ( fails (
                    [ & ]
                    {
                        low.test ( a );
                    },
                    Error::Cancelled
                ) );
                low.progress  = {};
                low.cancelled = {};
            }
        }
        catch ( const Error& e )
        {
            QFAIL ( qPrintable ( e.message + " " + e.detail ) );
        }
    }
    void nativeZipTest ()
    {
        // Independent raw Deflate fixtures. Both headers deliberately agree,
        // so the decoder itself must check byte consumption, output size and CRC.
        const auto path    = f ( "native-test.zip" );
        auto       fixture = [ & ] ( QByteArray name, QByteArray packed, quint32 size, quint32 crc, QByteArray extra = {} )
        {
            QByteArray  raw;
            QDataStream out ( &raw, QIODevice::WriteOnly );
            out.setByteOrder ( QDataStream::LittleEndian );
            const quint16 v = 20, flags = 0x800, method = 8, length = quint16 ( name.size () );
            const quint32 bytes = quint32 ( packed.size () );
            out << 0x04034b50u << v << flags << method << 0u << crc << bytes << size << length << quint16 ( 0 );
            out.writeRawData ( name.constData (), name.size () );
            out.writeRawData ( packed.constData (), packed.size () );
            const auto central = quint32 ( raw.size () );
            out << 0x02014b50u << v << v << flags << method << 0u << crc << bytes << size << length
                << quint16 ( extra.size () ) << quint16 ( 0 ) << 0u << 0u << 0u;
            out.writeRawData ( name.constData (), name.size () );
            out.writeRawData ( extra.constData (), extra.size () );
            const auto span = quint32 ( raw.size () ) - central;
            out << 0x06054b50u << 0u << quint16 ( 1 ) << quint16 ( 1 ) << span << central << quint16 ( 0 );
            write ( path, raw );
            return engine.open ( path );
        };
        try
        {
            const auto    abc = QByteArray::fromHex ( "4b4c4a0600" ), empty = QByteArray::fromHex ( "0300" );
            const quint32 crc = 0x352441c2;
            auto          a   = fixture ( "nested/item", abc, 3, crc );
            QVERIFY ( a.nativeZip && a.entry ( "nested" ).synthetic );
            QCOMPARE ( engine.test ( a ), 0 );
            QVERIFY ( !QFileInfo::exists ( f ( "nested" ) ) );
            const auto folder = fixture ( "folder/", empty, 0, 0 );
            QVERIFY ( folder.nativeZip && folder.entry ( "folder" ).folder );
            QCOMPARE ( engine.test ( folder ), 0 );
            QVERIFY ( fails (
                [ & ]
                {
                    engine.test ( a );
                }
            ) ); // Previous file was replaced.
            auto reject = [ & ] ( const Archive& bad )
            {
                QVERIFY ( bad.nativeZip );
                QVERIFY ( fails (
                    [ & ]
                    {
                        engine.test ( bad );
                    }
                ) );
            };
            reject ( fixture ( "item", abc, 3, crc + 1 ) );
            reject ( fixture ( "item", abc, 2, crc ) );
            reject ( fixture ( "item", abc, 4, crc ) );
            reject ( fixture ( "item", abc + "!", 3, crc ) );
            reject ( fixture ( "item", abc.chopped ( 1 ), 3, crc ) );
            reject ( fixture ( "folder/", empty + "!", 0, 0 ) );
            reject ( fixture ( "folder/", abc, 0, 0 ) );

            // Independent method-8 stream: 32 stored blocks, an aligned
            // non-final empty block and a short final Huffman block.
            const auto part = QByteArray ( 32768, 'A' );
            const auto raw = part.repeated ( 32 ) + "abc";
            auto prefix = ( QByteArray::fromHex ( "000080ff7f" ) + part ).repeated ( 32 );
            prefix += QByteArray::fromHex ( "000000ffff" );
            const quint32 fullCrc = libdeflate_crc32 ( 0, raw.constData (), raw.size () );
            auto extra = detail::zipRestartExtra (
                raw.size (), prefix.size () + abc.size (), 1024 * 1024, { quint32 ( prefix.size () ) }
            );
            const auto good = fixture ( "item.bin", prefix + abc, raw.size (), fullCrc, extra );
            QCOMPARE ( good.zipRestarts.size (), 1 );
            Engine reader;
            reader.threads = 2;
            reader.memoryMiB = 2;
            int segments = 0;
            QCOMPARE ( reader.test ( good, {}, nullptr, &segments ), 0 );
            QCOMPARE ( segments, QThread::idealThreadCount () > 1 ? 2 : 0 );
            const auto out = f ( "restart" );
            QCOMPARE ( reader.extract ( good, { out, {} } ).written, 1 );
            QCOMPARE ( bytes ( out + "/item.bin" ), raw );
            write ( out + "/item.bin", "preserve" );
            if ( QThread::idealThreadCount () > 1 )
            {
                std::atomic_bool stop{ false };
                reader.progress = [ & ] ( int value, const QString& name )
                {
                    if ( name == "item.bin" && value > 0 && value < 100 )
                        stop = true;
                };
                reader.cancelled = [ & ] { return stop.load (); };
                QVERIFY ( fails ( [ & ] { reader.extract ( good, { out, {}, Conflict::Replace } ); }, Error::Cancelled ) );
                QCOMPARE ( bytes ( out + "/item.bin" ), QByteArray ( "preserve" ) );
                reader.cancelled = {};
                reader.progress = {};
            }
            const auto wrongCrc = fixture ( "item.bin", prefix + abc, raw.size (), fullCrc ^ 1, extra );
            QVERIFY ( fails ( [ & ] { reader.extract ( wrongCrc, { out, {}, Conflict::Replace } ); } ) );
            QCOMPARE ( bytes ( out + "/item.bin" ), QByteArray ( "preserve" ) );
            reject ( fixture ( "item.bin", prefix + abc + "!", raw.size (), fullCrc, extra ) );
            reject ( fixture ( "item.bin", prefix + abc.chopped ( 1 ), raw.size (), fullCrc, extra ) );
            auto earlyEnd = prefix;
            earlyEnd[ earlyEnd.size () - 5 ] = 1;
            reject ( fixture ( "item.bin", earlyEnd + abc, raw.size (), fullCrc, extra ) );
            // A ZIP editor can keep the extra field after rewriting Deflate.
            // A valid member must survive a well-formed but stale split point.
            const auto stale = detail::zipRestartExtra (
                raw.size (), prefix.size () + abc.size (), 1024 * 1024, { quint32 ( prefix.size () - 1 ) }
            );
            const auto edited = fixture ( "item.bin", prefix + abc, raw.size (), fullCrc, stale );
            QCOMPARE ( edited.zipRestarts.size (), 1 );
            QCOMPARE ( reader.test ( edited, {}, nullptr, &segments ), 0 );
            QCOMPARE ( segments, 0 );
            QCOMPARE ( reader.extract ( edited, { out, {}, Conflict::Replace } ).written, 1 );
            QCOMPARE ( bytes ( out + "/item.bin" ), raw );
            extra.back () ^= 1;
            const auto damagedHint = fixture ( "item.bin", prefix + abc, raw.size (), fullCrc, extra );
            QVERIFY ( damagedHint.zipRestarts.isEmpty () );
            QCOMPARE ( reader.test ( damagedHint ), 0 );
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
        const auto path         = engine.create ( pack ( "cancellation-source.zip" ) );
        auto       a            = engine.open ( path );
        auto       zip          = bytes ( a.path );
        auto       entry        = a.entry ( source );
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
            QCOMPARE ( engine.test ( a ), 0 );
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
                    engine.test ( bad );
                }
            ) );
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
    void concurrentMultiArchive ()
    {
        // Stress-test concurrent Engine instances creating, verifying, and extracting
        // 4 .zip and 4 .7z archives simultaneously with byte-exact SHA-256 checks.
        QTemporaryDir work;
        QVERIFY ( work.isValid () );
        constexpr int           count = 4;
        QStringList             srcDirs, zipPaths, sevenPaths;
        QHash<QString, QString> expectedSha;
        for ( int i = 0; i < count; ++i )
        {
            const auto d = work.filePath ( QString ( "src-%1" ).arg ( i ) );
            QVERIFY ( QDir ().mkpath ( d ) );
            QRandomGenerator rng ( 9001 + i );
            for ( int j = 0; j < 24; ++j )
            {
                QByteArray payload ( ( 32 + j * 4 ) * 1024, Qt::Uninitialized );
                if ( j % 2 == 0 )
                    payload.fill ( char ( 'A' + ( i + j ) % 26 ) );
                else
                    rng.fillRange ( reinterpret_cast<quint32*> ( payload.data () ), payload.size () / 4 );
                const auto filePath = d + QString ( "/f-%1.bin" ).arg ( j );
                write ( filePath, payload );
                expectedSha.insert (
                    QString ( "src-%1/f-%2.bin" ).arg ( i ).arg ( j ),
                    QString::fromLatin1 ( QCryptographicHash::hash ( payload, QCryptographicHash::Sha256 ).toHex () )
                );
            }
            srcDirs << d;
            zipPaths << work.filePath ( QString ( "arc-%1.zip" ).arg ( i ) );
            sevenPaths << work.filePath ( QString ( "arc-%1.7z" ).arg ( i ) );
        }

        std::atomic<int> failures{ 0 };
        QMutex           errLock;
        QStringList      errors;
        auto             recordErr = [ & ] ( const QString& msg )
        {
            ++failures;
            QMutexLocker g ( &errLock );
            errors << msg;
        };

        const int totalTasks = count * 2;
        {
            std::vector<std::jthread> workers;
            workers.reserve ( totalTasks );
            for ( int t = 0; t < totalTasks; ++t )
            {
                workers.emplace_back (
                    [ &, t ]
                    {
                        try
                        {
                            const bool seven = t >= count;
                            const int  idx   = t % count;
                            Engine     local;
                            local.threads = 2;
                            Pack p;
                            p.format           = seven ? "7z" : "zip";
                            p.path             = seven ? sevenPaths[ idx ] : zipPaths[ idx ];
                            p.inputs           = { srcDirs[ idx ] };
                            p.level            = 5;
                            p.threads          = 2;
                            p.verify           = true;
                            const auto created = local.create ( p );
                            const auto opened  = local.open ( created );
                            if ( opened.adaptive )
                                throw Error{ "unexpected adaptive wrapper", created };
                            local.test ( opened );
                            const auto outDir = work.filePath ( QString ( "out-%1-%2" ).arg ( p.format ).arg ( idx ) );
                            const auto res    = local.extract ( opened, { outDir, {} } );
                            if ( res.written != 24 )
                                throw Error{ "unexpected extracted count", QString::number ( res.written ) };
                            for ( int j = 0; j < 24; ++j )
                            {
                                const auto rel = QString ( "src-%1/f-%2.bin" ).arg ( idx ).arg ( j );
                                const auto sha = QString::fromLatin1 (
                                    QCryptographicHash::hash (
                                        bytes ( outDir + '/' + rel ),
                                        QCryptographicHash::Sha256
                                    )
                                        .toHex ()
                                );
                                if ( sha != expectedSha.value ( rel ) )
                                    throw Error{ "SHA-256 mismatch", rel };
                            }
                        }
                        catch ( const Error& e )
                        {
                            recordErr ( e.message + ": " + e.detail );
                        }
                        catch ( const std::exception& e )
                        {
                            recordErr ( QString::fromUtf8 ( e.what () ) );
                        }
                    }
                );
            }
        }
        QVERIFY2 ( failures == 0, qPrintable ( errors.join ( "\n" ) ) );
    }
};
QTEST_GUILESS_MAIN ( ArchiveTest )
#include "archive_test.moc"
