// Isolated test editor. It only accepts the known temporary fixture, and
// emulates apps which save by renaming a sibling over the original file.
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>

int main ( int argc, char** argv )
{
    QCoreApplication app ( argc, argv );
    const auto       path   = qEnvironmentVariable ( "ASTRAZIP_FIXTURE_PATH" );
    const bool       office = path.endsWith ( "/编辑草稿.docx" );
    const auto       old =
        office ? QByteArray::fromBase64 ( qgetenv ( "ASTRAZIP_OLD_DOCX" ) ) : QByteArray ( "AstraZip fixture v1\n" );
    const auto replacement =
        office ? QByteArray::fromBase64 ( qgetenv ( "ASTRAZIP_NEW_DOCX" ) ) : QByteArray ( "AstraZip fixture v2\n" );
    if ( office && ( !old.startsWith ( "PK" ) || !replacement.startsWith ( "PK" ) ) )
        return 1;
    const QFileInfo info ( path );
    QDir            folder = info.dir ();
    if ( ( !office && !path.endsWith ( "/编辑草稿.txt" ) ) || !folder.dirName ().startsWith ( "AstraZip-edit-" )
         || info.isSymLink () || !folder.cdUp ()
         || folder.canonicalPath () != QDir ( QDir::tempPath () ).canonicalPath () )
        return 1;
    const auto modified = info.lastModified ();
    QFile      input ( path );
    if ( !input.open ( QIODevice::ReadOnly ) || input.read ( old.size () + 1 ) != old )
        return 2;
    input.close ();
    QSaveFile output ( path );
    if ( !output.open ( QIODevice::WriteOnly ) || output.write ( replacement ) != replacement.size ()
         || !output.commit () )
        return 3;
    if ( !input.open ( QIODevice::ReadWrite ) || !input.setFileTime ( modified, QFileDevice::FileModificationTime ) )
        return 4;
    return 0;
}
