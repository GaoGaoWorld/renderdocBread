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

#include <stdint.h>
#include <stdio.h>
#include <windows.h>
#include "api/replay/capture_options.h"

// Shared memory handoff between the injector and BreadCapture.dll so that
// early-injection strategies (such as QueueUserAPC or NtCreateThreadEx) can
// configure capture options, log paths and environment modifications and read
// back the target control ident without requiring additional CreateRemoteThread calls.
struct RdcInjectInitEnvEntry
{
  char name[256];
  char value[1024];
  uint32_t mod;
  uint32_t sep;
};

struct RdcInjectInitData
{
  uint32_t magic;
  uint32_t version;
  volatile LONG ready;
  volatile LONG targetIdent;
  char capfile[1024];
  char debuglog[1024];
  CaptureOptions opts;
  uint32_t envCount;
  RdcInjectInitEnvEntry env[32];
};

static const uint32_t RDC_INJECT_INIT_MAGIC = 0x52444349u;    // 'RDCI'
static const uint32_t RDC_INJECT_INIT_VERSION = 1u;

inline void FormatRdcInjectInitMappingName(DWORD pid, char *outBuf, size_t outSize)
{
  _snprintf_s(outBuf, outSize, _TRUNCATE, "Local\\BreadHandoff_%lu", (unsigned long)pid);
}
