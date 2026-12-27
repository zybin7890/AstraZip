#pragma once
// Independent AZO v1 reader. EGG format, Appendix A (CC0):
// https://github.com/alkegi/docs/blob/c9f27e2b8213f2489e4aa2246fc3655b33bd4747/egg.md
#include "archive.h"

#include <algorithm>
#include <array>
#include <memory>
#include <QtEndian>

namespace az::detail::eggazo
{
[[noreturn]] inline void invalid ()
{
    throw Error{ "EGG AZO 数据块损坏或不完整。" };
}

inline void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

class Range
{
    QByteArrayView bytes;
    qint64         cursor = 0;
    quint32        low = 0, high = 0xffffffffu, tag = 0;

    quint32 next ()
    {
        const auto i = cursor++;
        if ( i / 8 < bytes.size () )
            return ( quint8 ( bytes[ i / 8 ] ) >> ( 7 - ( i & 7 ) ) ) & 1;
        // The tag looks ahead by one word even on streams shorter than four bytes.
        if ( i >= qint64 ( bytes.size () ) * 8 + 32 )
            invalid ();
        return 0;
    }

    void normalize ()
    {
        while ( !( ( low ^ high ) & 0x80000000u ) )
        {
            low <<= 1;
            high = ( high << 1 ) | 1;
            tag  = ( tag << 1 ) | next ();
        }
        while ( ( low & 0x40000000u ) && !( high & 0x40000000u ) )
        {
            low  = ( low << 1 ) & 0x7fffffffu;
            high = ( high << 1 ) | 0x80000001u;
            tag  = ( ( tag << 1 ) ^ 0x80000000u ) | next ();
        }
    }

    quint32 step ( unsigned bits ) const
    {
        return quint32 ( ( quint64 ( high ) - low + 1 ) >> bits );
    }

public:
    explicit Range ( QByteArrayView input )
        : bytes ( input )
    {
        for ( int i = 0; i < 32; ++i )
            tag = ( tag << 1 ) | next ();
    }

    unsigned bit ( quint16 probability, unsigned bits )
    {
        const quint32 cut = low + step ( bits ) * probability;
        const bool    one = tag >= cut;
        if ( one )
            low = cut;
        else
            high = cut - 1;
        normalize ();
        return one;
    }

    quint32 extra ( unsigned bits )
    {
        if ( !bits )
            return 0;
        const auto unit = step ( bits );
        if ( !unit )
            invalid ();
        const auto value = ( tag - low ) / unit;
        if ( value >= ( 1u << bits ) )
            invalid ();
        low += value * unit;
        high = low + unit - 1;
        normalize ();
        return value;
    }

    void finish () const
    {
        // Two final range bits close the stream. Exclude the tag lookahead
        // before rounding to bytes so it cannot conceal extra payload.
        if ( ( cursor - 32 + 2 + 7 ) / 8 != bytes.size () )
            invalid ();
    }
};

inline void update ( quint16& p, unsigned bit, unsigned bits )
{
    const auto shift = bits - 6;
    if ( bit )
        p -= p >> shift;
    else
        p += ( ( 1u << bits ) - p ) >> shift;
}

struct Flag
{
    std::array<quint16, 256> probs;
    quint8                   context = 0;
    Flag ()
    {
        probs.fill ( 2048 );
    }

    bool read ( Range& r )
    {
        auto&      p = probs[ context ];
        const auto b = r.bit ( p, 12 );
        update ( p, b, 12 );
        context = quint8 ( context * 2 + b );
        return b;
    }
};

template <unsigned N>
struct Tree
{
    std::array<quint16, N> probs;
    Tree ()
    {
        probs.fill ( 512 );
    }

    unsigned read ( Range& r )
    {
        unsigned node = 1;
        while ( node < N )
        {
            auto&      p = probs[ node ];
            const auto b = r.bit ( p, 10 );
            update ( p, b, 10 );
            node = 2 * node + b;
        }
        return node - N;
    }
};

// Both predictors learn the symbol. Compare their updated probabilities
// along the same path to select the predictor for the next visit.
template <unsigned N, unsigned Shift>
struct Predictor
{
    std::array<Tree<N>, N>              fine;
    std::array<Tree<N>, ( N >> Shift )> coarse;
    std::array<int, N>                  score{};

    unsigned read ( Range& r, unsigned context )
    {
        auto&    a      = fine[ context ].probs;
        auto&    b      = coarse[ context >> Shift ].probs;
        auto&    rank   = score[ context ];
        auto&    chosen = rank >= 0 ? a : b;
        quint32  x = 1, y = 1;
        unsigned node = 1;
        while ( node < N )
        {
            const auto bit = r.bit ( chosen[ node ], 10 );
            update ( a[ node ], bit, 10 );
            update ( b[ node ], bit, 10 );
            if ( ( x | y ) & 0xffc00000u )
            {
                x >>= 10;
                y >>= 10;
            }
            x *= bit ? 1024 - a[ node ] : a[ node ];
            y *= bit ? 1024 - b[ node ] : b[ node ];
            node = 2 * node + bit;
        }
        rank += ( x > y ) - ( x < y );
        return node - N;
    }
};

// After the linear prefix each group doubles the span of its codes.
inline quint32 expand ( Range& r, unsigned code, unsigned minimum, unsigned prefix, unsigned group )
{
    if ( code < prefix )
        return minimum + code;
    code -= prefix;
    const unsigned bits = code / group;
    return minimum + prefix - group + ( ( group + code % group ) << bits ) + r.extra ( bits );
}

struct Recent
{
    struct Item
    {
        unsigned code;
        quint32  value;
    };
    std::array<Item, 2> last;
    Flag                reuse;
    Tree<2>             slot;
    Tree<128>           symbol;

    explicit Recent ( unsigned first )
        : last{ Item{ 0, first }, Item{ 1, first + 1 } }
    {
    }

    Item read ( Range& r, bool distance )
    {
        if ( reuse.read ( r ) )
        {
            if ( slot.read ( r ) )
                std::swap ( last[ 0 ], last[ 1 ] );
        }
        else
        {
            const auto code = symbol.read ( r );
            last[ 1 ]       = last[ 0 ];
            last[ 0 ]       = { code, distance ? expand ( r, code, 1, 16, 4 ) : code };
        }
        return last[ 0 ];
    }
};

struct Model
{
    Predictor<256, 5> literals;
    Predictor<128, 4> lengths;
    Flag              match, reuse;
    Recent            distances{ 1 }, indices{ 0 };
    struct Match
    {
        quint32 position, length;
    };
    std::array<Match, 128> history;

    Model ()
    {
        for ( unsigned i = 0; i < history.size (); ++i )
            history[ i ] = { 0, 2 + i };
    }

    Match readMatch ( Range& r, quint32 pos )
    {
        if ( reuse.read ( r ) )
        {
            const auto index = indices.read ( r, false ).value;
            const auto m     = history[ index ];
            std::move_backward ( history.begin (), history.begin () + index, history.begin () + index + 1 );
            history.front () = m;
            return m;
        }
        const auto distance = distances.read ( r, true );
        if ( distance.value > pos )
            invalid ();
        const auto n = expand ( r, lengths.read ( r, distance.code ), 2, 32, 8 );
        std::move_backward ( history.begin (), history.end () - 1, history.end () );
        history.front () = { pos, n };
        return { pos - distance.value, n };
    }

    void unpack ( QByteArrayView input, char* out, quint32 size, const Engine& engine )
    {
        Range r ( input );
        out[ 0 ]          = char ( literals.read ( r, 0 ) );
        quint32 nextCheck = 65536;
        for ( quint32 pos = 1; pos < size; )
        {
            if ( pos >= nextCheck )
            {
                check ( engine );
                nextCheck = pos + 65536;
            }
            if ( !match.read ( r ) )
            {
                out[ pos ] = char ( literals.read ( r, quint8 ( out[ pos - 1 ] ) ) );
                ++pos;
                continue;
            }
            const auto m = readMatch ( r, pos );
            if ( m.position >= pos || m.length > size - pos )
                invalid ();
            // Forward copies are intentional: a match may overlap its source.
            for ( quint32 i = 0; i < m.length; ++i )
                out[ pos + i ] = out[ m.position + i ];
            pos += m.length;
        }
        r.finish ();
    }
};

inline void undoFilter ( char* data, quint32 size, const Engine& engine )
{
    for ( quint32 i = 0, nextCheck = 0; i + 4 < size; )
    {
        if ( i >= nextCheck )
        {
            check ( engine );
            nextCheck = i + 65536;
        }
        if ( quint8 ( data[ i ] ) != 0xe8 && quint8 ( data[ i ] ) != 0xe9 )
        {
            ++i;
            continue;
        }
        if ( !data[ i + 4 ] || quint8 ( data[ i + 4 ] ) == 0xff )
        {
            const auto relative = qFromLittleEndian<quint32> ( data + i + 1 ) - i;
            qToLittleEndian<quint32> (
                relative & 0x01000000u ? relative | 0xff000000u : relative & 0x00ffffffu,
                data + i + 1
            );
        }
        i += 5;
    }
}

template <class Consume>
void decode ( QByteArrayView data, qint64 remaining, const Engine& engine, Consume consume )
{
    if ( data.size () < 2 || data[ 0 ] != '1' || quint8 ( data[ 1 ] ) > 1 )
        invalid ();
    const bool filter    = data[ 1 ];
    data                 = data.sliced ( 2 );
    constexpr qint64 MiB = 1024 * 1024;
    while ( data.size () >= 12 )
    {
        check ( engine );
        const auto size     = qFromBigEndian<quint32> ( data.data () );
        const auto packed   = qFromBigEndian<quint32> ( data.data () + 4 );
        const auto checksum = qFromBigEndian<quint32> ( data.data () + 8 );
        data                = data.sliced ( 12 );
        if ( ( size ^ packed ) != checksum || size > remaining || packed > quint64 ( data.size () ) )
            invalid ();
        if ( !size || !packed )
        {
            if ( size || packed || remaining || !data.isEmpty () )
                invalid ();
            return;
        }
        auto block = data.first ( packed );
        data       = data.sliced ( packed );
        remaining -= size;
        QByteArray output;
        if ( size != packed || filter )
        {
            const qint64 budget = qint64 ( engine.memoryMiB ) * MiB;
            if ( size > 128 * MiB || qint64 ( size ) + ( size != packed ? qint64 ( sizeof ( Model ) ) : 0 ) > budget )
                throw Error{ "EGG AZO 数据块超出解码缓存上限。" };
            if ( size != packed )
            {
                output = QByteArray ( size, Qt::Uninitialized );
                std::make_unique<Model> ()->unpack ( block, output.data (), size, engine );
            }
            else
                output = block.toByteArray ();
            if ( filter )
                undoFilter ( output.data (), size, engine );
            block = output;
        }
        while ( !block.isEmpty () )
        {
            const auto n = std::min<qsizetype> ( block.size (), MiB );
            consume ( block.first ( n ) );
            block = block.sliced ( n );
        }
    }
    invalid ();
}
} // namespace az::detail::eggazo
