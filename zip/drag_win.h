#pragma once

#include "archive.h"

struct IDataObject;

namespace az::detail
{
// The caller owns the initial COM reference. Null requests the existing
// temporary-file drag route (folders, encrypted members, Internet zone, etc.).
IDataObject* zipDragData ( const Archive& archive, const QStringList& selection );
bool         dragZipFiles ( const Archive& archive, const QStringList& selection );
} // namespace az::detail
