"""Run disposable GUIs on a private desktop and own their complete process trees."""
import ctypes
from ctypes import wintypes as wt
import json
import os
from pathlib import Path
import subprocess
import time
import uuid

from build_fs import logical_path, temporary_directory


class _Startup(ctypes.Structure):
    _fields_ = [('cb', wt.DWORD), ('reserved', wt.LPWSTR), ('desktop', wt.LPWSTR),
                ('title', wt.LPWSTR), ('x', wt.DWORD), ('y', wt.DWORD),
                ('sx', wt.DWORD), ('sy', wt.DWORD), ('cx', wt.DWORD), ('cy', wt.DWORD),
                ('fill', wt.DWORD), ('flags', wt.DWORD), ('show', wt.WORD),
                ('reservedSize', wt.WORD), ('reserved2', ctypes.c_void_p),
                ('stdin', wt.HANDLE), ('stdout', wt.HANDLE), ('stderr', wt.HANDLE)]


class _Process(ctypes.Structure):
    _fields_ = [('process', wt.HANDLE), ('thread', wt.HANDLE),
                ('pid', wt.DWORD), ('tid', wt.DWORD)]


class _Limits(ctypes.Structure):
    _fields_ = [('processTime', ctypes.c_longlong), ('jobTime', ctypes.c_longlong),
                ('flags', wt.DWORD), ('minWorkingSet', ctypes.c_size_t),
                ('maxWorkingSet', ctypes.c_size_t), ('activeProcesses', wt.DWORD),
                ('affinity', ctypes.c_size_t), ('priority', wt.DWORD), ('scheduling', wt.DWORD)]


class _ExtendedLimits(ctypes.Structure):
    _fields_ = [('basic', _Limits), ('ioCounters', ctypes.c_ulonglong * 6),
                ('processMemory', ctypes.c_size_t), ('jobMemory', ctypes.c_size_t),
                ('peakProcessMemory', ctypes.c_size_t), ('peakJobMemory', ctypes.c_size_t)]


class _Accounting(ctypes.Structure):
    _fields_ = [('totalUser', ctypes.c_longlong), ('totalKernel', ctypes.c_longlong),
                ('periodUser', ctypes.c_longlong), ('periodKernel', ctypes.c_longlong),
                ('pageFaults', wt.DWORD), ('total', wt.DWORD), ('active', wt.DWORD),
                ('terminated', wt.DWORD)]


def _check(ok):
    if not ok:
        raise ctypes.WinError(ctypes.get_last_error())


class _DesktopJob:
    def __init__(self):
        self.kernel = kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        self.user = user = ctypes.WinDLL('user32', use_last_error=True)
        self.advapi = advapi = ctypes.WinDLL('advapi32', use_last_error=True)
        self.window_callback = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
        kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wt.LPCWSTR]
        kernel.CreateJobObjectW.restype = wt.HANDLE
        kernel.SetInformationJobObject.argtypes = [wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD]
        kernel.QueryInformationJobObject.argtypes = [wt.HANDLE, ctypes.c_int, ctypes.c_void_p,
                                                    wt.DWORD, ctypes.POINTER(wt.DWORD)]
        kernel.AssignProcessToJobObject.argtypes = [wt.HANDLE, wt.HANDLE]
        kernel.IsProcessInJob.argtypes = [wt.HANDLE, wt.HANDLE, ctypes.POINTER(wt.BOOL)]
        kernel.CreateProcessW.argtypes = [
            wt.LPCWSTR, wt.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, wt.BOOL, wt.DWORD,
            ctypes.c_void_p, wt.LPCWSTR, ctypes.POINTER(_Startup), ctypes.POINTER(_Process)]
        kernel.ResumeThread.argtypes = [wt.HANDLE]
        kernel.ResumeThread.restype = wt.DWORD
        kernel.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
        kernel.WaitForSingleObject.restype = wt.DWORD
        kernel.GetExitCodeProcess.argtypes = [wt.HANDLE, ctypes.POINTER(wt.DWORD)]
        kernel.TerminateProcess.argtypes = [wt.HANDLE, wt.UINT]
        kernel.TerminateJobObject.argtypes = [wt.HANDLE, wt.UINT]
        kernel.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
        kernel.OpenProcess.restype = wt.HANDLE
        kernel.QueryFullProcessImageNameW.argtypes = [
            wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]
        kernel.CloseHandle.argtypes = [wt.HANDLE]
        user.CreateDesktopW.argtypes = [wt.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p,
                                       wt.DWORD, wt.DWORD, ctypes.c_void_p]
        user.CreateDesktopW.restype = wt.HANDLE
        user.CloseDesktop.argtypes = [wt.HANDLE]
        user.EnumDesktopWindows.argtypes = [wt.HANDLE, self.window_callback, wt.LPARAM]
        user.IsWindowVisible.argtypes = [wt.HWND]
        user.GetWindow.argtypes = [wt.HWND, wt.UINT]
        user.GetWindow.restype = wt.HWND
        user.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
        user.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
        advapi.OpenProcessToken.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(wt.HANDLE)]
        advapi.GetTokenInformation.argtypes = [
            wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD)]
        self.job = self.desktop = None
        self.processes = []
        self.window_processes = {}
        self.desktop_name = 'BreadProfile' + uuid.uuid4().hex

    def __enter__(self):
        try:
            self.job = self.kernel.CreateJobObjectW(None, None)
            _check(self.job)
            limits = _ExtendedLimits()
            limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            _check(self.kernel.SetInformationJobObject(
                self.job, 9, ctypes.byref(limits), ctypes.sizeof(limits)))
            self.desktop = self.user.CreateDesktopW(self.desktop_name, None, None, 0, 0x01ff, None)
            _check(self.desktop)
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def elevated(self, process):
        token = wt.HANDLE()
        _check(self.advapi.OpenProcessToken(process, 0x0008, ctypes.byref(token)))  # TOKEN_QUERY
        try:
            elevation, size = wt.DWORD(), wt.DWORD()
            _check(self.advapi.GetTokenInformation(
                token, 20, ctypes.byref(elevation), ctypes.sizeof(elevation), ctypes.byref(size)))
            return bool(elevation.value)  # TokenElevation
        finally:
            self.kernel.CloseHandle(token)

    def launch(self, executable, arguments, environment, *, require_elevated=False):
        startup = _Startup()
        startup.cb, startup.desktop = ctypes.sizeof(startup), self.desktop_name
        command = ctypes.create_unicode_buffer(subprocess.list2cmdline(
            [str(executable), *map(str, arguments)]))
        block = ctypes.create_unicode_buffer('\0'.join(
            f'{key}={value}' for key, value in sorted(environment.items(), key=lambda item: item[0].upper()))
            + '\0\0')
        process = _Process()
        # CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED
        _check(self.kernel.CreateProcessW(str(executable), command, None, None, False, 0x08000404,
                                        block, str(executable.parent), ctypes.byref(startup), ctypes.byref(process)))
        self.processes.append(process)
        try:
            # Assign before resuming so launcher children and detached sidecars stay in this job.
            _check(self.kernel.AssignProcessToJobObject(self.job, process.process))
            if require_elevated and not self.elevated(process.process):
                raise RuntimeError(f'{executable.name} did not start with an elevated token')
            _check(self.kernel.ResumeThread(process.thread) != 0xffffffff)
        except BaseException:
            self.kernel.TerminateProcess(process.process, 1)
            raise
        return process

    def wait(self, process, timeout):
        status = self.kernel.WaitForSingleObject(process.process, timeout * 1000)
        if status == 0x102:  # WAIT_TIMEOUT
            raise TimeoutError(f'Portable process {process.pid} did not exit within {timeout} seconds')
        _check(status == 0)
        code = wt.DWORD()
        _check(self.kernel.GetExitCodeProcess(process.process, ctypes.byref(code)))
        return code.value

    def main_windows(self, executable, title_prefix):
        windows = {}

        @self.window_callback
        def visit(window, _):
            if self.user.IsWindowVisible(window) and not self.user.GetWindow(window, 4):  # GW_OWNER
                title = ctypes.create_unicode_buffer(1024)
                self.user.GetWindowTextW(window, title, len(title))
                if title.value.startswith(title_prefix):
                    pid = wt.DWORD()
                    self.user.GetWindowThreadProcessId(window, ctypes.byref(pid))
                    if pid.value:
                        windows[pid.value] = title.value
            return True

        self.user.EnumDesktopWindows(self.desktop, visit, 0)
        expected = os.path.normcase(str(executable))
        instances = []
        for pid, title in sorted(windows.items()):
            # Query the window owner and hold its handle for shutdown synchronization.
            process = self.kernel.OpenProcess(0x101000, False, pid)  # SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION
            if not process:
                continue
            try:
                owned = wt.BOOL()
                path = ctypes.create_unicode_buffer(32768)
                size = wt.DWORD(len(path))
                if (self.kernel.IsProcessInJob(process, self.job, ctypes.byref(owned)) and owned.value
                        and self.kernel.QueryFullProcessImageNameW(process, 0, path, ctypes.byref(size))
                        and os.path.normcase(path.value) == expected):
                    instances.append({'pid': pid, 'windowTitle': title, 'elevated': self.elevated(process)})
                    if pid not in self.window_processes:
                        self.window_processes[pid] = process
                        process = None
            finally:
                if process:
                    self.kernel.CloseHandle(process)
        return instances

    def __exit__(self, exc_type, error, trace):
        if self.job:
            self.kernel.TerminateJobObject(self.job, 1)
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                accounting = _Accounting()
                if not self.kernel.QueryInformationJobObject(
                        self.job, 1, ctypes.byref(accounting), ctypes.sizeof(accounting), None) or not accounting.active:
                    break
                time.sleep(0.05)
            self.kernel.CloseHandle(self.job)
        for process in self.window_processes.values():
            self.kernel.WaitForSingleObject(process, 5000)
            self.kernel.CloseHandle(process)
        for process in self.processes:
            self.kernel.WaitForSingleObject(process.process, 5000)
            self.kernel.CloseHandle(process.process)
            self.kernel.CloseHandle(process.thread)
        if self.desktop:
            self.user.CloseDesktop(self.desktop)


def run_gui(executable, fixture, environment, timeout=90):
    with _DesktopJob() as job:
        process = job.launch(executable, ['--ui-script', fixture], environment)
        return job.wait(process, timeout)


def verify_launcher_instances(application, expected_window_prefix, launch_count):
    """Verify consecutive normal launches in one isolated profile and desktop."""
    from package_portable import RELEASE_GUI, RELEASE_LAUNCHER, RELEASE_MARKER
    from verify_portable_profile import discard_generated_bytecode, profile_environment

    application = Path(application).resolve()
    if not (application / RELEASE_MARKER).is_file():
        raise ValueError('Launcher validation requires the actual portable package marker')
    if launch_count < 2:
        raise ValueError('Launcher validation requires at least two launches')
    launcher = application / RELEASE_LAUNCHER
    main_executable = application / RELEASE_GUI
    with discard_generated_bytecode(application), temporary_directory(prefix='Bread-launchers-') as temp:
        root = logical_path(temp)
        env, profile = profile_environment(os.environ, root)
        env['TEMP'] = env['TMP'] = str(root)
        profile.mkdir(parents=True, exist_ok=True)
        # Avoid first-run prompts within the shared disposable profile.
        (profile / 'UI.config').write_text(json.dumps({
            'rdocConfigData': 1, 'Analytics_TotalOptOut': True,
            'CheckUpdate_AllowChecks': False, 'Tips_HasSeenFirst': True,
        }), encoding='utf-8')
        with _DesktopJob() as job:
            launchers = []
            for _ in range(launch_count):
                process = job.launch(launcher, [], env, require_elevated=True)
                code = job.wait(process, 30)
                if code:
                    raise RuntimeError(f'{RELEASE_LAUNCHER} exited with code {code}')
                launchers.append({'pid': process.pid, 'elevated': True})
            deadline = time.monotonic() + 90
            while time.monotonic() < deadline:
                instances = job.main_windows(main_executable, expected_window_prefix)
                if len(instances) == launch_count:
                    if not all(instance['elevated'] for instance in instances):
                        raise RuntimeError(f'{RELEASE_GUI} launched without an elevated token: {instances}')
                    return {'launchCount': launch_count, 'launchers': launchers, 'simultaneousWindows': instances}
                time.sleep(0.1)
            raise RuntimeError(f'Expected {launch_count} simultaneous {RELEASE_GUI} windows, found {instances}')
