// Isolated test editor. It only accepts the known temporary fixture, and
// emulates apps which save by renaming a sibling over the original file.
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSaveFile>
#include <QThread>

// A real, short-lived child that can only touch our isolated test fixture.
static int viewFixture ( const QString& path )
{
    const QFileInfo file ( path );
    auto            folder = file.dir ();
    const auto      root   = QString::fromUtf8 ( QByteArray::fromHex ( qgetenv ( "ASTRAZIP_TEST_VIEWER_ROOT" ) ) );
    const bool      change = file.fileName () == "修改副本.txt";
    if ( root.isEmpty () || ( !change && file.fileName () != "查看副本.txt" && file.fileName () != "提前关闭.txt" )
         || file.isSymLink () || !folder.dirName ().startsWith ( "AstraZip-" ) || !folder.cdUp ()
         || folder.canonicalPath () != QDir ( root ).canonicalPath () )
        return 11;
    QFile input ( path );
    if ( !input.open ( QIODevice::ReadOnly ) || input.readAll () != "AstraZip fixture v1\n" )
        return 12;
    QFile ready ( folder.filePath ( "started" ) );
    if ( !ready.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) )
        return 13;
    ready.close ();
    QElapsedTimer elapsed;
    elapsed.start ();
    while ( !QFileInfo::exists ( folder.filePath ( "release" ) ) && elapsed.elapsed () < 5500 )
        QThread::msleep ( 15 );
    input.close ();
    if ( elapsed.elapsed () >= 5500 )
        return 14;
    if ( change )
    {
        QSaveFile saved ( path );
        if ( !saved.open ( QIODevice::WriteOnly ) || saved.write ( "AstraZip fixture v2\n" ) != 20 || !saved.commit () )
            return 15;
    }
    QFile done ( folder.filePath ( "finished" ) );
    return done.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) ? 0 : 16;
}

int main ( int argc, char** argv )
{
    QCoreApplication app ( argc, argv );
    if ( app.arguments ().size () == 2 )
        return viewFixture ( app.arguments ().at ( 1 ) );
    const auto path   = qEnvironmentVariable ( "ASTRAZIP_FIXTURE_PATH" );
    const bool office = path.endsWith ( "/编辑草稿.docx" );
    const auto old =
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
