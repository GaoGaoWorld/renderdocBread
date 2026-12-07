/******************************************************************************
 * The MIT License (MIT)
 *
 * Copyright (c) 2015-2026 Baldur Karlsson
 * Copyright (c) 2014 Crytek
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 ******************************************************************************/

// win32_libentry.cpp : Defines the entry point for the DLL
#include <tchar.h>
#include <windows.h>
#include "common/common.h"
#include "core/core.h"
#include "core/settings.h"
#include "hooks/hooks.h"
#include "strings/string_utils.h"
#include "bread_inject_status.h"
#include "win32_inject_shared.h"

#include <iostream>

RDOC_CONFIG(bool, Debug_OpenConsole, false,
            "Open a diagnostic console window when injected into a target process. Off by default: "
            "a console window inside a game is both intrusive and trivially detectable. Logs are "
            "written to the capture log file; set BREAD_DEBUG_CONSOLE=1 to opt in.");

static bool OpenConsole()
{
  if(AllocConsole())
  {
    freopen("CONOUT$", "w", stdout);
    SetConsoleTitle(L"Bread Diagnostics");
    SetConsoleTextAttribute(GetStdHandle(STD_OUTPUT_HANDLE),
                            FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_RED);

    // Enable text selection (right-click copy) in the console window
    HANDLE hStdIn = GetStdHandle(STD_INPUT_HANDLE);
    DWORD consoleMode = 0;
    if(GetConsoleMode(hStdIn, &consoleMode))
    {
      consoleMode |= ENABLE_QUICK_EDIT_MODE | ENABLE_EXTENDED_FLAGS;
      SetConsoleMode(hStdIn, consoleMode);
    }

    std::cout << "[Bread] diagnostics console ready" << std::endl;
    return true;
  }

  return false;
}

//static bool CloseConsole()
//{
//  HWND hwndConsole = GetConsoleWindow();
//  if(hwndConsole)
//  {
//    ShowWindow(hwndConsole, SW_HIDE);
//    FreeConsole();
//    std::cout << "Console closed and hidden." << std::endl;
//    return true;
//  }
//  std::cout << "No console window found." << std::endl;
//  return false;
//}

// Injection progress channel owned by the target process. Kept open for the process lifetime so
// the MCP host can read the last completed stage at any point (including after a stall).
static HANDLE g_breadStatusMapping = NULL;
static BreadStatusData *g_breadStatus = NULL;

static void OpenBreadStatus()
{
  if(g_breadStatus)
    return;
  g_breadStatus = BreadStatusOpen(GetCurrentProcessId(), &g_breadStatusMapping);
  if(g_breadStatus)
  {
    HMODULE selfModule = NULL;
    if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCWSTR)&OpenBreadStatus, &selfModule))
    {
      g_breadStatus->moduleBase = (uint64_t)(uintptr_t)selfModule;
    }
    else
    {
      g_breadStatus->moduleBase = (uint64_t)(uintptr_t)GetModuleHandleW(NULL);
    }
    InterlockedOr((volatile LONG *)&g_breadStatus->flags, BreadFlag_ModuleLoaded);
    BreadStatusStage(g_breadStatus, BreadStage_DllAttached, "capture module DllMain entered");
  }
}

static bool IsReplayProgramMarkerPresent()
{
  return LibraryHooks::Detect(STRINGIZE(RDOC_BASE_NAME) "__replay__marker") ||
         LibraryHooks::Detect("BreadCore__replay__marker");
}

static BOOL add_hooks()
{
  OpenBreadStatus();

  wchar_t curFile[512];
  GetModuleFileNameW(NULL, curFile, 512);

  rdcstr f = get_basename(strlower(StringFormat::Wide2UTF8(curFile)));

  // bail immediately if we're in a system process. We don't want to hook, log, anything -
  // this instance is being used for a shell extension.
  if(f == "dllhost.exe" || f == "explorer.exe")
  {
#if ENABLED(RDOC_RELEASE)
    OutputDebugStringA(
        "Detecting shell process! Disabling hooking in dllhost.exe or explorer.exe\n");
#endif
    return TRUE;
  }

  // search for an exported symbol with this name, typically BreadCore__replay__marker
  if(IsReplayProgramMarkerPresent())
  {
    RDCDEBUG("Not creating hooks - in replay app");

    RenderDoc::Inst().SetReplayApp(true);

    RenderDoc::Inst().Initialise();

    LibraryHooks::ReplayInitialise();

    return true;
  }

  HANDLE initMapping = NULL;
  RdcInjectInitData *initData = NULL;
  {
    char mappingName[128] = {0};
    FormatRdcInjectInitMappingName(GetCurrentProcessId(), mappingName, sizeof(mappingName));
    initMapping = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, mappingName);
    if(initMapping != NULL)
    {
      initData = (RdcInjectInitData *)MapViewOfFile(initMapping, FILE_MAP_READ | FILE_MAP_WRITE, 0,
                                                    0, sizeof(RdcInjectInitData));
      if(initData && initData->magic == RDC_INJECT_INIT_MAGIC &&
         initData->version == RDC_INJECT_INIT_VERSION)
      {
        RenderDoc::Inst().SetCaptureOptions(initData->opts);
        if(initData->capfile[0])
          RenderDoc::Inst().SetCaptureFileTemplate(initData->capfile);
        if(initData->debuglog[0])
          RENDERDOC_SetDebugLogFile(initData->debuglog);
        const uint32_t envCount = initData->envCount <= 32 ? initData->envCount : 32;
        for(uint32_t i = 0; i < envCount; i++)
        {
          if(initData->env[i].name[0])
          {
            EnvironmentModification mod;
            mod.name = initData->env[i].name;
            mod.value = initData->env[i].value;
            mod.mod = (EnvMod)initData->env[i].mod;
            mod.sep = (EnvSep)initData->env[i].sep;
            Process::RegisterEnvironmentModification(mod);
          }
        }
      }
      else
      {
        if(initData)
          UnmapViewOfFile(initData);
        initData = NULL;
        CloseHandle(initMapping);
        initMapping = NULL;
      }
    }
  }

  RenderDoc::Inst().Initialise();

  BreadStatusStage(g_breadStatus, BreadStage_ConfigLoaded, "runtime initialised");
  if(RenderDoc::Inst().GetTargetControlIdent() != 0)
  {
    BreadStatusStage(g_breadStatus, BreadStage_TargetControlReady, "target control listening");
  }
  else
  {
    BreadStatusStage(g_breadStatus, BreadStage_Failed,
                     "target control socket unavailable (ports occupied)", ERROR_PORT_UNREACHABLE);
  }

  if(initData)
  {
    InterlockedExchange(&initData->targetIdent, (LONG)RenderDoc::Inst().GetTargetControlIdent());
    InterlockedExchange(&initData->ready, 1);
    UnmapViewOfFile(initData);
    initData = NULL;
  }
  if(initMapping)
  {
    CloseHandle(initMapping);
    initMapping = NULL;
  }

  // Open the console only when explicitly requested. A console window attached to a game is a
  // visible injection artifact and frequently freezes render-thread creation while the window
  // waits for input; the durable log is always the primary diagnostic channel.
  // A console window attached to a game is a visible injection artifact and frequently freezes
  // render-thread creation while the window waits for input. It is never opened from a persisted
  // setting: only an explicit BREAD_DEBUG_CONSOLE=1 opt-in creates it for local diagnosis.
  const char *consoleOverride = getenv("BREAD_DEBUG_CONSOLE");
  const bool forceConsole = consoleOverride && consoleOverride[0] && strcmp(consoleOverride, "0") != 0;
  if(forceConsole)
    OpenConsole();

  RDCLOG("Loading into %ls", curFile);

  LibraryHooks::RegisterHooks();

  BreadStatusStage(g_breadStatus, BreadStage_HooksRegistered, "graphics library hooks armed");

  return TRUE;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
  if(ul_reason_for_call == DLL_PROCESS_ATTACH)
  {
    bool isReplayApp = IsReplayProgramMarkerPresent();

    BOOL ret = add_hooks();
    SetLastError(0);

    if(!isReplayApp)
      std::cout << "[Bread] module attach " << (ret ? "ok" : "failed") << std::endl;

    return ret;
  }

  return TRUE;
}
