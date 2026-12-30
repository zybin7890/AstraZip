#pragma once

#include "archive.h"

#include <QBuffer>
#include <QtEndian>

namespace az::detail
{
void checkTarPath ( QString path, bool parents = true );

// 7-Zip can create filesystem hard links even with -snh- and returns no
// bytes for a selected alias. Never send such archives to its disk writer.
struct TarInput
{
    QFile      disk;
    QBuffer    memory;
    QIODevice& stream;

    explicit TarInput ( const Archive& a )
        : disk ( a.source () )
        , stream ( a.tarData.isNull () ? static_cast<QIODevice&> ( disk ) : static_cast<QIODevice&> ( memory ) )
    {
        if ( !a.tarData.isNull () )
            memory.setData ( a.tarData );
        else
            checkTarPath ( a.source () );
        if ( !stream.open ( QIODevice::ReadOnly ) )
            throw Error{ "无法读取 TAR 文件。", a.path };
    }

    void seek ( const Entry& e )
    {
        if ( e.size < 0 || e.size > stream.size () || e.dataOffset > quint64 ( stream.size () - e.size )
             || !stream.seek ( qint64 ( e.dataOffset ) ) )
            throw Error{ "TAR 文件数据范围无效。", e.path };
    }

    // Cross-check the codec's directory against the physical TAR records.
    // Only a preceding ordinary member may supply data. Link names are
    // compared as raw archive bytes and never interpreted as filesystem paths.
    void indexLinks ( Archive& a )
    {
        const auto bad = []
        {
            throw Error{ "TAR 硬链接或目标文件无效，已停止处理。" };
        };
        const auto field = [ & ] ( QByteArray bytes )
        {
            const auto end = bytes.indexOf ( '\0' );
            if ( end >= 0 )
            {
                for ( qsizetype i = end; i < bytes.size (); ++i )
                    if ( bytes.at ( i ) )
                        bad ();
                bytes.truncate ( end );
            }
            return bytes;
        };
        const auto octal = [ & ] ( QByteArray bytes )
        {
            bool       ok;
            const auto value = field ( bytes.trimmed () ).trimmed ().toULongLong ( &ok, 8 );
            if ( !ok )
                bad ();
            return value;
        };
        if ( a.format != "tar" || stream.size () % 512 )
            bad ();
        bool                   found = false;
        QHash<QByteArray, int> files;
        QByteArray             longName, longTarget;
        for ( int i = 0; i < a.entries.size (); )
        {
            auto&      e      = a.entries[ i ];
            const auto header = stream.read ( 512 );
            if ( header.size () != 512 || e.encrypted || e.link || e.synthetic )
                bad ();
            quint32 sum = 0;
            for ( int j = 0; j < 512; ++j )
                sum += j >= 148 && j < 156 ? 32 : quint8 ( header.at ( j ) );
            if ( octal ( header.mid ( 148, 8 ) ) != sum )
                bad ();
            const auto size = qFromBigEndian<quint32> ( header.constData () + 124 ) == 0x80000000u
                                ? qFromBigEndian<quint64> ( header.constData () + 128 )
                                : octal ( header.mid ( 124, 12 ) );
            if ( size > quint64 ( stream.size () - stream.pos () ) )
                bad ();
            const auto next = stream.pos () + qint64 ( ( size + 511 ) & ~quint64 ( 511 ) );
            const auto type = header.at ( 156 );
            if ( type == 'L' || type == 'K' )
            {
                // GNU long name and long link extensions used by 7-Zip.
                auto& value = type == 'L' ? longName : longTarget;
                if ( !value.isEmpty () || !size || size > 4 * 32760 )
                    bad ();
                const auto bytes = stream.read ( qint64 ( size ) );
                if ( quint64 ( bytes.size () ) != size || !bytes.endsWith ( '\0' ) || !stream.seek ( next ) )
                    bad ();
                value = field ( bytes );
                if ( value.isEmpty () )
                    bad ();
                continue;
            }
            auto name = longName.isEmpty () ? field ( header.left ( 100 ) ) : longName;
            if ( header.mid ( 257, 6 ) == QByteArray ( "ustar\0", 6 ) && header.at ( 345 ) )
                name = field ( header.mid ( 345, 155 ) ) + '/' + name;
            if ( type == '5' && name.endsWith ( '/' ) )
                name.chop ( 1 );
            const auto path    = QString ( e.path ).replace ( '\\', '/' );
            const auto decoded = a.readCodepage () && a.readCodepage () != 65001 ? QString::fromLocal8Bit ( name )
                                                                                 : QString::fromUtf8 ( name );
            if ( !validPath ( path ) || decoded != path || decoded.contains ( QChar::ReplacementCharacter )
                 || ( type == '5' ) != e.folder || e.size < 0 || quint64 ( e.size ) != size )
                bad ();
            const auto target = longTarget.isEmpty () ? field ( header.mid ( 157, 100 ) ) : longTarget;
            if ( type == '1' )
            {
                const int index = files.value ( target, -1 );
                if ( index < 0 || size || e.packed != 0 )
                    bad ();
                e.dataOffset = a.entries.at ( index ).dataOffset;
                e.size       = a.entries.at ( index ).size;
                found        = true;
            }
            else
            {
                if ( !target.isEmpty () || ( type != '0' && type != '\0' && type != '5' ) || ( e.folder && size ) )
                    bad ();
                if ( !e.folder )
                {
                    e.dataOffset = quint64 ( stream.pos () );
                    files.insert ( name, i );
                }
            }
            if ( !stream.seek ( next ) )
                bad ();
            longName.clear ();
            longTarget.clear ();
            ++i;
        }
        if ( !found || stream.read ( 1024 ) != QByteArray ( 1024, '\0' ) )
            bad ();
    }
};
} // namespace az::detail
