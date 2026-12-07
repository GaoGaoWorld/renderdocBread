/******************************************************************************
 * RenderPro hook data:
 *
 * RenderDoc's shim (renderdocshim64.dll) does not take parameters directly - it
 * reads a shared-memory block named "RenderDocGlobalHookData64" describing the
 * executable to match, the renderdoc dll to load, the capture file and the
 * capture options. Normally renderdoccmd.exe (started through AppInit) creates
 * that block; since AppInit is blocked on modern Windows we create it ourselves
 * and inject the shim through our window hook instead.
 ******************************************************************************/

#pragma once

#include <QString>

namespace RenderPro
{
// Creates/refreshes the shared block the shim reads. 'optsBlob' is the binary
// CaptureOptions struct (at most 512 bytes).
bool PrepareHookData(const QString &pathMatch, const QString &rdocPath, const QString &capFile,
                     const QString &debugLog, const void *optsBlob, int optsSize);

// Releases the shared block (the shim keeps its own copy).
void ClearHookData();
}    // namespace RenderPro
