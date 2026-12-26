#pragma once
#include <QString>

namespace AstraShell
{
// Call after constructing QCoreApplication. No startup registration.
bool enabled ();
bool removeIfOwned ();
bool setEnabled ( bool enable, QString* error = nullptr );
} // namespace AstraShell
