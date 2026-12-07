# Environment blockers

Two conditions stop a title before any connection route can matter. Both look like "the game is
broken" from the outside, and both cost the operator a full debugging session if you discover them
by trial and error. Check them first when a title exits within seconds and nothing you did to the
module could have caused it.

## 1. The title's kernel the title's own startup service is not running

Many protected titles ship a kernel driver and a Windows service that must both be live before the
game will initialise. When the service is stopped the game starts, reaches its early checks, and
exits — often within a few seconds, with a small non-zero exit code and no window.

Read the real state instead of guessing from the exit code:

```powershell
Get-Service | Where-Object { $_.Name -match 'AntiCheat|ACE|Guard' -or $_.DisplayName -match 'AntiCheat|ACE|Guard' } |
  Select-Object Name, DisplayName, Status, StartType
Get-CimInstance Win32_SystemDriver |
  Where-Object { $_.Name -match 'ACE|Guard' -or $_.DisplayName -match 'AntiCheat|ACE|Guard' } |
  Select-Object Name, DisplayName, State, StartMode, ExitCode
```

`State = Stopped` together with a stale `ExitCode` (31 is common) means the driver failed on an
earlier attempt and nobody retried. Start the service, then the driver, then launch the title
again:

```powershell
Start-Service -Name '<service name>'
Start-Service -Name '<driver name>'    # if the driver is exposed as a service
```

Both need elevation. After they are `Running`, a launch that previously died in four seconds will
survive. Confirm the title now reaches a window before you spend any time on the module.

Do not treat the exit code alone as evidence: the same code appears for a missing launcher ticket.
The service and driver state is the discriminator.

## 2. A launching command's job object kills the title when the command exits

Any process created by a shell invocation is placed in that shell's job object. When the command
returns, Windows tears the job down and the title goes with it — several seconds after a seemingly
successful start, often just after the window appears. The title looks like it crashed by itself.

Symptom to recognise: the game reaches a window, the monitoring loop ends, and the process is gone
in the next command with no crash log and no exit code you can read.

Start detached so the title outlives the command that started it:

```powershell
$result = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
  CommandLine = '<exact command line>'
  CurrentDirectory = '<working directory>'
}
$result.ProcessId
```

`Win32_Process.Create` runs through the WMI provider, not through your shell, so the process is not
in your job object. The command returns immediately and the title keeps running.

Verify survival explicitly before continuing:

```powershell
Start-Sleep -Seconds 8
Get-Process -Id <pid> -ErrorAction SilentlyContinue | Select-Object Id, ProcessName, StartTime
```

An empty result means it died anyway, and the cause is the title's own check — go back to
`symptom-triage.md`.

## Order of checks

When a protected title refuses to stay up, work in this order. Each step removes one class of
cause and costs seconds rather than minutes:

1. the title's own startup service and kernel driver `Running`
2. start command carries the launcher's own arguments (`launcher-dispatch.md`)
3. the start is detached from any job object
4. only then choose a connection route (`connection-routes.md`)

Trying routes before clearing these makes every failure ambiguous, which is what turns a
five-minute task into a fifteen-minute one.

## Read the exit evidence before changing parameters

A title that dies early has already recorded why. Before trying a different launch flag, spend one
command reading what it wrote:

```powershell
# the title's own log directory (usually beside the executable or under the user's saved data)
Get-ChildItem <title dir> -Recurse -Include *.log -ErrorAction SilentlyContinue |
  Sort-Object LastWriteTime -Descending | Select-Object -First 3 FullName, Length, LastWriteTime

# the launcher's log directory under the user's local application data
Get-ChildItem $env:LOCALAPPDATA -Directory -ErrorAction SilentlyContinue |
  Where-Object { $_.Name -like '*Launcher*' } |
  ForEach-Object { Get-ChildItem $_.FullName -Recurse -Include *.log -ErrorAction SilentlyContinue }

# the crash bucket and faulting module
Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=(Get-Date).AddMinutes(-10)} -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match 'faulting module|0x' } | Select-Object -First 3 TimeCreated, Message
```

The launcher's log usually contains the exact command line it would have used, including the
session arguments the direct start omitted. That is one read instead of ten guessed flag
combinations, and it is the same evidence the playbook record needs.

Two identical failures under different flags mean the flag is not the variable. Go back to the
evidence rather than adding a third guess.

