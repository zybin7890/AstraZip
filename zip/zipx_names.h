#pragma once
#include <memory>
#include <QString>

namespace az
{
class Engine;
namespace detail
{
// For an explicitly selected ZIP code page, feed 7-Zip a private UTF-8 view.
// All offsets refer to a single disk. Join split inputs before calling normalize.
class ZipxNames
{
public:
    static bool    supports ( int cp );
    static QString decodeComment ( QByteArrayView bytes, int codepage );
    explicit ZipxNames ( int codepage )
        : codepage ( codepage )
    {
    }
    void normalize ( const QString& source, const QString& utf8Copy, const Engine& engine );
    void restore (
        const QString& utf8Copy,
        const Engine&  engine,
        const QString& from = {},
        const QString& to   = {}
    ) const;

private:
    struct State;
    int                          codepage;
    std::shared_ptr<const State> original;
};
} // namespace detail
} // namespace az
