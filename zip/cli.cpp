#include "cli.h"

#include "archive.h"
#include "zipx_names.h"
#ifdef Q_OS_LINUX
#include "rar_linux.h"
#endif
#ifdef ASTRA_HAS_SHELL
#include "astra_shell.h"
#endif

#include <cstdio>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace az
{
namespace
{
int result ( const QJsonObject& json, int code = 0 )
{
    auto line = QJsonDocument ( json ).toJson ( QJsonDocument::Compact ) + '\n';
#ifdef Q_OS_WIN
    const HANDLE output = GetStdHandle ( STD_OUTPUT_HANDLE );
    if ( output && output != INVALID_HANDLE_VALUE )
    {
        DWORD written = 0;
        WriteFile ( output, line.constData (), DWORD ( line.size () ), &written, nullptr );
    }
#else
    std::fwrite ( line.constData (), 1, size_t ( line.size () ), stdout );
#endif
    return code;
}
QString readSecret ()
{
    QByteArray line;
#ifdef Q_OS_WIN
    const HANDLE input = GetStdHandle ( STD_INPUT_HANDLE );
    DWORD        n     = 0;
    char         c;
    while ( line.size () < 65536 && ReadFile ( input, &c, 1, &n, nullptr ) && n == 1 && c != '\n' )
        line += c;
#else
    QFile f;
    if ( f.open ( stdin, QIODevice::ReadOnly ) )
        line = f.readLine ( 65536 );
    if ( line.endsWith ( '\n' ) )
        line.chop ( 1 );
#endif
    if ( line.endsWith ( '\r' ) )
        line.chop ( 1 );
    if ( line.isEmpty () || line.size () >= 65536 || !line.isValidUtf8 () )
        throw Error{ "请输入一行 UTF-8 密码。" };
    const auto password = QString::fromUtf8 ( line );
    line.fill ( '\0' );
    return password;
}
} // namespace

int commandLine ( const QStringList& args )
{
    const auto help = QStringLiteral (
        "AstraZip [--engine auto|7z] [--conflict rename|skip|replace] [--password-stdin] "
        "[--codepage N] [--level 0..9] [--volume-mib N] --extract-to DIR ARCHIVE [MEMBER...] | "
        "--list ARCHIVE | --test ARCHIVE | --create OUTPUT INPUT... | --hash FILE | "
        "--repair-to NEWFILE DAMAGEDZIP | --version"
    );
    try
    {
        if ( args == QStringList{ "--version" } )
            return result (
                { { "ok", true }, { "name", "AstraZip" }, { "version", QCoreApplication::applicationVersion () } }
            );
        if ( args == QStringList{ "--help" } )
            return result (
                { { "ok", true },
                    { "usage", help },
                    { "version", QCoreApplication::applicationVersion () },
                    { "formats", QJsonArray::fromStringList ( packFormats () ) },
                    { "desktop",
                        "--browse|--choose|--smart|--here|--named|--check ARCHIVE | "
                        "--checksum FILE | --pack|--quick-zip|--quick-7z INPUT..." } }
            );
#ifdef ASTRA_HAS_SHELL
        if ( args.size () == 1
             && ( args[ 0 ] == "--register-shell" || args[ 0 ] == "--unregister-shell"
                  || args[ 0 ] == "--register-assoc" || args[ 0 ] == "--unregister-assoc" ) )
        {
            const auto          op = args[ 0 ];
            const auto          st = AstraShell::status ();
            QString             error;
            bool                ok = false;
            AstraShell::Options opts;
            if ( op == "--register-shell" )
            {
                opts.contextMenu      = true;
                opts.fileAssociations = st.fileAssociationsEnabled;
                ok                    = AstraShell::registerShell ( {}, opts, &error );
            }
            else if ( op == "--unregister-shell" )
            {
                if ( st.fileAssociationsEnabled )
                {
                    opts.contextMenu      = false;
                    opts.fileAssociations = true;
                    ok                    = AstraShell::registerShell ( {}, opts, &error );
                }
                else
                    ok = AstraShell::unregisterShell ( {}, opts, &error );
            }
            else if ( op == "--register-assoc" )
            {
                opts.contextMenu      = st.contextMenuEnabled;
                opts.fileAssociations = true;
                ok                    = AstraShell::registerShell ( {}, opts, &error );
            }
            else
            {
                if ( st.contextMenuEnabled )
                {
                    opts.contextMenu      = true;
                    opts.fileAssociations = false;
                    ok                    = AstraShell::registerShell ( {}, opts, &error );
                }
                else
                    ok = AstraShell::unregisterShell ( {}, opts, &error );
            }
            const auto  after = AstraShell::status ();
            QJsonObject reply{
                { "ok", ok },
                { "contextMenu", after.contextMenuEnabled },
                { "fileAssociations", after.fileAssociationsEnabled }
            };
            if ( !ok )
                reply[ "error" ] = error;
            return result ( reply, ok ? 0 : 2 );
        }
#endif
        Engine      engine;
        Unpack      options;
        Pack        pack;
        QString     password;
        int         codepage = 0;
        QStringList rest     = args;
        while ( rest.size () >= 2 )
        {
            const auto arg = rest.first ();
            if ( arg == "--password-stdin" )
            {
                password = readSecret ();
                rest.removeFirst ();
                continue;
            }
            if ( arg == "--engine" )
            {
                if ( rest[ 1 ] == "7z" )
                    engine.forceExternal = true;
                else if ( rest[ 1 ] != "auto" )
                    throw Error{ help };
            }
            else if ( arg == "--codepage" )
            {
                if ( codepage )
                    throw Error{ help };
                codepage = rest[ 1 ].toInt ();
                if ( !detail::ZipxNames::supports ( codepage ) )
                    throw Error{ "不支持此 ZIP 文件名编码。", rest[ 1 ] };
            }
            else if ( arg == "--conflict" )
            {
                if ( rest[ 1 ] == "skip" )
                    options.conflict = Conflict::Skip;
                else if ( rest[ 1 ] == "replace" )
                    options.conflict = Conflict::Replace;
                else if ( rest[ 1 ] != "rename" )
                    throw Error{ help };
            }
            else if ( arg == "--level" || arg == "--volume-mib" )
            {
                bool      ok    = false;
                const int value = rest[ 1 ].toInt ( &ok );
                if ( !ok || value < 0 || ( arg == "--level" && value > 9 ) )
                    throw Error{ help };
                if ( arg == "--level" )
                    pack.level = value;
                else
                    pack.volumeMiB = value;
            }
            else
                break;
            rest = rest.mid ( 2 );
        }
        if ( rest.size () < 2 )
            throw Error{ help };
        const auto op = rest.takeFirst ();
        if ( codepage && op != "--extract-to" && op != "--test" && op != "--list" )
            throw Error{ "--codepage 仅用于列出、测试和解压 ZIP 或 ZIPX。" };
        if ( rest.size () > 1 && rest.first () == "--" )
            rest.removeFirst ();
        QElapsedTimer timer;
        timer.start ();
        QJsonObject out{ { "ok", true } };
        if ( op == "--create" && rest.size () >= 2 )
        {
            pack.path     = rest.takeFirst ();
            pack.inputs   = rest;
            pack.password = password;
            pack.format.clear ();
            for ( const auto& fmt : packFormats () )
                if ( fmt.size () > pack.format.size () && pack.path.endsWith ( "." + fmt, Qt::CaseInsensitive ) )
                    pack.format = fmt;
            QString codec;
            out[ "path" ]   = engine.create ( pack, &codec );
            out[ "engine" ] = codec;
            if ( codec.startsWith ( "adaptive-" ) )
                out[ "adaptive" ] = true;
        }
        else if ( op == "--repair-to" && rest.size () == 2 )
        {
            const auto report    = engine.repair ( rest[ 1 ], rest[ 0 ] );
            out[ "path" ]        = rest[ 0 ];
            out[ "recovered" ]   = report.recovered;
            out[ "skipped" ]     = report.skipped;
            out[ "unknownTail" ] = report.unknownTail;
            out[ "issues" ]      = QJsonArray::fromStringList ( report.issues );
        }
        else if ( op == "--hash" && rest.size () == 1 )
        {
            const auto d    = engine.hash ( rest.first () );
            out[ "sha256" ] = d.sha256;
            out[ "sha512" ] = d.sha512;
            out[ "md5" ]    = d.md5;
            out[ "crc32" ]  = d.crc32;
        }
        else if (
            ( op == "--extract-to" && rest.size () >= 2 )
            || ( ( op == "--test" || op == "--list" ) && rest.size () == 1 )
        )
        {
            if ( op == "--extract-to" )
                options.destination = rest.takeFirst ();
            if ( codepage )
            {
                if ( !supportsZipCodepage ( rest.first () ) )
                    throw Error{ "--codepage 仅适用于 ZIP 或 ZIPX 文件。" };
                out[ "codepage" ] = codepage;
            }
            const auto a = engine.open ( rest.takeFirst (), password, codepage );
            if ( a.adaptive )
                out[ "adaptive" ] = true;
            out[ "engine" ]    = a.zpaq                 ? "libzpaq"
                               : ( a.alzip || a.extra ) ? "AstraZip"
                               : a.nativeZip            ? "libdeflate"
                               : a.nativeTar            ? "astrazip-tar"
                               : a.nativeSeven          ? "7z-inproc"
                                                        : "7z";
#ifdef Q_OS_LINUX
            if ( op != "--list" && a.nativeSeven && !engine.forceExternal && password.isEmpty ()
                 && detail::linuxRarReader ( a ) == detail::RarReader::LibArchive )
                out[ "engine" ] = "libarchive";
#endif
            out[ "format" ]    = a.format;
            out[ "files" ]     = a.files;
            out[ "bytes" ]     = a.unpacked;
            out[ "listMs" ]    = timer.elapsed ();
            auto reportStreams = [ & ] ( int streamed, int segments, int readers )
            {
                if ( readers )
                    out[ "rarReaders" ] = readers;
                if ( streamed )
                    out[ "streamedDeflate" ] = streamed;
                if ( segments )
                    out[ "deflateSegments" ] = segments;
            };
            if ( op == "--extract-to" )
            {
                options.selection = rest;
                const auto info   = engine.extract ( a, options, password );
                reportStreams ( info.streamedDeflate, info.deflateSegments, info.rarReaders );
                if ( info.lzma2Blocks )
                {
                    out[ "engine" ]      = "7z-sdk";
                    out[ "lzma2Blocks" ] = info.lzma2Blocks;
                }
                out[ "files" ]   = info.written;
                out[ "skipped" ] = info.skipped;
                out[ "renamed" ] = info.renamed;
                if ( !rest.isEmpty () )
                {
                    qint64 size = 0;
                    for ( const auto& key : compactSelection ( rest ) )
                        size += std::max<qint64> ( 0, a.entry ( key ).size );
                    out[ "bytes" ] = size;
                }
            }
            else if ( op == "--test" )
            {
                int        blocks = 0, segments = 0, readers = 0;
                const auto streamed = engine.test ( a, password, &blocks, &segments, &readers );
                reportStreams ( streamed, segments, readers );
                if ( blocks )
                {
                    out[ "engine" ]      = "7z-sdk";
                    out[ "lzma2Blocks" ] = blocks;
                }
            }
            else
            {
                if ( !a.comment.isEmpty () )
                    out[ "comment" ] = a.comment;
                QJsonArray entries;
                for ( const auto& item : a.entries )
                {
                    QJsonObject entry{
                        { "name", item.path },
                        { "folder", item.folder },
                        { "size", item.size },
                        { "packed", item.packed },
                        { "crc", item.crc },
                        { "encrypted", item.encrypted }
                    };
                    if ( !item.comment.isEmpty () )
                        entry[ "comment" ] = item.comment;
                    entries.append ( entry );
                }
                out[ "entries" ] = entries;
            }
        }
        else
            throw Error{ help };
        out[ "elapsedMs" ] = timer.elapsed ();
        return result ( out );
    }
    catch ( const Error& e )
    {
        return result (
            { { "ok", false }, { "error", e.message }, { "detail", e.detail } },
            e.type == Error::Password ? 3 : 2
        );
    }
    catch ( const std::exception& e )
    {
        return result ( { { "ok", false }, { "error", QString::fromUtf8 ( e.what () ) } }, 2 );
    }
}
} // namespace az
