/******************************************************************************
 * The MIT License (MIT)
 *
 * Copyright (c) 2026 BreadUltra Contributors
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

#pragma once

// Cross-process injection progress channel.
//
// The capture handoff mapping carries CaptureOptions and a large environment
// block, which makes it unsuitable for a lightweight observer. This second
// mapping contains only fixed-width POD fields so the MCP host can read it with
// ctypes and report exactly where an injection stalled: process open, remote
// allocation, remote thread, DllMain, hooks, target-control listen.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(RENDERDOC_PLATFORM_WIN32) || defined(_WIN32)
#include <windows.h>
#else
#error "bread_inject_status.h is Windows-only"
#endif

#define BREAD_STATUS_MAGIC 0x42524447u  // 'BRDG'
#define BREAD_STATUS_VERSION 3u
#define BREAD_STATUS_MAP_PREFIX "Local\\BreadStatus_"

enum BreadInjectStage : uint32_t
{
  BreadStage_None = 0,

  // injector-side progress
  BreadStage_InjectorStart = 10,
  BreadStage_ProcessOpened = 20,
  BreadStage_BitnessChecked = 25,
  BreadStage_RemoteMemoryAllocated = 30,
  BreadStage_RemoteMemoryWritten = 40,
  BreadStage_RemoteCallQueued = 50,
  BreadStage_RemoteCallReturned = 60,
  BreadStage_ModulePresent = 70,

  // target-side progress (written by the capture module)
  BreadStage_DllAttached = 100,
  BreadStage_ConfigLoaded = 110,
  BreadStage_HooksRegistered = 120,
  BreadStage_TargetControlReady = 130,
  BreadStage_GraphicsApiSeen = 140,
  BreadStage_PresentSeen = 150,

  BreadStage_Failed = 900,
};

enum BreadInjectMethod : uint32_t
{
  BreadMethod_Unknown = 0,
  BreadMethod_CreateRemoteThread = 1,
  BreadMethod_NtCreateThreadEx = 2,
  BreadMethod_RtlCreateUserThread = 3,
  BreadMethod_QueueUserApc = 4,
  BreadMethod_EarlyBirdApc = 5,
  BreadMethod_ThreadHijack = 6,
  BreadMethod_ManualMap = 7,
  BreadMethod_AppInit = 8,
  BreadMethod_WindowHook = 9,
};

enum BreadApiBit : uint32_t
{
  BreadApi_D3D11 = 1u << 0,
  BreadApi_D3D12 = 1u << 1,
  BreadApi_Vulkan = 1u << 2,
  BreadApi_OpenGL = 1u << 3,
  BreadApi_GLES = 1u << 4,
  BreadApi_D3D9 = 1u << 5,
  BreadApi_GDI = 1u << 6,
};

enum BreadStatusFlags : uint32_t
{
  BreadFlag_HooksRegistered = 1u << 0,
  BreadFlag_TargetControlReady = 1u << 1,
  BreadFlag_ConsoleAllocated = 1u << 2,
  BreadFlag_ModuleLoaded = 1u << 3,
  BreadFlag_Injected = 1u << 4,
};

#pragma pack(push, 8)
struct BreadStatusData
{
  uint32_t magic;           // 0
  uint32_t version;         // 4
  volatile uint32_t stage;  // 8
  uint32_t lastError;       // 12
  uint64_t startedTick;     // 16
  uint64_t stageTick;       // 24
  uint64_t moduleBase;      // 32
  uint32_t injectorPid;     // 40
  uint32_t injectorTid;     // 44
  uint32_t method;          // 48
  uint32_t flags;           // 52
  uint32_t apiMask;         // 56
  uint32_t presentCount;    // 60
  uint32_t hookedModules;   // 64
  uint32_t reserved32;      // 68
  char stageText[64];       // 72
  char detail[192];         // 136
  char moduleName[64];      // 328
  char methodName[32];      // 392
  char reserved[24];        // 424  total 448
};
#pragma pack(pop)

static_assert(sizeof(BreadStatusData) == 448, "BreadStatusData layout is shared with the MCP host");

inline void BreadStatusFormatMappingName(DWORD pid, char *outBuf, size_t outSize)
{
  _snprintf_s(outBuf, outSize, _TRUNCATE, BREAD_STATUS_MAP_PREFIX "%lu", (unsigned long)pid);
}

inline const char *BreadStageName(uint32_t stage)
{
  switch(stage)
  {
    case BreadStage_InjectorStart: return "injector_start";
    case BreadStage_ProcessOpened: return "process_opened";
    case BreadStage_BitnessChecked: return "bitness_checked";
    case BreadStage_RemoteMemoryAllocated: return "remote_memory_allocated";
    case BreadStage_RemoteMemoryWritten: return "remote_memory_written";
    case BreadStage_RemoteCallQueued: return "remote_call_queued";
    case BreadStage_RemoteCallReturned: return "remote_call_returned";
    case BreadStage_ModulePresent: return "module_present";
    case BreadStage_DllAttached: return "dll_attached";
    case BreadStage_ConfigLoaded: return "config_loaded";
    case BreadStage_HooksRegistered: return "hooks_registered";
    case BreadStage_TargetControlReady: return "target_control_ready";
    case BreadStage_GraphicsApiSeen: return "graphics_api_seen";
    case BreadStage_PresentSeen: return "present_seen";
    case BreadStage_Failed: return "failed";
    default: return "none";
  }
}

inline void BreadStatusSetText(char *dst, size_t dstSize, const char *text)
{
  if(!dst || dstSize == 0)
    return;
  dst[0] = 0;
  if(!text)
    return;
  strncpy_s(dst, dstSize, text, _TRUNCATE);
}

inline void BreadStatusStage(BreadStatusData *data, uint32_t stage, const char *text = NULL,
                             uint32_t lastError = 0)
{
  if(!data || data->magic != BREAD_STATUS_MAGIC)
    return;

  // Flags are independent evidence bits: a stage that is already further along must not suppress
  // the fact that hooks were armed, so record them before the monotonic stage check.
  if(stage == BreadStage_TargetControlReady)
    InterlockedOr((volatile LONG *)&data->flags, BreadFlag_TargetControlReady);
  if(stage == BreadStage_HooksRegistered)
    InterlockedOr((volatile LONG *)&data->flags, BreadFlag_HooksRegistered);

  // Stages are monotonic: a later observer must never be told that a completed step regressed,
  // regardless of which thread writes last (loader thread vs hook registration).
  const uint32_t current = (uint32_t)InterlockedCompareExchange((volatile LONG *)&data->stage, 0, 0);
  if(stage != BreadStage_Failed && current != BreadStage_Failed && stage < current)
    return;

  if(text)
    BreadStatusSetText(data->stageText, sizeof(data->stageText), text);
  BreadStatusSetText(data->detail, sizeof(data->detail), BreadStageName(stage));
  if(lastError)
  {
    InterlockedExchange((volatile LONG *)&data->lastError, (LONG)lastError);
    char errText[64];
    _snprintf_s(errText, sizeof(errText), _TRUNCATE, "win32 error %lu", (unsigned long)lastError);
    BreadStatusSetText(data->detail, sizeof(data->detail), errText);
  }
  if(stage == BreadStage_Failed)
    BreadStatusSetText(data->detail, sizeof(data->detail), text ? text : "failed");
  data->stageTick = GetTickCount64();
  InterlockedExchange((volatile LONG *)&data->stage, (LONG)stage);
}

inline void BreadStatusApi(BreadStatusData *data, uint32_t apiBit, const char *apiName)
{
  if(!data || data->magic != BREAD_STATUS_MAGIC)
    return;
  InterlockedOr((volatile LONG *)&data->apiMask, (LONG)apiBit);
  if(apiName)
    BreadStatusSetText(data->stageText, sizeof(data->stageText), apiName);
  data->stageTick = GetTickCount64();
  InterlockedExchange((volatile LONG *)&data->stage, (LONG)BreadStage_GraphicsApiSeen);
}

inline void BreadStatusPresent(BreadStatusData *data)
{
  if(!data || data->magic != BREAD_STATUS_MAGIC)
    return;
  InterlockedIncrement((volatile LONG *)&data->presentCount);
  data->stageTick = GetTickCount64();
  InterlockedExchange((volatile LONG *)&data->stage, (LONG)BreadStage_PresentSeen);
}

inline BreadStatusData *BreadStatusCreate(DWORD pid, HANDLE *outMapping)
{
  char name[128] = {0};
  BreadStatusFormatMappingName(pid, name, sizeof(name));
  HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                      sizeof(BreadStatusData), name);
  if(!mapping)
    return NULL;
  BreadStatusData *data = (BreadStatusData *)MapViewOfFile(
      mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(BreadStatusData));
  if(!data)
  {
    CloseHandle(mapping);
    return NULL;
  }
  memset(data, 0, sizeof(BreadStatusData));
  data->magic = BREAD_STATUS_MAGIC;
  data->version = BREAD_STATUS_VERSION;
  data->startedTick = GetTickCount64();
  data->stageTick = data->startedTick;
  data->injectorPid = GetCurrentProcessId();
  data->injectorTid = GetCurrentThreadId();
  if(outMapping)
    *outMapping = mapping;
  return data;
}

inline BreadStatusData *BreadStatusOpen(DWORD pid, HANDLE *outMapping)
{
  char name[128] = {0};
  BreadStatusFormatMappingName(pid, name, sizeof(name));
  HANDLE mapping = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
  if(!mapping)
    return NULL;
  BreadStatusData *data = (BreadStatusData *)MapViewOfFile(
      mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(BreadStatusData));
  if(!data || data->magic != BREAD_STATUS_MAGIC || data->version != BREAD_STATUS_VERSION)
  {
    if(data)
      UnmapViewOfFile(data);
    CloseHandle(mapping);
    return NULL;
  }
  if(outMapping)
    *outMapping = mapping;
  return data;
}
