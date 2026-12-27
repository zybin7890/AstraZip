#pragma once

#include "archive.h"

#include <QFileInfo>
#include <QProcess>

namespace zipx_fixture
{
// The application writes AES-256. Use its 7-Zip executable to make the
// legacy variant from the same single input folder, with no password in argv.
inline QString create ( const az::Pack& pack, bool legacy )
{
    if ( !legacy )
        return az::Engine ().create ( pack );
    const QFileInfo input ( pack.inputs.first () );
    QProcess        process;
    process.setWorkingDirectory ( input.absolutePath () );
    process.start (
        az::Engine::executable (),
        { "a", "-tzip", "-mm=LZMA", "-mcu=on", "-mem=ZipCrypto", "-p", pack.path, input.fileName () }
    );
    if ( !process.waitForStarted () )
        throw az::Error{ "7-Zip", process.errorString () };
    process.write ( ( pack.password.toUtf8 () + '\n' ).repeated ( 2 ) );
    process.closeWriteChannel ();
    if ( !process.waitForFinished () || process.exitStatus () != QProcess::NormalExit || process.exitCode () != 0 )
        throw az::Error{ "ZipCrypto", QString::fromUtf8 ( process.readAllStandardError () ) };
    return pack.path;
}
} // namespace zipx_fixture
