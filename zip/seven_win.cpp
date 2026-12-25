// AstraZip | Solid, Windows 7z handler. No SDK code or codec is embedded.
#include "archive.h"
#include <QFile>
#include <windows.h>
#include <propidl.h>
#include <oleauto.h>
#include <combaseapi.h>
#include <atomic>


namespace az::detail {
// Keep external linkage for COM types implemented by the DLL (including under LTO).
namespace seven {
// Binary interface subset of 7-Zip's IStream.h, IArchive.h and PropID.h.
// Only the 7z format is requested. Never search the archive directory for a DLL.
constexpr GUID sevenClass{0x23170F69,0x40C1,0x278A,{0x10,0,0,1,0x10,7,0,0}};
constexpr GUID sevenId(BYTE group, BYTE id) {
    return {0x23170F69,0x40C1,0x278A,{0,0,0,group,0,id,0,0}};
}
constexpr GUID archiveId = sevenId(6, 0x60);
struct Input : IUnknown {
    virtual HRESULT WINAPI Read(void *, UINT, UINT *) = 0;
    virtual HRESULT WINAPI Seek(INT64, UINT, UINT64 *) = 0;
};
struct Output : IUnknown {
    virtual HRESULT WINAPI Write(const void *, UINT, UINT *) = 0;
};
struct Callback : IUnknown {
    virtual HRESULT WINAPI SetTotal(UINT64) = 0;
    virtual HRESULT WINAPI SetCompleted(const UINT64 *) = 0;
    virtual HRESULT WINAPI GetStream(UINT, Output **, INT) = 0;
    virtual HRESULT WINAPI PrepareOperation(INT) = 0;
    virtual HRESULT WINAPI SetOperationResult(INT) = 0;
};
struct Reader : IUnknown {
    virtual HRESULT WINAPI Open(Input *, const UINT64 *, IUnknown *) = 0;
    virtual HRESULT WINAPI Close() = 0;
    virtual HRESULT WINAPI GetNumberOfItems(UINT *) = 0;
    virtual HRESULT WINAPI GetProperty(UINT, PROPID, PROPVARIANT *) = 0;
    virtual HRESULT WINAPI Extract(const UINT *, UINT, INT, Callback *) = 0;
    virtual HRESULT WINAPI GetArchiveProperty(PROPID, PROPVARIANT *) = 0;
};

enum Property : PROPID {
    Path=3, IsDir=6, Size=7, Packed=8, Attributes=9, Modified=12, Solid=13,
    Encrypted=15, Crc=19, Anti=21, Method=22, Comment=28, PhysicalSize=44,
    Posix=53, SymLink=54, AltStream=63, ErrorFlags=71, WarningFlags=72, Reparse=89, HardLink=90
};

// The caller retains the initial reference until the synchronous handler closes.
template<class Interface, BYTE group, BYTE id>
struct Local : Interface {
    std::atomic<ULONG> refs{1};
    ULONG WINAPI AddRef() override { return ++refs; }
    ULONG WINAPI Release() override { return --refs; }
    HRESULT WINAPI QueryInterface(REFIID iid, void **out) override {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != sevenId(group,id)) return E_NOINTERFACE;
        *out = static_cast<Interface *>(this);
        AddRef();
        return S_OK;
    }
};

struct Source final : Local<Input,3,3> {
    HANDLE file = INVALID_HANDLE_VALUE;
    ~Source() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); }
    HRESULT WINAPI Read(void *p, UINT n, UINT *done) override {
        DWORD count = 0;
        const bool ok = ReadFile(file,p,n,&count,nullptr);
        if (done) *done = count;
        return ok ? S_OK : E_FAIL;
    }
    HRESULT WINAPI Seek(INT64 offset, UINT origin, UINT64 *pos) override {
        LARGE_INTEGER delta{}, result{};
        delta.QuadPart = offset;
        if (!SetFilePointerEx(file,delta,&result,origin)) return E_FAIL;
        if (pos) *pos = result.QuadPart;
        return S_OK;
    }
};

struct Value : PROPVARIANT {
    Value() : PROPVARIANT{} {}
    ~Value() { PropVariantClear(this); }
    QString text() const {
        return vt == VT_BSTR ? QString::fromWCharArray(bstrVal, SysStringLen(bstrVal)) : QString();
    }
    bool set() const {
        return vt != VT_EMPTY && !(vt == VT_BOOL && !boolVal) &&
               !(vt == VT_UI4 && !ulVal) && !(vt == VT_BSTR && !SysStringLen(bstrVal));
    }
};

struct Session {
    Source source;
    HMODULE dll = nullptr;
    Reader *reader = nullptr;
    ~Session() {
        if (reader) { reader->Close(); reader->Release(); }
        if (dll) FreeLibrary(dll);
    }
    bool open(const Archive &a) {
        if (!a.path.endsWith(".7z", Qt::CaseInsensitive)) return false;
        const QString program = Engine::executable();
        if (program.isEmpty()) return false;
        const auto library=QDir::toNativeSeparators(QFileInfo(program).absolutePath()+"/7z.dll");
        dll = LoadLibraryExW(qUtf16Printable(library), nullptr,
                             LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return false;
        using Factory = HRESULT (WINAPI *)(const GUID *,const GUID *,void **);
        auto create = reinterpret_cast<Factory>(GetProcAddress(dll,"CreateObject"));
        void *object = nullptr;
        if (!create || create(&sevenClass,&archiveId,&object) != S_OK || !object) return false;
        reader = static_cast<Reader *>(object);
        source.file = CreateFileW(qUtf16Printable(QDir::toNativeSeparators(a.path)), GENERIC_READ,
                                  FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if (source.file == INVALID_HANDLE_VALUE) return false;
        constexpr UINT64 start = 0;
        if (reader->Open(&source,&start,nullptr) != S_OK) return false;
        Value physical, errors, warnings;
        return reader->GetArchiveProperty(PhysicalSize,&physical) == S_OK &&
               physical.vt == VT_UI8 && physical.uhVal.QuadPart == UINT64(a.size) &&
               reader->GetArchiveProperty(ErrorFlags,&errors) == S_OK && !errors.set() &&
               reader->GetArchiveProperty(WarningFlags,&warnings) == S_OK && !warnings.set();
    }
    bool list(Archive &a, const Engine &engine) {
        UINT count = 0;
        Value solid, method;
        if (reader->GetNumberOfItems(&count) != S_OK || count > 1000000 ||
            reader->GetArchiveProperty(Solid,&solid) != S_OK ||
            reader->GetArchiveProperty(Method,&method) != S_OK) return false;
        a.solid = solid.set();
        a.format = "7z";
        a.method = method.text();
        a.entries.reserve(count);
        for (UINT i=0; i<count; ++i) {
            if (engine.cancelled && engine.cancelled()) throw Error{"已取消",{},Error::Cancelled};
            auto get = [&](Property key, Value &v) { return reader->GetProperty(i,key,&v) == S_OK; };
            Value path, dir, size, packed, attr, modified, crc, codec, comment, encrypted, mode;
            if (!get(Path,path) || path.vt != VT_BSTR || !get(IsDir,dir) || dir.vt != VT_BOOL ||
                !get(Size,size) || size.vt != VT_UI8 || !get(Packed,packed) ||
                !get(Attributes,attr) || !get(Modified,modified) || !get(Crc,crc) ||
                !get(Method,codec) || !get(Comment,comment) || !get(Encrypted,encrypted) ||
                encrypted.set() || !get(Posix,mode)) return false;
            Entry e;
            e.path = path.text().replace('\\','/');
            e.folder = dir.set();
            for (auto key : {Anti, SymLink, HardLink, AltStream, Reparse}) {
                Value link;
                if (!get(key,link)) return false;
                e.link |= link.set();
            }
            const DWORD flags = attr.vt == VT_UI4 ? attr.ulVal : 0;
            const DWORD type = (mode.vt == VT_UI4 ? mode.ulVal : flags >> 16) & 0170000;
            e.link |= (flags & FILE_ATTRIBUTE_REPARSE_POINT) ||
                      (type && type != (e.folder ? 0040000u : 0100000u));
            if (e.link || !validPath(e.path)) throw Error{"压缩包包含不安全的路径或特殊条目。",e.path};
            // Delegate uncommon Windows metadata to the full 7z executable.
            if (flags & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY))
                return false;
            if (size.uhVal.QuadPart > INT64_MAX || (packed.vt == VT_UI8 && packed.uhVal.QuadPart > INT64_MAX))
                throw Error{"压缩包中的文件大小超出范围。",e.path};
            e.size = size.uhVal.QuadPart;
            if (packed.vt == VT_UI8) e.packed = packed.uhVal.QuadPart;
            if (crc.vt == VT_UI4) e.crc = QString("%1").arg(crc.ulVal,8,16,QChar('0')).toUpper();
            else if (e.size) return false;
            e.method = codec.text();
            e.comment = comment.text();
            if (modified.vt == VT_FILETIME) {
                ULARGE_INTEGER ticks{};
                ticks.LowPart = modified.filetime.dwLowDateTime;
                ticks.HighPart = modified.filetime.dwHighDateTime;
                e.modifiedMs = qint64(ticks.QuadPart / 10000) - 11644473600000LL;
                e.modified = QDateTime::fromMSecsSinceEpoch(e.modifiedMs).toString("yyyy-MM-dd HH:mm:ss");
            }
            if (e.folder) e.attributes += 'D';
            if (flags & FILE_ATTRIBUTE_ARCHIVE) e.attributes += 'A';
            a.entries.append(std::move(e));
        }
        return true;
    }
};


struct Sink final : Local<Output,3,2> {
    QFile file;
    const Engine &engine;
    qint64 left = 0;
    explicit Sink(const Engine &e) : engine(e) {}
    HRESULT WINAPI Write(const void *data, UINT size, UINT *done) override {
        if (done) *done = 0;
        try {
            if (engine.cancelled && engine.cancelled()) return E_ABORT;
            if (size > left || file.write(static_cast<const char *>(data),size) != size) return E_FAIL;
            left -= size;
            if (done) *done = size;
            return S_OK;
        } catch (...) { return E_FAIL; }
    }
};

struct Extractor final : Local<Callback,6,0x20> {
    const Archive &archive;
    const QString &stage;
    Sink sink;
    UINT next = 0;
    int percent = -1;
    Extractor(const Archive &a, const QString &dir, const Engine &e) : archive(a),stage(dir),sink(e) {}
    HRESULT WINAPI SetTotal(UINT64) override { return S_OK; }
    HRESULT WINAPI SetCompleted(const UINT64 *n) override {
        try {
            const auto &e = sink.engine;
            if (e.cancelled && e.cancelled()) return E_ABORT;
            if (n && archive.unpacked && e.progress) {
                int p = int(100.0 * std::min(*n,UINT64(archive.unpacked)) / archive.unpacked);
                if (p != percent) e.progress(percent=p,"正在解压 7z");
            }
            return S_OK;
        } catch (...) { return E_FAIL; }
    }
    HRESULT WINAPI GetStream(UINT i, Output **out, INT mode) override {
        *out = nullptr;
        try {
            if (mode || i != next || i >= archive.entries.size() || sink.file.isOpen()) return E_FAIL;
            if (sink.engine.cancelled && sink.engine.cancelled()) return E_ABORT;
            const auto &item = archive.entries.at(i);
            const QString path = stage + '/' + item.path;
            if (item.folder) {
                ensureDirectory(path);
                return S_OK;
            }
            if (item.path.contains('/')) ensureDirectory(QFileInfo(path).absolutePath());
            sink.file.setFileName(path);
            if (!sink.file.open(QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered))
                return E_FAIL;
            sink.left = item.size;
            sink.AddRef();
            *out = &sink;
            return S_OK;
        } catch (...) { return E_FAIL; }
    }
    HRESULT WINAPI PrepareOperation(INT mode) override { return mode ? E_FAIL : S_OK; }
    HRESULT WINAPI SetOperationResult(INT result) override {
        // 7-Zip reports data and CRC errors per item, even when Extract succeeds.
        if (result || next >= archive.entries.size()) return E_FAIL;
        try {
            const auto &item = archive.entries.at(next);
            if (!item.folder) {
                if (!sink.file.isOpen() || sink.left || !sink.file.flush()) return E_FAIL;
                if (item.modifiedMs && !sink.file.setFileTime(QDateTime::fromMSecsSinceEpoch(item.modifiedMs),
                                                              QFileDevice::FileModificationTime)) return E_FAIL;
                sink.file.close();
                if (sink.file.error() != QFileDevice::NoError) return E_FAIL;
            }
            ++next;
            return S_OK;
        } catch (...) { return E_FAIL; }
    }
};
} // namespace seven

bool readSeven(Archive &a, const Engine &engine) {
    seven::Session session;
    if (!session.open(a)) return false;
    Archive candidate = a;
    if (!session.list(candidate,engine)) return false;
    candidate.nativeSeven = true;
    a = std::move(candidate);
    return true;
}

bool unpackSeven(const Archive &a, const QString &stage, const Engine &engine) {
    Archive current;
    seven::Extractor callback(a,stage,engine);
    seven::Session session;
    if (!session.open(a)) return false;
    if (!session.list(current,engine)) throw Error{"无法核对 7z 目录，请重新打开。"};
    const auto count = current.entries.size();
    if (count > a.entries.size() || (count < a.entries.size() && !a.entries.at(count).synthetic))
        throw Error{"压缩包已更改，请重新打开。"};
    for (qsizetype i=0; i<count; ++i) {
        const auto &old = a.entries.at(i), &item = current.entries.at(i);
        if (item.path != old.path || item.folder != old.folder || item.crc != old.crc ||
            (!item.folder && item.size != old.size)) throw Error{"压缩包已更改，请重新打开。"};
    }
    if (engine.progress) engine.progress(0,"正在解压 7z (7z.dll)");
    const HRESULT status = session.reader->Extract(nullptr,UINT_MAX,0,&callback);
    if (status == E_ABORT || (engine.cancelled && engine.cancelled())) throw Error{"已取消",{},Error::Cancelled};
    if (status != S_OK || callback.next != count)
        throw Error{"7z 解压、CRC 校验或写入失败。",callback.sink.file.fileName()};
    return true;
}
} // namespace az::detail
