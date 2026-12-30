#pragma once

#include <QStringList>

namespace az
{
struct Pack;
class Engine;
namespace detail
{
// inputs are the validated absolute paths after any root-folder expansion.
// false leaves part untouched so the caller can use the external encoder.
bool writeFastZip (
    const QString&     part,
    const QStringList& inputs,
    const Pack&        s,
    const Engine&      engine,
    qint64*            inputBytes = nullptr
);
} // namespace detail
} // namespace az
