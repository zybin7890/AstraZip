#pragma once

#include "third_party/lzma/Lzma2Enc.h"

#include <functional>
#include <QString>
#include <vector>

namespace az
{
class Engine;
}

namespace az::detail
{
#ifdef Q_OS_LINUX
// MemAvailable constrained by all readable cgroup v2 ancestors. A
// negative result means that the hierarchy could not be verified.
qint64 linuxEncoderHeadroom ();
#endif
// Size hints only. A missing or unhelpful plan leaves SDK block sizing intact.
std::vector<size_t> planLzmaBlocks (
    const QString& path, quint64 size, size_t block, size_t dict, const Engine& engine,
    const std::function<qint64 ( char*, qint64 )>& read
);
// Reuse the automatic 7z match settings for a standard XZ block. The
// return value is the independent block size in bytes, or 0 for defaults.
qint64 tuneXzBlocks ( const QString& path, qint64 size, int level, int workers, CLzma2EncProps& properties );
} // namespace az::detail
