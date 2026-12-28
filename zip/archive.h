#pragma once

#include <functional>
#include <memory>
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QStringList>
#include <QTemporaryDir>

namespace az
{

struct Error
{
    enum Type
    {
        General,
        Password,
        Cancelled
    };
    QString message;
    QString detail = {};
    Type    type   = General;
};

struct Entry
{
    QString path, modified, method, crc, comment, attributes;
    qint64  size = -1, packed = -1;
    bool    folder = false, encrypted = false, synthetic = false, link = false;
    quint32 dataCrc    = 0;
    quint64 dataOffset = 0;
    qint64  modifiedMs = 0;
    bool    deflated   = false;
#ifdef Q_OS_LINUX
    QFileDevice::Permissions tarPermissions{};
#endif
    QString name () const
    {
        return path.section ( '/', -1 );
    }
    QString parent () const
    {
        return path.section ( '/', 0, -2 );
    }
};

namespace detail
{
class ZipxParts;
}
struct AlzipIndex;
struct ExtraIndex;
struct ZpaqIndex;
struct Archive
{
    QString                           path, format, comment, method;
    qint64                            size = 0, unpacked = 0;
    QDateTime                         modified;
    int                               files = 0, folders = 0, volumes = 1, codepage = 0;
    bool                              encrypted = false, solid = false, nativeZip = false, nativeSeven = false;
    QList<Entry>                      entries;
    QHash<QString, int>               index;
    QHash<QString, QList<int>>        children;
    std::shared_ptr<const AlzipIndex> alzip;
    std::shared_ptr<const ExtraIndex> extra;
    std::shared_ptr<const ZpaqIndex>  zpaq;
    // Original location remains authoritative. A private ZIP view is used for
    // disk-relative .z01 sets and explicitly decoded names.
    std::shared_ptr<const detail::ZipxParts> zipxParts;
    std::shared_ptr<QTemporaryDir>           zipxView;
    // For an adaptive package path/size identify the outer archive. The ZIP
    // reader uses the verified private copy for member offsets.
    bool                           adaptive = false;
    qint64                         innerSize = 0;
    // Compressed tar uses the inner archive for browsing and extraction.
    std::shared_ptr<QTemporaryDir> cache;
    QString                        inner;
    QByteArray                     tarData;
    QString                        source () const
    {
        if ( zipxView )
            return zipxView->filePath ( codepage > 0 ? "names.zip" : "part.zip" );
        return inner.isEmpty () ? path : inner;
    }
    int readCodepage () const
    {
        return zipxView ? 0 : codepage;
    }
    QString      name () const;
    QString      stem () const;
    bool         zipx () const;
    bool         editable () const;
    bool         canUpdateDocument ( const Entry& item ) const;
    QString      extractTo ( bool smart = true, bool folderForSingleFile = false ) const;
    const Entry& entry ( const QString& path ) const;
};

enum class Conflict
{
    Rename,
    Skip,
    Replace
};
struct Unpack
{
    QString     destination;
    QStringList selection;
    Conflict    conflict = Conflict::Rename;
    bool        scan     = false;
};
struct Unpacked
{
    int         written = 0, skipped = 0, renamed = 0;
    QStringList roots;
    int         streamedDeflate = 0;
    int         lzma2Blocks = 0;
};
struct Pack
{
    QString     path;
    QStringList inputs;
    QString     format = "zip";
    int         level  = 5;
    QString     password;
    int         volumeMiB = 0;
    bool        hideNames = true, solid = true, replace = false, verify = true;
    QString     method, comment;
    int         threads    = 0;
    bool        skipThumbs = false, utf8 = true, preserveNtfs = true, skipRoot = false;
};
struct Edit
{
    enum Mode
    {
        Add,
        Delete,
        Rename,
        Folder,
        Comment,
        Document
    } mode;
    QStringList paths;
    QString     target = {};
};
struct RepairReport
{
    int         recovered = 0, skipped = 0;
    bool        unknownTail = false;
    QStringList issues;
    QString     summary () const;
};
struct Digest
{
    QString crc32, sha256, sha512, md5, sha1;
};
struct MemberDigest
{
    QString path;
    qint64  size = -1; // directories
    Digest  values;
};

bool        validPath ( const QString& path );
QString     formatSize ( qint64 n );
QStringList compactSelection ( QStringList selection );
QStringList packFormats ();
QString     canonicalFormat ( const QString& suffix );
bool        rawStream ( const QString& suffix );
QString     archiveFilter ();
bool        looksLikeArchive ( const QString& name );
bool        supportsZipCodepage ( const QString& name );

class Engine
{
public:
    std::function<void ( int, const QString& )> progress;
    std::function<bool ()>                      cancelled;
    bool                                        forceExternal = false, verifyChanges = true, copyZone = true;
    int                                         threads = 0, memoryMiB = 384;
    static QString                              executable ();
    Archive    open ( const QString& path, const QString& password = {}, int codepage = 0 );
    // Returns the number of ZIP members verified with streaming Deflate.
    int        test ( const Archive& archive, const QString& password = {}, int* lzma2Blocks = nullptr );
    QByteArray preview ( const Archive& archive, const QString& member, const QString& password = {} );
    Unpacked   extract ( const Archive& archive, const Unpack& opts, const QString& password = {} );
    QString    create ( const Pack& opts, QString* encoder = nullptr );
    QString    convert ( const Archive& archive, Pack opts, const QString& password = {} );
    void       edit (
        const Archive&                                archive,
        const Edit&                                   change,
        const std::function<void ( const Archive& )>& beforeCommit = {},
        const QString&                                password     = {}
    );
    Digest              hash ( const QString& file );
    QList<MemberDigest> memberDigests (
        const Archive&     archive,
        const QStringList& selection,
        const QString&     password = {}
    );
    RepairReport            repair ( const QString& source, const QString& destination );
    QString                 scan ( const Archive& archive, const QString& password = {} );
    static constexpr qint64 previewLimit = 32 * 1024 * 1024;

private:
    Digest      fileDigest ( const QString& file, bool member );
    void        check () const;
    void        notify ( QString message, int percent = -1 );
    QByteArray  command ( QStringList args, const QString& password = {}, const QString& cwd = {}, qint64 limit = 0 );
    void        copyFile ( const QString& src, const QString& dst );
    Archive     list ( const QString& file, const QString& password, int codepage );
    Archive     openAdaptive ( const Archive& outer );
    QString     tryAdaptive ( const Pack& options, const QStringList& inputs, qint64 bytes,
                              const QTemporaryDir& temp, const QString& first );
    QString     scanFiles ( const QString& directory, const Archive& archive, const QList<int>& indices );
    struct Sources
    {
        qint64 bytes = 0;
        qsizetype files = 0;
        bool topLevelOnly = false;
    };
    QStringList inputList ( const QStringList& inputs, const QString& output,
                            QHash<QString, qint64>* added = nullptr, Sources* stats = nullptr );
    QString     label;
};

namespace detail
{
QStringList splitZip ( const QString& source, const QString& base, qint64 limit, const Engine& engine );
QString     externalSource ( const Archive& archive, std::unique_ptr<QTemporaryDir>& scratch );
void        indexEntries ( Archive& archive );
void        unchanged ( const Archive& archive );
void        ensureDirectory ( const QString& path );
void        checkSpace ( const QString& directory, qint64 bytes, bool nativeZip );
void        writeNames ( const QString& file, const QStringList& names );
bool        linked ( const QFileInfo& file );
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
bool readTarMemory ( const Archive& outer, Archive& inner, const Engine& engine );
bool readSeven ( Archive& archive, const Engine& engine );
bool unpackSeven ( const Archive& archive, const QString& stage, const Engine& engine, int& blocks );
#endif
void verifyZipPayload (
    QByteArrayView payload,
    bool           deflated,
    qint64         size,
    quint32        crc,
    const QString& name,
    const Engine&  engine
);
bool       readAlzip ( Archive& archive, const Engine& engine );
QByteArray processAlzip (
    const Archive&    archive,
    const Engine&     engine,
    const QList<int>& selection = {},
    const QString&    stage     = {},
    bool              preview   = false
);
bool       readZpaq ( Archive& archive, const Engine& engine );
QByteArray processZpaq (
    const Archive&    archive,
    const Engine&     engine,
    const QList<int>& selection = {},
    const QString&    stage     = {},
    bool              preview   = false
);
void       writeZpaq ( const QString& part, const QStringList& inputs, const Pack& opts, const Engine& engine );
bool       readExtra ( Archive& archive, const Engine& engine );
QByteArray processExtra (
    const Archive&    archive,
    const Engine&     engine,
    const QList<int>& selection = {},
    const QString&    stage     = {},
    bool              preview   = false
);
void       writeData ( const QString& path, const void* data, const Entry& item );
bool       readZip ( Archive& archive, const Engine& engine );
int        testZip ( const Archive& archive, const Engine& engine );
QByteArray readMember ( const Archive& archive, const Entry& entry );
void       setComment ( const QString& path, const QString& text );
int unpackZip ( const Archive& archive, const QList<int>& indices, const QString& destination, const Engine& engine );
QStringList readFlags ( int codepage );
void        markOrigin ( const Archive& archive, const QList<int>& indices, const QString& stage );
void        copyOrigin ( const QString& source, const QString& destination );
} // namespace detail

} // namespace az
