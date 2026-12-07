// rdinject3.cpp - window-hook injector with retry + module verification.
// Mirrors RenderProHook::InjectWindowHook so results match the shipped code.
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>

static DWORD g_pid = 0;
static int g_posted = 0;

static BOOL CALLBACK EnumProc(HWND hwnd, LPARAM)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == g_pid)
    {
        if (PostMessageW(hwnd, WM_NULL, 0, 0))
            g_posted++;
    }
    return TRUE;
}

static bool ModuleLoaded(DWORD pid, const wchar_t *name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W me;
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me))
    {
        do
        {
            if (_wcsicmp(me.szModule, name) == 0)
            {
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 3)
    {
        wprintf(L"usage: rdinject3 <pid> <hookdll>\n");
        return 64;
    }
    g_pid = (DWORD)_wtoi(argv[1]);

    HMODULE hmod = LoadLibraryW(argv[2]);
    if (!hmod)
    {
        wprintf(L"LoadLibrary failed %lu\n", GetLastError());
        return 1;
    }
    HOOKPROC proc = (HOOKPROC)GetProcAddress(hmod, "RDGetMsgProc");
    if (!proc)
    {
        wprintf(L"GetProcAddress failed %lu\n", GetLastError());
        return 2;
    }
    HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, proc, hmod, 0);
    if (!hook)
    {
        wprintf(L"SetWindowsHookEx failed %lu\n", GetLastError());
        return 3;
    }

    bool loaded = false;
    for (int round = 0; round < 40; round++)
    {
        EnumWindows(EnumProc, 0);
        if (ModuleLoaded(g_pid, L"rdhook64.dll") || ModuleLoaded(g_pid, L"system_load.dll") || ModuleLoaded(g_pid, L"renderdoc.dll"))
        {
            loaded = true;
            wprintf(L"module detected at round %d\n", round);
            break;
        }
        Sleep(300);
    }

    UnhookWindowsHookEx(hook);
    wprintf(L"posted=%d loaded=%s\n", g_posted, loaded ? L"YES" : L"NO");
    return loaded ? 0 : 4;
}
