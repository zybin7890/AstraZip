#pragma once

#include "archive.h"

namespace az::detail
{
// Empty tarArgs means a single regular file. False leaves the destination untouched.
bool writeFastXz (
    const QString&     destination,
    const QStringList& inputs,
    qint64             size,
    QStringList        tarArgs,
    const Pack&        settings,
    const Engine&      engine
);
} // namespace az::detail
