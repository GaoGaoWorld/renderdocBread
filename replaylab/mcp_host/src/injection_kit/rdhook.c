// rdhook.c - WH_GETMESSAGE hook DLL.
//
// When injected by SetWindowsHookEx it:
//   1. loads renderdoc.dll living next to this DLL,
//   2. if a file named "rdhook.capfile.txt" exists next to the DLL, reads the
//      capture path from it and calls RENDERDOC_StartSelfHostCapture() so the
//      target immediately starts a self-hosted capture.
#include <windows.h>
#include <stdio.h>

typedef void (*StartSelfHostCapture_t)(const char *capturefile);

static HMODULE g_self = NULL;
static volatile LONG g_done = 0;

static void LogNextToDll(const wchar_t *msg)
{
    wchar_t path[MAX_PATH] = {0};
    if (!GetModuleFileNameW(g_self, path, MAX_PATH - 1))
        return;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash)
        return;
    lstrcpynW(slash + 1, L"rdhook.log", (int)(MAX_PATH - (slash + 1 - path)));
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD wrote = 0;
    DWORD len = (DWORD)(wcslen(msg) * sizeof(wchar_t));
    WriteFile(h, msg, len, &wrote, NULL);
    WriteFile(h, L"\r\n", 4, &wrote, NULL);
    CloseHandle(h);
}

static void DoWork(void)
{
    if (InterlockedCompareExchange(&g_done, 1, 0) != 0)
        return;

    wchar_t dir[MAX_PATH] = {0};
    if (!GetModuleFileNameW(g_self, dir, MAX_PATH - 1))
        return;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (!slash)
        return;
    *slash = 0;

    // The official shim reads the shared hook data block and performs the real
    // hooking (INTERNAL_SetCaptureOptions etc.). Loading renderdoc.dll alone does
    // nothing, so the shim is what we must load.
    wchar_t dllPath[MAX_PATH];
    HMODULE rd = NULL;

    lstrcpynW(dllPath, dir, MAX_PATH);
    lstrcatW(dllPath, L"\\renderdocshim64.dll");
    rd = LoadLibraryW(dllPath);
    if (rd)
        LogNextToDll(L"renderdocshim64.dll loaded");

    if (!rd)
    {
        lstrcpynW(dllPath, dir, MAX_PATH);
        lstrcatW(dllPath, L"\\system_load.dll");
        rd = LoadLibraryW(dllPath);
        LogNextToDll(rd ? L"system_load.dll loaded" : L"system_load.dll load FAILED");
    }
    if (!rd)
        return;

    // optional: start a self-hosted capture using the path from rdhook.capfile.txt
    wchar_t capPath[MAX_PATH];
    lstrcpynW(capPath, dir, MAX_PATH);
    lstrcatW(capPath, L"\\rdhook.capfile.txt");

    HANDLE h = CreateFileW(capPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;

    char buf[MAX_PATH] = {0};
    DWORD got = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &got, NULL);
    CloseHandle(h);
    if (got == 0)
        return;

    // strip trailing CR/LF
    while (got > 0 && (buf[got - 1] == '\r' || buf[got - 1] == '\n'))
        buf[--got] = 0;

    StartSelfHostCapture_t start =
        (StartSelfHostCapture_t)GetProcAddress(rd, "RENDERDOC_StartSelfHostCapture");
    if (!start)
    {
        LogNextToDll(L"RENDERDOC_StartSelfHostCapture not found");
        return;
    }
    start(buf);
    LogNextToDll(L"RENDERDOC_StartSelfHostCapture called");
}

__declspec(dllexport) LRESULT CALLBACK RDGetMsgProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION)
        DoWork();
    return CallNextHookEx(NULL, code, wParam, lParam);
}

__declspec(dllexport) LRESULT CALLBACK RDCbtProc(int code, WPARAM wParam, LPARAM lParam)
{
    // WH_CBT fires during window creation, which happens before a game creates
    // its D3D12 device - this gets us in earlier than WH_GETMESSAGE.
    DoWork();
    return CallNextHookEx(NULL, code, wParam, lParam);
}

BOOL WINAPI DllMain(HMODULE hModule, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_self = hModule;
        DisableThreadLibraryCalls(hModule);
        // NOTE: do NOT call DoWork() here - LoadLibrary inside DllMain runs under
        // the loader lock and fails with ERROR_DLL_INIT_FAILED. The hook proc
        // runs right after and performs the work outside the lock.
    }
    return TRUE;
}
