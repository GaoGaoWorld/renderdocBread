# 模块加载与 RenderDoc 挂钩 —— AI 可直接引用的规范

## 目标
把 RenderDoc 以用户态方式加载进目标进程，并让它真正挂上图形 API 钩子。

## 硬性约束
- **不要用 AppInit_DLLs**：Win10 已硬化，未签名模块不会被加载；且需要 8.3 短名
- **不要用远程线程创建**：目标进程的完整性检查会优先关注这条路径
- **不要只 LoadLibrary(renderdoc.dll)**：不会挂钩，必须走 shim 协议

## 架构
```
宿主(注入发起)
  ├─ 写共享内存 RenderDocGlobalHookData64 (ShimData)
  └─ SetWindowsHookEx(WH_CBT / WH_GETMESSAGE, dwThreadId=0)
        ↓ 目标进程创建窗口/取消息时，系统映射
rdhook64.dll (注入器)
  └─ LoadLibrary(renderdocshim64.dll)
        ↓ 读共享内存
renderdocshim64.dll (官方 shim)
  ├─ 匹配 pathmatchstring
  ├─ LoadLibrary(rdocpath = system_load.dll)
  └─ INTERNAL_SetCaptureOptions(opts) / INTERNAL_SetLogFile(capfile)
        ↓
system_load.dll (renderdoc.dll 改名)
  └─ 注册 D3D11/D3D12/DXGI/GL/Vulkan 钩子 → overlay + 抓帧
```

## 数据结构
```c
struct ShimData {
  wchar_t       pathmatchstring[2048];
  wchar_t       rdocpath[2048];
  char          debuglog[2048];
  char          capfile[2048];
  unsigned char opts[512];      // 二进制 CaptureOptions
};
// x64: "RenderDocGlobalHookData64"   x86: "RenderDocGlobalHookData32"
```

## 步骤
1. **写注入器 DLL**：导出 `RDGetMsgProc`(WH_GETMESSAGE) 与 `RDCbtProc`(WH_CBT)，
   首次触发时 `LoadLibrary` 同目录 `renderdocshim64.dll`（兜底 `system_load.dll`）。
   - 禁止在 `DllMain` 里 LoadLibrary（加载器锁 → 错误 1114）
   - 用 `InterlockedCompareExchange(&g_done,1,0)` 保证只执行一次
2. **宿主创建共享内存**并填好五个字段，句柄保持到注入完成
3. **目标启动前**装常驻钩子：`WH_CBT` + `WH_GETMESSAGE`，`dwThreadId=0`
4. **催消息**：轮询目标 pid，向其所有窗口 `PostMessage(WM_NULL)`
5. **多轮重试 + 校验**：用 `CreateToolhelp32Snapshot` 检查目标里是否出现 `rdhook64.dll`
6. **成功后** `EndPersistentHook()` 卸载钩子

## 成功判据（日志）
| 日志 | 含义 |
|---|---|
| `Loading into <exe>` | DLL 进去了 |
| `Registering D3D11/D3D12/DXGI/... hooks` | 钩子已注册 |
| `Adding D3D12 device frame capturer` | **真正挂上设备（决定性）** |
| 游戏左上角 `Capturing D3D12. Frame: N ...` | overlay 生效 |
| `%TEMP%\*_frameNN.rdc` | 抓帧成功 |

## 失败模式
| 现象 | 原因 | 处理 |
|---|---|---|
| 进程里有 DLL 但无任何日志 | 没走 shim 协议 | 加载 shim，不要直接加载 renderdoc |
| 有 `Registering` 无 `Adding D3D12` | 注入晚于设备创建 | 先装钩子再启动游戏；D3D12 必须早于设备 |
| `LoadLibrary failed 1114` | DllMain 里加载 DLL | 改到钩子过程里 |
| `SetWindowsHookEx` 返回 87 | 逐线程挂钩，线程无消息队列 | 用 `dwThreadId=0` 桌面级 |
| 加载成功但无 overlay | 完整性检查拦截 | 见下 |

## 完整性检查（关键结论）
`ACE-ADVT` / `ACE-BASE` 等内核驱动会拦截 `CreateToolhelp32Snapshot`：

```
win32_hook.cpp - Warning - CreateToolhelp32Snapshot() -> 0x00000018 (ERROR_BAD_LENGTH)
```

后果：RenderDoc 无法枚举已加载模块 → 无法 patch 其 IAT →
游戏创建图形设备时走原始函数 → 无 overlay、抓不到帧。

可选绕过：直接遍历 PEB 加载器链表（`__readgsqword(0x60)` → `PEB->Ldr->InMemoryOrderModuleList`），
不需要任何 API。若仍失败，说明存在内存写入层面的拦截，用户态方案基本到头。

**凡是带内核级完整性校验的标题，这套用户态加载大概率只能"进去"，不能"挂钩"。**

## 与内核（r0）的关系
本方案 100% 用户态：无远程线程、无驱动调用、无内核读写。
原版附带的 `DXReport_driver.sys` 经静态审计为只读（`MmProbeAndLockPages` 引用 0 处），
不具备内核写入能力，因此**不是** r0 注入，仅用于读取内核模块信息。
