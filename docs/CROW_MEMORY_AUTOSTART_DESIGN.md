# Crow Memory Auto-Start Design

## Version
- **Version:** 1.5.0
- **Date:** 2026-06-13 (original), revised 2026-11-26 for the native C++20 release
- **Status:** Superseded by the serverless architecture
- **Scope:** Windows 10/11, standard user account (non-elevated), Zoo Code / Roo Code / Kimi Code clients
- **Current Status (2026-11-26):** **Crow Memory 1.5.0 has no auto-start mechanism at all.** There is no server, no listening port, no scheduler task, no Startup-folder shortcut, and no Python process to keep alive. Memory is read and written by the native `crow` binary, which the host agent spawns on demand as a short-lived process. The Task Scheduler / Startup-folder design described below applied to the retired v1.4 HTTP+SSE server and is kept only as historical record.

---

## 1. What replaced auto-start

### 1.1 The old problem this document solved

The v1.4 edition ran a long-lived Python server (`crow_mcp_server.py`) that held two listeners and had to be alive before an IDE connected. That created four problems: it needed a logon trigger, it could start twice, it raced IDE startup, and it needed a health signal. Every one of those problems came from having a server in the first place.

### 1.2 The v1.5.0 answer: no server, so no auto-start

Crow Memory 1.5.0 is one native C++20 binary (`crow` / `crow.exe`) that reads and writes `<CROW_HOME>/crow.db` directly. The host agent runs it as a short-lived child process on its own hot path:

| Trigger | Command the host runs | Lifetime |
|---------|----------------------|----------|
| Session start | `<CROW_BIN> hook session-start --format text` | one process, exits 0 |
| Prompt submit | `<CROW_BIN> hook pre-invocation --format text` | one process, exits 0 |
| After shell tool | `<CROW_BIN> hook post-tool --format text` | one process, exits 0 |
| MCP tool call | `<CROW_BIN> serve-stdio` | one process per client session |
| Install / upgrade | `crow install` | one process, exits 0 |

`<CROW_BIN>` is the installed binary path (`<CROW_HOME>/bin/crow.exe` on Windows, `<CROW_HOME>/bin/crow` elsewhere). `crow install` writes it into each tool's config.

Because every invocation is a fresh process that opens the database, uses it, and exits, there is nothing to keep alive:

- **No logon trigger is needed.** Nothing has to be running before the first prompt.
- **No duplicate-instance problem exists.** Each process opens the same SQLite file under WAL; SQLite locking, not port binding, serializes access.
- **No startup race exists.** The first hook call *is* the start.
- **No health endpoint is needed.** A hook that cannot reach the database prints nothing and exits 0, so the host agent is never blocked.
- **No Python runtime, virtualenv, or model download is needed at logon.** The encoder model is installed once by `crow install` under `<CROW_HOME>/models/`.

### 1.3 Removing a v1.4 auto-start registration

If a machine still carries the v1.4 auto-start artifacts, remove them by hand. They reference `start_crow_sse.bat`, ports 9020/9021, and a Python interpreter, none of which v1.5.0 uses:

```powershell
# 1. Task Scheduler task (may not exist; that is fine)
schtasks /delete /tn "CrowMemoryAuto" /f

# 2. Startup-folder shortcut
Remove-Item "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\Startup\Crow_Memory_SSE.bat" -ErrorAction SilentlyContinue
```

Then confirm nothing is listening on the old ports:

```powershell
netstat -ano | findstr ":9020 "
netstat -ano | findstr ":9021 "
```

Both commands should print nothing. The installer prints the same reminder as its final next-step line, and `crow admin --action diagnostics` reports the database path and row counts without contacting any port.

### 1.4 Concurrency and fail-open behavior

The native binary uses SQLite in WAL mode with `busy_timeout`:

- Hook reads and writes (including post-tool auto-ingest and the automatic consolidation) use a 250 ms busy timeout and fail open with exit code 0.
- `crow admin` and `crow migrate` writes use 5000 ms.

A hook therefore never fails the host agent, even when another process holds the write lock. That property is what makes the "no server" design safe on the agent hot path.

---

## 2. Archival: the v1.4 Task Scheduler / Startup-folder design

> The rest of this document is the original v1.4 design, kept as historical evidence. It describes `crow_mcp_server.py`, ports 9020/9021, `start_crow_sse.bat`, and `memory/.crow_ready`, all of which are retired in 1.5.0. Do not follow these instructions on a 1.5.0 install.

### 2.1 Technical Specification

#### 2.1.1 Goals and Core Constraints

| Goal | Description |
|------|-------------|
| **G1** | Start `crow_mcp_server.py` automatically after user logon without requiring administrator privileges. |
| **G2** | Prevent multiple concurrent server instances (duplicate `python.exe` processes on ports 9020/9021). |
| **G3** | Ensure the Task Scheduler-based supervisor does not declare failure and spawn a second instance while the first instance is still completing its health check. |
| **G4** | Maximize the probability that an MCP client connecting immediately after VS Code auto-start finds a healthy Crow server, even under race conditions. |
| **G5** | Preserve idempotency and safe uninstall paths for all auto-start artifacts. |

**Core Constraints:**
- Must work on a **standard (non-admin) Windows user account**.
- Must **not** require UAC elevation during normal install/uninstall.
- Must **not** introduce new persistent network listeners or services beyond the existing `crow_mcp_server.py`.
- Must remain compatible with the existing dual-port architecture: SSE on `127.0.0.1:9020`, Streamable HTTP on `127.0.0.1:9021`.

#### 2.1.2 Communication Layer Overview

```
+-------------------------------------------------------------+
|                        Windows Session                       |
|  +------------------------+    +-------------------------+  |
|  |   Windows Task Scheduler|    |   Startup Folder        |  |
|  |   (User-context, no UAC)|    |   (Fallback launcher)   |  |
|  |   - Trigger: At logon   |    |   - Runs 10 s delayed   |  |
|  |   - RestartInterval: 3m |    |   - Idempotent check    |  |
|  |   - AllowStartOnDemand  |    |                         |  |
|  +-----------+-------------+    +------------+------------+  |
|              |                              |               |
|              v                              v               |
|       +---------------------------------------------+       |
|       |        start_crow_sse.bat                    |       |
|       |  - Port-check dedupe (netstat)              |       |
|       |  - Stale lock/.crow_ready cleanup           |       |
|       |  - Launch python detached (hidden window)   |       |
|       |  - Health poll with bounded backoff         |       |
|       |  - Max 2 internal retries                   |       |
|       +--------------------+------------------------+       |
|                            |                                |
|                            v                                |
|       +---------------------------------------------+       |
|       |      crow_mcp_server.py --transport dual    |       |
|       |        Port 9020 (SSE) / 9021 (HTTP)        |       |
|       |        Writes memory/.crow_ready            |       |
|       +--------------------+------------------------+       |
|                            |                                |
|              +-------------+-------------+                  |
|              |                           |                  |
|              v                           v                  |
|    +--------------------+     +--------------------+        |
|    |   Zoo / Roo / VS    |     |   Kimi Code        |        |
|    |   Code MCP client   |     |   MCP client       |        |
|    |   (SSE @ 9020)      |     |   (HTTP @ 9021)    |        |
|    +--------------------+     +--------------------+        |
+-------------------------------------------------------------+
```

#### 2.1.3 Type Definitions and Interfaces

All interfaces between the installer, the launcher, the server, and the IDE remain unchanged at the wire level. The revisions are limited to **registration strategy**, **timing parameters**, and **race-condition mitigation**.

##### 2.1.3.1 Server readiness signal

| Field | Value | File |
|-------|-------|------|
| `ready_file` | `memory/.crow_ready` | `memory/.crow_ready` |
| Content | ISO-8601 timestamp + listening ports | written by `crow_mcp_server.py` |

Example content:
```text
2026-06-13T06:40:00+09:00 SSE=9020 HTTP=9021 PID=12345
```

##### 2.1.3.2 Health endpoint

| Endpoint | Purpose |
|----------|---------|
| `GET http://127.0.0.1:9020/health` | Lightweight liveness probe (SSE app, custom_route) |
| `GET http://127.0.0.1:9021/health` | HTTP app health endpoint (Kimi Code, custom_route) |
| `GET http://127.0.0.1:9020/sse` | Zoo/Roo Code SSE endpoint |
| `GET http://127.0.0.1:9021/mcp` | Kimi Code Streamable HTTP endpoint |

---

### 2.2 Architecture Decisions

#### 2.2.1 Design Patterns and Tech Stack

| Decision | Rationale |
|----------|-----------|
| **User-context Task Scheduler via `schtasks.exe /it /ru %USERNAME%`** | `Register-ScheduledTask` requires elevation because it defaults to the `LocalSystem`/root task folder. Using `schtasks.exe` with `/it` (interactive only) and `/ru %USERNAME%` creates a task that runs **only in the interactive session of the logged-on user**, which does **not** require administrator rights. |
| **Dual registration: Task Scheduler + Startup folder** | Task Scheduler is the primary, reliable trigger. The Startup folder acts as a fallback for portable or restricted environments where Task Scheduler creation may silently fail. The launcher itself is idempotent, so running twice is harmless. |
| **RestartInterval raised to 3 minutes** | The original 1-minute interval was shorter than the worst-case health-check duration. A 3-minute interval gives the first launch enough time to finish its two internal retries (worst-case ~150 s) plus margin, preventing duplicate instances. |
| **Bounded, shortened health check inside `start_crow_sse.bat`** | Cap the maximum wait to ~75 s and reduce `MAX_ATTEMPTS` so the launcher either succeeds or exits quickly. The Task Scheduler supervisor then waits the full 3 minutes before re-evaluating. |
| **MCP client retry is the final line of defense** | No OS-level trigger can perfectly synchronize with an arbitrary IDE startup time. The definitive fix is ensuring the MCP client configuration and the IDE tolerate transient connection errors and retry. |

#### 2.2.2 Admin-Privilege-Free Task Registration

The revised installer uses **`schtasks.exe`** instead of the PowerShell `Register-ScheduledTask` cmdlet.

**Why `Register-ScheduledTask` fails without admin rights:**
- The cmdlet targets the root task folder (`\`) by default.
- Writing to the root task folder or registering a task with system-wide scope requires `SeCreateGlobalPrivilege`/elevated token.

**Why `schtasks.exe /it` succeeds:**
- `/it` = run only when the user is logged on.
- `/ru %USERNAME%` = run as the current interactive user, not `SYSTEM`.
- Windows allows a user to create a task that runs **in their own session** without elevation.

**Proposed command (run from `install.ps1` / `install.py`):**

```powershell
$TaskName = "CrowMemoryAuto"
$BatPath  = "$CrowDir\start_crow_sse.bat"
$UserName = $env:USERNAME

schtasks /create `
  /tn "$TaskName" `
  /tr "`"$BatPath`"" `
  /sc onlogon `
  /it `
  /ru "$UserName" `
  /f
```

**Constraints and validation:**
- `/f` overwrites any existing task of the same name, ensuring idempotency.
- If `schtasks` returns `ERROR: Access is denied`, the installer falls back to the Startup-folder-only registration and prints a warning.
- The task is stored under the user's task folder, visible in `Task Scheduler Library` without requiring admin approval.

#### 2.2.3 Timing: RestartInterval and Health Check

##### 2.2.3.1 Original problem

- Health check worst-case duration: `2 + 2 + 3 + 5*17 = 92` s across 20 attempts.
- Plus two internal retries with a 5 s gap: `~100` s.
- Original `RestartInterval` = 60 s.
- Result: Task Scheduler considers the first run failed before it finishes.

##### 2.2.3.2 Revised parameters

| Parameter | Old Value | New Value | File |
|-----------|-----------|-----------|------|
| `RestartInterval` (Task Scheduler) | 1 minute | **3 minutes** | registered by installer |
| `RestartCount` | unspecified | **3** | registered by installer |
| `MAX_ATTEMPTS` in health poll | 20 | **12** | `start_crow_sse.bat` |
| Backoff sequence | 2,2,3,5,5,... | 1,1,2,3,3,3,... | `start_crow_sse.bat` |
| Internal retry count | 2 | **2** (unchanged) | `start_crow_sse.bat` |

**New worst-case single-run duration:**
```
1 + 1 + 2 + 3*9 = 33 s   (12 attempts)
+ 5 s retry gap * 1       = 38 s first retry cycle
+ second retry cycle      = 76 s total worst case
```

This is well under the 3-minute `RestartInterval`, eliminating the collision.

#### 2.2.4 Race Condition at Logon: Realistic Mitigation

No single Windows trigger can guarantee the server starts before every possible IDE launch. The revised design uses a **defense-in-depth** strategy:

```
Layer 1: Task Scheduler AtLogon  (earliest reliable OS trigger)
Layer 2: Startup folder launcher (10 s delayed, fallback)
Layer 3: Port-check dedupe inside start_crow_sse.bat (prevents duplicates)
Layer 4: .crow_ready file + health endpoint (server signals readiness)
Layer 5: MCP client retry configuration (client-side tolerance)
```

##### 2.2.4.1 Server-side race mitigation

1. **Port-check before launch:** `start_crow_sse.bat` checks `netstat` for port 9020/9021. If already listening, it exits silently.
2. **Single-instance lock file:** `memory/crow.bin.lock` is cleaned at startup and written by the server process. A second launcher checks the lock and exits.
3. **Ready file semantics:** `memory/.crow_ready` is written only after the HTTP server reports `is_ready=True`. It is removed on launcher exit if health check failed.

##### 2.2.4.2 Client-side race mitigation

The most reliable fix is **MCP client retry**. The installer should document and, where possible, configure:

- **Kimi Code:** HTTP transport reconnects are handled by the Kimi MCP client; no user action is typically required.
- **Roo Code / Cline:** The SSE client normally retries with exponential backoff. Verify `cline_mcp_settings.json` does not set `disableSSE: true`.
- **Zoo Code:** Same as Roo Code; uses SSE URL `http://127.0.0.1:9020/sse`.

If the client does **not** retry automatically, the fallback is:
- The user opens a new chat or waits ~10 s; the next tool call will succeed.
- The Startup-folder launcher provides a second start attempt ~10 s after logon.

#### 2.2.5 Additional WARNING Handling (Recommended)

| # | Warning | Mitigation |
|---|---------|------------|
| 4 | `.crow_ready` vs actual HTTP response gap | Ready file is written by the server after `await server.start()` returns. The launcher still performs an HTTP `GET /` before declaring success. |
| 5 | Multi-user file/port conflicts | Server binds to `127.0.0.1` only. Lock/ready files are per-user because the project lives in the user's own directory (`%USERPROFILE%`). |
| 6 | Startup shortcut idempotency | Installer uses `/f` for Task Scheduler and overwrites the `.bat` shortcut in the Startup folder on every install. Uninstall removes both. |
| 7 | `sentence-transformers` first model download timeout | First install is interactive; installer pre-runs `python -c "from sentence_transformers import SentenceTransformer; SentenceTransformer('nomic-ai/nomic-embed-text-v1.5')"` to warm the cache. |

---

## 3. Archival: implementation plan (v1.4)

> Retained as historical evidence. None of these sub-tasks apply to 1.5.0, whose installer is the native `crow install` command with no autostart step.

### Sub-task 1: Update installer PowerShell script (`install.ps1`)

**Exact file to modify:** `install.ps1`

**Prerequisites:**
- None beyond existing `install.ps1`.

**Implementation details:**
1. Replace the Startup-folder-only registration with a helper function `Register-CrowAutoStart`.
2. Attempt Task Scheduler registration using `schtasks.exe /create /sc onlogon /it /ru %USERNAME% /f`.
3. On success, also copy `start_crow_sse.bat` to the Startup folder as a fallback.
4. On failure (access denied), fall back to Startup-folder-only registration and print a warning.
5. Add an `Unregister-CrowAutoStart` function (or separate `uninstall.ps1`) that:
   - Runs `schtasks /delete /tn CrowMemoryAuto /f`.
   - Removes `%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\Crow_Memory_SSE.bat`.

**Acceptance criteria:**
- Running `install.ps1` as a standard user creates `CrowMemoryAuto` in Task Scheduler without UAC.
- Running the installer twice does not create duplicate tasks or shortcuts.
- The uninstaller removes both the task and the shortcut.

### Sub-task 2: Update installer Python script (`install.py`)

**Exact file to modify:** `install.py`

**Prerequisites:**
- Sub-task 1 design is finalized.

**Implementation details:**
1. Add a `register_autostart_windows()` function that mirrors the PowerShell logic.
2. Use `subprocess.run(["schtasks", "/create", ...])` on Windows.
3. Detect non-zero exit code and fall back to Startup-folder registration.
4. Ensure idempotency via `/f` and overwrite of the Startup shortcut.
5. Add an `unregister_autostart_windows()` function for symmetry.

**Acceptance criteria:**
- `python install.py` succeeds as a standard user.
- Both Task Scheduler and Startup folder artifacts are created/updated.

### Sub-task 3: Reduce health-check timeout in `start_crow_sse.bat`

**Exact file to modify:** `start_crow_sse.bat`

**Prerequisites:**
- Sub-task 4 (Task Scheduler `RestartInterval`) is set to 3 minutes.

**Implementation details:**
1. Change `MAX_ATTEMPTS` from `20` to `12`.
2. Change the backoff schedule to `1s, 1s, 2s, 3s, 3s, 3s, ...`.
3. Keep the existing two internal retry cycles.
4. Ensure the batch still exits with code `0` on success and `1` on failure so Task Scheduler restart logic works correctly.

**Acceptance criteria:**
- Worst-case launcher duration is under 90 s.
- Success path completes within 10 s on a warm cache.

### Sub-task 4: Register Task Scheduler with 3-minute restart interval

**Exact files to modify:** `install.ps1`, `install.py`

**Prerequisites:**
- Sub-task 3 reduces launcher duration to < 90 s.

**Implementation details:**
1. When registering the task, set `RestartInterval` to `PT3M` (3 minutes).
2. Set `RestartCount` to `3`.
3. Set `AllowStartOnDemand` to `true` so the user can manually trigger it from Task Scheduler without admin rights.

**PowerShell equivalent via XML task definition (if `schtasks` flags are insufficient):**
```xml
<Settings>
  <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
  <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
  <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
  <AllowHardTerminate>true</AllowHardTerminate>
  <StartWhenAvailable>true</StartWhenAvailable>
  <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>
  <IdleSettings>
    <StopOnIdleEnd>false</StopOnIdleEnd>
    <RestartOnIdle>false</RestartOnIdle>
  </IdleSettings>
  <AllowStartOnDemand>true</AllowStartOnDemand>
  <Enabled>true</Enabled>
  <Hidden>false</Hidden>
  <RunOnlyIfIdle>false</RunOnlyIfIdle>
  <DisallowStartIfRemoteAppSession>false</DisallowStartIfRemoteAppSession>
  <UseUnifiedSchedulingEngine>true</UseUnifiedSchedulingEngine>
  <WakeToRun>false</WakeToRun>
  <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
  <Priority>7</Priority>
  <RestartOnFailure>
    <Interval>PT3M</Interval>
    <Count>3</Count>
  </RestartOnFailure>
</Settings>
```

**Acceptance criteria:**
- Task Scheduler shows `Restart every: 3 minutes` and `Attempt to restart up to: 3 times`.
- A simulated slow start (e.g., adding `timeout /t 70` to the batch) does not trigger a duplicate instance.

### Sub-task 5: Document MCP client retry expectations

**Exact file to create/modify:** `README.md` or `docs/PROJECT_CONTEXT.md`

**Prerequisites:**
- None.

**Implementation details:**
1. Add a section "Auto-start race conditions and client retry".
2. State that Crow server may take up to 30 s after logon to be ready.
3. Confirm that Kimi/Roo/Zoo Code SSE/HTTP clients retry automatically.
4. Provide a manual workaround: wait 10 s or reload the window (`Ctrl+Shift+P` → `Developer: Reload Window`).

**Acceptance criteria:**
- Users can find the retry behavior and workarounds without reading code.

### Sub-task 6: (Optional but recommended) Add warm-up step for first model download

**Exact files to modify:** `install.ps1`, `install.py`

**Prerequisites:**
- `requirements.txt` already includes `sentence-transformers`.

**Implementation details:**
1. After `pip install`, run a short Python snippet that imports `SentenceTransformer` and instantiates `SentenceTransformer('nomic-ai/nomic-embed-text-v1.5')`.
2. This downloads the model during the interactive install, preventing the first health check from timing out.

**Acceptance criteria:**
- First logon after install completes health check in < 10 s.

---

## 4. Archival: summary of critical issue resolutions (v1.4)

| CRITICAL | Issue | Resolution |
|----------|-------|------------|
| **#1** | Admin privilege required for `Register-ScheduledTask` | Use `schtasks.exe /create /it /ru %USERNAME%` to register a user-context task without elevation. |
| **#2** | RestartInterval 1 min < health check ~100 s | Raise `RestartInterval` to **3 minutes** and reduce launcher health check to **< 90 s worst case**. |
| **#3** | AtLogon timing race with VS Code auto-start | Defense in depth: Task Scheduler + Startup folder + port/lock dedupe + `.crow_ready` signal + MCP client retry tolerance. |

---

## 5. Archival: testing checklist for code implementation (v1.4)

- [ ] Install as standard user (no UAC prompt) → Task Scheduler `CrowMemoryAuto` exists.
- [ ] Re-run installer → no duplicate task or shortcut.
- [ ] Uninstall → task and shortcut removed.
- [ ] Simulate slow server start (`timeout /t 70` in batch) → Task Scheduler does not launch second instance before first finishes.
- [ ] Simulate server crash → Task Scheduler restarts after 3 minutes, up to 3 times.
- [ ] Leave port already listening → second launcher exits immediately (no duplicate).
- [ ] First install on clean machine → model warm-up prevents health-check timeout.

---

## 6. Archival: current implementation notes (2026-08-30, v1.4)

### 6.1 Startup Folder as Primary Auto-Start Path

Task Scheduler 등록(`CrowMemoryAuto`)은 Windows 표준 사용자 계정에서 `schtasks /create /sc onlogon` 실행 시 **액세스 거부(Access Denied)**로 실패했습니다. 따라서 당시 실질적 자동 시작 경로는 **Startup 폴더**였습니다:

```text
%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\Crow_Memory_SSE.bat
```

이 배치 파일은 `start_crow_sse.bat`를 직접 호출하며, Windows 로그온 시 자동 실행되었습니다. 1.5.0에서는 이 파일이 불필요하며, 1.3절의 절차로 제거합니다.

### 6.2 venv Python Priority Logic

`start_crow_sse.bat`는 Python 인터프리터 탐지 시 다음 우선순위를 적용했습니다:

```batch
REM PYTHON_EXE 로직 (start_crow_sse.bat 내)
if exist "%~dp0.venv\Scripts\python.exe" (
    set "PYTHON_EXE=%~dp0.venv\Scripts\python.exe"
) else (
    set "PYTHON_EXE=python"
)
```

1. 프로젝트 디렉토리 내 `.venv/Scripts/python.exe` 우선 탐지
2. 없으면 시스템 PATH의 `python` 폴백

1.5.0에는 Python 인터프리터가 전혀 관여하지 않습니다.

### 6.3 Global MCP Registration

Zoo Code / Roo Code에서 Crow Memory 서버에 연결하기 위해 글로벌 MCP 설정에 등록되었습니다:

```json
// %USERPROFILE%/.zoo/mcp_settings.json (또는 .roo/mcp.json)
{
  "mcpServers": {
    "crow-memory": {
      "command": "C:\\Users\\<you>\\.crow-memory\\bin\\crow.exe",
      "args": ["serve-stdio"],
      "env": { "CROW_HOME": "C:\\Users\\<you>\\.crow-memory" }
    }
  }
}
```

1.5.0에서는 `crow install`이 이 항목을 stdio 네이티브 바이너리로 기록합니다. URL(`http://127.0.0.1:9020/sse`) 표기는 더 이상 쓰이지 않습니다.

### 6.4 MCP SDK 2.1.1 Impact on Transport

MCP Python SDK 2.1.1 마이그레이션 이후:
- `streamable_http_app()`의 기본 경로는 `/mcp` (기존 루트 `/` 아님)
- `json_response=True` 옵션으로 단순 JSON 응답 호환
- `session_manager.run()`은 `streamable_http_app()`의 lifespan에 자동 포함
- Kimi Code `~/.kimi/mcp.json`의 URL은 `http://127.0.0.1:9021/mcp` 권장

1.5.0에서는 HTTP 전송 자체가 사라졌고, Kimi Code는 `crow install`이 기록한 stdio `crow-memory` 항목을 사용합니다.

---

*End of revised design.*
