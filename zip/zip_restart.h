#pragma once

#include "third_party/libdeflate/libdeflate.h"

#include <QByteArray>
#include <QtEndian>
#include <vector>

namespace az::detail
{
// Optional ZIP central directory hint. The compressed member remains one
// RFC 1951 stream. Each non-final segment ends with a byte-aligned sync
// flush, and the next segment starts with an empty history.
//
// Little endian: id, length, "AZR1", raw stride, packed lengths except
// the last (inferred from the directory), CRC32 of the preceding payload.
constexpr quint16 zipRestartId = 0xa5a7;
constexpr quint32 zipRestartMagic = 0x31525a41;

inline bool zipRestartLayout ( quint64 size, quint32 span, size_t count )
{
    return span >= 1024 * 1024 && span <= 32 * 1024 * 1024 && size > span
        && count <= ( UINT16_MAX - 16 ) / 4 && count == ( size - 1 ) / span;
}

inline QByteArray zipRestartExtra (
    quint64 size, quint64 packed, quint32 span, const std::vector<quint32>& lengths
)
{
    if ( !zipRestartLayout ( size, span, lengths.size () ) )
        return {};
    QByteArray bytes ( 16 + qsizetype ( lengths.size () ) * 4, Qt::Uninitialized );
    auto* p = bytes.data ();
    qToLittleEndian ( zipRestartId, p );
    qToLittleEndian ( quint16 ( bytes.size () - 4 ), p + 2 );
    qToLittleEndian ( zipRestartMagic, p + 4 );
    qToLittleEndian ( span, p + 8 );
    for ( const auto length : lengths )
    {
        if ( length < 5 || length >= packed || length > 2 * span )
            return {};
        qToLittleEndian ( length, p + 12 );
        packed -= length;
        p += 4;
    }
    if ( packed < 2 || packed > 2 * span )
        return {};
    qToLittleEndian ( quint32 ( libdeflate_crc32 ( 0, bytes.constData () + 4, size_t ( bytes.size () - 8 ) ) ), p + 12 );
    return bytes;
}
} // namespace az::detail
