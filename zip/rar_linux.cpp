// Debian can provide the RAR format handler without the non-free decoder.
#include "rar_linux.h"

#include <QDir>
#include "seven_linux.h"
#include AZ_LIBARCHIVE_HEADER
#include <archive_entry.h>
#include <libdeflate.h>

namespace az::detail
{
namespace
{
struct RarCodecs
{
    bool legacy = false, modern = false, plugin = false;
    RarCodecs ()
    {
        auto& module = seven::module ();
        if ( !module.compatible )
            return;
        // Use the loaded module's method list, not its list of file formats.
        using Count = seven::HRESULT ( * ) ( seven::UINT* );
        using Get   = seven::HRESULT ( * ) ( seven::UINT, seven::PROPID, seven::PROPVARIANT* );
        auto count  = reinterpret_cast<Count> ( module.library.resolve ( "GetNumberOfMethods" ) );
        auto get    = reinterpret_cast<Get> ( module.library.resolve ( "GetMethodProperty" ) );
        seven::UINT n = 0;
        if ( count && get && count ( &n ) == seven::S_OK )
        {
            for ( seven::UINT i = 0; i < n; ++i )
            {
                seven::PROPVARIANT value{};
                if ( get ( i, 1 /* kName */, &value ) == seven::S_OK && value.vt == seven::VT_BSTR )
                {
                    const auto name = QString::fromWCharArray ( value.bstrVal, seven::SysStringLen ( value.bstrVal ) );
                    modern |= name == "Rar5";
                    legacy |= name == "Rar3";
                }
                module.clear ( &value );
            }
        }
        // Standalone 7zip-rar codecs are loaded by the CLI, not CreateObject.
        const QDir codecs ( QFileInfo ( module.library.fileName () ).absoluteDir ().filePath ( "Codecs" ) );
        plugin = !codecs.entryList ( { "Rar*.so" }, QDir::Files ).isEmpty ();
    }
};
} // namespace

RarReader linuxRarReader ( const Archive& a )
{
    if ( ( a.format != "rar" && a.format != "rar5" ) || a.encrypted || a.volumes != 1 || a.codepage )
        return RarReader::Handler;
    static const RarCodecs codecs;
    if ( a.format == "rar5" ? codecs.modern : codecs.legacy )
        return RarReader::Handler;
    return codecs.plugin ? RarReader::Command : RarReader::LibArchive;
}

void readLinuxRar ( const Archive& a, const Engine& engine, const SevenWrite& write )
{
    const bool modern = a.format == "rar5";
    QFile      source ( a.source () );
    if ( !a.nativeSeven || engine.forceExternal || !source.open ( QIODevice::ReadOnly | QIODevice::Unbuffered )
         || source.size () != a.size || linuxRarReader ( a ) != RarReader::LibArchive )
        throw Error{ "无法读取 RAR 文件，请重新打开。", a.path };
    std::unique_ptr<archive, decltype ( &archive_read_free )> handle ( archive_read_new (), archive_read_free );
    auto* reader = handle.get ();
    if ( !reader
         || ( modern ? archive_read_support_format_rar5 ( reader ) : archive_read_support_format_rar ( reader ) )
                != ARCHIVE_OK
         || archive_read_open_fd ( reader, source.handle (), 256 * 1024 ) != ARCHIVE_OK )
        throw Error{ "无法初始化 RAR 解码器。", a.path };

    auto check = [ & ]
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
    };
    QByteArray buffer ( 256 * 1024, Qt::Uninitialized );
    qsizetype  index = 0;
    qint64     bytes = 0;
    int        percent = -1;
    for ( ;; )
    {
        check ();
        archive_entry* header = nullptr;
        const int status = archive_read_next_header ( reader, &header );
        if ( status == ARCHIVE_EOF )
            break;
        if ( status != ARCHIVE_OK || !header || index >= a.entries.size ()
             || archive_format ( reader ) != ( modern ? ARCHIVE_FORMAT_RAR_V5 : ARCHIVE_FORMAT_RAR ) )
            throw Error{ "RAR 文件目录不完整或格式不受支持。", a.path };

        // Never extract by a name supplied by libarchive. Only the previously
        // indexed entry can reach the caller's private staging callback.
        const auto& item = a.entries.at ( index );
        const auto  type = archive_entry_filetype ( header );
        const auto* raw  = archive_entry_pathname_utf8 ( header );
        const bool  dir  = type == AE_IFDIR;
        if ( !raw || ( !dir && type != AE_IFREG ) || item.synthetic || item.link || item.encrypted
             || archive_entry_is_encrypted ( header ) || archive_entry_symlink ( header )
             || archive_entry_hardlink ( header ) || ( !dir && archive_entry_nlink ( header ) > 1 ) )
            throw Error{ "RAR 包含加密、链接或特殊条目。", item.path };
        QByteArray name ( raw );
        name.replace ( '\\', '/' );
        if ( dir && name.endsWith ( '/' ) )
            name.chop ( 1 );
        const auto size = dir ? 0 : item.size;
        if ( name != item.path.toUtf8 () || !validPath ( item.path ) || dir != item.folder || size < 0
             || !archive_entry_size_is_set ( header ) || archive_entry_size ( header ) != size
             || size > a.unpacked - bytes )
            throw Error{ "RAR 条目与原目录不一致。", item.path };

        quint32 crc = 0;
        if ( size == 0 )
        {
            // libarchive 3.7 can report a data error on an empty solid member.
            if ( archive_read_data_skip ( reader ) != ARCHIVE_OK )
                throw Error{ "无法读取空的 RAR 条目。", item.path };
        }
        else
        {
            // Decode predecessors too. Skipping compressed data can discard the
            // dictionary required by a later selected member of a solid archive.
            qint64 left = size;
            for ( ;; )
            {
                check ();
                const auto n = archive_read_data ( reader, buffer.data (), size_t ( buffer.size () ) );
                if ( !n )
                    break;
                if ( n < 0 || n > left )
                    throw Error{ "RAR 数据损坏或解码失败。", item.path };
                crc = libdeflate_crc32 ( crc, buffer.constData (), size_t ( n ) );
                if ( write )
                    write ( int ( index ), buffer.constData (), size_t ( n ), false );
                left -= n;
                bytes += n;
                const int next = int ( 100.0 * bytes / a.unpacked );
                if ( engine.progress && next != percent )
                    engine.progress ( percent = next, "正在校验 RAR" );
            }
            if ( left )
                throw Error{ "RAR 条目长度不符。", item.path };
        }
        if ( ( !dir || !item.crc.isEmpty () )
             && item.crc != QString ( "%1" ).arg ( crc, 8, 16, QChar ( '0' ) ).toUpper () )
            throw Error{ "RAR 条目 CRC 校验失败。", item.path };
        check ();
        if ( write )
            write ( int ( index ), nullptr, 0, true );
        ++index;
    }
    while ( index < a.entries.size () && a.entries.at ( index ).synthetic && a.entries.at ( index ).folder )
        ++index;
    if ( index != a.entries.size () || bytes != a.unpacked || archive_read_has_encrypted_entries ( reader ) > 0
         || archive_read_close ( reader ) != ARCHIVE_OK )
        throw Error{ "RAR 目录或数据不完整。", a.path };
    check ();
}
} // namespace az::detail
