#pragma once

#include <memory>
#include <QString>

class QTemporaryDir;

namespace az
{
class Engine;
struct Archive;

namespace detail
{
// 7-Zip recognises numbered disks only when the last disk is named .zip.
// When names need decoding, the caller joins the pieces directly instead.
struct ZipxInput
{
    QString                        last;
    int                            volumes = 1;
    std::shared_ptr<QTemporaryDir> alias;
};
ZipxInput zipxInput ( const QString& path, bool decodeNames, const Engine& engine );

class ZipxParts
{
    struct State;
    std::shared_ptr<State> state;

public:
    explicit ZipxParts ( const Archive& archive );
    bool writable () const;
    void unchanged () const;
    // This read-only copy may live in a private system temporary directory.
    void    readSingle ( const QString& single, const Engine& engine ) const;
    void    join ( const QString& single, const Engine& engine ) const;
    QString stage ( const QString& single, const Engine& engine ) const;
    void    commit ( const QString& stagedFirst, const Engine& engine ) const;
};
} // namespace detail
} // namespace az
