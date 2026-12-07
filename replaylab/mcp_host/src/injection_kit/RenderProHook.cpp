#include "RenderProHook.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <windows.h>
#include <tlhelp32.h>

namespace RenderPro
{
static const wchar_t *kHookDllName = L"rdhook64.dll";
static const wchar_t *kCapFile = L"rdhook.capfile.txt";

QString HookDllPath()
{
  return QCoreApplication::applicationDirPath() + QLatin1Char('/') +
         QString::fromWCharArray(kHookDllName);
}

bool CanUseWindowHook()
{
  return QFileInfo::exists(HookDllPath());
}

bool WriteHookCapturePath(const QString &capturePath)
{
  QString path =
      QCoreApplication::applicationDirPath() + QLatin1Char('/') + QString::fromWCharArray(kCapFile);
  if(capturePath.isEmpty())
  {
    QFile::remove(path);
    return true;
  }
  QFile f(path);
  if(!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    return false;
  f.write(capturePath.toLocal8Bit());
  f.close();
  return true;
}

unsigned int FindProcessByName(const QString &exeName)
{
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if(snap == INVALID_HANDLE_VALUE)
    return 0;

  unsigned int found = 0;
  PROCESSENTRY32W pe;
  pe.dwSize = sizeof(pe);
  if(Process32FirstW(snap, &pe))
  {
    do
    {
      QString name = QString::fromWCharArray(pe.szExeFile);
      if(name.compare(exeName, Qt::CaseInsensitive) == 0)
      {
        found = (unsigned int)pe.th32ProcessID;
        break;
      }
    } while(Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return found;
}

unsigned int WaitForProcessByName(const QString &exeName, int timeoutMs)
{
  const int step = 250;
  for(int waited = 0; waited <= timeoutMs; waited += step)
  {
    unsigned int pid = FindProcessByName(exeName);
    if(pid != 0)
      return pid;
    QThread::msleep(step);
  }
  return 0;
}

bool IsModuleLoaded(unsigned int pid, const wchar_t *name)
{
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
  if(snap == INVALID_HANDLE_VALUE)
    return false;

  bool found = false;
  MODULEENTRY32W me;
  me.dwSize = sizeof(me);
  if(Module32FirstW(snap, &me))
  {
    do
    {
      if(_wcsicmp(me.szModule, name) == 0)
      {
        found = true;
        break;
      }
    } while(Module32NextW(snap, &me));
  }
  CloseHandle(snap);
  return found;
}

struct EnumCtx
{
  unsigned int pid;
  int posted;
};

static BOOL CALLBACK EnumProc(HWND hwnd, LPARAM lParam)
{
  EnumCtx *ctx = (EnumCtx *)lParam;
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if(pid == ctx->pid)
  {
    if(PostMessageW(hwnd, WM_NULL, 0, 0))
      ctx->posted++;
  }
  return TRUE;
}

// Nudge every window of the target once; returns how many messages were posted.
static int Nudge(unsigned int pid)
{
  EnumCtx ctx;
  ctx.pid = pid;
  ctx.posted = 0;
  EnumWindows(EnumProc, (LPARAM)&ctx);
  return ctx.posted;
}

int InjectWindowHook(unsigned int pid)
{
  if(pid == 0)
    return -1;

  QString dll = HookDllPath();
  HMODULE hmod = LoadLibraryW((const wchar_t *)dll.utf16());
  if(!hmod)
    return -1;

  HOOKPROC proc = (HOOKPROC)GetProcAddress(hmod, "RDGetMsgProc");
  if(!proc)
  {
    FreeLibrary(hmod);
    return -1;
  }

  int totalPosted = 0;
  bool loaded = false;

  // The target may still be starting up (no message queue yet), so install the
  // hook, nudge, and retry a few times instead of relying on one shot.
  for(int attempt = 0; attempt < 8 && !loaded; attempt++)
  {
    HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, proc, hmod, 0);
    if(hook)
    {
      for(int i = 0; i < 10 && !loaded; i++)
      {
        totalPosted += Nudge(pid);
        if(IsModuleLoaded(pid, kHookDllName) || IsModuleLoaded(pid, L"renderdoc.dll"))
        {
          loaded = true;
          break;
        }
        Sleep(250);
      }
      UnhookWindowsHookEx(hook);
    }
    if(!loaded)
      Sleep(400);
  }

  FreeLibrary(hmod);

  if(loaded)
    return 1;
  return totalPosted > 0 ? 0 : -2;
}
}    // namespace RenderPro

namespace RenderPro
{
static HHOOK g_persistentHook = NULL;
static HMODULE g_persistentModule = NULL;

bool BeginPersistentHook()
{
  if(g_persistentHook)
    return true;

  QString dll = HookDllPath();
  g_persistentModule = LoadLibraryW((const wchar_t *)dll.utf16());
  if(!g_persistentModule)
    return false;

  HOOKPROC proc = (HOOKPROC)GetProcAddress(g_persistentModule, "RDGetMsgProc");
  if(!proc)
  {
    FreeLibrary(g_persistentModule);
    g_persistentModule = NULL;
    return false;
  }

  g_persistentHook = SetWindowsHookExW(WH_GETMESSAGE, proc, g_persistentModule, 0);

  // WH_CBT fires while the target is still creating its windows, which is
  // earlier than the first GetMessage - important for D3D12 games that create
  // their device during startup.
  HOOKPROC cbt = (HOOKPROC)GetProcAddress(g_persistentModule, "RDCbtProc");
  if(cbt)
    SetWindowsHookExW(WH_CBT, cbt, g_persistentModule, 0);
  if(!g_persistentHook)
  {
    FreeLibrary(g_persistentModule);
    g_persistentModule = NULL;
    return false;
  }
  return true;
}

void EndPersistentHook()
{
  if(g_persistentHook)
  {
    UnhookWindowsHookEx(g_persistentHook);
    g_persistentHook = NULL;
  }
  if(g_persistentModule)
  {
    FreeLibrary(g_persistentModule);
    g_persistentModule = NULL;
  }
}
}    // namespace RenderPro