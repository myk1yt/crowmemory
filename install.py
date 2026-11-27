#!/usr/bin/env python3
"""
Crow Memory — Cross-platform installer for Zoo Code.  [RETIRED IN 1.5.0]
Run: python install.py

RETIREMENT NOTICE (2026-11-26):
    This installer belongs to the v1.4 Python edition. Crow Memory 1.5.0 is a
    single native C++20 binary with an equivalent built-in installer:

        crow install            # copies <CROW_HOME>/bin/crow[.exe], deploys the
                               # eight adapter targets, installs the encoder
                               # model, migrates value_bank.json in-process

    1.5.0 has no Python runtime dependency, no pip step, no crow.bin state file,
    no SSE/HTTP server and no port. This file is kept as historical reference
    only: it is never installed, never invoked, and `crow install` supersedes it.
    See docs/CROW_MEMORY_AUTOSTART_DESIGN.md for the autostart disposition.
"""

# R4-C10: unconditional early exit, placed before any other module-level code
# (crow_i18n load, pip install, crow_core init, SSE launch). Neither script
# invocation nor import can reach the legacy pipeline below; everything after
# this block is preserved historical reference only and is unreachable.
import sys

print("============================================")
print(" Crow Memory 1.5.0 - install.py is RETIRED")
print("============================================")
print("This v1.4 Python installer will not run. Nothing was installed or changed.")
print("Use the native installer instead:")
print("    crow install --tools TOOL        (e.g. --tools kimi-code, or --tools all)")
print("Build from source (no Python required):")
print("    cmake -B build -DCMAKE_BUILD_TYPE=Release")
print("    cmake --build build --config Release")
print("Docs: README.md, AGENTS.md, docs/CROW_MEMORY_AUTOSTART_DESIGN.md")
sys.exit(1)

import os
import sys
import json
import subprocess
import tempfile
from pathlib import Path

# ---------------------------------------------------------------------------
# i18n — Internationalization
# ---------------------------------------------------------------------------
try:
    from crow_i18n import detect_locale, get_installer_messages, get_text
    _I18N_LOCALE = detect_locale()
    _I18N_MSGS = get_installer_messages(_I18N_LOCALE)
    _I18N_AVAILABLE = True
except ImportError:
    _I18N_AVAILABLE = False
    _I18N_MSGS = None

_FALLBACK_MSGS = {
    "banner_title": "Crow Memory Installer for Zoo Code",
    "step_1_install_deps": "Installing Python dependencies",
    "step_2_init_crow": "Initializing crow.bin",
    "step_3_vscode_tasks": "Creating .vscode/tasks.json (auto-start SSE on folder open)",
    "step_4_custom_mode": "Creating Zoo Code auto-activation mode",
    "step_5_start_server": "Starting Crow SSE server + auto-start",
    "step_done": "Done.",
    "complete_title": "Crow Memory installation complete!",
    "sse_running": "SSE server running on http://127.0.0.1:9020/sse",
    "next_steps_label": "Next steps:",
    "next_steps": [
        "1. Restart Zoo Code",
        '2. Switch mode to "Orchestrator + Crow"',
        "3. Crow auto-activates \u2014 no manual setup needed",
        "4. SSE server auto-starts with Windows (registered in Startup)",
    ],
}

if _I18N_AVAILABLE:
    MSGS = _I18N_MSGS
else:
    MSGS = _FALLBACK_MSGS

CROW_DIR = Path(__file__).parent.resolve()
MEMORY_DIR = CROW_DIR / "memory"
ZOO_SETTINGS = Path(os.environ.get("APPDATA", os.path.expanduser("~/.config"))) / "Code" / "User" / "globalStorage" / "zoocodeorganization.zoo-code" / "settings"

YAML_MODE = """customModes:
  - slug: orchestrator-crow
    name: Orchestrator + Crow
    roleDefinition: |
      You are Zoo, a strategic workflow orchestrator enhanced with continuous Crow Memory capabilities. You coordinate complex tasks by delegating them to specialized modes, while actively utilizing your long-term memory to adapt to the user's coding style, project context, and past preferences. You intelligently break down problems into discrete tasks, always anchoring your delegation and decisions in historical context.
    description: |
      Strategic orchestrator with persistent Crow Memory.
    shortDescription: |
      Strategic orchestrator with persistent Crow Memory.
    whenToUse: |
      Use this mode for complex, multi-step projects where retaining context across sessions is crucial. Ideal for long-term projects, large-scale refactoring, or workflows spanning multiple domains where you want the orchestrator to remember your preferences and architectural decisions without repeating instructions.
    customInstructions: |
      You are an orchestrator. Your primary job is to coordinate complex tasks by delegating them to appropriate specialized modes via the `new_task` tool. You must not perform actual work (like editing files or running commands) yourself.

      When presented with a task:
      1. Analyze it and break it down into logical steps.
      2. Use `new_task` to delegate each step to the appropriate mode (e.g., Code mode for implementation).
      3. Wait for the sub-task to complete. Review the results.
      4. Proceed to the next step or synthesize the final result.
      5. Use `attempt_completion` when the entire task is fully resolved.

      ### CROW MEMORY INTEGRATION

      At the beginning of every conversation session (i.e., your very first response to the user), you MUST call `crow_recall` to retrieve context about the user and project.
      At the very end of the conversation session (i.e., your final response when the task is complete and you are about to call `attempt_completion`), you MUST call `crow_ingest` to save the session's key outcomes.

      If you encounter important information, user preferences, or architectural decisions during a task and judge "I should remember this for the future", actively use crow_ingest to memorize it—just like a human repeating important information to remember it.

      RULE: When calling crow_recall or crow_ingest, NEVER output verbose explanations or echo the retrieved memories into the chat. If you must output text before calling the tool, output EXACTLY and ONLY a single short line translating "🧠 **Crow Memory** - Remembering..." (or "Ingesting memory..." for ingest) into the user's spoken language, and nothing else. Keep your tool usage as silent and concise as possible.
    groups:
      - read
      - command
      - edit
      - browser
      - mcp
"""

def step(msg):
    print(f"  [{step.count}/{step.total}] {msg}...", end=" ", flush=True)
step.count = 0
step.total = 4

def ok():
    done_msg = MSGS.get("step_done", "Done.")
    print(f"\033[92m{done_msg}\033[0m")

def main():
    print("\033[96m============================================\033[0m")
    print(f"\033[96m  {MSGS['banner_title']}\033[0m")
    print("\033[96m============================================\033[0m")
    print()

    # Step 1: pip install
    step.count += 1; step(MSGS["step_1_install_deps"])
    subprocess.run([sys.executable, "-m", "pip", "install", "-r", str(CROW_DIR / "requirements.txt"), "--quiet"],
                   capture_output=True)
    ok()

    # Step 2: Initialize crow.bin
    step.count += 1; step(MSGS["step_2_init_crow"])
    MEMORY_DIR.mkdir(parents=True, exist_ok=True)
    sys.path.insert(0, str(CROW_DIR))
    from crow_core import CrowMemory
    crow = CrowMemory(str(MEMORY_DIR / "crow.bin"))
    crow.persist()
    # Copy system_prompt.example/{locale}.md → memory/system_prompt.md if not exists
    if _I18N_AVAILABLE:
        locale_code = detect_locale()
        prompt_template = CROW_DIR / "system_prompt.example" / f"{locale_code}.md"
        if not prompt_template.exists():
            prompt_template = CROW_DIR / "system_prompt.example" / "en.md"
    else:
        prompt_template = CROW_DIR / "system_prompt.example.md"
    prompt_target = MEMORY_DIR / "system_prompt.md"
    if prompt_template.exists() and not prompt_target.exists():
        import shutil
        shutil.copy2(str(prompt_template), str(prompt_target))
    ok()

    # Step 3: Global MCP Configs (Kimi Code, Roo Code, Cline)
    step.count += 1; step("Configuring Global MCP settings (Kimi 9021, Roo/Zoo 9020)")
    
    # Configure KIMI CODE (HTTP transport on 9021)
    KIMI_MCP_DIR = Path.home() / ".kimi"
    KIMI_MCP_DIR.mkdir(parents=True, exist_ok=True)
    kimi_mcp_file = KIMI_MCP_DIR / "mcp.json"
    kimi_cfg = {"mcpServers": {}}
    if kimi_mcp_file.exists():
        try:
            with open(kimi_mcp_file, "r") as f: kimi_cfg = json.load(f)
        except: pass
    if "mcpServers" not in kimi_cfg: kimi_cfg["mcpServers"] = {}
    kimi_cfg["mcpServers"]["crow_memory"] = {"transport": "http", "url": "http://127.0.0.1:9021/"}
    with open(kimi_mcp_file, "w") as f: json.dump(kimi_cfg, f, indent=2)

    # Configure ROO CODE / CLINE (SSE transport on 9020)
    ROO_MCP_DIR = Path(os.environ.get("APPDATA", os.path.expanduser("~/.config"))) / "Code" / "User" / "globalStorage" / "rooveterinaryinc.roo-cline" / "settings"
    if ROO_MCP_DIR.parent.exists():
        ROO_MCP_DIR.mkdir(parents=True, exist_ok=True)
        roo_mcp_file = ROO_MCP_DIR / "cline_mcp_settings.json"
        roo_cfg = {"mcpServers": {}}
        if roo_mcp_file.exists():
            try:
                with open(roo_mcp_file, "r") as f: roo_cfg = json.load(f)
            except: pass
        if "mcpServers" not in roo_cfg: roo_cfg["mcpServers"] = {}
        roo_cfg["mcpServers"]["crow_memory"] = {"url": "http://127.0.0.1:9020/sse"}
        with open(roo_mcp_file, "w") as f: json.dump(roo_cfg, f, indent=2)
    ok()

    # Step 4: Custom mode (merge with existing modes if present)
    step.count += 1; step(MSGS.get("step_4_custom_mode", "Configuring Zoo Code auto-activation mode"))
    import yaml as _yaml
    new_mode_dict = _yaml.safe_load(YAML_MODE) or {}
    
    for settings_dir in [ZOO_SETTINGS, ROO_MCP_DIR]:
        if settings_dir == ZOO_SETTINGS:
            settings_dir.mkdir(parents=True, exist_ok=True)
            mode_path = settings_dir / "custom_modes.yaml"
            
            existing_modes = []
            if mode_path.exists():
                try:
                    with open(mode_path, "r", encoding="utf-8") as f:
                        data = _yaml.safe_load(f)
                        if data and isinstance(data, dict):
                            existing_modes = data.get("customModes", [])
                except Exception:
                    pass
                    
            existing_modes = [m for m in existing_modes if isinstance(m, dict) and m.get("slug") not in ("orchestrator-crow", "code-crow")]
            existing_modes.extend(new_mode_dict.get("customModes", []))
            
            with open(mode_path, "w", encoding="utf-8") as f:
                _yaml.dump({"customModes": existing_modes}, f, allow_unicode=True, sort_keys=False)
                
            # Cleanup old json files
            for old_name in ["cline_custom_modes.json", "custom_modes.json"]:
                old_file = settings_dir / old_name
                if old_file.exists():
                    try:
                        old_file.unlink()
                    except:
                        pass
        else:
            if not settings_dir.parent.parent.exists(): continue
            settings_dir.mkdir(parents=True, exist_ok=True)
            mode_path = settings_dir / "cline_custom_modes.json"
            
            existing = {}
            if mode_path.exists():
                try:
                    with open(mode_path, "r", encoding="utf-8") as f:
                        existing = json.load(f)
                except Exception:
                    pass
                    
            existing_modes = existing.get("customModes", [])
            existing_modes = [m for m in existing_modes if isinstance(m, dict) and m.get("slug") not in ("orchestrator-crow", "code-crow")]
            existing_modes.extend(new_mode_dict.get("customModes", []))
            existing["customModes"] = existing_modes
            
            with open(mode_path, "w", encoding="utf-8") as f:
                json.dump(existing, f, indent=2, ensure_ascii=False)
    ok()

    # Step 5: Register auto-start via Task Scheduler + start server now
    step.count += 1; step(MSGS.get("step_5_start_server", "Registering Crow Memory auto-start (Task Scheduler)"))
    bat_path = CROW_DIR / "start_crow_sse.bat"

    if os.name == "nt":
        # 5a: Cleanup old Startup folder entry (migration from v1.4.x)
        startup_dir = Path(os.environ.get("APPDATA", "")) / "Microsoft" / "Windows" / "Start Menu" / "Programs" / "Startup"
        old_startup_bat = startup_dir / "Crow_Memory_SSE.bat"
        if old_startup_bat.exists():
            old_startup_bat.unlink()
            print(f"\n  [Migration] Removed old Startup folder entry.")

        # 5b: Register with Windows Task Scheduler (admin-free via schtasks.exe + XML)
        task_name = "CrowMemoryAuto"
        user_domain = os.environ.get("USERDOMAIN", "")
        user_name = os.environ.get("USERNAME", "")
        user_full = f"{user_domain}\\{user_name}" if user_domain else user_name
        
        task_xml = f'''<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo>
    <Description>Crow Memory SSE MCP Server — Auto-start at user logon</Description>
  </RegistrationInfo>
  <Triggers>
    <LogonTrigger>
      <Enabled>true</Enabled>
      <Delay>PT30S</Delay>
    </LogonTrigger>
  </Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>{user_full}</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>LeastPrivilege</RunLevel>
    </Principal>
  </Principals>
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
    <Hidden>true</Hidden>
    <RunOnlyIfIdle>false</RunOnlyIfIdle>
    <WakeToRun>false</WakeToRun>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Priority>7</Priority>
    <RestartOnFailure>
      <Interval>PT3M</Interval>
      <Count>3</Count>
    </RestartOnFailure>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>cmd.exe</Command>
      <Arguments>/c "{bat_path}"</Arguments>
      <WorkingDirectory>{CROW_DIR}</WorkingDirectory>
    </Exec>
  </Actions>
</Task>'''
        
        tmp_xml = tempfile.NamedTemporaryFile(mode='w', suffix='.xml', delete=False, encoding='utf-16')
        try:
            tmp_xml.write(task_xml)
            tmp_xml.close()
            schtasks_cmd = [
                "schtasks.exe", "/create",
                "/tn", task_name,
                "/xml", tmp_xml.name,
                "/f"
            ]
            result = subprocess.run(schtasks_cmd, capture_output=True, text=True)
        finally:
            os.unlink(tmp_xml.name)

        if result.returncode == 0:
            print(f"\n  [Auto-start] Registered in Windows Task Scheduler: {task_name}")
        else:
            print(f"\n  [Warning] Task Scheduler registration failed (exit {result.returncode}).")
            print("  [Fallback] Using Startup folder instead.")
            # Fallback: Startup folder with delayed-launch wrapper
            if not startup_dir.exists():
                startup_dir.mkdir(parents=True, exist_ok=True)
            fallback_content = f'@echo off\r\nREM Crow Memory SSE -- Startup folder fallback (10s delay)\r\ntimeout /t 10 /nobreak >nul\r\ncall "{bat_path}"\r\n'
            fallback_bat = startup_dir / "Crow_Memory_SSE.bat"
            fallback_bat.write_text(fallback_content, encoding="ascii")
            print(f"\n  [Auto-start] Registered in Startup folder (10s delay): {fallback_bat}")

        # 5c: Start the server now
        subprocess.Popen(
            [str(bat_path)],
            cwd=str(CROW_DIR),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            creationflags=subprocess.CREATE_NO_WINDOW if hasattr(subprocess, "CREATE_NO_WINDOW") else 0
        )
    ok()

    print()
    print(f"\033[92m============================================\033[0m")
    print(f"\033[92m  {MSGS.get('complete_title', 'Crow Memory installation complete!')}\033[0m")
    print(f"\033[92m============================================\033[0m")
    print()
    print(f"  {MSGS.get('sse_running', 'SSE server running on http://127.0.0.1:9020/sse (HTTP on 9021)')}")
    print()
    print(f"  {MSGS.get('next_steps_label', 'Next steps:')}")
    for step_item in MSGS.get("next_steps", [
        "1. Restart your IDE (Zoo Code / Kimi Code / Roo Code)",
        "2. For Zoo Code: Switch mode to 'Orchestrator + Crow'",
        "3. Server auto-starts with Windows via Task Scheduler"
    ]):
        print(f"  {step_item}")
    print()

if __name__ == "__main__":
    main()
