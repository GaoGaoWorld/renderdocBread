#include "RenderProHookData.h"

#include <windows.h>

namespace RenderPro
{
// Mirrors renderdocshim/renderdocshim.h
struct ShimData
{
  wchar_t pathmatchstring[2048];
  wchar_t rdocpath[2048];
  char debuglog[2048];
  char capfile[2048];
  unsigned char opts[512];
};

static const char *kMappingName = "RenderDocGlobalHookData64";
static HANDLE g_mapping = NULL;

void ClearHookData()
{
  if(g_mapping)
  {
    CloseHandle(g_mapping);
    g_mapping = NULL;
  }
}

bool PrepareHookData(const QString &pathMatch, const QString &rdocPath, const QString &capFile,
                     const QString &debugLog, const void *optsBlob, int optsSize)
{
  ClearHookData();

  g_mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(ShimData),
                                 kMappingName);
  if(!g_mapping)
    return false;

  ShimData *data = (ShimData *)MapViewOfFile(g_mapping, FILE_MAP_WRITE, 0, 0, sizeof(ShimData));
  if(!data)
  {
    ClearHookData();
    return false;
  }

  memset(data, 0, sizeof(ShimData));

  const wchar_t *pm = (const wchar_t *)pathMatch.utf16();
  const wchar_t *rp = (const wchar_t *)rdocPath.utf16();
  wcsncpy_s(data->pathmatchstring, 2048, pm, _TRUNCATE);
  wcsncpy_s(data->rdocpath, 2048, rp, _TRUNCATE);
  strncpy_s(data->debuglog, 2048, debugLog.toUtf8().constData(), _TRUNCATE);
  strncpy_s(data->capfile, 2048, capFile.toUtf8().constData(), _TRUNCATE);

  if(optsBlob && optsSize > 0)
    memcpy(data->opts, optsBlob, optsSize > 512 ? 512 : (size_t)optsSize);

  UnmapViewOfFile(data);
  return true;
}
}    // namespace RenderPro
