"""Verify embedded UAC manifests without running the release executables."""

import argparse
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
from xml.etree import ElementTree

from release_policy import load_policy

LOAD_LIBRARY_AS_DATAFILE = 0x00000002
LOAD_LIBRARY_AS_IMAGE_RESOURCE = 0x00000020
RT_MANIFEST = 24
APPLICATION_MANIFEST_ID = 1
UAC_NAMESPACE = "urn:schemas-microsoft-com:asm.v3"


def read_application_manifest(executable):
    if os.name != "nt":
        raise ValueError("Inspecting Windows executable manifests requires Windows")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    handle = wintypes.HANDLE

    def bind(name, result_type, *argument_types):
        function = getattr(kernel, name)
        function.restype = result_type
        function.argtypes = argument_types
        return function

    load = bind("LoadLibraryExW", handle, wintypes.LPCWSTR, handle, wintypes.DWORD)
    free = bind("FreeLibrary", wintypes.BOOL, handle)
    find = bind("FindResourceW", handle, handle, ctypes.c_void_p, ctypes.c_void_p)
    size_of = bind("SizeofResource", wintypes.DWORD, handle, handle)
    load_resource = bind("LoadResource", handle, handle, handle)
    lock_resource = bind("LockResource", ctypes.c_void_p, handle)

    module = load(str(executable.resolve(strict=True)), None,
                  LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)
    if not module:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        resource = find(module, APPLICATION_MANIFEST_ID, RT_MANIFEST)
        if not resource:
            raise ValueError(f"{executable.name} has no embedded application manifest")
        size = size_of(module, resource)
        data = load_resource(module, resource)
        address = lock_resource(data) if data else None
        if not size or not address:
            raise ValueError(f"Cannot read the embedded manifest in {executable.name}")
        return ctypes.string_at(address, size)
    finally:
        free(module)


def verify_execution_level(executable, expected_level):
    try:
        manifest = ElementTree.fromstring(read_application_manifest(executable))
    except ElementTree.ParseError as error:
        raise ValueError(f"Invalid embedded manifest XML in {executable.name}: {error}") from error
    entries = manifest.findall("./uac:trustInfo/uac:security/uac:requestedPrivileges/uac:requestedExecutionLevel",
                               {"uac": UAC_NAMESPACE})
    if len(entries) != 1 or entries[0].get("level") != expected_level or entries[0].get("uiAccess") != "false":
        raise ValueError(f"{executable.name} must embed requestedExecutionLevel "
                         f"level={expected_level!r} and uiAccess='false'")


def verify_portable_executables(directory, layout):
    for name in (layout["launcherExecutable"], layout["mainExecutable"]):
        verify_execution_level(directory / name, layout["windowsUacExecutionLevel"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--application", type=Path, required=True)
    args = parser.parse_args()
    try:
        layout = load_policy()["portableLayout"]
        verify_portable_executables(args.application, layout)
    except (OSError, ValueError) as error:
        parser.exit(1, f"Windows manifest verification failed: {error}\n")
    print(f"Verified {layout['windowsUacExecutionLevel']} manifests in "
          f"{layout['launcherExecutable']} and {layout['mainExecutable']}")


if __name__ == "__main__":
    main()
