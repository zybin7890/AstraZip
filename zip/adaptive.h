#pragma once

#include <QHash>
#include <QStringList>

namespace az::detail
{
// Deliberately narrow: never infer a layer merely from a .zip extension.
bool layerName ( const QString& path );
// Compressed percentage of a bounded sample, or -1 if not available.
int sampleRatio ( const QString& path, qint64 bytes );
// Automatic, single-file LZMA2 jobs only. An empty result keeps codec defaults.
QString sevenMethod ( const QString& path, qint64 bytes, int level, int workers, bool* mixedBinary = nullptr );
QString documentMethod ( const QHash<qint64, QStringList>& samples, qint64 bytes, qsizetype files );
} // namespace az::detail
