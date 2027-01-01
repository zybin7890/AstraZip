#pragma once

#include <QByteArray>
#include <QStringList>

namespace az
{
struct Pack;
class Engine;
namespace detail
{
// inputs are the validated absolute paths after any root-folder expansion.
// false leaves part untouched so the caller can use the external encoder.
bool writeZipOrTar (
    const QString&     part,
    const QStringList& inputs,
    const Pack&        s,
    const Engine&      engine,
    qint64*            inputBytes = nullptr
);
// Empty means the existing streaming TAR encoder must handle this input.
QByteArray readTarBlock (
    const QStringList& inputs, const Pack& settings, const Engine& engine, qint64 bytes, qint64 limit
);
} // namespace detail
} // namespace az
