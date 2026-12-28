#pragma once

#include <QString>

namespace az::detail
{
// Deliberately narrow: never infer a layer merely from a .zip extension.
bool layerName ( const QString& path );
// Compressed percentage of a bounded sample, or -1 if not available.
int sampleRatio ( const QString& path, qint64 bytes );
}
