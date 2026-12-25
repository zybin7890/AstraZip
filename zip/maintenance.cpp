#include "archive.h"
#include <QDirIterator>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QtEndian>
#include <numeric>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace az {
namespace {
void put16(QByteArray &buffer, quint16 n) {
    n=qToLittleEndian(n);
    buffer.append(reinterpret_cast<const char *>(&n),2);
}
void put32(QByteArray &buffer, quint32 n) {
    n=qToLittleEndian(n);
    buffer.append(reinterpret_cast<const char *>(&n),4);
}
#ifdef Q_OS_WIN
class Scanner {
    HMODULE lib = LoadLibraryExW(L"amsi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Init = HRESULT (WINAPI *)(LPCWSTR,void **);
    using Scan = HRESULT (WINAPI *)(void *,void *,ULONG,LPCWSTR,void *,int *);
    using End = void (WINAPI *)(void *);
    Scan scan = nullptr;
    End end = nullptr;
    void *context = nullptr;
public:
    void start() {
        if (!lib) throw Error{"无法加载 Windows AMSI。"};
        auto init = reinterpret_cast<Init>(GetProcAddress(lib,"AmsiInitialize"));
        scan = reinterpret_cast<Scan>(GetProcAddress(lib,"AmsiScanBuffer"));
        end = reinterpret_cast<End>(GetProcAddress(lib,"AmsiUninitialize"));
        if (!init || !scan || !end || FAILED(init(L"AstraZip", &context)) || !context)
            throw Error{"系统未提供可用的 AMSI 扫描服务。"};
    }
    ~Scanner() {
        if (context && end) end(context);
        if (lib) FreeLibrary(lib);
    }
    void inspect(const QString &path, const QString &display) const {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) throw Error{"无法读取待扫描文件。",display};
        if (!f.size()) return;
        auto *data=f.map(0,f.size());
        if (!data) throw Error{"无法映射待扫描文件。",display};
        int result=0;
        const auto status=scan(context,data,ULONG(f.size()),
            reinterpret_cast<LPCWSTR>(display.utf16()),nullptr,&result);
        f.unmap(data);
        if (FAILED(status)) throw Error{"扫描服务未能检查此文件。",display};
        if (result>=32768 || (result>=16384 && result<=20479))
            throw Error{"安全软件或系统策略阻止了此文件。",display};
    }
};
QByteArray zoneData(const QString &source) {
    QFile marker(source + ":Zone.Identifier");
    if (!marker.open(QIODevice::ReadOnly)) return {};
    const auto header = QString::fromUtf8(marker.read(4096));
    const auto hit=QRegularExpression(R"((?:^|\n)ZoneId=([0-4])(?:\r?\n|$))").match(header);
    if (!hit.hasMatch()) return {};
    return "[ZoneTransfer]\r\nZoneId="+hit.captured(1).toUtf8()+"\r\n";
}
void writeZone(const QString &path,const QByteArray &data) {
    if(data.isEmpty())return;
    QFile out(path+":Zone.Identifier");
    if (!out.open(QIODevice::WriteOnly) || out.write(data)!=data.size() || !out.flush())
        throw Error{"无法为该文件保留来源标记。",path};
}
#endif
}

void detail::copyOrigin(const QString &source,const QString &destination) {
#ifdef Q_OS_WIN
    writeZone(destination,zoneData(source));
#else
    Q_UNUSED(source)
    Q_UNUSED(destination)
#endif
}

void detail::markOrigin(const Archive &a, const QList<int> &indices, const QString &stage) {
#ifdef Q_OS_WIN
    const auto data=zoneData(a.path);
    if (data.isEmpty()) return;
    for (int index:indices) {
        const auto &entry=a.entries.at(index);
        if (!entry.folder)writeZone(stage+"/"+entry.path,data);
    }
#else
    Q_UNUSED(a)
    Q_UNUSED(indices)
    Q_UNUSED(stage)
#endif
}

QString Engine::scan(const Archive &archive,const QString &password) {
    notify("正在准备扫描");
    QTemporaryDir temp;
    if (!temp.isValid()) throw Error{"无法创建扫描目录。",temp.errorString()};
    const auto folder=temp.filePath("contents");
    extract(archive,{folder,{}},password);
    QList<int> indices(archive.entries.size());
    std::iota(indices.begin(),indices.end(),0);
    return scanFiles(folder,archive,indices);
}

QString Engine::scanFiles(const QString &folder,const Archive &archive,const QList<int> &indices) {
    notify("正在扫描文件");
#ifdef Q_OS_WIN
    Scanner scanner;
    scanner.start();
#else
    const auto scanner=QStandardPaths::findExecutable("clamscan");
    if (scanner.isEmpty()) throw Error{"未安装 ClamAV，请安装 clamscan 后再扫描。"};
#endif
#ifdef Q_OS_WIN
    const auto total=std::count_if(indices.cbegin(),indices.cend(),[&archive](int index){
        return !archive.entries.at(index).folder;
    });
    int checked=0,previous=-1;
    for (const auto index:indices) {
        const auto &e=archive.entries.at(index);
        if (e.folder) continue;
        check();
        const auto path=folder+"/"+e.path;
        if (QFileInfo(path).size()>512LL*1024*1024)
            throw Error{"存在超过 512 MB 的文件，未完成扫描。",e.path};
        const int percent=int(100LL*checked/total);
        if (percent!=previous) {
            previous=percent;
            notify(e.path,percent);
        }
        scanner.inspect(path,e.path);
        ++checked;
    }
    return QString("Windows AMSI 已检查 %1 个文件，未报告威胁。").arg(checked);
#else
    Q_UNUSED(archive)
    Q_UNUSED(indices)
    QProcess p;
    p.start(scanner,{"--recursive","--infected",folder});
    if (!p.waitForStarted()) throw Error{"无法启动扫描程序。",p.errorString()};
    while (p.state()!=QProcess::NotRunning) {
        p.waitForFinished(80);
        if (cancelled && cancelled()) {p.kill();p.waitForFinished();check();}
    }
    const auto details=QString::fromUtf8(p.readAllStandardOutput())+QString::fromUtf8(p.readAllStandardError());
    if(p.exitStatus()!=QProcess::NormalExit || p.exitCode()!=0)
        throw Error{p.exitCode()==1?"ClamAV 检测到威胁。":"ClamAV 未能完成扫描。",details};
    return details;
#endif
}

// Rebuild a missing central directory from contiguous, bounded local records.
// Never search arbitrary payloads for signatures or modify the original file.
int Engine::repair(const QString &source, const QString &destination) {
    const QFileInfo dst(destination);
    if (dst.exists() || detail::linked(dst)) throw Error{"请指定不存在的目标文件。",destination};
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly)||input.size()<30 || input.size()>=UINT32_MAX)
        throw Error{"请选择 4 GB 以下的普通 ZIP 文件。",source};
    detail::ensureDirectory(dst.absolutePath());
    QTemporaryDir temp(dst.absolutePath()+"/.astrazip-fix-XXXXXX");
    if (!temp.isValid())throw Error{"无法建立修复目录。"};
    QFile file(temp.filePath("repaired.zip"));
    if (!file.open(QIODevice::WriteOnly|QIODevice::NewOnly))throw Error{"无法新建修复文件。"};
    QByteArray central;
    int recovered=0;
    auto append=[&](const QByteArray &bytes){
        if (file.write(bytes)!=bytes.size()) throw Error{"写入修复文件失败。",file.errorString()};
    };
    while (input.bytesAvailable()>=30) {
        const auto header=input.read(30);
        if (header.size()!=30 || !header.startsWith("PK\x03\x04")) break;
        const auto *p=header.constData();
        const auto flags=qFromLittleEndian<quint16>(p+6);
        const auto length=qFromLittleEndian<quint32>(p+18);
        const auto filename=qFromLittleEndian<quint16>(p+26);
        const auto extra=qFromLittleEndian<quint16>(p+28);
        if ((flags&0x2049) || length==UINT32_MAX || ++recovered>=65535)
            throw Error{"修复仅支持未加密且本地文件头中包含完整大小的 ZIP32 文件。"};
        if (!filename || input.bytesAvailable()<qint64(filename)+extra+length)
            throw Error{"本地文件记录不完整，无法无损修复。"};
        auto fields=input.read(filename+extra);
        if (fields.size()!=filename+extra)throw Error{"文件头不完整。"};
        if (central.size()+fields.size()>128*1024*1024)throw Error{"压缩目录过大。"};
        put32(central,0x02014b50);
        put16(central,20);
        central.append(p+4,26);
        put16(central,0);put16(central,0);put16(central,0);
        put32(central,fields.at(filename-1)=='/'?16:32);
        put32(central,quint32(file.pos()));
        central.append(fields);
        append(header);append(fields);
        qint64 remaining=length;
        while (remaining>0) {
            check();
            auto chunk=input.read(std::min(remaining,qint64(1024*1024)));
            if(chunk.isEmpty())throw Error{"读取文件内容失败。"};
            append(chunk);
            remaining-=chunk.size();
        }
        notify("正在重建 ZIP 目录",int(input.pos()*100/input.size()));
    }
    if (!recovered || file.pos()+central.size()+22>=UINT32_MAX) throw Error{"没有可修复的 ZIP32 项目。"};
    QByteArray end;
    put32(end,0x06054b50);put32(end,0);
    put16(end,quint16(recovered));put16(end,quint16(recovered));
    put32(end,quint32(central.size()));put32(end,quint32(file.pos()));put16(end,0);
    append(central);append(end);
    file.close();
    if(file.error()!=QFile::NoError)throw Error{"无法保存修复文件。",file.errorString()};
    test(open(file.fileName()));
    if (copyZone) detail::copyOrigin(source,file.fileName());
    check();
    if (!file.rename(dst.absoluteFilePath()))throw Error{"无法保存修复文件。",file.errorString()};
    return recovered;
}
} // namespace az
