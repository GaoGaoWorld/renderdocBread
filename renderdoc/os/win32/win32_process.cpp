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

// must be separate so that it's included first and not sorted by clang-format
#include <windows.h>

#include <Psapi.h>
#include <tchar.h>
#include <tlhelp32.h>
#include "common/formatting.h"
#include "core/core.h"
#include "core/settings.h"
#include "os/os_specific.h"
#include "strings/string_utils.h"

#include <iostream>

RDOC_CONFIG(rdcstr, Inject_CustomDLLPath, "",
            "Custom module path to load in place of the default BreadCapture.dll. "
            "Leave empty to use the default. The DLL must match the target process architecture.");
RDOC_CONFIG(rdcstr, Inject_Method, "auto",
            "Module load method: auto, remote thread, "
            "nt_create_thread_ex, rtl_create_user_thread, queue_user_apc, early_bird_apc, or "
            "existing thread context (suspend a thread, redirect its instruction pointer).");
RDOC_CONFIG(rdcstr, Inject_GlobalHookMode, "auto",
            "Global hook mode: auto (try appinit then window_hook), appinit, window_hook, or "
            "window_hook_getmessage.");
#include "bread_inject_status.h"
#include "win32_inject_shared.h"
#include "win32_pe_parse.h"

#include <string>
#include <api/replay/renderdoc_replay.h>

static rdcarray<EnvironmentModification> &GetEnvModifications()
{
  static rdcarray<EnvironmentModification> envCallbacks;
  return envCallbacks;
}

struct InsensitiveComparison
{
  bool operator()(const rdcstr &a, const rdcstr &b) const { return strlower(a) < strlower(b); }
};

typedef std::map<rdcstr, rdcstr, InsensitiveComparison> EnvMap;

static EnvMap EnvStringToEnvMap(const wchar_t *envstring)
{
  EnvMap ret;

  const wchar_t *e = envstring;

  while(*e)
  {
    const wchar_t *equals = wcschr(e, L'=');

    rdcstr name = StringFormat::Wide2UTF8(rdcwstr(e, equals - e));
    rdcstr value = StringFormat::Wide2UTF8(equals + 1);

    ret[name] = value;

    // jump to \0 and past it
    e += wcslen(e) + 1;
  }

  return ret;
}

void Process::RegisterEnvironmentModification(const EnvironmentModification &modif)
{
  GetEnvModifications().push_back(modif);
}

static void ApplyEnvModifications(EnvMap &envValues,
                                  const rdcarray<EnvironmentModification> &modifications,
                                  bool setToSystem)
{
  for(size_t i = 0; i < modifications.size(); i++)
  {
    const EnvironmentModification &m = modifications[i];

    rdcstr value;

    auto it = envValues.find(m.name);
    if(it != envValues.end())
      value = it->second;

    switch(m.mod)
    {
      case EnvMod::Set: value = m.value.c_str(); break;
      case EnvMod::Append:
      {
        if(!value.empty())
        {
          if(m.sep == EnvSep::Platform || m.sep == EnvSep::SemiColon)
            value += ";";
          else if(m.sep == EnvSep::Colon)
            value += ":";
        }
        value += m.value.c_str();
        break;
      }
      case EnvMod::Prepend:
      {
        if(!value.empty())
        {
          rdcstr prep = m.value;
          if(m.sep == EnvSep::Platform || m.sep == EnvSep::SemiColon)
            prep += ";";
          else if(m.sep == EnvSep::Colon)
            prep += ":";
          value = prep + value;
        }
        else
        {
          value = m.value.c_str();
        }
        break;
      }
    }

    envValues[m.name] = value;

    if(setToSystem)
      SetEnvironmentVariableW(StringFormat::UTF82Wide(m.name).c_str(),
                              StringFormat::UTF82Wide(value).c_str());
  }
}

// on windows we apply environment changes here, after process initialisation
// but before any real work (in RenderDoc::Initialise) so that we support
// loading the module into processes we did not start (ie did not control the
// starting environment for), or even the application loading the dll itself
// without any interaction with our replay app.
void Process::ApplyEnvironmentModification()
{
  // turn environment string to a UTF-8 map
  LPWCH envStrings = GetEnvironmentStringsW();
  EnvMap envValues = EnvStringToEnvMap(envStrings);
  FreeEnvironmentStringsW(envStrings);
  rdcarray<EnvironmentModification> &modifications = GetEnvModifications();

  ApplyEnvModifications(envValues, modifications, true);

  // these have been applied to the current process
  modifications.clear();
}

rdcstr Process::GetEnvVariable(const rdcstr &name)
{
  const rdcwstr wideName = StringFormat::UTF82Wide(name);
  DWORD len = GetEnvironmentVariableW(wideName.c_str(), NULL, 0);
  while(len > 0)
  {
    rdcarray<wchar_t> value;
    value.resize(len);
    const DWORD copied = GetEnvironmentVariableW(wideName.c_str(), value.data(), len);
    if(copied == 0)
      break;
    // The environment can grow between the size query and the read. Retry with the new size
    // instead of converting truncated or uninitialized data.
    if(copied >= len)
    {
      len = copied;
      continue;
    }
    rdcstr ret = StringFormat::Wide2UTF8(value.data());
    ret.trim();
    return ret;
  }
  return rdcstr();
}

uint64_t Process::GetMemoryUsage()
{
  HANDLE proc = GetCurrentProcess();

  if(proc == NULL)
  {
    RDCERR("Couldn't open process: %d", GetLastError());
    return 0;
  }

  PROCESS_MEMORY_COUNTERS memInfo = {};

  uint64_t ret = 0;

  if(GetProcessMemoryInfo(proc, &memInfo, sizeof(memInfo)))
  {
    ret = memInfo.WorkingSetSize;
  }
  else
  {
    RDCERR("Couldn't get process memory info: %d", GetLastError());
  }

  return ret;
}

// helpers for various shims and dlls etc, not part of the public API
extern "C" __declspec(dllexport) void __cdecl INTERNAL_GetTargetControlIdent(uint32_t *ident)
{
  if(ident)
    *ident = RenderDoc::Inst().GetTargetControlIdent();
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_SetCaptureOptions(CaptureOptions *opts)
{
  if(opts)
    RenderDoc::Inst().SetCaptureOptions(*opts);
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_SetCaptureFile(const char *capfile)
{
  if(capfile)
    RenderDoc::Inst().SetCaptureFileTemplate(capfile);
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_SetDebugLogFile(const char *logfile)
{
  RENDERDOC_SetDebugLogFile(logfile ? logfile : rdcstr());
}

static EnvironmentModification tempEnvMod;

extern "C" __declspec(dllexport) void __cdecl INTERNAL_EnvModName(const char *name)
{
  if(name)
    tempEnvMod.name = name;
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_EnvModValue(const char *value)
{
  if(value)
    tempEnvMod.value = value;
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_EnvSep(EnvSep *sep)
{
  if(sep)
    tempEnvMod.sep = *sep;
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_EnvMod(EnvMod *mod)
{
  if(mod)
  {
    tempEnvMod.mod = *mod;
    Process::RegisterEnvironmentModification(tempEnvMod);
  }
}

extern "C" __declspec(dllexport) void __cdecl INTERNAL_ApplyEnvMods(void *ignored)
{
  Process::ApplyEnvironmentModification();
}

typedef LONG(NTAPI *pNtCreateThreadEx)(PHANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
                                       LPVOID ObjectAttributes, HANDLE ProcessHandle,
                                       LPTHREAD_START_ROUTINE StartRoutine, LPVOID Argument,
                                       ULONG CreateFlags, SIZE_T ZeroBits, SIZE_T StackSize,
                                       SIZE_T MaximumStackSize, LPVOID AttributeList);

// Enable debug privilege once per loader process. Without it, protected/elevated targets refuse
// with ERROR_ACCESS_DENIED even when the account is an administrator and the token is elevated.
static void EnableDebugPrivilegeOnce()
{
  static bool attempted = false;
  if(attempted)
    return;
  attempted = true;

  HANDLE token = NULL;
  if(!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    return;

  LUID luid = {};
  if(LookupPrivilegeValueW(NULL, SE_DEBUG_NAME, &luid))
  {
    TOKEN_PRIVILEGES privileges = {};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = luid;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges), NULL, NULL);
  }
  CloseHandle(token);
}

struct ScopedInjectInitMapping
{
  HANDLE mapping = NULL;
  RdcInjectInitData *data = NULL;

  bool Create(DWORD pid, const rdcstr &capturefile, const rdcstr &debugLogfile,
              const CaptureOptions &opts, const rdcarray<EnvironmentModification> &env)
  {
    char mappingName[128] = {0};
    FormatRdcInjectInitMappingName(pid, mappingName, sizeof(mappingName));
    mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                 sizeof(RdcInjectInitData), mappingName);
    if(!mapping)
      return false;

    data = (RdcInjectInitData *)MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                                              sizeof(RdcInjectInitData));
    if(!data)
    {
      CloseHandle(mapping);
      mapping = NULL;
      return false;
    }

    memset(data, 0, sizeof(RdcInjectInitData));
    data->magic = RDC_INJECT_INIT_MAGIC;
    data->version = RDC_INJECT_INIT_VERSION;
    data->opts = opts;
    if(!capturefile.empty())
      strncpy_s(data->capfile, capturefile.c_str(), _TRUNCATE);
    if(!debugLogfile.empty())
      strncpy_s(data->debuglog, debugLogfile.c_str(), _TRUNCATE);

    uint32_t count = 0;
    for(const EnvironmentModification &e : env)
    {
      if(count >= 32)
        break;
      rdcstr trimmed = e.name.trimmed();
      if(trimmed.empty())
        continue;
      strncpy_s(data->env[count].name, trimmed.c_str(), _TRUNCATE);
      strncpy_s(data->env[count].value, e.value.c_str(), _TRUNCATE);
      data->env[count].mod = (uint32_t)e.mod;
      data->env[count].sep = (uint32_t)e.sep;
      count++;
    }
    data->envCount = count;
    return true;
  }

  ~ScopedInjectInitMapping()
  {
    if(data)
      UnmapViewOfFile(data);
    if(mapping)
      CloseHandle(mapping);
  }
};

uintptr_t FindRemoteDLL(DWORD pid, rdcstr libName);

static bool InjectDLLWithMethod(HANDLE hProcess, DWORD pid, HANDLE hPrimaryThread,
                                const rdcwstr &libName, const rdcstr &method,
                                DWORD &outLastError, rdcstr &outMethodUsed,
                                void **outDeferredRemoteMem = NULL,
                                BreadStatusData *injectStatus = NULL)
{
  outLastError = 0;
  if(outDeferredRemoteMem)
    *outDeferredRemoteMem = NULL;

  BreadStatusStage(injectStatus, BreadStage_InjectorStart, "resolving injection primitives");

  wchar_t dllPath[MAX_PATH + 1] = {0};
  wcscpy_s(dllPath, libName.c_str());

  static HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
  if(kernel32 == NULL)
  {
    outLastError = GetLastError();
    RDCERR("Couldn't get handle for kernel32.dll");
    BreadStatusStage(injectStatus, BreadStage_Failed, "kernel32 unavailable", outLastError);
    return false;
  }

  LPTHREAD_START_ROUTINE loadLibW = (LPTHREAD_START_ROUTINE)GetProcAddress(kernel32, "LoadLibraryW");
  if(loadLibW == NULL)
  {
    outLastError = GetLastError();
    RDCERR("Couldn't resolve LoadLibraryW");
    BreadStatusStage(injectStatus, BreadStage_Failed, "LoadLibraryW unresolved", outLastError);
    return false;
  }

  void *remoteMem =
      VirtualAllocEx(hProcess, NULL, sizeof(dllPath), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if(!remoteMem)
  {
    outLastError = GetLastError();
    RDCERR("Couldn't allocate remote memory for DLL '%ls': %u", libName.c_str(), outLastError);
    BreadStatusStage(injectStatus, BreadStage_Failed, "VirtualAllocEx failed", outLastError);
    return false;
  }

  BreadStatusStage(injectStatus, BreadStage_RemoteMemoryAllocated, "remote argument page allocated");

  if(!WriteProcessMemory(hProcess, remoteMem, (void *)dllPath, sizeof(dllPath), NULL))
  {
    outLastError = GetLastError();
    RDCERR("Couldn't write remote memory %p with dllPath '%ls': %u", remoteMem, dllPath,
           outLastError);
    BreadStatusStage(injectStatus, BreadStage_Failed, "WriteProcessMemory failed", outLastError);
    VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
    return false;
  }

  BreadStatusStage(injectStatus, BreadStage_RemoteMemoryWritten, "module path written");

  rdcstr normalized = strlower(method);
  if(normalized.empty() || normalized == "auto")
    normalized = "create_remote_thread";

  // Thread execution hijack ("劫持"): suspend an existing thread, point its instruction pointer at a
  // small stub that calls LoadLibraryW, then let the stub restore the original register/stack/RIP
  // state. No new thread is created, so thread-creation callbacks and CreateRemoteThread watches
  // never fire.
  if(normalized == "thread_hijack")
  {
    outMethodUsed = "thread_hijack";

    HANDLE hThread = hPrimaryThread;
    bool ownThread = false;
    if(hThread == NULL)
    {
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if(snap != INVALID_HANDLE_VALUE)
      {
        THREADENTRY32 te = {};
        te.dwSize = sizeof(te);
        if(Thread32First(snap, &te))
        {
          do
          {
            if(te.th32OwnerProcessID == pid && te.th32ThreadID != GetCurrentThreadId())
            {
              hThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT |
                                       THREAD_QUERY_INFORMATION,
                                   FALSE, te.th32ThreadID);
              if(hThread)
              {
                ownThread = true;
                break;
              }
            }
          } while(Thread32Next(snap, &te));
        }
        CloseHandle(snap);
      }
    }

    if(hThread == NULL)
    {
      outLastError = GetLastError();
      BreadStatusStage(injectStatus, BreadStage_Failed, "thread hijack: no thread available",
                       outLastError);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    if(SuspendThread(hThread) == (DWORD)-1)
    {
      outLastError = GetLastError();
      BreadStatusStage(injectStatus, BreadStage_Failed, "thread hijack: SuspendThread failed",
                       outLastError);
      if(ownThread)
        CloseHandle(hThread);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    CONTEXT original = {};
    original.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if(!GetThreadContext(hThread, &original))
    {
      outLastError = GetLastError();
      ResumeThread(hThread);
      BreadStatusStage(injectStatus, BreadStage_Failed, "thread hijack: GetThreadContext failed",
                       outLastError);
      if(ownThread)
        CloseHandle(hThread);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    BreadStatusStage(injectStatus, BreadStage_RemoteCallQueued,
                     "thread hijack: thread suspended");

    void *remoteCode = VirtualAllocEx(hProcess, NULL, 128, MEM_COMMIT | MEM_RESERVE,
                                      PAGE_EXECUTE_READWRITE);
    if(remoteCode == NULL)
    {
      outLastError = GetLastError();
      ResumeThread(hThread);
      BreadStatusStage(injectStatus, BreadStage_Failed, "thread hijack: VirtualAllocEx failed",
                       outLastError);
      if(ownThread)
        CloseHandle(hThread);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    BYTE code[128] = {};
    SIZE_T codeLen = 0;
    const uint64_t remotePath = (uint64_t)(uintptr_t)remoteMem;
    const uint64_t loadLib = (uint64_t)(uintptr_t)loadLibW;

#if ENABLED(RDOC_X64)
    const uint64_t originalRip = (uint64_t)original.Rip;
    const uint64_t originalRsp = (uint64_t)original.Rsp;
    const BYTE stub[] = {
        0x9C,                                            // pushfq
        0x50,                                            // push rax
        0x51,                                            // push rcx
        0x52,                                            // push rdx
        0x41, 0x50,                                      // push r8
        0x41, 0x51,                                      // push r9
        0x41, 0x52,                                      // push r10
        0x41, 0x53,                                      // push r11
        0x48, 0x83, 0xEC, 0x28,                          // sub rsp, 0x28 (shadow + align)
        0x48, 0xB9, 0, 0, 0, 0, 0, 0, 0, 0,              // mov rcx, <remotePath>
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,              // mov rax, <LoadLibraryW>
        0xFF, 0xD0,                                      // call rax
        0x48, 0x83, 0xC4, 0x28,                          // add rsp, 0x28
        0x41, 0x5B,                                      // pop r11
        0x41, 0x5A,                                      // pop r10
        0x41, 0x59,                                      // pop r9
        0x41, 0x58,                                      // pop r8
        0x5A,                                            // pop rdx
        0x59,                                            // pop rcx
        0x58,                                            // pop rax
        0x9D,                                            // popfq
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,              // mov rax, <originalRip>
        0xFF, 0xE0                                       // jmp rax
    };
    memcpy(code, stub, sizeof(stub));
    memcpy(code + 18, &remotePath, sizeof(uint64_t));
    memcpy(code + 28, &loadLib, sizeof(uint64_t));
    memcpy(code + 56, &originalRip, sizeof(uint64_t));
    codeLen = sizeof(stub);
#else
    const uint32_t originalEip = (uint32_t)original.Eip;
    const BYTE stub[] = {
        0x60,                                            // pushad
        0x68, 0, 0, 0, 0,                                // push <remotePath>
        0xB8, 0, 0, 0, 0,                                // mov eax, <LoadLibraryW>
        0xFF, 0xD0,                                      // call eax
        0x61,                                            // popad
        0x68, 0, 0, 0, 0,                                // push <originalEip>
        0xC3                                             // ret
    };
    memcpy(code, stub, sizeof(stub));
    memcpy(code + 2, &remotePath, sizeof(uint32_t));
    memcpy(code + 7, &loadLib, sizeof(uint32_t));
    memcpy(code + 15, &originalEip, sizeof(uint32_t));
    codeLen = sizeof(stub);
#endif

    if(!WriteProcessMemory(hProcess, remoteCode, code, codeLen, NULL))
    {
      outLastError = GetLastError();
      ResumeThread(hThread);
      BreadStatusStage(injectStatus, BreadStage_Failed,
                       "thread hijack: writing stub failed", outLastError);
      if(ownThread)
        CloseHandle(hThread);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      VirtualFreeEx(hProcess, remoteCode, 0, MEM_RELEASE);
      return false;
    }

    CONTEXT hijacked = original;
#if ENABLED(RDOC_X64)
    hijacked.Rip = (DWORD64)(uintptr_t)remoteCode;
    // Preserve the original stack so the stub's epilogue lands on the untouched frame.
    hijacked.Rsp = (DWORD64)originalRsp;
#else
    hijacked.Eip = (DWORD)(uintptr_t)remoteCode;
#endif

    if(!SetThreadContext(hThread, &hijacked))
    {
      outLastError = GetLastError();
      ResumeThread(hThread);
      BreadStatusStage(injectStatus, BreadStage_Failed,
                       "thread hijack: SetThreadContext failed", outLastError);
      if(ownThread)
        CloseHandle(hThread);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      VirtualFreeEx(hProcess, remoteCode, 0, MEM_RELEASE);
      return false;
    }

    ResumeThread(hThread);
    // For a CREATE_SUSPENDED launch the process-wide suspend count is still one: the stub only
    // runs after the launch path's own resume. Keep the hijack self-contained by consuming it here.
    if(hPrimaryThread != NULL)
      ResumeThread(hThread);

    wchar_t moduleName[MAX_PATH] = {0};
    const wchar_t *base = wcsrchr(dllPath, L'\\');
    wcscpy_s(moduleName, base ? base + 1 : dllPath);

    bool loaded = false;
    for(int attempt = 0; attempt < 200; attempt++)
    {
      if(FindRemoteDLL(pid, StringFormat::Wide2UTF8(moduleName)) != 0)
      {
        loaded = true;
        break;
      }
      if(WaitForSingleObject(hProcess, 0) == WAIT_OBJECT_0)
        break;
      Sleep(50);
    }

    if(!loaded)
    {
      outLastError = ERROR_TIMEOUT;
      // Restore the exact pre-hijack context when the module never reported. If the target is
      // already gone the calls fail harmlessly.
      if(SuspendThread(hThread) != (DWORD)-1)
      {
        SetThreadContext(hThread, &original);
        ResumeThread(hThread);
        if(hPrimaryThread != NULL)
          ResumeThread(hThread);
      }
      BreadStatusStage(injectStatus, BreadStage_Failed,
                       "thread hijack: module did not load (stub may be blocked in DllMain)",
                       outLastError);
      if(ownThread)
        CloseHandle(hThread);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      VirtualFreeEx(hProcess, remoteCode, 0, MEM_RELEASE);
      return false;
    }

    BreadStatusStage(injectStatus, BreadStage_RemoteCallReturned, "thread hijack: module loaded");
    if(ownThread)
      CloseHandle(hThread);
    // Keep the argument page alive: the hijacked thread may still be inside LoadLibraryW/DllMain.
    // Deliberately keep the stub page mapped: the hijacked thread may still be unwinding it.
    return true;
  }

  if(normalized == "queue_user_apc" || normalized == "early_bird_apc")
  {
    typedef LONG(NTAPI * pNtQueueApcThread)(HANDLE ThreadHandle, PVOID ApcRoutine,
                                            PVOID ApcArgument1, PVOID ApcArgument2,
                                            PVOID ApcArgument3);
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    pNtQueueApcThread ntQueueApc =
        (normalized == "early_bird_apc" && ntdll)
            ? (pNtQueueApcThread)GetProcAddress(ntdll, "NtQueueApcThread")
            : NULL;

    outMethodUsed = normalized;
    bool queued = false;
    if(hPrimaryThread != NULL)
    {
      if(ntQueueApc != NULL)
      {
        LONG status = ntQueueApc(hPrimaryThread, (PVOID)loadLibW, remoteMem, NULL, NULL);
        if(status == 0)
        {
          queued = true;
        }
        else
        {
          RDCWARN("NtQueueApcThread on primary thread returned NTSTATUS 0x%08x; falling back to "
                  "QueueUserAPC",
                  (unsigned int)status);
        }
      }
      if(!queued && QueueUserAPC((PAPCFUNC)loadLibW, hPrimaryThread, (ULONG_PTR)remoteMem) != 0)
      {
        queued = true;
      }
      else if(!queued)
      {
        outLastError = GetLastError();
        RDCERR("QueueUserAPC on primary thread failed: %u", outLastError);
      }
    }
    else
    {
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if(snap != INVALID_HANDLE_VALUE)
      {
        THREADENTRY32 te = {};
        te.dwSize = sizeof(te);
        if(Thread32First(snap, &te))
        {
          do
          {
            if(te.th32OwnerProcessID == pid)
            {
              HANDLE th = OpenThread(THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
              if(th)
              {
                if(ntQueueApc != NULL &&
                   ntQueueApc(th, (PVOID)loadLibW, remoteMem, NULL, NULL) == 0)
                  queued = true;
                else if(QueueUserAPC((PAPCFUNC)loadLibW, th, (ULONG_PTR)remoteMem) != 0)
                  queued = true;
                CloseHandle(th);
              }
            }
          } while(Thread32Next(snap, &te));
        }
        CloseHandle(snap);
      }
      if(!queued)
        outLastError = GetLastError();
    }

    if(!queued)
    {
      BreadStatusStage(injectStatus, BreadStage_Failed, "APC queue failed", outLastError);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    BreadStatusStage(injectStatus, BreadStage_RemoteCallQueued, "APC queued");
    if(outDeferredRemoteMem)
      *outDeferredRemoteMem = remoteMem;
    return true;
  }

  if(normalized == "rtl_create_user_thread")
  {
    typedef LONG(NTAPI * pRtlCreateUserThread)(
        HANDLE ProcessHandle, PSECURITY_DESCRIPTOR SecurityDescriptor, BOOLEAN CreateSuspended,
        ULONG StackZeroBits, SIZE_T StackReserved, SIZE_T StackCommit, PVOID StartAddress,
        PVOID StartParameter, PHANDLE ThreadHandle, PVOID ClientId);

    outMethodUsed = "rtl_create_user_thread";
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    pRtlCreateUserThread rtlCreate =
        ntdll ? (pRtlCreateUserThread)GetProcAddress(ntdll, "RtlCreateUserThread") : NULL;
    if(rtlCreate == NULL)
    {
      outLastError = ERROR_PROC_NOT_FOUND;
      RDCERR("RtlCreateUserThread unavailable in ntdll.dll");
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    HANDLE hThread = NULL;
    LONG status = rtlCreate(hProcess, NULL, FALSE, 0, 1024 * 1024U, 0, (PVOID)loadLibW, remoteMem,
                            &hThread, NULL);
    if(status == 0 && hThread != NULL)
    {
      BreadStatusStage(injectStatus, BreadStage_RemoteCallQueued, "RtlCreateUserThread created");
      WaitForSingleObject(hThread, 15000);
      CloseHandle(hThread);
      BreadStatusStage(injectStatus, BreadStage_RemoteCallReturned, "RtlCreateUserThread returned");
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return true;
    }
    else
    {
      outLastError = (DWORD)status;
      RDCERR("RtlCreateUserThread failed with NTSTATUS 0x%08x", (unsigned int)status);
      BreadStatusStage(injectStatus, BreadStage_Failed, "RtlCreateUserThread failed", outLastError);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }
  }

  if(normalized == "nt_create_thread_ex")
  {
    outMethodUsed = "nt_create_thread_ex";
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    pNtCreateThreadEx ntCreate =
        ntdll ? (pNtCreateThreadEx)GetProcAddress(ntdll, "NtCreateThreadEx") : NULL;
    if(ntCreate == NULL)
    {
      outLastError = ERROR_PROC_NOT_FOUND;
      RDCERR("NtCreateThreadEx unavailable in ntdll.dll");
      BreadStatusStage(injectStatus, BreadStage_Failed, "NtCreateThreadEx unresolved", outLastError);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }

    HANDLE hThread = NULL;
    LONG ntstatus = ntCreate(&hThread, THREAD_ALL_ACCESS, NULL, hProcess, loadLibW, remoteMem, 0, 0,
                             1024 * 1024U, 0, NULL);
    if(ntstatus == 0 && hThread != NULL)
    {
      BreadStatusStage(injectStatus, BreadStage_RemoteCallQueued, "NtCreateThreadEx created");
      WaitForSingleObject(hThread, 15000);
      CloseHandle(hThread);
      BreadStatusStage(injectStatus, BreadStage_RemoteCallReturned, "NtCreateThreadEx returned");
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return true;
    }
    else
    {
      outLastError = (DWORD)ntstatus;
      RDCERR("NtCreateThreadEx failed with NTSTATUS 0x%08x", (unsigned int)ntstatus);
      BreadStatusStage(injectStatus, BreadStage_Failed, "NtCreateThreadEx failed", outLastError);
      VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
      return false;
    }
  }

  outMethodUsed = "create_remote_thread";
  HANDLE hThread = CreateRemoteThread(hProcess, NULL, 1024 * 1024U, loadLibW, remoteMem, 0, NULL);
  if(hThread)
  {
    BreadStatusStage(injectStatus, BreadStage_RemoteCallQueued, "CreateRemoteThread created");
    WaitForSingleObject(hThread, 15000);
    CloseHandle(hThread);
    BreadStatusStage(injectStatus, BreadStage_RemoteCallReturned, "CreateRemoteThread returned");
    VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
    return true;
  }

  outLastError = GetLastError();
  RDCERR("Couldn't create remote thread for LoadLibraryW: %u", outLastError);
  BreadStatusStage(injectStatus, BreadStage_Failed, "CreateRemoteThread failed", outLastError);
  VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
  return false;
}

void InjectDLL(HANDLE hProcess, rdcwstr libName)
{
  DWORD err = 0;
  rdcstr used;
  InjectDLLWithMethod(hProcess, GetProcessId(hProcess), NULL, libName, "create_remote_thread", err,
                      used, NULL);
}

uintptr_t FindRemoteDLL(DWORD pid, rdcstr libName)
{
  HANDLE hModuleSnap = INVALID_HANDLE_VALUE;

  rdcwstr wlibName = StringFormat::UTF82Wide(strlower(libName));

  // up to 10 retries
  for(int i = 0; i < 10; i++)
  {
    hModuleSnap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);

    if(hModuleSnap == INVALID_HANDLE_VALUE)
    {
      DWORD err = GetLastError();

      RDCWARN("CreateToolhelp32Snapshot(%u) -> 0x%08x", pid, err);

      // retry if error is ERROR_BAD_LENGTH
      if(err == ERROR_BAD_LENGTH)
        continue;
    }

    // didn't retry, or succeeded
    break;
  }

  if(hModuleSnap == INVALID_HANDLE_VALUE)
  {
    RDCERR("Couldn't create toolhelp dump of modules in process %u", pid);
    return 0;
  }

  MODULEENTRY32 me32;
  RDCEraseEl(me32);
  me32.dwSize = sizeof(MODULEENTRY32);

  BOOL success = Module32First(hModuleSnap, &me32);

  if(success == FALSE)
  {
    DWORD err = GetLastError();

    RDCERR("Couldn't get first module in process %u: 0x%08x", pid, err);
    CloseHandle(hModuleSnap);
    return 0;
  }

  uintptr_t ret = 0;

  int numModules = 0;

  do
  {
    wchar_t modnameLower[MAX_MODULE_NAME32 + 1];
    RDCEraseEl(modnameLower);
    wcsncpy_s(modnameLower, me32.szModule, MAX_MODULE_NAME32);

    wchar_t *wc = &modnameLower[0];
    while(*wc)
    {
      *wc = towlower(*wc);
      wc++;
    }

    numModules++;

    if(wcsstr(modnameLower, wlibName.c_str()) == modnameLower)
    {
      ret = (uintptr_t)me32.modBaseAddr;
    }
  } while(ret == 0 && Module32Next(hModuleSnap, &me32));

  if(ret == 0)
  {
    HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);

    DWORD exitCode = 0;

    if(h)
      GetExitCodeProcess(h, &exitCode);

    if(h == NULL || exitCode != STILL_ACTIVE)
    {
      RDCERR(
          "Error injecting into remote process with PID %u which is no longer available.\n"
          "Possibly the process has crashed during early startup, or is missing DLLs to run?",
          pid);
    }
    else
    {
      RDCERR("Couldn't find module '%s' among %d modules", libName.c_str(), numModules);
    }

    if(h)
      CloseHandle(h);
  }

  CloseHandle(hModuleSnap);

  return ret;
}

void InjectFunctionCall(HANDLE hProcess, const wchar_t* dllPath, uintptr_t renderdoc_remote, const char *funcName,
                        void *data, const size_t dataLen)
{
  if(dataLen == 0)
  {
    RDCERR("Invalid function call injection attempt");
    return;
  }

  RDCDEBUG("Injecting call to %s", funcName);

  // Always resolve function RVA from the actual remote DLL file on disk, because the local DLL
  // (renderdoc.dll) and the remote DLL (system_load.dll) may have different export layouts
  // even in Development builds, due to RENDERDOC_NO_EXPORTS changing linker output.
  DWORD functionRVA = GetFunctionRVA(dllPath, funcName);
  if(functionRVA == 0)
    return;
  uintptr_t func_remote = renderdoc_remote + functionRVA;

  void *remoteMem = VirtualAllocEx(hProcess, NULL, dataLen, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
  SIZE_T numWritten;
  WriteProcessMemory(hProcess, remoteMem, data, dataLen, &numWritten);

  HANDLE hThread =
      CreateRemoteThread(hProcess, NULL, 0, (LPTHREAD_START_ROUTINE)func_remote, remoteMem, 0, NULL);
  WaitForSingleObject(hThread, INFINITE);

  ReadProcessMemory(hProcess, remoteMem, data, dataLen, &numWritten);

  CloseHandle(hThread);
  VirtualFreeEx(hProcess, remoteMem, 0, MEM_RELEASE);
}

static PROCESS_INFORMATION RunProcess(const rdcstr &app, const rdcstr &workingDir,
                                      const rdcstr &cmdLine,
                                      const rdcarray<EnvironmentModification> &env, bool internal,
                                      HANDLE *phChildStdOutput_Rd, HANDLE *phChildStdError_Rd,
                                      DWORD *outLaunchErr = NULL)
{
  PROCESS_INFORMATION pi;
  STARTUPINFO si;
  SECURITY_ATTRIBUTES pSec;
  SECURITY_ATTRIBUTES tSec;

  RDCEraseEl(pi);
  RDCEraseEl(si);
  RDCEraseEl(pSec);
  RDCEraseEl(tSec);

  si.cb = sizeof(si);

  pSec.nLength = sizeof(pSec);
  tSec.nLength = sizeof(tSec);

  rdcwstr workdir = L"";

  if(!workingDir.empty())
    workdir = StringFormat::UTF82Wide(workingDir);
  else
    workdir = StringFormat::UTF82Wide(get_dirname(app));

  wchar_t *paramsAlloc = NULL;

  rdcwstr wapp = StringFormat::UTF82Wide(app);

  // CreateProcessW can modify the params, need space.
  size_t len = wapp.length() + 10;

  rdcwstr wcmd = L"";

  if(!cmdLine.empty())
  {
    wcmd = StringFormat::UTF82Wide(cmdLine);
    len += wcmd.length();
  }

  paramsAlloc = new wchar_t[len];

  RDCEraseMem(paramsAlloc, len * sizeof(wchar_t));

  wcscpy_s(paramsAlloc, len, L"\"");
  wcscat_s(paramsAlloc, len, wapp.c_str());
  wcscat_s(paramsAlloc, len, L"\"");

  if(!cmdLine.empty())
  {
    wcscat_s(paramsAlloc, len, L" ");
    wcscat_s(paramsAlloc, len, wcmd.c_str());
  }

  bool inheritHandles = false;

  HANDLE hChildStdOutput_Wr = 0, hChildStdError_Wr = 0;
  if(phChildStdOutput_Rd)
  {
    RDCASSERT(phChildStdError_Rd);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    if(!CreatePipe(phChildStdOutput_Rd, &hChildStdOutput_Wr, &sa, 0))
      RDCERR("Could not create pipe to read stdout");
    if(!SetHandleInformation(*phChildStdOutput_Rd, HANDLE_FLAG_INHERIT, 0))
      RDCERR("Could not set pipe handle information");

    if(!CreatePipe(phChildStdError_Rd, &hChildStdError_Wr, &sa, 0))
      RDCERR("Could not create pipe to read stdout");
    if(!SetHandleInformation(*phChildStdError_Rd, HANDLE_FLAG_INHERIT, 0))
      RDCERR("Could not set pipe handle information");

    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = hChildStdOutput_Wr;
    si.hStdError = hChildStdError_Wr;

    // Need to inherit handles in CreateProcess for ReadFile to read stdout
    inheritHandles = true;
  }

  // if it's a utility launch, hide the command prompt window from showing
  if(phChildStdOutput_Rd || internal)
    si.dwFlags |= STARTF_USESHOWWINDOW;

  if(!internal)
    RDCLOG("Running process %s", app.c_str());

  // turn environment string to a UTF-8 map
  std::wstring envString;

  if(!env.empty())
  {
    LPWCH envStrings = GetEnvironmentStringsW();
    EnvMap envValues = EnvStringToEnvMap(envStrings);
    FreeEnvironmentStringsW(envStrings);

    ApplyEnvModifications(envValues, env, false);

    for(auto it = envValues.begin(); it != envValues.end(); ++it)
    {
      envString += StringFormat::UTF82Wide(it->first).c_str();
      envString += L"=";
      envString += StringFormat::UTF82Wide(it->second).c_str();
      envString.push_back(0);
    }
  }

  BOOL retValue = CreateProcessW(
      NULL, paramsAlloc, &pSec, &tSec, inheritHandles, CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
      envString.empty() ? NULL : (void *)envString.data(), workdir.c_str(), &si, &pi);

  DWORD err = GetLastError();
  if(outLaunchErr)
    *outLaunchErr = retValue ? 0 : err;

  if(phChildStdOutput_Rd)
  {
    CloseHandle(hChildStdOutput_Wr);
    CloseHandle(hChildStdError_Wr);
  }

  SAFE_DELETE_ARRAY(paramsAlloc);

  if(!retValue)
  {
    if(!internal)
      RDCWARN("Process %s could not be loaded (error %d).", app.c_str(), err);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    RDCEraseEl(pi);
  }

  return pi;
}

static bool FileExistsOnDisk(const rdcstr &path)
{
  if(path.empty())
    return false;
  DWORD attrs = GetFileAttributesW(StringFormat::UTF82Wide(path).c_str());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static rdcpair<RDResult, uint32_t> InjectIntoProcessInternal(
    uint32_t pid, HANDLE hPrimaryThread, const rdcarray<EnvironmentModification> &env,
    const rdcstr &capturefile, const CaptureOptions &opts, bool waitForExit, bool *resumedThread)
{
  if(resumedThread)
    *resumedThread = false;

  EnableDebugPrivilegeOnce();

  rdcwstr wcapturefile = StringFormat::UTF82Wide(capturefile);

  // Progress channel is created before OpenProcess so an access-denied attempt still leaves a
  // readable explanation for the MCP host instead of an opaque retry loop.
  BreadStatusData *injectStatus = BreadStatusCreate(pid, NULL);
  BreadStatusStage(injectStatus, BreadStage_InjectorStart, "opening target process");

  HANDLE hProcess =
      OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                      PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE,
                  FALSE, pid);

  if(hProcess == NULL)
  {
    DWORD err = GetLastError();
    BreadStatusStage(injectStatus, BreadStage_Failed, "OpenProcess failed", err);
    RDResult result;
    SET_ERROR_RESULT(
        result, ResultCode::InjectionFailed,
        "OpenProcess(pid=%u) failed (Win32 error %lu). %s", pid, (unsigned long)err,
        err == ERROR_ACCESS_DENIED
            ? "Access denied - target may be running as Administrator or protected."
            : "Target process may have already exited or is inaccessible.");
    return {result, 0};
  }

  BreadStatusStage(injectStatus, BreadStage_ProcessOpened, "target process opened");

  if(opts.delayForDebugger > 0)
  {
    RDCDEBUG("Waiting for debugger attach to %lu", pid);
    uint32_t timeout = 0;

    BOOL debuggerAttached = FALSE;

    while(!debuggerAttached)
    {
      CheckRemoteDebuggerPresent(hProcess, &debuggerAttached);

      Sleep(10);
      timeout += 10;

      if(timeout > opts.delayForDebugger * 1000)
        break;
    }

    if(debuggerAttached)
      RDCDEBUG("Debugger attach detected after %.2f s", float(timeout) / 1000.0f);
    else
      RDCDEBUG("Timed out waiting for debugger, gave up after %u s", opts.delayForDebugger);
  }

  RDCLOG("Injecting capture module into process %lu", pid);

  wchar_t renderdocPath[MAX_PATH] = {0};
  rdcstr customDLL = Inject_CustomDLLPath();
  if(!customDLL.empty())
  {
    rdcwstr wcustom = StringFormat::UTF82Wide(customDLL);
    wcsncpy_s(renderdocPath, wcustom.c_str(), MAX_PATH - 1);
    std::cout << "Using custom inject DLL: " << customDLL.c_str() << std::endl;
  }
  else
  {
    // Resolve beside the running injector executable. This is valid for BreadLaunch.exe,
    // qrenderdoc/BreadUltra and every relocated package layout, and does not depend on the
    // injector itself exporting the capture module's base name.
    GetModuleFileNameW(NULL, &renderdocPath[0], MAX_PATH - 1);
    wchar_t *lastSlash = wcsrchr(renderdocPath, L'\\');
    if(lastSlash)
      lastSlash[1] = 0;
    else
      renderdocPath[0] = 0;
    wcscat_s(renderdocPath, MAX_PATH, TEXT(REMOTE_DLL_NAME));
  }

  if(injectStatus)
  {
    char moduleName[64] = {0};
    WideCharToMultiByte(CP_UTF8, 0, renderdocPath, -1, moduleName, sizeof(moduleName) - 1, NULL, NULL);
    BreadStatusSetText(injectStatus->moduleName, sizeof(injectStatus->moduleName), moduleName);
  }

  wchar_t renderdocPathLower[MAX_PATH] = {0};
  memcpy(renderdocPathLower, renderdocPath, MAX_PATH * sizeof(wchar_t));
  for(size_t i = 0; i < MAX_PATH && renderdocPathLower[i]; i++)
  {
    // lowercase
    if(renderdocPathLower[i] >= 'A' && renderdocPathLower[i] <= 'Z')
      renderdocPathLower[i] = 'a' + char(renderdocPathLower[i] - 'A');

    // normalise paths
    if(renderdocPathLower[i] == '/')
      renderdocPathLower[i] = '\\';
  }

  BOOL isWow64 = FALSE;
  BOOL success = IsWow64Process(hProcess, &isWow64);

  if(!success)
  {
    DWORD err = GetLastError();
    RDResult result;
    SET_ERROR_RESULT(result, ResultCode::IncompatibleProcess,
                     "Couldn't determine bitness of process, err: %08x", err);
    CloseHandle(hProcess);
    return {result, 0};
  }

  bool capalt = false;

#if DISABLED(RDOC_X64)
  BOOL selfWow64 = FALSE;

  HANDLE hSelfProcess = GetCurrentProcess();

  // check to see if we're a WoW64 process
  success = IsWow64Process(hSelfProcess, &selfWow64);

  CloseHandle(hSelfProcess);

  if(!success)
  {
    DWORD err = GetLastError();
    RDResult result;
    SET_ERROR_RESULT(result, ResultCode::IncompatibleProcess,
                     "Couldn't determine bitness of self, err: %08x", err);
    CloseHandle(hProcess);
    return {result, 0};
  }

  // we know we're 32-bit, so if the target process is not wow64
  // and we are, it's 64-bit. If we're both not wow64 then we're
  // running on 32-bit windows, and if we're both wow64 then we're
  // both 32-bit on 64-bit windows.
  //
  // We don't support capturing 64-bit programs from a 32-bit install
  // because it's pointless - a 64-bit install will work for all in
  // that case. But we do want to handle the case of:
  // 64-bit renderdoc -> 32-bit program (via 32-bit renderdoccmd)
  //    -> 64-bit program (going back to 64-bit renderdoccmd).
  // so we try to see if we're an x86 invoked renderdoccmd in an
  // otherwise 64-bit install, and 'promote' back to 64-bit.
  if(selfWow64 && !isWow64)
  {
    wchar_t *slash = wcsrchr(renderdocPath, L'\\');

    if(slash && slash > renderdocPath + 4)
    {
      slash -= 4;

      if(slash && !wcsncmp(slash, L"\\x86", 4))
      {
        RDCDEBUG("Promoting back to 64-bit");
        capalt = true;
      }
    }

    // if it looks like we're in the development environment, look for the alternate bitness in the
    // corresponding folder
    if(!capalt)
    {
      const wchar_t *devLocation = wcsstr(renderdocPathLower, L"\\win32\\development\\");
      if(!devLocation)
        devLocation = wcsstr(renderdocPathLower, L"\\win32\\release\\");

      if(devLocation)
      {
        RDCDEBUG("Promoting back to 64-bit");
        capalt = true;
      }
    }

    // if we couldn't promote, then bail out.
    if(!capalt)
    {
      RDCDEBUG("Running from %ls", renderdocPathLower);

      CloseHandle(hProcess);
      RDResult result;
      SET_ERROR_RESULT(result, ResultCode::IncompatibleProcess,
                       "Can't capture 64-bit program with 32-bit build of BreadUltra. Please run a "
                       "64-bit build of BreadUltra");
      return {result, 0};
    }
  }
#else
  // farm off to alternate bitness renderdoccmd.exe

  // if the target process is 'wow64' that means it's 32-bit.
  capalt = (isWow64 == TRUE);
#endif

  if(capalt)
  {
#if ENABLED(RDOC_X64)
    // if it looks like we're in the development environment, look for the alternate bitness in the
    // corresponding folder
    const wchar_t *devLocation = wcsstr(renderdocPathLower, L"\\x64\\development\\");
    if(devLocation)
    {
      size_t idx = devLocation - renderdocPathLower;

      renderdocPath[idx] = 0;

      wcscat_s(renderdocPath, L"\\Win32\\Development\\BreadLaunch.exe");
    }

    if(!devLocation)
    {
      devLocation = wcsstr(renderdocPathLower, L"\\x64\\release\\");

      if(devLocation)
      {
        size_t idx = devLocation - renderdocPathLower;

        renderdocPath[idx] = 0;

        wcscat_s(renderdocPath, L"\\Win32\\Release\\BreadLaunch.exe");
      }
    }

    if(!devLocation)
    {
      // look in a subfolder for x86.

      // remove the filename from the path
      wchar_t *slash = wcsrchr(renderdocPath, L'\\');

      if(slash)
        *slash = 0;

      // append path
      wcscat_s(renderdocPath, L"\\x86\\BreadLaunch.exe");
    }
#else
    // if it looks like we're in the development environment, look for the alternate bitness in the
    // corresponding folder
    const wchar_t *devLocation = wcsstr(renderdocPathLower, L"\\win32\\development\\");
    if(devLocation)
    {
      size_t idx = devLocation - renderdocPathLower;

      renderdocPath[idx] = 0;

      wcscat_s(renderdocPath, L"\\x64\\Development\\BreadLaunch.exe");
    }

    if(!devLocation)
    {
      devLocation = wcsstr(renderdocPathLower, L"\\win32\\release\\");

      if(devLocation)
      {
        size_t idx = devLocation - renderdocPathLower;

        renderdocPath[idx] = 0;

        wcscat_s(renderdocPath, L"\\x64\\Release\\BreadLaunch.exe");
      }
    }

    if(!devLocation)
    {
      // look upwards on 32-bit to find the parent BreadLaunch.
      wchar_t *slash = wcsrchr(renderdocPath, L'\\');

      // remove the filename
      if(slash)
        *slash = 0;

      // remove the \\x86
      slash = wcsrchr(renderdocPath, L'\\');

      if(slash)
        *slash = 0;

      // append path
      wcscat_s(renderdocPath, L"\\BreadLaunch.exe");
    }
#endif

    PROCESS_INFORMATION pi;
    STARTUPINFO si;
    SECURITY_ATTRIBUTES pSec;
    SECURITY_ATTRIBUTES tSec;

    RDCEraseEl(pi);
    RDCEraseEl(si);
    RDCEraseEl(pSec);
    RDCEraseEl(tSec);

    // hide the console window
    si.cb = sizeof(si);
    si.dwFlags |= STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    pSec.nLength = sizeof(pSec);
    tSec.nLength = sizeof(tSec);

    // serialise to string with two chars per byte
    rdcstr optstr = opts.EncodeAsString();

    wchar_t *paramsAlloc = new wchar_t[2048];

    rdcstr debugLogfile = RDCGETLOGFILE();
    rdcwstr wdebugLogfile = StringFormat::UTF82Wide(debugLogfile);

    _snwprintf_s(
        paramsAlloc, 2047, 2047,
        L"\"%ls\" capaltbit --pid=%u --capfile=\"%ls\" --debuglog=\"%ls\" --capopts=\"%hs\" --customdll=\"%hs\"",
        renderdocPath, pid, wcapturefile.c_str(), wdebugLogfile.c_str(), optstr.c_str(),
        customDLL.c_str());

    RDCDEBUG("params %ls", paramsAlloc);

    paramsAlloc[2047] = 0;

    wchar_t *commandLine = paramsAlloc;

    std::wstring cmdWithEnv;

    if(!env.empty())
    {
      cmdWithEnv = paramsAlloc;

      for(const EnvironmentModification &e : env)
      {
        rdcstr name = e.name.trimmed();
        rdcstr value = e.value;

        if(name == "")
          break;

        cmdWithEnv += L" +env-";
        switch(e.mod)
        {
          case EnvMod::Set: cmdWithEnv += L"replace"; break;
          case EnvMod::Append: cmdWithEnv += L"append"; break;
          case EnvMod::Prepend: cmdWithEnv += L"prepend"; break;
        }

        if(e.mod != EnvMod::Set)
        {
          switch(e.sep)
          {
            case EnvSep::Platform: cmdWithEnv += L"-platform"; break;
            case EnvSep::SemiColon: cmdWithEnv += L"-semicolon"; break;
            case EnvSep::Colon: cmdWithEnv += L"-colon"; break;
            case EnvSep::NoSep: break;
          }
        }

        cmdWithEnv += L" ";

        // escape the parameters
        for(size_t it = 0; it < name.size(); it++)
        {
          if(name[it] == '"')
          {
            name.insert(it, '\\');
            it++;
          }
        }

        for(size_t it = 0; it < value.size(); it++)
        {
          if(value[it] == '"')
          {
            value.insert(it, '\\');
            it++;
          }
        }

        if(name.back() == '\\')
          name += "\\";

        if(value.back() == '\\')
          value += "\\";

        cmdWithEnv += L"\"" + std::wstring(StringFormat::UTF82Wide(name).c_str()) + L"\" ";
        cmdWithEnv += L"\"" + std::wstring(StringFormat::UTF82Wide(value).c_str()) + L"\" ";
      }

      commandLine = (wchar_t *)cmdWithEnv.c_str();
    }

    BOOL retValue = CreateProcessW(NULL, commandLine, &pSec, &tSec, false,
                                   CREATE_NEW_CONSOLE | CREATE_SUSPENDED, NULL, NULL, &si, &pi);

    SAFE_DELETE_ARRAY(paramsAlloc);

    if(!retValue)
    {
      RDResult result;
#if RENDERDOC_OFFICIAL_BUILD
      SET_ERROR_RESULT(result, ResultCode::InternalError,
                       "Can't run 32-bit BreadLaunch to capture 32-bit program.");
#else
      SET_ERROR_RESULT(
          result, ResultCode::InternalError,
          "Can't run 32-bit BreadLaunch to capture 32-bit program. "
          "If this is a locally built BreadUltra you must build both 32-bit and 64-bit versions.");
#endif
      CloseHandle(hProcess);
      return {result, 0};
    }

    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hThread, INFINITE);
    CloseHandle(pi.hThread);

    DWORD exitCode = 0;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);

    if(waitForExit)
      WaitForSingleObject(hProcess, INFINITE);

    CloseHandle(hProcess);

    if(exitCode == 0)
    {
      RDResult result;
      SET_ERROR_RESULT(result, ResultCode::UnknownError,
                       "Encountered error while launching target 32-bit program.");
      return {result, 0};
    }

    if(exitCode < RenderDoc_FirstTargetControlPort)
    {
      ResultCode code = (ResultCode)exitCode;

      RDResult result;
      SET_ERROR_RESULT(result, code, "32-bit BreadLaunch returned '%s'", ToStr(code).c_str());
      return {code, 0};
    }

    return {ResultCode::Succeeded, (uint32_t)exitCode};
  }

  rdcstr debugLogfile = RDCGETLOGFILE();
  ScopedInjectInitMapping initMapping;
  initMapping.Create(pid, capturefile, debugLogfile, opts, env);

  DWORD injectWin32Err = 0;
  rdcstr methodUsed;
  void *deferredRemoteMem = NULL;
  rdcstr configuredMethod = Inject_Method();
  // Allow an explicit per-launch override without writing the persistent configuration. This is
  // what the MCP host and external test harnesses use to exercise one primitive deterministically.
  const char *methodOverride = getenv("BREAD_INJECT_METHOD");
  if(methodOverride && methodOverride[0])
  {
    configuredMethod = methodOverride;
    RDCLOG("Injection method overridden by BREAD_INJECT_METHOD=%s", methodOverride);
  }
  bool randomizedModule = false;
  if(configuredMethod == "random_module")
  {
    // Module-stomping-lite: load an identically-built capture module from a one-off file name so
    // module-name based detection never sees BreadCapture.dll. The executable image is unchanged.
    configuredMethod = "thread_hijack";
    randomizedModule = true;
    wchar_t tempDir[MAX_PATH] = {0};
    if(GetTempPathW(MAX_PATH, tempDir) != 0)
    {
      wchar_t copyPath[MAX_PATH] = {0};
      _snwprintf_s(copyPath, MAX_PATH, _TRUNCATE, L"%sbx_%08lx_%04x.dll", tempDir,
                   (unsigned long)GetCurrentProcessId(), (unsigned int)(GetTickCount64() & 0xFFFF));
      if(CopyFileW(renderdocPath, copyPath, FALSE))
      {
        wcscpy_s(renderdocPath, MAX_PATH, copyPath);
        if(injectStatus)
        {
          char randomizedName[64] = {0};
          WideCharToMultiByte(CP_UTF8, 0, renderdocPath, -1, randomizedName,
                              sizeof(randomizedName) - 1, NULL, NULL);
          BreadStatusSetText(injectStatus->moduleName, sizeof(injectStatus->moduleName),
                             randomizedName);
        }
        BreadStatusStage(injectStatus, BreadStage_InjectorStart,
                         "randomised module copy prepared");
      }
      else
      {
        BreadStatusStage(injectStatus, BreadStage_Failed,
                         "randomised module copy failed; using canonical module name",
                         GetLastError());
        randomizedModule = false;
      }
    }
  }

  bool injectCalled =
      InjectDLLWithMethod(hProcess, pid, hPrimaryThread, renderdocPath, configuredMethod,
                          injectWin32Err, methodUsed, &deferredRemoteMem, injectStatus);

  if(injectStatus)
  {
    BreadStatusSetText(injectStatus->methodName, sizeof(injectStatus->methodName),
                       methodUsed.c_str());
    injectStatus->method = (uint32_t)BreadMethod_Unknown;
    if(methodUsed == "create_remote_thread")
      injectStatus->method = BreadMethod_CreateRemoteThread;
    else if(methodUsed == "nt_create_thread_ex")
      injectStatus->method = BreadMethod_NtCreateThreadEx;
    else if(methodUsed == "rtl_create_user_thread")
      injectStatus->method = BreadMethod_RtlCreateUserThread;
    else if(methodUsed == "queue_user_apc")
      injectStatus->method = BreadMethod_QueueUserApc;
    else if(methodUsed == "early_bird_apc")
      injectStatus->method = BreadMethod_EarlyBirdApc;
    else if(methodUsed == "thread_hijack")
      injectStatus->method = BreadMethod_ThreadHijack;
    else if(methodUsed == "manual_map")
      injectStatus->method = BreadMethod_ManualMap;
  }

  if(injectCalled && (methodUsed == "queue_user_apc" || methodUsed == "early_bird_apc"))
  {
    if(hPrimaryThread != NULL)
    {
      ResumeThread(hPrimaryThread);
      if(resumedThread)
        *resumedThread = true;
    }

    const uint32_t maxWaitMs = hPrimaryThread != NULL ? 6000u : 3000u;
    for(uint32_t waited = 0; waited < maxWaitMs; waited += 25u)
    {
      if(initMapping.data && InterlockedCompareExchange(&initMapping.data->ready, 0, 0) != 0)
        break;
      if(WaitForSingleObject(hProcess, 0) == WAIT_OBJECT_0)
        break;
      Sleep(25);
    }

    if(deferredRemoteMem)
      VirtualFreeEx(hProcess, deferredRemoteMem, 0, MEM_RELEASE);
  }

  bool isCustomDLL = !customDLL.empty();

  // For custom DLLs, search for the custom DLL name; otherwise use the canonical capture module
  // name unless a randomized copy was actually loaded.
  rdcstr searchDllName = REMOTE_DLL_NAME;
  if(isCustomDLL)
  {
    // Extract filename from full path
    const char *lastSlash = strrchr(customDLL.c_str(), '\\');
    const char *lastFwdSlash = strrchr(customDLL.c_str(), '/');
    if(lastFwdSlash && (!lastSlash || lastFwdSlash > lastSlash))
      lastSlash = lastFwdSlash;
    searchDllName = lastSlash ? lastSlash + 1 : customDLL.c_str();
  }
  else if(randomizedModule)
  {
    const wchar_t *slash = wcsrchr(renderdocPath, L'\\');
    searchDllName = StringFormat::Wide2UTF8(slash ? slash + 1 : renderdocPath);
  }

  rdcpair<RDResult, uint32_t> result = {ResultCode::Succeeded, 0};

  // Fast path: BreadCapture.dll already initialized via shared memory handoff!
  if(initMapping.data && InterlockedCompareExchange(&initMapping.data->ready, 0, 0) != 0)
  {
    BreadStatusStage(injectStatus, BreadStage_TargetControlReady, "handoff completed by module");
    result.second = (uint32_t)InterlockedCompareExchange(&initMapping.data->targetIdent, 0, 0);
    if(result.second == 0)
    {
      SET_ERROR_RESULT(
          result.first, ResultCode::InjectionFailed,
          "Injected '%s' via %s, but target control socket could not be opened (all target "
          "control ports may be occupied).",
          searchDllName.c_str(), methodUsed.c_str());
    }
  }
  else
  {
    uintptr_t loc = FindRemoteDLL(pid, searchDllName);

    if(loc == 0)
    {
      DWORD exitCode = STILL_ACTIVE;
      GetExitCodeProcess(hProcess, &exitCode);
      BreadStatusStage(injectStatus, BreadStage_Failed,
                       exitCode != STILL_ACTIVE ? "target exited before module load"
                                                : "module not present after remote call",
                       injectWin32Err);
      if(exitCode != STILL_ACTIVE)
      {
        SET_ERROR_RESULT(
            result.first, ResultCode::InjectionFailed,
            "Failed to inject '%s' via %s (Win32 error %lu): target process PID %u exited early "
            "(exitCode=0x%08x). It may be a launcher stub, require a specific working directory, "
            "or need child-process/global hooking.",
            searchDllName.c_str(), methodUsed.c_str(), (unsigned long)injectWin32Err, pid,
            (unsigned int)exitCode);
      }
      else if(isCustomDLL)
      {
        SET_ERROR_RESULT(
            result.first, ResultCode::InjectionFailed,
            "Failed to inject custom DLL '%s' via %s into PID %u (Win32 error %lu).",
            customDLL.c_str(), methodUsed.c_str(), pid, (unsigned long)injectWin32Err);
      }
      else
      {
        SET_ERROR_RESULT(
            result.first, ResultCode::InjectionFailed,
            "Failed to inject %s via %s into PID %u (Win32 error %lu). Check permissions, "
            "anti-injection protections, or try another injection strategy.",
            REMOTE_DLL_NAME, methodUsed.c_str(), pid, (unsigned long)injectWin32Err);
      }
    }
    else if(isCustomDLL && GetFunctionRVA(renderdocPath, "INTERNAL_GetTargetControlIdent", true) == 0)
    {
      BreadStatusStage(injectStatus, BreadStage_ModulePresent, "custom module mapped");
      // Arbitrary injection DLLs have no target-control protocol. Capture runtimes and bootstrap
      // adapters that export it still need their options, capture path and connection ident.
      std::cout << "Custom DLL injected successfully: " << customDLL.c_str() << std::endl;
    }
    else
    {
      // Fallback path (e.g. custom capture DLL without RdcInjectInit shared-memory support).
      if(!capturefile.empty())
        InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_SetCaptureFile",
                           (void *)capturefile.c_str(), capturefile.size() + 1);

      InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_SetDebugLogFile",
                         (void *)debugLogfile.c_str(), debugLogfile.size() + 1);

      InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_SetCaptureOptions",
                         (CaptureOptions *)&opts, sizeof(CaptureOptions));

      InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_GetTargetControlIdent",
                         &result.second, sizeof(result.second));

      if(!env.empty())
      {
        for(const EnvironmentModification &e : env)
        {
          rdcstr name = e.name.trimmed();
          rdcstr value = e.value;
          EnvMod mod = e.mod;
          EnvSep sep = e.sep;

          if(name == "")
            break;

          InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_EnvModName",
                             (void *)name.c_str(), name.size() + 1);
          InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_EnvModValue",
                             (void *)value.c_str(), value.size() + 1);
          InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_EnvSep", &sep, sizeof(sep));
          InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_EnvMod", &mod, sizeof(mod));
        }

        void *dummy = NULL;
        InjectFunctionCall(hProcess, renderdocPath, loc, "INTERNAL_ApplyEnvMods", &dummy,
                           sizeof(dummy));
      }
    }
  }

  if(waitForExit)
    WaitForSingleObject(hProcess, INFINITE);

  CloseHandle(hProcess);

  return result;
}

rdcpair<RDResult, uint32_t> Process::InjectIntoProcess(uint32_t pid,
                                                       const rdcarray<EnvironmentModification> &env,
                                                       const rdcstr &capturefile,
                                                       const CaptureOptions &opts, bool waitForExit)
{
  return InjectIntoProcessInternal(pid, NULL, env, capturefile, opts, waitForExit, NULL);
}

uint32_t Process::LaunchProcess(const rdcstr &app, const rdcstr &workingDir, const rdcstr &cmdLine,
                                bool internal, ProcessResult *result)
{
  HANDLE hChildStdOutput_Rd = NULL, hChildStdError_Rd = NULL;

  rdcstr appPath = app;
  size_t len = appPath.length();
  rdcstr ext;
  if(len > 4)
    ext = strlower(appPath.substr(len - 4));
  if(ext != ".exe")
    appPath += ".exe";

  PROCESS_INFORMATION pi =
      RunProcess(appPath, workingDir, cmdLine, {}, internal, result ? &hChildStdOutput_Rd : NULL,
                 result ? &hChildStdError_Rd : NULL);

  if(pi.dwProcessId == 0)
  {
    if(!internal)
      RDCWARN("Couldn't launch process '%s'", appPath.c_str());

    if(hChildStdError_Rd != NULL)
      CloseHandle(hChildStdError_Rd);
    if(hChildStdOutput_Rd != NULL)
      CloseHandle(hChildStdOutput_Rd);

    return 0;
  }

  if(!internal)
    RDCLOG("Launched process '%s' with '%s'", appPath.c_str(), cmdLine.c_str());

  ResumeThread(pi.hThread);

  if(result)
  {
    result->strStdout = "";
    result->strStderror = "";

    char chBuf[4096];
    DWORD dwOutputRead, dwErrorRead;
    BOOL success = FALSE;
    rdcstr s;
    for(;;)
    {
      success = ReadFile(hChildStdOutput_Rd, chBuf, sizeof(chBuf), &dwOutputRead, NULL);
      s = rdcstr(chBuf, dwOutputRead);
      result->strStdout += s;

      if(!success && !dwOutputRead)
        break;
    }

    for(;;)
    {
      success = ReadFile(hChildStdError_Rd, chBuf, sizeof(chBuf), &dwErrorRead, NULL);
      s = rdcstr(chBuf, dwErrorRead);
      result->strStderror += s;

      if(!success && !dwErrorRead)
        break;
    }

    CloseHandle(hChildStdOutput_Rd);
    CloseHandle(hChildStdError_Rd);

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, (LPDWORD)&result->retCode);
  }

  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  return pi.dwProcessId;
}

uint32_t Process::LaunchScript(const rdcstr &script, const rdcstr &workingDir,
                               const rdcstr &argList, bool internal, ProcessResult *result)
{
  // Change parameters to invoke command interpreter
  rdcstr args = "/C " + script + " " + argList;

  return LaunchProcess("cmd.exe", workingDir, args, internal, result);
}

rdcpair<RDResult, uint32_t> Process::LaunchAndInjectIntoProcess(
    const rdcstr &app, const rdcstr &workingDir, const rdcstr &cmdLine,
    const rdcarray<EnvironmentModification> &env, const rdcstr &capturefile,
    const CaptureOptions &opts, bool waitForExit)
{
  void *func =
      GetProcAddress(GetModuleHandleA(STRINGIZE(RDOC_BASE_NAME) ".dll"), "INTERNAL_SetCaptureFile");

  if(func == NULL)
  {
    const char *rdoc_dll = STRINGIZE(RDOC_BASE_NAME);
    RDResult result;
    SET_ERROR_RESULT(result, ResultCode::InternalError,
                     "Can't find required export function in %s.dll - corrupted/missing file?",
                     rdoc_dll);
    return {result, 0};
  }

  if(get_basename(app) == "explorer.exe" || get_basename(app) == "dllhost.exe")
  {
    RDResult result;
    SET_ERROR_RESULT(
        result, ResultCode::InjectionFailed,
        "For safety reasons BreadUltra does not support capturing executables with a "
        "reserved system filename such as '%s'. Please rename your executable to capture.",
        get_basename(app).c_str());
    return {result, 0};
  }

  DWORD launchErr = 0;
  PROCESS_INFORMATION pi =
      RunProcess(app, workingDir, cmdLine, env, false, NULL, NULL, &launchErr);

  if(pi.dwProcessId == 0)
  {
    RDResult result;
    SET_ERROR_RESULT(
        result, ResultCode::InjectionFailed,
        "Failed to launch process '%s' (Win32 error %lu). %s", app.c_str(),
        (unsigned long)launchErr,
        launchErr == ERROR_ELEVATION_REQUIRED
            ? "Target executable requires Administrator elevation (ERROR_ELEVATION_REQUIRED). "
              "Run BreadUltra as Administrator or use global hook / launcher workflow."
            : (launchErr == ERROR_FILE_NOT_FOUND || launchErr == ERROR_PATH_NOT_FOUND
                   ? "Executable or working directory path was not found."
                   : "Check executable path, working directory, and permissions."));
    return {result, 0};
  }

  bool resumedThread = false;
  rdcpair<RDResult, uint32_t> ret =
      InjectIntoProcessInternal(pi.dwProcessId, pi.hThread, {}, capturefile, opts, false, &resumedThread);

  CloseHandle(pi.hProcess);
  if(!resumedThread)
  {
    ResumeThread(pi.hThread);
    ResumeThread(pi.hThread);
  }

  if(ret.second == 0 || ret.first != ResultCode::Succeeded)
  {
    CloseHandle(pi.hThread);
    return ret;
  }

  if(waitForExit)
    WaitForSingleObject(pi.hThread, INFINITE);

  CloseHandle(pi.hThread);

  return ret;
}

bool Process::CanGlobalHook()
{
  // all we need is admin rights and it's the caller's responsibility to ensure that.
  return true;
}

// to simplify the below code, rather than splitting by 32-bit/64-bit we split by native and Wow32.
// This means that for 32-bit code (whether it's on 32-bit OS or not) we just have native, and the
// Wow32 stuff is empty/unused. For 64-bit we use both. Thus the native registry key is always the
// same path regardless of the bitness we're running as and we don't have to move things around or
// have conditionals all over

struct GlobalHookData
{
  struct
  {
    HANDLE pipe = NULL;
    DWORD appinitEnabled = 0;
    rdcwstr appinitDLLs;
  } dataNative, dataWow32;

  bool usedRegistry = false;
  bool usedWindowHook = false;
  int32_t finished = 0;
  Threading::ThreadHandle pipeThread = 0;
};

// utility function to close the registry keys, print an error, and quit
static RDResult HandleRegError(HKEY keyNative, HKEY keyWow32, LSTATUS ret, const char *msg)
{
  if(keyNative)
    RegCloseKey(keyNative);

  if(keyWow32)
    RegCloseKey(keyWow32);

  RDCLOG("Error with AppInit registry keys - %s (%d)", msg, ret);

  RETURN_ERROR_RESULT(ResultCode::InjectionFailed,
                      "Error updating registry to enable global hook.\n"
                      "Check that BreadUltra is correctly running as administrator.");
}

#define REG_CHECK(msg)                                    \
  if(ret != ERROR_SUCCESS)                                \
  {                                                       \
    return HandleRegError(keyNative, keyWow32, ret, msg); \
  }

// function to backup the previous settings for AppInit, then enable it and write our own paths.
RDResult BackupAndChangeRegistry(GlobalHookData &hookdata, const rdcstr &shimpathWow32,
                                 const rdcstr &shimpathNative)
{
  HKEY keyNative = NULL;
  HKEY keyWow32 = NULL;

  // AppInit_DLLs requires short paths, but short paths can be disabled globally or on a per-volume
  // level. If short paths are disabled we'll get the long path back, we *always* expect the path to
  // get shorter because the shim filename is bigger than 8.3.

  DWORD nativeShortSize = GetShortPathNameW(StringFormat::UTF82Wide(shimpathNative).c_str(), NULL,
                                            (DWORD)shimpathNative.length());
  if(nativeShortSize == (DWORD)shimpathNative.length() + 1)
  {
    RETURN_ERROR_RESULT(
        ResultCode::FileIOFailed,
        "BreadUltra is installed on a volume or system that has short paths disabled.\n"
        "For the AppInit global hook, short paths must be enabled where BreadUltra is installed.");
  }

  if(!shimpathWow32.empty())
  {
    DWORD wow32ShortSize = GetShortPathNameW(StringFormat::UTF82Wide(shimpathWow32).c_str(), NULL,
                                             (DWORD)shimpathWow32.length());

    if(wow32ShortSize == (DWORD)shimpathWow32.length() + 1)
    {
      RETURN_ERROR_RESULT(
          ResultCode::FileIOFailed,
          "BreadUltra is installed on a volume or system that has short paths disabled.\n"
          "For the AppInit global hook, short paths must be enabled where BreadUltra is installed.");
    }
  }

  // open the native key
  LSTATUS ret = RegCreateKeyExA(HKEY_LOCAL_MACHINE,
                                "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows", 0, NULL,
                                0, KEY_READ | KEY_WRITE, NULL, &keyNative, NULL);

  REG_CHECK("Could not open AppInit key");

  // if we are doing Wow32, open that key as well
  if(!shimpathWow32.empty())
  {
    ret = RegCreateKeyExA(HKEY_LOCAL_MACHINE,
                          "SOFTWARE\\Wow6432Node\\Microsoft\\Windows NT\\CurrentVersion\\Windows",
                          0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &keyWow32, NULL);

    REG_CHECK("Could not open AppInit key");
  }

  const DWORD one = 1;

  // fetch the previous data for LoadAppInit_DLLs and AppInit_DLLs
  DWORD sz = 4;
  ret = RegGetValueA(keyNative, NULL, "LoadAppInit_DLLs", RRF_RT_REG_DWORD, NULL,
                     (void *)&hookdata.dataNative.appinitEnabled, &sz);
  REG_CHECK("Could not fetch LoadAppInit_DLLs");

  sz = 0;
  ret = RegGetValueW(keyNative, NULL, L"AppInit_DLLs", RRF_RT_ANY, NULL, NULL, &sz);
  if(ret == ERROR_MORE_DATA || ret == ERROR_SUCCESS)
  {
    hookdata.dataNative.appinitDLLs = rdcwstr(sz / sizeof(wchar_t));
    ret = RegGetValueW(keyNative, NULL, L"AppInit_DLLs", RRF_RT_ANY, NULL,
                       hookdata.dataNative.appinitDLLs.data(), &sz);
  }
  REG_CHECK("Could not fetch AppInit_DLLs");

  // set DWORD:1 for LoadAppInit_DLLs and convert our path to a short path then set it
  ret = RegSetValueExA(keyNative, "LoadAppInit_DLLs", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
  REG_CHECK("Could not set LoadAppInit_DLLs");

  rdcwstr shortpath(shimpathNative.size());
  GetShortPathNameW(StringFormat::UTF82Wide(shimpathNative).c_str(), shortpath.data(),
                    (DWORD)shortpath.length());

  ret = RegSetValueExW(keyNative, L"AppInit_DLLs", 0, REG_SZ, (const BYTE *)shortpath.data(),
                       DWORD(shortpath.length() * sizeof(wchar_t)));
  REG_CHECK("Could not set AppInit_DLLs");

  // if we're doing Wow32, repeat the process for those keys
  if(keyWow32)
  {
    sz = 4;
    ret = RegGetValueA(keyWow32, NULL, "LoadAppInit_DLLs", RRF_RT_REG_DWORD, NULL,
                       (void *)&hookdata.dataWow32.appinitEnabled, &sz);
    REG_CHECK("Could not fetch LoadAppInit_DLLs");

    sz = 0;
    ret = RegGetValueW(keyWow32, NULL, L"AppInit_DLLs", RRF_RT_ANY, NULL, NULL, &sz);
    if(ret == ERROR_MORE_DATA || ret == ERROR_SUCCESS)
    {
      hookdata.dataWow32.appinitDLLs = rdcwstr(sz / sizeof(wchar_t));
      ret = RegGetValueW(keyWow32, NULL, L"AppInit_DLLs", RRF_RT_ANY, NULL,
                         hookdata.dataWow32.appinitDLLs.data(), &sz);
    }
    REG_CHECK("Could not fetch AppInit_DLLs");

    ret = RegSetValueExA(keyWow32, "LoadAppInit_DLLs", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
    REG_CHECK("Could not set LoadAppInit_DLLs");

    shortpath = rdcwstr(shimpathWow32.size());
    GetShortPathNameW(StringFormat::UTF82Wide(shimpathWow32).c_str(), shortpath.data(),
                      (DWORD)shortpath.length());

    ret = RegSetValueExW(keyWow32, L"AppInit_DLLs", 0, REG_SZ, (const BYTE *)shortpath.data(),
                         DWORD(shortpath.length() * sizeof(wchar_t)));
    REG_CHECK("Could not set AppInit_DLLs");
  }

  std::wstring backup;

  // write a .reg file that contains the previous settings, so that if all else fails the user can
  // manually insert it back into the registry to restore everything.
  backup += L"Windows Registry Editor Version 5.00\n";
  backup += L"\n";
  backup += L"[HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows]\n";
  backup += L"\"LoadAppInit_DLLs\"=dword:0000000";
  backup += (hookdata.dataNative.appinitEnabled ? L"1\n" : L"0\n");
  backup += L"\"AppInit_DLLs\"=\"";
  // we append with the C string so we don't add trailing NULLs into the text.
  backup += hookdata.dataNative.appinitDLLs.c_str();
  backup += L"\"\n";
  if(keyWow32)
  {
    backup += L"\n";
    backup +=
        L"[HKEY_LOCAL_MACHINE\\SOFTWARE\\Wow6432Node\\Microsoft\\"
        L"Windows NT\\CurrentVersion\\Windows]\n";
    backup += L"\"LoadAppInit_DLLs\"=dword:0000000";
    backup += (hookdata.dataWow32.appinitEnabled ? L"1\n" : L"0\n");
    backup += L"\"AppInit_DLLs\"=\"";
    backup += hookdata.dataWow32.appinitDLLs.c_str();
    backup += L"\"\n";
  }

  if(keyNative)
    RegCloseKey(keyNative);

  if(keyWow32)
    RegCloseKey(keyWow32);

  keyNative = keyWow32 = NULL;

  // write it to disk but don't fail if we can't, just print it to the log and keep going.
  wchar_t reg_backup[MAX_PATH];
  GetTempPathW(MAX_PATH, reg_backup);
  wcscat_s(reg_backup, L"Rdc_RestoreGlobalHook.reg");

  FILE *f = NULL;
  _wfopen_s(&f, reg_backup, L"w");
  if(f)
  {
    fputws(backup.c_str(), f);
    fclose(f);
  }
  else
  {
    RDCERR("Error opening registry backup file %ls", reg_backup);
    RDCERR("Backup registry data is:\n\n%ls\n\n", backup.c_str());
  }

  return RDResult();
}

// switch error-handling to print-and-continue, as we can't really do anything about it at this
// point and we want to continue restoring in case only one thing failed.
#undef REG_CHECK
#define REG_CHECK(msg)                                                      \
  if(ret != ERROR_SUCCESS)                                                  \
  {                                                                         \
    HandleRegError(keyNative, keyWow32, ret, "Could not open AppInit key"); \
  }

void RestoreRegistry(const GlobalHookData &hookdata)
{
  HKEY keyNative = NULL;
  HKEY keyWow32 = NULL;
  LSTATUS ret = RegCreateKeyExA(HKEY_LOCAL_MACHINE,
                                "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Windows", 0, NULL,
                                0, KEY_READ | KEY_WRITE, NULL, &keyNative, NULL);

  REG_CHECK("Could not open AppInit key");

#if ENABLED(RDOC_X64)
  ret = RegCreateKeyExA(HKEY_LOCAL_MACHINE,
                        "SOFTWARE\\Wow6432Node\\Microsoft\\Windows NT\\CurrentVersion\\Windows", 0,
                        NULL, 0, KEY_READ | KEY_WRITE, NULL, &keyWow32, NULL);

  REG_CHECK("Could not open AppInit key");
#endif

  // set the native values back to where they were
  ret = RegSetValueExA(keyNative, "LoadAppInit_DLLs", 0, REG_DWORD,
                       (const BYTE *)&hookdata.dataNative.appinitEnabled,
                       sizeof(hookdata.dataNative.appinitEnabled));
  REG_CHECK("Could not set LoadAppInit_DLLs");

  ret = RegSetValueExW(keyNative, L"AppInit_DLLs", 0, REG_SZ,
                       (const BYTE *)hookdata.dataNative.appinitDLLs.c_str(),
                       DWORD(hookdata.dataNative.appinitDLLs.length() * sizeof(wchar_t)));
  REG_CHECK("Could not set AppInit_DLLs");

  // if we opened it, restore the Wow32 values as well
  if(keyWow32)
  {
    ret = RegSetValueExA(keyWow32, "LoadAppInit_DLLs", 0, REG_DWORD,
                         (const BYTE *)&hookdata.dataWow32.appinitEnabled,
                         sizeof(hookdata.dataWow32.appinitEnabled));
    REG_CHECK("Could not set LoadAppInit_DLLs");

    ret = RegSetValueExW(keyWow32, L"AppInit_DLLs", 0, REG_SZ,
                         (const BYTE *)hookdata.dataWow32.appinitDLLs.c_str(),
                         DWORD(hookdata.dataWow32.appinitDLLs.length() * sizeof(wchar_t)));
    REG_CHECK("Could not set AppInit_DLLs");
  }
}

static GlobalHookData *globalHook = NULL;

// a thread we run in the background just to keep the pipes open and wait until we're ready to stop
// the global hook.
static void GlobalHookThread()
{
  Threading::SetCurrentThreadName("GlobalHookThread");

  // keep looping doing an atomic compare-exchange to check that finished is still 0
  while(Atomic::CmpExch32(&globalHook->finished, 0, 0) == 0)
  {
    // wake every quarter of a second to test again
    Threading::Sleep(250);
  }

  char exitData[32] = "exit";

  // write some data into the pipe and close it. The data is (currently) unimportant, just that it
  // causes the blocking read on the other end to succeed and close the program.
  DWORD dummy = 0;
  if(globalHook->dataNative.pipe)
  {
    WriteFile(globalHook->dataNative.pipe, exitData, (DWORD)sizeof(exitData), &dummy, NULL);
    CloseHandle(globalHook->dataNative.pipe);
  }

  if(globalHook->dataWow32.pipe)
  {
    WriteFile(globalHook->dataWow32.pipe, exitData, (DWORD)sizeof(exitData), &dummy, NULL);
    CloseHandle(globalHook->dataWow32.pipe);
  }
}

RDResult Process::StartGlobalHook(const rdcstr &pathmatch, const rdcstr &capturefile,
                                  const CaptureOptions &opts)
{
  if(pathmatch.empty())
  {
    RETURN_ERROR_RESULT(ResultCode::InvalidParameter,
                        "Invalid global hook parameter, empty path to match");
  }

  rdcstr renderdocPath;
  FileIO::GetLibraryFilename(renderdocPath);

  renderdocPath = get_dirname(renderdocPath);

  // the native BreadLaunch.exe is always next to the dll. Wow32 will be somewhere else
  rdcstr cmdpathNative = renderdocPath + "\\BreadLaunch.exe";
  rdcstr cmdpathWow32;

  rdcstr shimpathNative = renderdocPath;
  rdcstr shimpathWow32;

#if ENABLED(RDOC_X64)

  // native shim is BreadShim64.dll
  shimpathNative = renderdocPath + "\\BreadShim64.dll";

  // if it looks like we're in the development environment, look for the alternate bitness in the
  // corresponding folder
  int devLocation = renderdocPath.find("\\x64\\Development");
  if(devLocation >= 0)
  {
    renderdocPath.erase(devLocation, ~0U);

    shimpathWow32 = renderdocPath + "\\Win32\\Development\\BreadShim32.dll";
    cmdpathWow32 = renderdocPath + "\\Win32\\Development\\BreadLaunch.exe";
  }
  else
  {
    devLocation = renderdocPath.find("\\x64\\Release");

    if(devLocation >= 0)
    {
      renderdocPath.erase(devLocation, ~0U);

      shimpathWow32 = renderdocPath + "\\Win32\\Release\\BreadShim32.dll";
      cmdpathWow32 = renderdocPath + "\\Win32\\Release\\BreadLaunch.exe";
    }
  }

  // if we're not in the dev environment, assume it's under a x86\ subfolder
  if(devLocation < 0)
  {
    shimpathWow32 = renderdocPath + "\\x86\\BreadShim32.dll";
    cmdpathWow32 = renderdocPath + "\\x86\\BreadLaunch.exe";
  }

  // Only enable Wow32 hooking when both 32-bit helper binaries actually exist on disk.
  if(!FileExistsOnDisk(shimpathWow32) || !FileExistsOnDisk(cmdpathWow32))
  {
    shimpathWow32.clear();
    cmdpathWow32.clear();
  }

#else

  // nothing fancy to do here for 32-bit, just point the shim next to our dll.
  shimpathNative = renderdocPath + "\\BreadShim32.dll";

#endif

  if(!FileExistsOnDisk(cmdpathNative) || !FileExistsOnDisk(shimpathNative))
  {
    RETURN_ERROR_RESULT(ResultCode::FileIOFailed,
                        "Global hook helper binaries missing: expected '%s' and '%s'.",
                        cmdpathNative.c_str(), shimpathNative.c_str());
  }

  GlobalHookData hookdata;

  rdcstr hookMode = strlower(Inject_GlobalHookMode());
  if(hookMode.empty())
    hookMode = "auto";

  bool useGetMessageHook = false;
  if(hookMode == "window_hook" || hookMode == "window_hook_getmessage")
  {
    hookdata.usedWindowHook = true;
    hookdata.usedRegistry = false;
    useGetMessageHook = (hookMode == "window_hook_getmessage");
  }
  else if(hookMode == "appinit")
  {
    RDResult regStatus = BackupAndChangeRegistry(hookdata, shimpathWow32, shimpathNative);
    if(regStatus != ResultCode::Succeeded)
      return regStatus;
    hookdata.usedRegistry = true;
    hookdata.usedWindowHook = false;
  }
  else
  {
    // "auto": try AppInit first for earliest injection, and seamlessly fall back to
    // SetWindowsHookEx window hook if non-admin or short paths are unavailable.
    RDResult regStatus = BackupAndChangeRegistry(hookdata, shimpathWow32, shimpathNative);
    if(regStatus == ResultCode::Succeeded)
    {
      hookdata.usedRegistry = true;
      hookdata.usedWindowHook = false;
    }
    else
    {
      RDCLOG("AppInit global hook unavailable (%s); falling back to SetWindowsHookEx window hook.",
             regStatus.message.c_str());
      hookdata.usedRegistry = false;
      hookdata.usedWindowHook = true;
    }
  }

  PROCESS_INFORMATION pi = {0};
  STARTUPINFO si = {0};
  SECURITY_ATTRIBUTES pSec = {0};
  SECURITY_ATTRIBUTES tSec = {0};
  pSec.nLength = sizeof(pSec);
  tSec.nLength = sizeof(tSec);

  si.cb = sizeof(si);

  // serialise to string with two chars per byte
  rdcstr optstr = opts.EncodeAsString();
  rdcstr debugLogfile = RDCGETLOGFILE();
  rdcstr customDLL = Inject_CustomDLLPath();
  const char *windowHookFlag =
      hookdata.usedWindowHook
          ? (useGetMessageHook ? " --windowhook --windowhook-getmessage" : " --windowhook")
          : "";

  rdcstr params = StringFormat::Fmt(
      "\"%s\" globalhook%s --match \"%s\" --capfile \"%s\" --debuglog \"%s\" --capopts \"%s\" --customdll \"%s\"",
      cmdpathNative.c_str(), windowHookFlag, pathmatch.c_str(), capturefile.c_str(),
      debugLogfile.c_str(), optstr.c_str(), customDLL.c_str());

  rdcwstr paramsAlloc = StringFormat::UTF82Wide(params);

  // we'll be setting stdin
  si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;

  // hide the console window
  si.wShowWindow = SW_HIDE;

  // this is the end of the pipe that the child will inherit and use as stdin
  HANDLE childEnd = NULL;

  DWORD err;

  // create a pipe with the writing end for us, and the reading end as the child process's stdin
  {
    SECURITY_ATTRIBUTES pipeSec;
    pipeSec.nLength = sizeof(SECURITY_ATTRIBUTES);
    pipeSec.bInheritHandle = TRUE;
    pipeSec.lpSecurityDescriptor = NULL;

    BOOL res;
    res = CreatePipe(&childEnd, &hookdata.dataNative.pipe, &pipeSec, 0);

    if(!res)
    {
      err = GetLastError();
      if(hookdata.usedRegistry)
        RestoreRegistry(hookdata);
      RETURN_ERROR_RESULT(ResultCode::InternalError, "Could not create native stdin pipe (err %u)",
                          err);
    }

    // we don't want the child process to inherit our end
    res = SetHandleInformation(hookdata.dataNative.pipe, HANDLE_FLAG_INHERIT, 0);

    if(!res)
    {
      err = GetLastError();
      if(hookdata.usedRegistry)
        RestoreRegistry(hookdata);
      RETURN_ERROR_RESULT(ResultCode::InternalError,
                          "Could not make native stdin pipe inheritable (err %u)", err);
    }

    si.hStdInput = childEnd;
  }

  // launch the process
  BOOL retValue = CreateProcessW(NULL, &paramsAlloc[0], &pSec, &tSec, true, CREATE_NEW_CONSOLE,
                                 NULL, NULL, &si, &pi);

  err = GetLastError();

  // we don't need this end anymore, the child has it
  CloseHandle(childEnd);

  if(retValue == FALSE)
  {
    CloseHandle(hookdata.dataNative.pipe);
    if(hookdata.usedRegistry)
      RestoreRegistry(hookdata);
    RETURN_ERROR_RESULT(ResultCode::InternalError, "Can't launch BreadLaunch from '%s' (err %u)",
                        cmdpathNative.c_str(), err);
  }

  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  RDCEraseEl(pi);

// repeat the process for the Wow32 BreadLaunch if available
#if ENABLED(RDOC_X64)
  if(!cmdpathWow32.empty())
  {
    params = StringFormat::Fmt(
        "\"%s\" globalhook%s --match \"%s\" --capfile \"%s\" --debuglog \"%s\" --capopts \"%s\" --customdll \"%s\"",
        cmdpathWow32.c_str(), windowHookFlag, pathmatch.c_str(), capturefile.c_str(),
        debugLogfile.c_str(), optstr.c_str(), customDLL.c_str());

    paramsAlloc = StringFormat::UTF82Wide(params);

    {
      SECURITY_ATTRIBUTES pipeSec;
      pipeSec.nLength = sizeof(SECURITY_ATTRIBUTES);
      pipeSec.bInheritHandle = TRUE;
      pipeSec.lpSecurityDescriptor = NULL;

      BOOL res;
      res = CreatePipe(&childEnd, &hookdata.dataWow32.pipe, &pipeSec, 0);

      if(!res)
      {
        err = GetLastError();
        if(hookdata.usedRegistry)
          RestoreRegistry(hookdata);
        RETURN_ERROR_RESULT(ResultCode::InternalError, "Could not create 32-bit stdin pipe (err %u)",
                            err);
      }

      res = SetHandleInformation(hookdata.dataWow32.pipe, HANDLE_FLAG_INHERIT, 0);

      if(!res)
      {
        err = GetLastError();
        if(hookdata.usedRegistry)
          RestoreRegistry(hookdata);
        RETURN_ERROR_RESULT(ResultCode::InternalError,
                            "Could not make 32-bit stdin pipe inheritable (err %u)", err);
      }

      si.hStdInput = childEnd;
    }

    retValue = CreateProcessW(NULL, &paramsAlloc[0], &pSec, &tSec, true, CREATE_NEW_CONSOLE, NULL,
                              NULL, &si, &pi);

    err = GetLastError();

    // we don't need this end anymore
    CloseHandle(childEnd);

    if(retValue == FALSE)
    {
      CloseHandle(hookdata.dataNative.pipe);
      CloseHandle(hookdata.dataWow32.pipe);
      if(hookdata.usedRegistry)
        RestoreRegistry(hookdata);
      RETURN_ERROR_RESULT(ResultCode::InternalError, "Can't launch BreadLaunch from '%s' (err %u)",
                          cmdpathWow32.c_str(), err);
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
#endif

  // set static global pointer with our data, and launch the thread
  globalHook = new GlobalHookData;
  *globalHook = hookdata;

  globalHook->pipeThread = Threading::CreateThread(&GlobalHookThread);

  return RDResult();
}

bool Process::IsGlobalHookActive()
{
  return globalHook != NULL;
}
void Process::StopGlobalHook()
{
  if(!globalHook)
    return;

  // set the finished flag and join to the thread so it closes the pipes (and so the child
  // processes)
  Atomic::Inc32(&globalHook->finished);

  Threading::JoinThread(globalHook->pipeThread);
  Threading::CloseThread(globalHook->pipeThread);

  // restore the registry settings from before we started (only if AppInit was modified)
  if(globalHook->usedRegistry)
    RestoreRegistry(*globalHook);

  delete globalHook;
  globalHook = NULL;
}

bool Process::IsModuleLoaded(const rdcstr &module)
{
  return GetModuleHandleA(module.c_str()) != NULL;
}

void *Process::LoadModule(const rdcstr &module)
{
  HMODULE mod = GetModuleHandleA(module.c_str());
  if(mod != NULL)
    return mod;

  return LoadLibraryA(module.c_str());
}

void *Process::GetFunctionAddress(void *module, const rdcstr &function)
{
  if(module == NULL)
    return NULL;

  return (void *)GetProcAddress((HMODULE)module, function.c_str());
}

uint32_t Process::GetCurrentPID()
{
  return (uint32_t)GetCurrentProcessId();
}

void Process::Shutdown()
{
  // nothing to do
}
