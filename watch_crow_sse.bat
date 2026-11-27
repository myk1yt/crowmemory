@echo off
REM =====================================================================
REM  RETIRED IN 1.5.0 — kept as historical reference only.
REM  Crow Memory 1.5.0 is serverless: one native `crow` binary reads and
REM  writes <CROW_HOME>\crow.db directly. There is no server to watch and
REM  no port to poll. This watchdog is NOT installed or invoked by 1.5.0.
REM
REM  --- v1.4 description (archival) ---
REM  Crow SSE Server Watchdog
REM  Polls port 9020 every 30 seconds.
REM  If the server is not running, starts it automatically via start_crow_sse.bat.
REM =====================================================================
REM R4-C10: unconditional early exit. This retired watchdog never runs: no
REM 30s poll loop, no call to start_crow_sse.bat, no python. Everything below
REM is preserved historical reference only and is unreachable.
echo ============================================
echo  Crow Memory 1.5.0 - watch_crow_sse.bat is RETIRED
echo ============================================
echo This v1.4 watchdog will not run. No server was started.
echo Crow Memory 1.5.0 is serverless: no port, no Python runtime.
echo Use the native installer instead:
echo     crow install --tools TOOL
echo Build from source (no Python required):
echo     cmake -B build -DCMAKE_BUILD_TYPE=Release
echo     cmake --build build --config Release
echo Docs: README.md, AGENTS.md, docs/CROW_MEMORY_AUTOSTART_DESIGN.md
exit /b 1
setlocal enabledelayedexpansion
cd /d "%~dp0"
set "LOG_FILE=%~dp0sse_server.log"
set "PORT=9020"

echo [%date% %time%] [INFO] [Watchdog] Started. Polling port %PORT% every 30s. >> "%LOG_FILE%"

:loop
timeout /t 30 /nobreak >nul

REM Check if server is listening on port 9020
netstat -ano 2>nul | findstr ":%PORT% " | findstr "LISTENING" >nul 2>&1
if !ERRORLEVEL! neq 0 (
    echo [%date% %time%] [WARN] [Watchdog] Server is down on port %PORT%. Starting... >> "%LOG_FILE%"
    call "%~dp0start_crow_sse.bat"
) else (
    echo [%date% %time%] [INFO] [Watchdog] Server is running on port %PORT%. >> "%LOG_FILE%"
)
goto loop

endlocal
