#pragma once
// ALZ method 1, independent reader. Framing specification (CC0), section 5.1:
// https://github.com/alkegi/docs/blob/master/alz.md
#include "archive.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace az::detail::alzbzip
{
constexpr int maxBlock    = 900000;
constexpr int maxAlphabet = 258; // Bytes plus RUNA/RUNB and EOB, minus the first MTF byte.

[[noreturn]] inline void invalid ()
{
    throw Error{ "ALZ BZip2 数据块损坏或不完整。" };
}

// Markers following a block can start in the middle of a byte.
struct Bits
{
    QByteArrayView input;
    qsizetype      index  = 0;
    quint64        buffer = 0;
    int            left   = 0;

    quint32 read ( int n )
    {
        while ( left < n )
        {
            if ( index == input.size () )
                invalid ();
            buffer = ( buffer << 8 ) | quint8 ( input[ index++ ] );
            left += 8;
        }
        left -= n;
        return quint32 ( ( buffer >> left ) & ( ( quint64 ( 1 ) << n ) - 1 ) );
    }
};

inline quint8 moveToFront ( quint8* list, int index )
{
    const auto value = list[ index ];
    std::memmove ( list + 1, list, size_t ( index ) );
    list[ 0 ] = value;
    return value;
}

struct Huffman
{
    static constexpr int maxBits     = 20;
    int                  firstLength = maxBits;
    int                  limit[ maxBits + 1 ], offset[ maxBits + 1 ];
    quint16              symbols[ maxAlphabet ];

    void load ( Bits& bits, int count, const Engine& engine )
    {
        int      length  = int ( bits.read ( 5 ) );
        unsigned changes = 0;
        int      lengths[ maxAlphabet ];
        for ( int i = 0; i < count; ++i )
        {
            for ( ;; )
            {
                if ( length < 1 || length > maxBits )
                    invalid ();
                if ( !bits.read ( 1 ) )
                    break;
                length += bits.read ( 1 ) ? -1 : 1;
                // Repeated up/down adjustments can span a large damaged header.
                if ( ++changes % 4096 == 0 && engine.cancelled && engine.cancelled () )
                    throw Error{ "已取消", {}, Error::Cancelled };
            }
            lengths[ i ] = length;
            firstLength  = std::min ( firstLength, length );
        }

        // Sort by code length, then symbol. limit is exclusive.
        int next = 0, used = 0;
        for ( int n = firstLength; n <= maxBits; ++n )
        {
            offset[ n ] = used - next;
            for ( int i = 0; i < count; ++i )
            {
                if ( lengths[ i ] == n )
                {
                    symbols[ used++ ] = quint16 ( i );
                    ++next;
                }
            }
            if ( next > ( 1 << n ) )
                invalid ();
            limit[ n ] = next;
            next *= 2;
        }
    }

    int symbol ( Bits& bits ) const
    {
        int n    = firstLength;
        int code = int ( bits.read ( n ) );
        while ( code >= limit[ n ] )
        {
            if ( ++n > maxBits )
                invalid ();
            code = code * 2 + int ( bits.read ( 1 ) );
        }
        return symbols[ code + offset[ n ] ];
    }
};

inline int readColumn ( Bits& bits, quint32* column, int capacity, const Engine& engine )
{
    quint8     alphabet[ 256 ];
    int        used   = 0;
    const auto groups = bits.read ( 16 );
    for ( int i = 0; i < 16; ++i )
    {
        if ( groups & ( 0x8000u >> i ) )
        {
            const auto mask = bits.read ( 16 );
            for ( int j = 0; j < 16; ++j )
                if ( mask & ( 0x8000u >> j ) )
                    alphabet[ used++ ] = quint8 ( 16 * i + j );
        }
    }

    const int                             tables = int ( bits.read ( 3 ) ), count = int ( bits.read ( 15 ) );
    std::array<quint8, maxBlock / 50 + 2> selectors;
    if ( !used || tables < 2 || tables > 6 || !count || count > int ( selectors.size () ) )
        invalid ();
    quint8 order[]{ 0, 1, 2, 3, 4, 5 };
    for ( int i = 0; i < count; ++i )
    {
        int which = 0;
        while ( bits.read ( 1 ) )
        {
            if ( ++which >= tables )
                invalid ();
        }
        selectors[ i ] = moveToFront ( order, which );
    }
    Huffman codes[ 6 ];
    for ( int i = 0; i < tables; ++i )
        codes[ i ].load ( bits, used + 2, engine );

    int size = 0, weight = 1;
    for ( int i = 0; i < count; ++i )
    {
        if ( ( i % 128 ) == 0 && engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto& tree = codes[ selectors[ i ] ];
        for ( int j = 0; j < 50; ++j )
        {
            const int value = tree.symbol ( bits );
            if ( value == used + 1 )
            {
                if ( !size || i + 1 != count )
                    invalid ();
                return size;
            }
            // RUNA and RUNB are successive binary digits of a run of the
            // front symbol. Bound the run before allowing its weight to grow.
            const int run = value < 2 ? ( value + 1 ) * weight : 1;
            if ( run > maxBlock - size )
                invalid ();
            if ( run > capacity - size )
                throw Error{ "ALZ BZip2 块超过声明长度或解码内存预算。" };
            const quint8 byte = value < 2 ? alphabet[ 0 ] : moveToFront ( alphabet, value - 1 );
            std::fill_n ( column + size, run, quint32 ( byte ) );
            size += run;
            weight = value < 2 ? weight * 2 : 1;
        }
    }
    invalid ();
}

template <class Consume>
void decode ( QByteArrayView input, qint64 size, const Engine& engine, Consume consume )
{
    Bits          bits{ input };
    constexpr int chunk = 64 * 1024;
    // At most one extra RLE count byte for every four output bytes.
    const int                  required  = std::min ( maxBlock, int ( std::min<qint64> ( size, maxBlock ) ) * 5 / 4 );
    const int                  workspace = std::clamp ( engine.memoryMiB, 1, 4 ) * 1024 * 1024;
    const int                  capacity = std::min ( required, ( workspace - 2 * chunk ) / int ( sizeof ( quint32 ) ) );
    std::unique_ptr<quint32[]> column;
    QByteArray                 buffer;
    while ( true )
    {
        const auto magic = bits.read ( 32 );
        if ( magic == 0x444c5a02 )
        {
            if ( bits.index != input.size () || bits.read ( bits.left ) )
                invalid ();
            return;
        }
        if ( magic != 0x444c5a01 || !capacity )
            invalid ();
        if ( !column )
        {
            column = std::make_unique_for_overwrite<quint32[]> ( size_t ( capacity ) );
            buffer.resizeForOverwrite ( chunk );
        }
        const int start = int ( bits.read ( 24 ) );
        const int n     = readColumn ( bits, column.get (), capacity, engine );
        if ( start >= n )
            invalid ();

        // The low byte is the BWT last column. The upper bits hold the stable
        // permutation from each first-column row to its last-column row.
        int cursor[ 257 ]{};
        for ( int i = 0; i < n; ++i )
            ++cursor[ column[ i ] + 1 ];
        for ( int i = 1; i < 256; ++i )
            cursor[ i ] += cursor[ i - 1 ];
        for ( int i = 0; i < n; ++i )
        {
            const int row = cursor[ column[ i ] & 255 ]++;
            column[ row ] |= quint32 ( i ) << 8;
        }

        auto* out = buffer.data ();
        int   row = start, previous = -1, repeats = 0, pending = 0;
        for ( int i = 0; i < n; ++i )
        {
            row              = int ( column[ row ] >> 8 );
            const int value  = int ( column[ row ] & 255 );
            int       length = 1;
            if ( repeats == 4 )
            {
                length  = value;
                repeats = 0;
            }
            else
            {
                repeats  = value == previous ? repeats + 1 : 1;
                previous = value;
            }
            if ( pending + length > chunk )
            {
                consume ( QByteArrayView ( buffer.constData (), pending ) );
                pending = 0;
            }
            if ( length == 1 )
                out[ pending++ ] = char ( previous );
            else
            {
                std::memset ( out + pending, previous, size_t ( length ) );
                pending += length;
            }
        }
        if ( repeats == 4 )
            invalid ();
        if ( pending )
            consume ( QByteArrayView ( buffer.constData (), pending ) );
    }
}
} // namespace az::detail::alzbzip
