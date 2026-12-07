#include <windows.h>

#include <string>

namespace
{
bool IsRegularFile(const std::wstring &path)
{
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

std::wstring PendingLegacyUpdate(const std::wstring &directory)
{
  WIN32_FIND_DATAW entry = {};
  const HANDLE search = FindFirstFileW((directory + L".bread-update-*").c_str(), &entry);
  if(search == INVALID_HANDLE_VALUE)
    return {};

  std::wstring archive;
  do
  {
    if(!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
       (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
      continue;

    const std::wstring stage = directory + entry.cFileName + L"\\";
    if(IsRegularFile(stage + L"ApplyBreadUpdate.ps1") && IsRegularFile(stage + L"update.zip"))
    {
      archive = stage + L"update.zip";
      break;
    }
  } while(FindNextFileW(search, &entry));
  FindClose(search);
  return archive;
}

struct WindowSearch
{
  DWORD processId;
  bool found = false;
};

BOOL CALLBACK FindMainWindow(HWND window, LPARAM parameter)
{
  WindowSearch &search = *reinterpret_cast<WindowSearch *>(parameter);
  DWORD ownerProcess = 0;
  GetWindowThreadProcessId(window, &ownerProcess);
  search.found = ownerProcess == search.processId && IsWindowVisible(window) &&
                 !GetWindow(window, GW_OWNER);
  return !search.found;
}

DWORD ChildExitCode(HANDLE process)
{
  DWORD exitCode = 1;
  GetExitCodeProcess(process, &exitCode);
  return exitCode;
}

DWORD WaitForLegacyRestart(HINSTANCE instance, const PROCESS_INFORMATION &child,
                           const std::wstring &archive)
{
  const ULONGLONG deadline = GetTickCount64() + 90000;
  for(;;)
  {
    WindowSearch search = {child.dwProcessId};
    EnumWindows(FindMainWindow, reinterpret_cast<LPARAM>(&search));
    if(search.found)
      break;
    if(WaitForSingleObject(child.hProcess, 50) == WAIT_OBJECT_0)
      return ChildExitCode(child.hProcess);
    if(GetTickCount64() >= deadline)
      return ERROR_TIMEOUT;
  }

  // Existing installers poll our PID's MainWindowHandle. Signal readiness only after the
  // actual GUI owns a visible window, without activating another window or adding a taskbar item.
  HWND ready = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"STATIC", L"",
                             WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, nullptr);
  if(!ready)
    return GetLastError();

  SetLayeredWindowAttributes(ready, 0, 0, LWA_ALPHA);
  ShowWindow(ready, SW_SHOWNOACTIVATE);
  const ULONGLONG cleanupDeadline = GetTickCount64() + 90000;
  while(IsRegularFile(archive) && GetTickCount64() < cleanupDeadline)
  {
    if(MsgWaitForMultipleObjects(1, &child.hProcess, FALSE, 100, QS_ALLINPUT) == WAIT_OBJECT_0)
      break;

    MSG message = {};
    while(PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
      DispatchMessageW(&message);
  }
  DestroyWindow(ready);
  return 0;
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR arguments, int)
{
  std::wstring module(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, module.data(), DWORD(module.size()));
  if(!length || length >= module.size())
    return 1;
  module.resize(length);
  const size_t slash = module.find_last_of(L"\\/");
  if(slash == std::wstring::npos)
    return 1;
  const std::wstring directory = module.substr(0, slash + 1);

  std::wstring executable = directory + L"RdcBread.exe";
  if(!IsRegularFile(executable))
    executable = directory + L"BreadUltra.exe";

  std::wstring command = L"\"" + executable + L"\"";
  if(arguments && *arguments)
    command += L" " + std::wstring(arguments);

  STARTUPINFOW inherited = {};
  GetStartupInfoW(&inherited);
  const bool inheritStandardHandles = (inherited.dwFlags & STARTF_USESTDHANDLES) != 0;
  STARTUPINFOW startup = {};
  startup.cb = sizeof(startup);
  if(inheritStandardHandles)
  {
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = inherited.hStdInput;
    startup.hStdOutput = inherited.hStdOutput;
    startup.hStdError = inherited.hStdError;
  }
  const std::wstring pendingUpdate = PendingLegacyUpdate(directory);
  PROCESS_INFORMATION child = {};
  if(!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, inheritStandardHandles, 0,
                     nullptr, nullptr, &startup, &child))
    return int(GetLastError());

  CloseHandle(child.hThread);
  DWORD exitCode = 0;
  if(!pendingUpdate.empty())
    exitCode = WaitForLegacyRestart(instance, child, pendingUpdate);
  else if(inheritStandardHandles)
  {
    WaitForSingleObject(child.hProcess, INFINITE);
    exitCode = ChildExitCode(child.hProcess);
  }
  CloseHandle(child.hProcess);
  return int(exitCode);
}
