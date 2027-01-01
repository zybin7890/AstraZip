#pragma once

#include <QHash>
#include <QStringList>

namespace az::detail
{
// Deliberately narrow: never infer a layer merely from a .zip extension.
bool layerName ( const QString& path );
// Compressed percentage of a bounded sample, or -1 if not available.
int sampleRatio ( const QString& path, qint64 bytes );
enum class SevenPages
{
    Encode,      // normal LZMA2 search
    Structured,  // retain the binary tree for regular regions
    Mixed        // sparse hash chain for mostly uncompressible input
};
inline bool flatHistogram ( const uchar* data, size_t size ) noexcept
{
    quint16 hist[ 256 ]{};
    quint32 pairs = 0;
    for ( size_t i = 0; i < size; ++i )
        pairs += hist[ data[ i ] ]++;
    // Expected byte collisions are n*(n-1)/512. Leave room for statistical
    // noise; actual COPY selection also requires the repeated-anchor check.
    return pairs <= size * ( size - 1 ) / 512 + size / 5;
}
// Automatic, single-file LZMA2 jobs only. An empty result keeps codec defaults.
QString sevenMethod ( const QString& path, qint64 bytes, int level, int workers, SevenPages* pages = nullptr );
QString documentMethod ( const QHash<qint64, QStringList>& samples, qint64 bytes, qsizetype files, int level = 5 );
} // namespace az::detail
