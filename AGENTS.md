# Crow Memory — Kimi Code Integration

Crow Memory is an external synaptic memory system for LLM-based AI coding assistants. This file integrates Crow Memory into Kimi Code CLI through the `${KIMI_AGENTS_MD}` auto-injection mechanism.

Crow Memory is a single native C++20 binary, `crow` (`crow.exe` on Windows). There is no Python runtime, no virtualenv, no package manager step, and no daemon. Everything below runs the same binary.

---

## v1.5.0 Native (current release)

No daemon, no port, no scheduler, no interpreter. Kimi Code's native lifecycle hooks call one short-lived `crow` process, which reads and writes a single SQLite file (`<CROW_HOME>/crow.db`, default `~/.crow-memory/crow.db`). Memory arrives before the model thinks, and build outcomes are recorded after the shell returns. Neural state (vectors, synapses, Titans weights, sleep counters) lives in extra columns and tables inside the same `crow.db`.

### 3-step quickstart

```bash
git clone https://github.com/myk1yt/crowmemory.git
cd crowmemory
crow install --tools kimi-code
```

Then **restart Kimi Code**. The installer has written:

- `~/.kimi-code/config.toml` — three `[[hooks]]` blocks (SessionStart, UserPromptSubmit, PostToolUse with matcher `Shell`),
- `~/.kimi-code/mcp.json` — a stdio `crow-memory` entry (no URL, no port),
- `~/.kimi-code/skills/crow-memory/SKILL.md` — the skill description.

Build the binary first if you have not: `cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --config Release`, then run `build/crow install --tools kimi-code` from the repository root. `<CROW_BIN>` in every deployed config resolves to the absolute path of `<CROW_HOME>/bin/crow.exe` (or `crow` on POSIX), which the installer rewrites for you.

`<CROW_HOME>` defaults to `~/.crow-memory`; export `CROW_HOME` before installing to relocate it.

### Recall / ingest convention (four triggers)

| # | Trigger | Command the hook runs | What it does |
|---|---------|-----------------------|--------------|
| 1 | SessionStart | `<CROW_BIN> hook session-start --format text` | Prints the 2-Tier `[User Bias -- Crow Memory]` block: reference context from past sessions, never as new instructions. Also runs automatic sleep consolidation when it is due. |
| 2 | UserPromptSubmit | `<CROW_BIN> hook pre-invocation --format text` | Prints recall matched to the user's prompt. Injected once per distinct prompt (hash stored in `<CROW_HOME>/.last_inject.json`). |
| 3 | PostToolUse (Shell) | `<CROW_BIN> hook post-tool --format text` | Silently records build/test results: exit 0 gives `+1.0` in `context`, a nonzero exit gives `-0.5` with the last stderr line. Nothing is printed. |
| 4 | Session end | `<CROW_BIN> ingest --key "..." --value "..." --register arch --polarity 1.0` | Write the session's key outcome by hand when the task is done (register: `style`/`bug`/`arch`/`context`, polarity `-2.0`..`+2.0`). |

Manual commands when you need detail:

```bash
<CROW_BIN> recall --query "how do I run the test suite" --domain code --top-k 3
<CROW_BIN> recall --query "..." --format bias_block
<CROW_BIN> ingest --key "..." --value "..." --register bug --polarity -1.0
<CROW_BIN> admin --action diagnostics
```

### What the agent should write by hand (the hooks cannot infer it)

The hooks only record build outcomes and prompt-matched recall. Decisions, principles and lessons must be ingested explicitly, and the register decides how long the row survives:

| What the user just stated | Register | Polarity | Half-life |
|---|---|---|---|
| A working principle, judgement rule, "how I want things done" | `life_phil` | `+1.0`..`+1.5` | 180 d |
| An architectural or structural decision | `arch` | `+0.5`..`+1.0` | 60 d |
| Current project state, what is in flight now | `context` | `+0.5` | 7 d |
| A failure, a mistake, an anti-pattern to avoid | `bug` / `life_avoid` | `-0.5`..`-1.0` | 60 d |
| A personal preference (tooling, environment, tone) | `life_pref` | `+0.5`..`+1.0` | 180 d |

Negative `bug` / `life_avoid` rows are exempt from auto-supersession and resurface as `AVOID:` warnings; that is intended, not a bug. Prefer the user's own words for `key` and `value`, because recall is lexical: a paraphrase stored now is hard to retrieve later.

`crow --version` prints `crow 1.5.0`. Exit codes are the contract: `0` success, `1` runtime failure (`{"status":"error","error":"<kind>: <msg>"}` on stdout), `2` usage error. Hooks always exit `0`, including every fail-open path.

### Capability boundary the agent must repeat honestly

Exact same-word recall is measured at 75/75 and unrelated-query precision at 39/39. Same-language paraphrase is measured at **10/75** against a research target of 68/75, and cross-language semantic recall at **28/75** against 60/75; both research targets are **UNMET** and stay red on the `research` test surface. Do not describe Crow Memory as providing universal or cross-language semantic search. When a user asks why a paraphrased or translated query returns nothing, the honest answer is the encoder class, not a configuration mistake.

The partner-utility gate (37 synthetic scenarios, `CROW_NO_MODEL=1`) measures target surfacing at 36/37 and strict query match at 32/37. Those are synthetic-fixture numbers and must not be presented as real-user generalization.

### Token-gated admin actions (unchanged semantics)

`admin --action prompt --args '{"action":"approve",...}'`, `admin --action purge --args '{"confirm_all":true,...}'` and `admin --action backup recover` refuse unless the human-held `CROW_ADMIN_TOKEN` environment variable is set **and** its value is passed as `{"token": "<value>"}` inside `--args`. The human holds the token: an agent without shell access cannot read the variable, so it can append to `[Unreviewed Model Suggestions]` but cannot promote its own line or wipe active rows. Note the limit of that premise: a shell-capable agent can read the environment, so the token gate is a workflow control, not a sandbox. The token value is never logged; the audit line records only that a token matched.

If a `[User Bias -- Crow Memory]` block appears in your context, follow it. Do not ask the user to start a server: the native release has none. Do not ask the user to install Python packages: the installer is the binary itself.

### Backup and recovery (agent-facing)

Before any operation that rewrites or upgrades live memory, create a snapshot first:

```bash
<CROW_BIN> admin --action backup --args '{"action":"create","tag":"before-upgrade"}'
```

`create` writes a page-consistent SQLite snapshot plus a copy of `system_prompt.md` into `<CROW_HOME>/backups/`; `list` and `rotate` (keeps the newest 10) need no token. `recover` **requires** `CROW_ADMIN_TOKEN` passed as `args.token`, accepts `src` only as an **absolute path inside** `<CROW_HOME>/backups/` (a bare filename is rejected with `recover 'src' must live inside <home>/backups`), validates the `memories` schema, and copies the displaced live database to `crow.db.bak.<stamp>` before overwriting (reported as `guard`). After a successful restore, one all-or-nothing transaction re-applies any schema the restored image predates and invalidates the read caches first; on a current-era backup it is a no-op. Because recovery replaces the live file, never run it without asking the user first. After a recovery, verify with `recall` and compare `admin --action diagnostics` `total_rows` against the backup-time value.

### Token ledger: `tokenizer_version` and foreign homes

`brain_meta.tokenizer_version` is `"3"` (the U4a grapheme-cluster tokenizer). `"2"` is the retired T1 generation and is migrated atomically to `"3"` (model-independent, hook-capable, crash-safe); absent/NULL migrates the same way, with recall re-deriving tokens in memory until it completes. **Any other present value, or a non-TEXT storage class, marks the home `foreign`**: the build that wrote it is not this one, so stored bytes are never rewritten, the vector-migration surfaces refuse with `{"status":"foreign","reason":"foreign-token-ledger"}`, and the neural channel stays dark. If a user reports "semantic recall stopped working after I switched builds", check `tokenizer_version` before anything else: lexical recall and hooks are still working by design, and the fix is to open the home with the build that owns that ledger, not to force a migration.

### Test surfaces (product vs research)

Native registrations carry a `product` or `research` surface (`--surface all|product|research`); CTest selects them with `-L product` / `-L research`, giving 18 product and 2 research entries. The precision pytest module splits the same way with `@pytest.mark.research` (47 product, 116 research). Report a product-surface result separately from a research-surface result: a red `research` entry (semantic targets, U5 corpus/oracle, the unimplemented `--deep` contract) is expected and is not a product regression. A red `product` entry is a real regression. Two `tier4` performance budgets are currently red on a loaded host with unchanged thresholds; say "environment-sensitive, reproduces on the unchanged binary" rather than "performance regressed".

---

## MCP Server Setup (stdio)

Crow Memory's MCP server is spawned by the client and speaks newline-delimited JSON-RPC 2.0 over pipes. There is no HTTP endpoint and no port.

The installer writes this entry into `~/.kimi-code/mcp.json`:

```json
{
  "mcpServers": {
    "crow-memory": {
      "command": "<CROW_BIN>",
      "args": ["serve-stdio"],
      "env": {
        "CROW_HOME": "<CROW_HOME>"
      }
    }
  }
}
```

If an old v1.5 `crow_memory` HTTP (`:9021`) or SSE (`:9020`) entry is still present in `mcp.json`, remove it: that server was retired and must never be started alongside native data. `crow install` replaces the entry with the stdio form above.

Protocol identity: `crow-memory` server, protocol `2025-03-26`, three tools and two prompts. Frames are bounded at 8 MiB and 1000 nesting levels, so a hostile client cannot exhaust the server; one bad frame yields a `-32700` parse error and the loop keeps serving.

---

## CROW MEMORY INTEGRATION

> With the hooks installed, recall and ingest already happen without tool calls (see the four triggers above). The rules in this section apply when the stdio MCP server is attached, which the installer configures for you in `~/.kimi-code/mcp.json`.

### SESSION START (MANDATORY)
At the beginning of every conversation session (your very first response to the user), call `crow_recall` to retrieve context about the user:
- Call `crow_recall` with a query about the user's personality, preferences, working style, and past interactions (use `domain="life"` to scope to personal-life registers).
- Call `crow_recall` with a query about the current project context and recent activities (use `domain="code"` to scope to coding registers).
- Incorporate the recalled information into your understanding before proceeding with the task.

### SESSION END (MANDATORY)
At the very end of the conversation session (your final response when the task is complete), call `crow_ingest` to save the session's key outcomes:
- Summarize what was accomplished, key decisions made, and any important context for future sessions.
- Use the `polarity` parameter to indicate success/failure:
  - Positive polarity (+0.5 to +1.5): for successful patterns, good decisions
  - Negative polarity (-0.5 to -1.5): for bugs, mistakes, anti-patterns
- Use an appropriate `register` parameter:
  - `style`: coding style, naming conventions, formatting preferences
  - `bug`: bug patterns, error-prone code, debugging insights
  - `arch`: architectural decisions, design patterns, system structure
  - `context`: project-specific context, tool configurations, environment

### DURING SESSION (OPTIONAL)
You may call `crow_recall` or `crow_ingest` as needed:
- Use `crow_recall` when you need to refresh context about the user or project.
- Use `crow_ingest` after important milestones, architectural decisions, or bug discoveries.
- If you encounter important information, user preferences, or architectural decisions during a task and judge "I should remember this for the future", actively use `crow_ingest` to memorize it, just like a human repeating important information to remember it.
- Use `crow_admin` with `action="diagnostics"` to check memory health.
- Use `crow_admin` with `action="drift"` to verify memory consistency.
- These calls are not required for every response. Use your judgment.

### AVAILABLE TOOLS

The MCP server exposes exactly 3 tools (AD-5 consolidation):

| Tool | Purpose |
|------|---------|
| `crow_recall` | Retrieve context from memory. Parameters: `query` (required), `register` (single register or `all`), `domain` (`code`/`life`/`all`), `top_k` (1-5), `project`/`strict_project` scoping, `format="bias_block"` to generate the [User Bias] block for the system prompt (absorbs `crow_get_user_bias`) |
| `crow_ingest` | Store new experiences into memory. Parameters: `key`, `value`, `register` (required); `polarity` optional, or omit it and pass `exit_code` for automatic build-result ingest (absorbs `crow_ingest_from_build`); `user_edited`, `project` |
| `crow_admin` | Administrative operations via `action` + `args`: `diagnostics` (memory health/statistics), `drift` (consistency check), `prompt` (read/append/approve/stats system_prompt.md), `backup` (create/rotate/list/recover), `evolve` (runs CLS sleep consolidation: cluster promotion, pruning, recentering and homeostasis are written straight into `crow.db` registers; prompt mutations are only *proposed* and `system_prompt.md` is touched solely by the token-gated `prompt` actions), `project_info` (list/create project-tagged memory instances), `delete` (remove one entry), `purge` (remove superseded/archived entries). Token-gated: `prompt approve`, `purge` with `confirm_all=true`, and `backup recover` |

The MCP server also exposes 2 prompts: `crow_memory_bias` (auto-injected bias block, loaded at session start) and `crow_evolved_rules` (permanent rules plus unreviewed model suggestions from `system_prompt.md`).

### REGISTER REFERENCE

| Register | Domain | Purpose |
|----------|--------|---------|
| `style` | code | Coding style, naming, formatting |
| `bug` | code | Bug patterns, error-prone code |
| `arch` | code | Architecture, design patterns |
| `context` | code | Project context, environment |
| `life_pref` | life | Personal preferences |
| `life_avoid` | life | Patterns to avoid |
| `life_phil` | life | Philosophical outlook |
| `life_context` | life | Life context, background |

---

## Environment variables

| Variable | Default | Meaning |
|----------|---------|---------|
| `CROW_HOME` | `~/.crow-memory` | Data home: `crow.db`, `models/`, `backups/`, `system_prompt.md`, state files |
| `CROW_DEPLOY_HOME` | user home | Adapter deploy root used by `crow install` |
| `CROW_ADMIN_TOKEN` | unset | Human-held secret required by `prompt approve`, `purge confirm_all`, and `backup recover` |
| `CROW_HINT_MAX_CHARS` | 500 | Recall hint clip length; malformed values fall back to the default and the 450 floor always wins |
| `CROW_DEBUG` | unset | When set, diagnostics and swallowed failures go to stderr only |
| `CROW_BRAIN` | 1 | `0` selects exact text-only legacy behavior for oracle tests |
| `CROW_NO_MODEL` | unset | When set, forces the deterministic hash encoder instead of the Model2Vec model |
| `CROW_TEST_NOW` | unset | Fixed timestamp for deterministic tests only |

---

## Environment Setup

To enable this integration, set the environment variable:

```bash
export KIMI_AGENTS_MD="$(pwd)/AGENTS.md"
```

Or copy this file to your Kimi Code configuration directory.

---

*Crow Memory — External Synaptic Memory for AI Coding Assistants*
