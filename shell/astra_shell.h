#pragma once

#include <QString>
#include <QStringList>

namespace AstraShell
{
struct Options
{
    // Production defaults to HKCU\Software\Classes; tests inject an isolated HKCU prefix.
    QString rootPrefix       = QStringLiteral ( "Software\\Classes" );
    QString ledgerPath       = QStringLiteral ( "Software\\AstraSuite\\ExplorerIntegration" );
    bool    contextMenu      = true;
    bool    fileAssociations = false;
};

struct Status
{
    bool        contextMenuEnabled      = false;
    bool        fileAssociationsEnabled = false;
    bool        ownedByCurrentExe       = false;
    QStringList associatedExtensions;
    QString     registeredExe;
};

// Backwards-compatible default helpers (portable-safe: never call at startup).
// Default mode manages Current-User context menu entries without hijacking
// existing file association defaults (Bandizip, 7-Zip, etc.).
bool enabled ();
bool removeIfOwned ();
bool setEnabled ( bool enable, QString* error = nullptr );

// Explicit opt-in HKCU registration / status / cleanup APIs.
Status      status ( const QString& exePath = {}, const Options& options = {} );
bool        registerShell ( const QString& exePath, const Options& options = {}, QString* error = nullptr );
bool        unregisterShell ( const QString& exePath = {}, const Options& options = {}, QString* error = nullptr );
bool        removeIfOwned ( const QString& exePath, const Options& options );
QStringList supportedArchiveExtensions ();
} // namespace AstraShell
