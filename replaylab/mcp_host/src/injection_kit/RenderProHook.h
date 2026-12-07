/******************************************************************************
 * RenderPro hook injector.
 *
 * Implements the window-hook (WH_GETMESSAGE) injection used by the shipped
 * tool as its `window_hook` global hook mode. The hook DLL (rdhook64.dll) is
 * mapped into the target by the system and loads renderdoc.dll from its own
 * directory, optionally starting a self-hosted capture.
 *
 * This path needs no CreateRemoteThread and does not depend on AppInit_DLLs.
 ******************************************************************************/

#pragma once

#include <QString>

namespace RenderPro
{
// Path of the hook DLL shipped next to the executable.
QString HookDllPath();

// True when the hook DLL exists and can be loaded.
bool CanUseWindowHook();

// Writes the capture file path the hook DLL should use (rdhook.capfile.txt
// next to the DLL). Pass an empty string to clear it.
bool WriteHookCapturePath(const QString &capturePath);

// Finds the first process whose image name matches (case-insensitive).
// Returns 0 when not found.
unsigned int FindProcessByName(const QString &exeName);

// Waits up to timeoutMs for a process with that image name to appear.
unsigned int WaitForProcessByName(const QString &exeName, int timeoutMs);

// Installs a persistent desktop-wide WH_GETMESSAGE hook. Call this BEFORE the
// target process starts so the shim loads renderdoc before the game creates its
// D3D12 device (RenderDoc cannot retro-hook an existing D3D12 device).
bool BeginPersistentHook();
void EndPersistentHook();

// Installs a desktop-wide WH_GETMESSAGE hook and nudges the target's windows so
// the hook DLL gets mapped into it. Returns the number of window messages
// delivered, or -1 on failure.
int InjectWindowHook(unsigned int pid);
}    // namespace RenderPro
