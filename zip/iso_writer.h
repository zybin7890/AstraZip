#pragma once

#include "archive.h"

class QFile;

namespace az::detail
{
struct IsoEntry
{
    QString   path;
    quint64   size;
    QDateTime modified;
    bool      folder;
};

// Write both directory trees, leaving the file positioned at the first
// payload. Nonempty files occupy consecutive 2048-byte aligned extents.
qint64 writeIsoHeader ( QFile& file, const QList<IsoEntry>& items, const Engine& engine );
bool needsUdf ( const QList<IsoEntry>& items );
qint64 writeUdfHeader ( QFile& file, const QList<IsoEntry>& items, const Engine& engine );
void writeUdfFooter ( QFile& file, qint64 size );
void verifyIso (
    const QString& path, const QList<IsoEntry>& items, qint64 dataOffset, qint64 dataEnd, quint32 payloadCrc, Engine& engine
);
bool writeIso ( const QString& path, const QStringList& inputs, const Pack& settings, Engine& engine );
} // namespace az::detail
