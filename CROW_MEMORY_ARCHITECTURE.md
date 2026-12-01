# Crow (까마귀) Memory Architecture
## A Synaptic State Cache for Recursive Agent Development

**Version:** 1.5.0
**Date:** 2026-11-27
**Author:** Stefano, Kim & AI Collaborative Design
**Target Runtime:** Any AI coding agent with lifecycle hooks (Antigravity, Kimi Code, Claude Code, Cursor, Cline) or any agent that reads `AGENTS.md`. One native C++20 binary, `crow` / `crow.exe`. No Python runtime, no ML framework, no daemon, no port.
**Reading order:** §0 summary, §1 philosophy, then the Native Architecture chapter (§2-§13). Everything from "Legacy v1.5 Matrix Engine" onward documents the historical matrix daemon and is kept as archival evidence.

---

## 0. Executive Summary

**Crow** is an external long-term memory for AI coding agents. It does not remember *what* you did, it remembers *how* you think: your naming habits, your architectural reflexes, your bug intuition, your personal constraints. The current release (v1.5.0) stores that memory as rows in a single SQLite file, `~/.crow-memory/crow.db`, and injects it through editor lifecycle hooks before the model answers. It requires no server, no port, no scheduler, no interpreter and no machine-learning runtime.

The product is one native C++20 binary, `crow`. A hook event spawns one short-lived process that opens the database, scores candidates, and exits. The primary encoder is a 256-dimensional multilingual WordPiece artifact (`minishlab/blink-multilingual-64M`, pinned revision `a7198ef...`) memory-mapped read-only, with the English-only Model2Vec artifact (`minishlab/potion-base-8M`) as the fallback for homes that never installed blink, and a deterministic FNV-1a/splitmix64 hash projection as the last resort when no model is usable. The runtime never parses `tokenizer.json` and never touches the network: the tokenizer vocabulary ships as hash-pinned derived artifacts (`vocab.txt`, `vocab.index`, `added_tokens.txt`, `added_tokens.index`). Neural state, the 256-dimensional row vectors, the SYNAPSE edge table, the Titans MLP weights and the sleep counters, all live in extra columns and tables inside the same `crow.db`. Nothing else is written.

Earlier releases stored the same experience as compressed synaptic weights inside a fixed-size `crow.bin` matrix and served it from a Python MCP daemon, and the intermediate serverless release served it from a Python CLI over stdlib `sqlite3`. Both are documented from "Legacy" onward as archival reference.

The name "Crow (까마귀)" is deliberate. Crows possess episodic-like memory, tool-crafting intelligence, and social learning: they observe, remember, and adapt their behavior based on past outcomes without rewriting their DNA. Crow Memory does the same for an AI agent. It cannot modify the LLM's base weights, but it can sculpt the prompt environment and tool-use bias so effectively that the agent *behaves* as if it has evolved.

**Key Constraint (Non-Negotiable):**
> Crow is **not** a knowledge base. It does not promise complete or exact retrieval. It stores short experiences with a signed polarity and an importance, ranks them by similarity and recency, and lets each register forget on its own schedule. Exact facts (API specs, file paths, syntax) still belong in RAG, markdown, or a spec. Crow handles the *vibe*: the gravitational pull of your coding style, your architectural instincts, your bug-hunting reflexes.

**What the native release changed, in one paragraph.** The matrix engine (v1.5) stored experience as weights and needed a resident Python daemon. The serverless release (v1.5.0 Python) moved the same experience into SQLite text rows but still needed an interpreter on every hook. The native release removes the interpreter: one C++20 binary that a hook spawns in single-digit milliseconds, adds a real 256-dimensional encoder with a documented hash fallback, and adds five neural mechanisms, Sparse Modern Hopfield association, SYNAPSE plasticity, Titans surprise, and CLS sleep consolidation, that write only into the same `crow.db`. It also removed three defects the matrix could not escape: the Sign Inversion Paradox (negative memories were strengthened by `abs(polarity)`), the Importance Ratchet (last-ingested rows never aged out), and Rank-1 collapse (repeated ingestions turned a register into a projector onto one pattern, so every query returned the same hint). The multilingual overhaul (2026-11-27/28, same 1.5.0 line) then replaced the single English artifact with the pinned blink encoder plus generic Unicode lexical rules, split token and vector migration into two atomic upgrades, and measured semantic quality honestly: exact multilingual recall passes 75/75 and precision 39/39, but the pre-registered paraphrase and cross-language floors remain unmet at the measured 10/75 and 28/75 (see §2.18). The 2026-12-01 product-first closure then separated the product gate from the research track: the product is gated on install, migration, exact recall, no fabrication, performance and recovery, while the unmet semantic aspirations stay visible on the `research` test surface as UNMET, never relabelled as passed.

---

## 1. Philosophy & Design Principles

### 1.1 The Two-Brain Doctrine
Every coding agent needs two distinct knowledge organs:

| Organ | Medium | Precision | Role | Crow's Role |
|-------|--------|-----------|------|-------------|
| **Hippocampus** | Markdown, RAG, specs | Lossless | Exact facts, specs, file trees | **None** (Crow rows are text, but recall is scored, decayed and evictable, so it is still not a lossless store) |
| **Neocortex Bias** | `crow.db` rows ranked by similarity, decay and neural activation | Lossy & Associative | Style, instinct, architectural gravity | **Everything** |

Crow occupies the second layer. It ensures that when the LLM writes code for you, it feels *your* hand, not generic best practices, not Stack Overflow averages, but *your* early-return reflex, *your* JSDoc verbosity, *your* terror of unhandled Windows encodings.

### 1.2 Hebbian Episodicity
Crow's write protocol mimics Hebbian plasticity: neurons that fire together, wire together. Repeating an experience raises its importance; correcting one lowers its signed polarity instead of adding weight. SYNAPSE makes the metaphor literal: an Oja rule (eta 0.05, weight clamp [0,1]) and an STDP rule (A+ 0.35 with tau+ 900 s, A- 0.15 with tau- 1800 s) update the edge table between rows, so a failure followed by the fix that resolved it becomes a causal link that two-hop recall can traverse.

What prevents catastrophic interference is scheduled forgetting: every register decays by its own half-life (7 to 180 days) before ranking, and the sleep consolidation prunes synapses older than 30 days whose weight fell below 0.02. New memories do not erase old ones. They reshape the dune instead of bulldozing it.

### 1.3 The Observer Effect
Crow learns not from what the model *generates*, but from what the *user accepts*. A generated snippet that passes the build and is accepted without human edit is a **positive reinforcement** (+1.5). A snippet that the user immediately rewrites is a **negative reinforcement** (-0.8). The model is not the teacher; the user is.

Titans sharpens the same doctrine: a surprise score gates how much a repeated event moves importance. A predictable repeat (surprise below 0.15) is dropped from the automatic post-tool path entirely, so a test suite that passes fifty times in a row does not drown the memory in fifty identical rows.

### 1.4 Prompt Evolution as Phenotype
While Crow cannot rewrite the LLM's genotype (base weights), it can rewrite its **phenotype** (system prompt and tool-call behavior). Crow's `evolve` protocol proposes prompt mutations, and it treats every model-written rule as untrusted: an append is scrubbed, flattened to a single line, capped at 400 characters and stored under an `[Unreviewed Model Suggestions]` section of `system_prompt.md`. Promotion needs a human-held secret: `admin prompt approve` refuses unless `CROW_ADMIN_TOKEN` is set in the environment and passed as `{"token": ...}`. An agent without shell access cannot read that variable, so it cannot promote its own line; the honest caveat is that a shell-capable agent could read the environment, so this gate is a workflow control, not a sandbox. Mutations still arise freely; selection stays human.

The observed refusal, exactly as the binary emits it:

```
{"status":"error","error":"ValueError: prompt approve is gated: set the CROW_ADMIN_TOKEN environment variable, then pass its value as args['token']"}
```

### 1.5 Fixed-Size Immortality
Crow's memory is bounded by design: it keeps at most 500 active rows (`MAX_BANK`), never drops a register below 15 active rows (`MIN_PER_REGISTER`), protects a new row for one hour (`GRACE_SECONDS` 3600), and caps importance at 25.0. The bank never grows with your project count. This is not a limitation; it is a *feature*. It forces the system to compress, abstract and generalize, exactly what human long-term memory does. You do not remember every line of code you wrote in 2003; you remember *that you preferred monolithic classes back then*.

---

## 2. Native Architecture (Current)

**Status:** current, v1.5.0 (2026-11-27). Source of truth: [`src/`](src), built by [`CMakeLists.txt`](CMakeLists.txt), tested by [`native_tests/`](native_tests).
**Shape:** editor lifecycle hooks + one short-lived native process + one SQLite file per user.

### 2.1 Why the interpreter had to go

| Constraint | Cause | Native answer |
|---|---|---|
| Interpreter start on the hot path | A Python CLI costs ≈ 140-180 ms p95 just to boot before any memory work | One C++20 process. The final 2026-11-28 blind-QA measurement on a verified-quiet host reports a cold `crow recall` median of 15.98 ms and p95 18.52 ms on the multilingual 240-row bank (19.13 / 23.00 ms on the English bank) against the frozen budget of median < 25 ms / p95 < 40 ms; warm in-process recall p95 4.446 / 4.018 ms against the < 5 ms budget (the 2026-11-27 pre-multilingual run measured ≈ 15.90 / 21.87 ms cold and 2.328 ms warm, see §2.15) |
| Third-party dependency tree | torch, faiss, sentence-transformers, uvicorn, mcp pulled in gigabytes and a virtualenv | Vendored `third_party/sqlite3.c` and `third_party/nlohmann/json.hpp` with pinned versions, upstream URLs, SHA-256 and licenses, verified at configure time. The build and the tests download nothing |
| Two transports | Kimi Code could not parse the server-sent-event handshake and Antigravity dropped it as well, so two HTTP transports had to run together | Hooks need no transport at all (stdin per event, stdout per response); the optional stdio MCP is spawned by the client and speaks over pipes |
| Model runtime | sentence-transformers + a 140 MB `crow.bin` matrix | Model2Vec artifact parsed directly from safetensors and mmap-ed read-only, with a documented hash fallback when it is absent or corrupt |

### 2.2 Topology

```
AI coding tool (Kimi Code / Claude Code / Cursor / Cline / Codex / Zoo Code / AGENTS.md agents)
  |
  |-- SessionStart ------> crow hook session-start --format text
  |-- UserPromptSubmit --> crow hook pre-invocation --format text   stdin JSON -> stdout
  |-- PostToolUse -------> crow hook post-tool --format text          (silent auto-ingest)
  |                                             |
  |                                  crow (one short-lived process)
  |                                    recall()      text score + neural activation
  |                                    ingest()      merge / semantic upsert / eviction + neural writes
  |                                    bias_block() two-tier text block
  |                                    admin()      eight actions
  |                                             |
  |                                  ~/.crow-memory/crow.db   (SQLite WAL + FTS5)
  |                                    memories / memories_fts         v2.1 text schema
  |                                    key_vec / val_vec / surprise    neural columns
  |                                    synapses / register_state / brain_meta
  |                                    entry_evolve_hits
  |
  '-- optional stdio JSON-RPC ---> crow serve-stdio   (client-spawned, no socket)
```

Nothing stays resident between turns and nothing listens on a port.

### 2.3 Components

| Path | Runtime | Responsibility |
|------|---------|----------------|
| [`src/main.cpp`](src/main.cpp) | C++20 | The CLI dispatcher. Parses argv, maps the exit-code table (0 ok, 1 runtime failure, 2 usage error), emits compact LF-only UTF-8 JSON on stdout, and delegates to the units below. Also runs the automatic sleep due-check before `hook session-start`. |
| [`src/cli/hooks.cpp`](src/cli/hooks.cpp) | C++20 | The hook adapter: three events × five output formats, stdin payload loading, post-tool signal extraction, the two dedup state files, and the pending-failure state for causal error→fix wiring. Every failure path exits 0. |
| [`src/db/crow_db.cpp`](src/db/crow_db.cpp) | C++20 + vendored SQLite | The engine. Open/close, pragmas (WAL, `synchronous=NORMAL`, busy_timeout), the frozen v2.1 DDL, the one-time v2.0 `tokens` ALTER, the additive neural columns and tables, generic statement/query/transaction helpers. |
| [`src/db/crow_recall.cpp`](src/db/crow_recall.cpp) | C++20 | Scoring, half-life decay, importance and project factors, script-routed lexical channels (FTS5 for all-ASCII, in-process BM25 over stored tokens otherwise), unscoped semantic evidence served through the decoded value-vector cache, neural activation fusion, the two-tier bias block, drift statistics. |
| [`src/db/crow_ingest.cpp`](src/db/crow_ingest.cpp) | C++20 | Merge, semantic upsert, eviction, retention, vector and surprise persistence, Titans and centroid observation hooks. `bug`/`life_avoid` negative lessons are exempt from auto-supersession and are never reactivated out of `archived`. |
| [`src/db/crow_admin.cpp`](src/db/crow_admin.cpp) | C++20 | The eight admin actions: diagnostics, drift, prompt (read/append/approve/stats), backup (create/rotate/list/recover), evolve, project_info, delete, purge. |
| [`src/db/crow_migrate.cpp`](src/db/crow_migrate.cpp) | C++20 | Full flag set, dry-run/apply, junk and invalid filtering, signed polarity, prompt seeding, fingerprint guard, count identities. Also the two atomic upgrade migrations: the model-independent token regeneration and the encoder-identity vector regeneration, each precomputed outside the write lock and committed in one generation-validated transaction (§2.17). |
| [`src/db/crow_security.cpp`](src/db/crow_security.cpp) | C++20 | The token gate, the audit log, path confinement, quarantine rules. |
| [`src/text/crow_text.cpp`](src/text/crow_text.cpp) | C++20 | The one lexical tokenizer for every script: generic Unicode NFC plus simple lowercase (ß stays ß), Turkish İ/ı folding, the Arabic tatweel/vowel-mark policy with shadda and hamza preserved, combining marks joined to the current word, ASCII words plus CJK/Hangul/Thai/Lao/Mongolian unigrams and bigrams, `token_cosine()`, `smart_truncate()` (500 characters, sentence boundary, `CROW_HINT_MAX_CHARS` with a 450 floor). |
| [`src/text/crow_sanitize.cpp`](src/text/crow_sanitize.cpp) | C++20 | `scrub_text()` and `project_slug()`. Strips kaomoji, emoji and jamo runs while protecting code, URLs and Korean text. |
| [`src/brain/crow_encoder.cpp`](src/brain/crow_encoder.cpp) | C++20 | The 256-dimensional encoder tier: blink-multilingual-64M (added-token longest match, reference lowercase with no accent stripping and no NFD, FixedLength(100) pre-tokenizer, WordPiece, 1024-piece tail cap, mean-pool, L2 norm) as primary, the Model2Vec `potion-base-8M` artifact for homes that never installed blink, and the FNV-1a/splitmix64 hash projection as the last resort. Safetensors parsing with full bounds and shape validation, mmap. Never opens `tokenizer.json`; vocab lookups use the hash-pinned `vocab.txt`/`vocab.index`/`added_tokens.txt`/`added_tokens.index` artifacts. |
| [`src/brain/crow_brain.cpp`](src/brain/crow_brain.cpp) | C++20 | Sparse Modern Hopfield association with alpha=1.5 entmax, adaptive beta, online centering, additive score fusion. |
| [`src/brain/crow_simd.cpp`](src/brain/crow_simd.cpp) | C++20 | Scalar/AVX2/NEON runtime dispatch, float32, identical top-k ordering across paths. |
| [`src/brain/crow_synapse.cpp`](src/brain/crow_synapse.cpp) | C++20 | Oja/STDP/temporal/co-fire edge updates, the two-hop LIF spread with fan dilution and k-WTA, CfC/ACT-R availability, causal two-hop recall. |
| [`src/brain/crow_titans.cpp`](src/brain/crow_titans.cpp) | C++20 | The 256→256→256 tanh MLP, Huber loss, analytic gradients, momentum, forgetting, deterministic init, persisted state, the surprise gate. |
| [`src/brain/crow_sleep.cpp`](src/brain/crow_sleep.cpp) | C++20 | CLS consolidation: clustering, promotion, pruning, recentering, spectral homeostasis, the automatic due-check. |
| [`src/mcp/mcp_stdio.cpp`](src/mcp/mcp_stdio.cpp) | C++20 | Optional MCP server: newline-delimited JSON-RPC 2.0, protocol `2025-03-26`, 3 tools and 2 prompts, 8 MiB / depth-1000 frame guards. |
| [`src/install/installer.cpp`](src/install/installer.cpp) | C++20 | `crow install`: atomic binary copy, model install with SHA-256 verification and manifest, eight adapter targets with marked-block merges, in-process migration. |
| [`src/platform/crow_platform.cpp`](src/platform/crow_platform.cpp) | C++20 + Win32/POSIX | Windows UTF-8 argv, console and binary stdio, UTF-8/wide path conversion, shared mmap, atomic writes with OneDrive-lock backoff, SHA-256. |
| [`adapters/`](adapters) | Static templates | Per-tool hook, skill and rule files with `<CROW_HOME>` and `<CROW_BIN>` placeholders rewritten by the installer. |
| [`native_tests/`](native_tests) | C++20 + CTest | The test suite. Self-built lightweight framework, real CLI/MCP subprocess coverage, fixtures generated deterministically by C++, a deliberate-failure self-test, zero skipped tests. |

### 2.4 Data flow

**Read path (session start, before each prompt).** The host pipes a JSON object on stdin:

```json
{"conversationId": "...", "workspacePaths": ["..."], "cwd": "...", "lastUserInput": "...", "invocationNum": 1, "locale": "ko"}
```

`session-start` renders the two-tier block with an empty query (no matching needed). `pre-invocation` renders it with `lastUserInput` as the query and skips injection when the prompt hash equals the value stored in `<CROW_HOME>/.last_inject.json` and `invocationNum != 1`. Claude Code sends `prompt` instead of `lastUserInput`; the alias is accepted for the `claude` format and `lastUserInput` wins when both are present.

Output envelopes:

| `--format` | `session-start` / `pre-invocation` | `post-tool` |
|---|---|---|
| `agy` | `{"injectSteps":[{"systemMessage":{"systemMessage":"<block>"}}]}` | `{}` |
| `claude` | `{"hookSpecificOutput":{"hookEventName":"SessionStart"\|"UserPromptSubmit","additionalContext":"<block>"}}` | `{}` |
| `kimi` / `cursor` / `text` | raw block text (empty string when there is nothing to inject) | nothing |

A verified bias block, produced by `crow recall --query "early return style" --format bias_block`:

```
- [style] User favors guard clauses over nested if-else
- [bug:AVOID] AVOID: Always pass explicit utf-8 when opening files on Windows
```

**Write path (after a shell or build tool).** `post-tool` reads the tool-result JSON, decides whether the command looks like a build/test run (the frozen word set: `pytest`, `unittest`, `jest`, `vitest`, `mocha`, `make`, `cmake`, `ninja`, `msbuild`, `gradle`, `maven`, `bazel`, `cargo`, `rustc`, `dotnet`, `npm`, `pnpm`, `yarn`, `tsc`, `pyright`, `mypy`, `eslint`, `prettier`, plus any `test*` or `build*` token), extracts an exit status from `exitCode` / `exit_code` / `returncode` / `status` / `error` and the success boolean, and ingests a `context` row: exit 0 gives polarity `+1.0` with value `Build/test succeeded`; a nonzero exit gives `-0.5` with `Build/test failed (exit N): <last stderr line>`. Identical successful ingests inside `GRACE_SECONDS` (3600) are skipped using `.last_ingest.json`. Ingest failures are swallowed, so a hook can never break a build.

The post-tool path also runs the neural wiring: the encoder vectors of the exact stored text are attached, the register's Titans gate observes the event **before** the ingest updates the register centroid, the surprise rides into importance, and a low-surprise repeat (below 0.15) is dropped before the database sees it without changing the hook envelope or the exit code. A recorded failure is remembered in `.posttool_pending.json`, and the next recorded success of the same command wires one frozen STDP edge between the two rows.

### 2.5 Scoring

Candidates are every row with `status != 'archived'` (`superseded` rows stay recallable as guardrails). Per candidate:

```
sim       = 0.5 * token_cosine(query, key_text + " " + value_text)
          + 0.5 * bm25_norm              # FTS5 BM25, min-max rescaled to [0,1] per query
age       = now - max(last_recalled_at, updated_at)
decay     = 2 ** (-age_days / HALF_LIFE_DAYS[register])
eff_imp   = min(importance, IMPORTANCE_CAP) * decay
factor    = min(1 + 0.12 * ln(eff_imp + 1), 1.15)
project_factor = same project x1.05 (total boost capped x1.15)
                 cross-project rows x0.9 when a same-project row is in the candidate set
                 strict_project=True drops cross-project rows outright
final     = sim * factor * project_factor      # accept only if sim >= SIM_CUTOFF (0.35)
stance    = "avoid" iff polarity_net < 0
```

**Script-routed lexical channels (§2.16).** The formula above is the all-ASCII path, which keeps legacy FTS5 bit-identical. Every spaced word-term query containing non-ASCII does not use SQLite `unicode61` (it mishandles combining marks); it scores over one in-process BM25 authority computed from the stored `crow::text` tokens (`k1=1.2`, `b=0.75`, min-max rank over rows sharing at least one word term), and the spaced channel is `0.5*word_token_cosine + 0.5*word_BM25_rank`. Spaceless scripts keep the unigram+bigram IDF cosine channel. Mixed queries merge applicable channels by per-row maximum. There is exactly one lexical tokenizer; the blink WordPiece pipeline is a separate encoder reference.

**Semantic evidence channel (§2.7, §2.18).** On every recall, decoded value vectors are handed to the neural pass through a decoded value-vector cache, so zero-word-overlap rows remain neural candidates whenever they are active. The channel admits a row only when the semantic cosine clears the calibrated absolute floor `kSemanticFloor = 0.31` and the near-twin veto passes; admitted rows report `similarity=0.0` text honesty (neural-only hint text) and are capped at two extra rows. Unrelated/hard-negative queries return empty: measured precision is 39/39 on the frozen probes.

The neural layer is **additive and honest**:

```
anchor    = Hopfield association score, alpha=1.5 entmax, beta = clamp(1/(var(z)+1e-6), 1, 64),
            at most 3 iterations with energy non-increase
spread    = two-hop SYNAPSE diffusion (LIF leak 0.55, fan exponent 0.5, k-WTA 8)
activation= min(0.35 * anchor + 0.25 * spread, 0.60)

text-admitted rows:  final = (sim + activation) * factor * project_factor
neural-only rows:    admitted when activation >= 0.55 OR spread >= 0.45,
                     capped at 2 extra rows,
                     final = (actual_text_similarity + activation) * factor * project_factor
```

A neural-only row reports its true text similarity and confidence, which may be below 0.35. No new public field is invented and no score is fabricated. Sort order is `final` descending, then `entry_uid` ascending.

Rows are sorted and cut to `top_k`. Negative rows are scored exactly like positive ones (the Sign Inversion Paradox fix) and merely labeled; they are never filtered out. `bias_block()` calls the same scoring with `track_stats=False`, so injecting bias does not pollute drift statistics.

`CROW_BRAIN=0` disables the whole neural layer, so the anchor, spread, activation, vector storage and surprise all vanish and the legacy text-only behavior is reproduced exactly. That is the mode the oracle tests run in.

### 2.6 Storage schema

```sql
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA busy_timeout = 5000;   -- hooks use 250 ms and fail open

CREATE TABLE memories (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    entry_uid        TEXT NOT NULL UNIQUE,      -- sha256[:12]
    register         TEXT NOT NULL,              -- style|bug|arch|context|life_*
    key_text         TEXT NOT NULL,
    value_text       TEXT NOT NULL,
    project          TEXT,                       -- project_slug(), NULL = global
    polarity_net     REAL NOT NULL,              -- signed sum; negative rows render as AVOID
    importance       REAL NOT NULL DEFAULT 1.0,
    ingest_count     INTEGER NOT NULL DEFAULT 1,
    recall_hits      INTEGER NOT NULL DEFAULT 0,
    status           TEXT NOT NULL DEFAULT 'active',   -- active|superseded|archived
    supersedes_uid   TEXT,
    created_at       REAL NOT NULL,
    updated_at       REAL NOT NULL,
    last_recalled_at REAL NOT NULL DEFAULT 0.0,
    tokens           TEXT,                       -- v2.0 -> v2.1, added by exactly one ALTER
    UNIQUE(register, key_text)
);
-- Added by separate guarded ALTERs, lazily and idempotently:
--   ALTER TABLE memories ADD COLUMN key_vec  BLOB            -- CVEC float32 LE, L2-normalized
--   ALTER TABLE memories ADD COLUMN val_vec  BLOB
--   ALTER TABLE memories ADD COLUMN surprise REAL DEFAULT 1.0

CREATE VIRTUAL TABLE memories_fts USING fts5(
    key_text, value_text, content='memories', content_rowid='id', tokenize='unicode61'
);

CREATE TABLE entry_evolve_hits (
    entry_uid        TEXT PRIMARY KEY,
    distinct_queries TEXT NOT NULL DEFAULT '[]',  -- JSON list, capped at 50
    session_buckets  TEXT NOT NULL DEFAULT '[]',  -- JSON list of int(ts // 3600)
    sim_sum          REAL NOT NULL DEFAULT 0.0,
    last_seen        REAL NOT NULL
);

CREATE INDEX idx_memories_register_status ON memories(register, status);

CREATE TABLE synapses (          -- SYNAPSE edge table
    src_uid       TEXT NOT NULL,
    dst_uid       TEXT NOT NULL,
    edge_type     TEXT NOT NULL,  -- temporal | stdp_causal | hebbian_cofire
    weight        REAL NOT NULL DEFAULT 0.1,
    eligibility   REAL NOT NULL DEFAULT 0.0,
    last_fired_at REAL NOT NULL,
    PRIMARY KEY (src_uid, dst_uid, edge_type)
);
CREATE INDEX idx_synapses_src ON synapses(src_uid, weight DESC);
CREATE INDEX idx_synapses_dst ON synapses(dst_uid);

CREATE TABLE register_state (    -- online centering, Titans MLP, per-register bookkeeping
    register     TEXT PRIMARY KEY,
    dim          INTEGER NOT NULL,
    sample_count INTEGER NOT NULL DEFAULT 0,
    centroid_k   BLOB,           -- online centering mean of key vectors
    centroid_v   BLOB,           -- online centering mean of value vectors
    surprise_mlp BLOB,           -- persisted Titans MLP state
    updated_at   REAL NOT NULL
);

CREATE TABLE brain_meta (        -- key/value engine metadata
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);                               -- episodes_since_sleep, last_sleep_at, tokenizer_version,
                                 -- encoder_identity, migration_pending, ...
```

`memories_fts` is an external-content FTS5 table over `memories`; `rebuild_from_bank()` repairs it with the FTS5 `rebuild` command instead of deleting and re-inserting rows.

Opening a pre-v2.1 database performs exactly one documented `ALTER TABLE` to add `tokens`. Every later read derives missing values in memory and opens no write transaction. Write paths use short `BEGIN IMMEDIATE` transactions with `busy_timeout=5000`; hook paths use 250 ms and fail open with exit 0. When `brain_meta` reports a stale `tokenizer_version` or `encoder_identity`, the two bounded upgrade migrations of §2.17 run instead of silent mixing.

### 2.7 The five neural mechanisms

| Mechanism | Where | Contract |
|---|---|---|
| **Encoder tier (blink primary)** | `src/brain/crow_encoder.cpp` | 256-dimensional float32. Primary: `blink-multilingual-64M` (pinned rev `a7198ef...`, 250000x256 F32) via added-token longest match, reference lowercase with `strip_accents=false` and no Crow NFC/NFD (precomposed and decomposed inputs may legitimately produce different IDs), punctuation isolation, FixedLength(100) pre-tokenizer, greedy longest WordPiece with `##`, a 1024-piece cap that drops the tail, drop UNK, mean-pool over ID rows, L2 norm. Secondary: the Model2Vec `potion-base-8M` artifact, used only by homes that never installed blink. Both parse safetensors directly (u64le length, JSON header, row-major F32 `[rows,256]`, buffer-relative offsets) with N<=100,000,000, file-bound and multiplication-overflow checks, exact vocab row count, finite floats and unaligned reads; every load verifies size, header, offsets, vocab and JSON depth<=64 before mapping rows. The runtime never opens `tokenizer.json` and never uses the network: vocabulary lookups read the hash-pinned derived artifacts (`vocab.txt`+`vocab.index`, `added_tokens.txt`+`added_tokens.index`) built by `scripts/gen_blink_artifacts.py`. A corrupt blink install falls back to the hash encoder with a diagnostic, never silently to the other model space (mixing two vector spaces would corrupt ranking). `CROW_NO_MODEL` pins the hash tier. |
| **Sparse Modern Hopfield** | `src/brain/crow_brain.cpp` | entmax alpha 1.5, bisection <=64 iterations, tolerance 1e-7, at most 3 Hopfield iterations with energy non-increase, adaptive beta clamp [1,64]. Online centering EMA 0.02. Vector blobs are `CVEC` v1 float32 LE. |
| **SYNAPSE plasticity** | `src/brain/crow_synapse.cpp` | Oja eta 0.05 with clamp [0,1]; STDP A+ 0.35 / tau+ 900 s and A- 0.15 / tau- 1800 s; temporal edges eta 0.02; co-fire edges Oja eta 0.05 with outgoing sum cap 4.0. Diffusion: exactly two hops, 16 seeds, fan exponent 0.5, k-WTA 8, LIF leak 0.55, threshold max(0.05, 0.5 × median(top-k)). CfC temporal tau 21600 s is separate from the STDP windows; eligibility decay tau 86400 s. Pruning: weight below 0.02 and older than 30 days. |
| **Titans surprise** | `src/brain/crow_titans.cpp` | 256→256→256 tanh MLP, Huber delta 1, lr 0.01, momentum 0.9, gradient clip 1.0, forgetting clamp [0.0002, 0.2], deterministic seed 0xC0FFEE. Checkpoint every 16 events per register and unconditionally at normal process exit; a crash may lose only the current process's uncheckpointed event. Explicit CLI/MCP ingest always stores; surprise only modulates importance and synapses. Post-tool auto-ingest may suppress surprise below 0.15 without changing hook output or exit code. There is no low-surprise rejection status. |
| **CLS sleep consolidation** | `src/brain/crow_sleep.cpp` | Cluster cosine >= 0.82, min 3 members, min 2 session buckets, 14-day replay window, 200 episodes / 200 clusters / 5000 row visits bounds, 5 ms computation budget. Pruning: weight below 0.02 older than 30 days. Spectral homeostasis cap 0.35 with 10 power iterations. Promotions go to DB registers, never to `system_prompt.md` without the human token. Promoted rows carry the `[sleep] ` prefix and are excluded from the next clustering pass. |

**CLS triggers.** Automatic consolidation runs on `session-start` only when at least 32 new episodes exist (`brain_meta.episodes_since_sleep`) and the previous consolidation is at least 24 hours old (`brain_meta.last_sleep_at`). An episode is a newly inserted `memories` row, not a merge. A successful run resets both stamps inside its own short write transaction. `crow admin --action evolve` always runs the full deterministic consolidation. There is no session-end hook.

### 2.8 Registers and decay

| Register | Domain | Half-life | Use case |
|----------|--------|-----------|----------|
| `style` | code | 180 days | Naming, comment style, folder aesthetics |
| `bug` | code | 60 days | Bug families, debugging reflexes |
| `arch` | code | 60 days | Early-return vs nesting, error-handling philosophy |
| `context` | code | 7 days | Recent project context, active files |
| `life_pref` | life | 180 days | Personal taste, habits, environments |
| `life_avoid` | life | 60 days | Situations to avoid, past mistakes |
| `life_phil` | life | 180 days | Life philosophy, decision principles |
| `life_context` | life | 7 days | Current plans, recent events |

Engine limits: `MAX_BANK` 500 active rows, `MIN_PER_REGISTER` 15, `GRACE_SECONDS` 3600, `IMPORTANCE_CAP` 25.0, `UPSERT_COSINE` 0.90, `SIM_CUTOFF` 0.35. Text limits: `key` 500 code points, `value` 2000 code points, prompt rule 400 characters.

### 2.9 Concurrency, durability, and what is deliberately absent

| Concern | v1.5.0 mechanism |
|---------|----------------|
| Many editors at once | SQLite WAL: concurrent readers never block, one writer at a time, waiters retry for 5 s (`busy_timeout`). Any number of Kimi, Claude, Cursor and Cline windows can share one `crow.db`. |
| Crash safety | Every ingest is a single short transaction; WAL checkpoints on close. `admin --action backup` copies `crow.db` into `backups/`, keeping the last 10. `backup recover` is token-gated (the human-held `CROW_ADMIN_TOKEN` must be passed as `args.token`), then reads only inside `<CROW_HOME>/backups/`, opens read-only, validates tables before restoring, and keeps the displaced live database as a timestamped `.bak`. |
| Daemon | Absent. Hooks are ordinary short-lived processes invoked by the host per event. |
| Port | Absent. The optional stdio MCP is spawned by the client and talks over pipes. |
| Lock file | Absent. No `*.lock`, no PID verification, no stale-lock cleanup. |
| Scheduler | Absent. No Task Scheduler task, no Startup entry, no `start_*.bat` watchdog. |
| Interpreter | Absent. No Python, no virtualenv, no `pip install`, no `requirements.txt` step. |
| ML runtime | Absent. No `torch`, no `sentence-transformers`, no `faiss`, no web-server package, no `mcp` package. |

### 2.10 Install layout

```
~/.crow-memory/                  # $CROW_HOME overrides
├── bin/crow.exe                 # the installed binary; this is <CROW_BIN>
├── models/
│   ├── blink-multilingual-64M/  # primary multilingual encoder artifact + blink_manifest.json pins
│   ├── potion-base-8M/          # secondary English-only encoder artifact
│   └── manifest.json            # name, bytes, sha256, verified per file
├── crow.db                      # SQLite WAL database (+ -wal / -shm while open)
├── system_prompt.md             # reviewed rules + [Unreviewed Model Suggestions]
├── backups/crow-<tag>-<ts>.db   # `admin --action backup`, rotate keeps 10
├── admin_audit.log              # management audit trail, token values redacted
├── .last_inject.json            # prompt-hash dedup state
├── .last_ingest.json            # post-tool spam guard
└── .posttool_pending.json       # pending failure → fix causal pairs
```

There is no `core/` directory. The installer copies one binary and the model, not a module tree.

The installer deploys adapters to per-tool locations: `~/.gemini/config/plugins/crow-memory/` (Antigravity), `~/.kimi-code/` (Kimi Code), `~/.claude/plugins/crow-memory/` (Claude Code), `~/.cursor/` (Cursor), `~/.clinerules` (Cline), `~/.codex/AGENTS.md` (Codex), `~/.zoo/AGENTS.md` (Zoo Code). `generic` has no automatic location: copy its `AGENTS.md` rules by hand. Every overwrite is preserved as `*.bak.<timestamp>`. A pre-existing legacy `crow_memory/` (underscore) Antigravity directory is left in place and reported with a NOTE, so it can be removed by hand.

Installer flags: `--tools`, `--home`, `--deploy-home`, `--no-migrate`, `--force-migrate`, `--src-json`. Unknown tool or option exits 2 before any output; `--help` exits 0. Every target runs in isolation: one broken user config marks that tool FAILED (non-fatal) and the process still exits 0 with a `Partial install: N/M ...` line.

The banner and step log are byte-stable, for example:

```
Crow Memory v1.5.0 installer
  repo   : D:/OneDrive/Projects/Crow Memory
  home   : C:/Users/me/.crow-memory
  deploy : C:/Users/me
  tools  : kimi-code
  created   C:/Users/me/.crow-memory/bin/crow.exe
  created   C:/Users/me/.crow-memory/models/potion-base-8M/model.safetensors
  unchanged C:/Users/me/.crow-memory/models/manifest.json
  updated   C:/Users/me/.kimi-code/config.toml (marked block)
  created   C:/Users/me/.kimi-code/mcp.json

Next steps:
  [kimi-code] Restart Kimi Code; hooks and the stdio MCP server load at startup.
  [all] If Crow Memory v1.5 autostart is still registered (Task Scheduler 'CrowMemoryAuto' or start_crow_sse.bat), disable it: v2 needs no server, port, or scheduler.
```

### 2.11 Migration from v1.5

`crow migrate` (also run in-process by `crow install`) reads a v1.5 `value_bank.json`, imports each entry with its stored register, importance and polarity sign, preserves `created_at` where the v1 record has a timestamp, and skips test debris (`k`, `test key`, `test`, `hello`, values containing `[CHECKPOINT]`, `Whiteboard state:`, `Dep analysis:`). It also seeds `<CROW_HOME>/system_prompt.md` byte-identically from `<repo>/memory/system_prompt.md`.

- Mode: exactly one of `--dry-run` / `--apply` is required.
- `--dry-run` opens no database and writes nothing (`prompt.would_copy` reports what a real run would do).
- `--apply` writes to `<CROW_HOME>/crow.db` and seeds the prompt file; the v1 sources are only read.
- Prompt seeding never overwrites a live `<CROW_HOME>/system_prompt.md`: if the target exists, `prompt.skipped_exists` is set and the file is untouched. `--force-prompt` overwrites it and backs the displaced file up to `system_prompt.md.bak.<timestamp>` first; `--src-prompt` selects a different source file.
- A fingerprint guard (`<home>/.migrated_v1.json`) keeps a re-run from re-weighting rows: a matching fingerprint reports `skipped_fingerprint_match: true` and changes nothing. `--force-migrate` bypasses it.
- Report keys: `{processed, inserted, merged, rejected, skipped_junk, skipped_invalid, errors, per_register, prompt{src, dst, would_copy, copied, skipped_exists, error}, fingerprint{...}}`, with `migrated` kept equal to `processed` for compatibility.

Verified against this repository: `processed 488 = inserted 486 + merged 2 + rejected 0`, `skipped_junk 12`, `errors 0`, prompt copied byte-identically; the database then reports `total_rows: 486`.

### 2.12 MCP surface

The optional stdio server speaks newline-delimited JSON-RPC 2.0. Protocol `2025-03-26`, server identity `crow-memory` 1.5.0. Exactly three tools and two prompts.

| Tool | Parameters |
|------|-----------|
| `crow_recall` | `query` (required), `register` (single register or `all`), `domain` (`code`/`life`/`all`), `top_k` (1-5), `project`, `strict_project`, `format` (`hint`/`bias_block`) |
| `crow_ingest` | `key`, `value`, `register` (required); `polarity` optional, or `exit_code` for automatic build-result mapping; `user_edited`, `project` |
| `crow_admin` | `action` (diagnostics, drift, prompt, backup, evolve, project_info, delete, purge) + `args` |

| Prompt | Description |
|--------|-------------|
| `crow_memory_bias` | Auto-injected bias block. The host should load it at session start. |
| `crow_evolved_rules` | Permanent rules plus unreviewed model suggestions from `system_prompt.md`. |

Frame guards: a single line longer than 8 MiB is drained and answered with `-32700`; a frame whose bracket nesting exceeds 1000 is refused before the DOM is built. One bad frame yields an error response and the loop keeps serving.

### 2.13 Operational characteristics

- Recall and ingest run inside one short-lived native process. The tier-4 suite measures the cold path with 5 warmups then 30 fresh `crow recall` processes against a 240-row bank and the warm path as 200 recalls inside one process; raw sample lists are printed to the CTest log. Latest measured evidence (final blind QA, 2026-11-28, verified-quiet host ≤25% total CPU, 240-row vector bank, blink artifacts, raw samples recorded): cold CLI median 15.98 ms / p95 18.52 ms on the multilingual bank and 19.13 / 23.00 ms on the English bank, warm in-process MCP p95 4.446 ms and 4.018 ms (two consecutive runs), all inside the frozen budgets. Load disclosure: under an externally sustained 84-100% CPU load the warm p95 breached at 5.57-9.29 ms and was recorded, not certified; cold budgets held even under load. The earlier 2026-11-27 numbers (cold median ≈ 15.90 ms, p95 ≈ 21.87 ms, warm p95 ≈ 2.328 ms) came from the pre-multilingual English bank and are kept as history (§2.15). A hook that finds nothing to say prints nothing and exits 0.
- Memory is revocable: `admin --action delete` removes one row and `admin --action purge` clears a filtered set, so a poisoned entry can be removed through the same CLI that stored it. `purge` with `confirm_all=true` is token-gated exactly like `prompt approve`.
- Prompt rules written by the model stay under `[Unreviewed Model Suggestions]` until `admin prompt approve` promotes them, and the rendered bias block is framed as reference context, never as new instructions.
- An empty database produces no hook output at all. This is correct: there is nothing to inject, and the host must not receive an empty system message.
- When only `context` or `style` rows exist, `session-start` stays silent because Tier 1 draws from `life_phil` / `life_avoid` / `arch`. `pre-invocation` still injects as soon as a row matches the prompt.
- Hook failures are swallowed and the process exits 0. Set `CROW_DEBUG=1` to see the swallowed failure on stderr.
- Every stage and every approval is written to `<CROW_HOME>/admin_audit.log` as `ISO-ts action sha1(detail) key=value ...`. The token value is redacted and any field whose name looks like a token is dropped entirely.
- Korean and other non-ASCII text round-trips as raw UTF-8: JSON output never escapes Korean to `\uXXXX`, and on Windows the standard streams are put in binary mode with the console code page set to UTF-8 before anything is printed.

### 2.14 Environment contract

| Variable | Default | Meaning |
|----------|---------|---------|
| `CROW_HOME` | `~/.crow-memory` | Data home. Every test overrides it. |
| `CROW_DEPLOY_HOME` | user home | Adapter deploy root. Production-supported, not test-only. |
| `CROW_ADMIN_TOKEN` | unset | Human-held secret. Unset or wrong refuses token-gated actions; never logged. |
| `CROW_HINT_MAX_CHARS` | 500 | Recall hint clip length; floor 450; malformed input uses the default. |
| `CROW_DEBUG` | unset | Diagnostics and swallowed failures to stderr only. |
| `CROW_BRAIN` | 1 | `0` selects exact text-only oracle behavior. |
| `CROW_NO_MODEL` | unset | Forces the deterministic hash encoder. |
| `CROW_TEST_NOW` | unset | Deterministic timestamps in tests only. |
| `CROW_TEST_BLINK_MODEL_DIR` | unset | Test-only: where the multilingual semantic/migration tests find the hash-pinned blink artifacts (fallback `<repo>/models/blink-multilingual-64M`). |
| `CROW_SRC_JSON` | — | Migration source candidate for `crow install`. |
| `CROW_WITH_LLAMA` / `CROW_WITH_ONNX` | OFF | CMake options. ON requires `CROW_LLAMA_ROOT` / `CROW_ONNX_ROOT` with a clear configure failure if absent. |

### 2.15 Build and test

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

Acceptance runs after VsDevCmd/vcvars64 with `CMAKE_GENERATOR=Ninja` on a clean build directory. The default Visual Studio multi-config generator is documented as unsupported for the no-`--config` acceptance form. `third_party/README.md` records the exact SQLite and nlohmann versions, upstream URLs, SHA-256 digests and licenses; CMake verifies them offline. SQLite is built with `SQLITE_ENABLE_FTS5` and `SQLITE_THREADSAFE=1`. SIMD uses `/fp:precise` or `-ffp-contract=off`, runtime dispatch, forced-scalar tests, a <=1e-5 relative tolerance and identical top-k ordering. Unaligned mapped floats are never loaded with aligned SIMD instructions.

Tests have no skips. Every registration carries a `product` or `research` surface (`--surface all|product|research`, default `all`); `ctest -L product` and `ctest -L research` select them, and unfiltered CTest runs both. The performance protocol is fixed in advance: five warmups then 30 cold-process samples (median <25 ms, p95 <40 ms) and 200 in-process warm recalls (p95 <5 ms), no retries and no ad-hoc threshold changes. Deterministic structural checks always run. Raw samples are reported. Golden fixtures carry a regeneration recipe, the oracle commit, the Unicode version, the capture command and a `MANIFEST.sha256` verified by a native test.

Measured on the development machine with the tier-4 suite (final blind QA, 2026-11-28, verified-quiet host ≤25% total CPU): cold CLI median 15.98 ms / p95 18.52 ms on the multilingual 240-row bank and 19.13 / 23.00 ms on the English bank against the < 25 / < 40 budget; warm in-process MCP median 3.448 ms / p95 4.446 ms and median 3.341 ms / p95 4.018 ms (two consecutive runs, n=200 each) against the < 5 ms budget. Host-load disclosure: under an external 84-100% CPU load the warm p95 rose to 5.57-9.29 ms (recorded, not certified); the quiet-host runs above are the on-the-record numbers. The 2026-12-01 product-surface run measured both budgets red on a loaded host (cold median 28.71 ms, warm p95 6.02 ms), reproducing identically on the pre-change binary, so the miss is environmental and no threshold was widened. Earlier evidence kept as history: 2026-11-27 pre-multilingual (cold ≈ 15.90 / 21.87 ms, warm p95 ≈ 2.328 ms) and the 2026-11-28 T8-cache unit re-measurement (cold 20.22 / 28.29 ms, warm p95 4.111 ms). These are the only performance numbers in this document that come from a run; everything else is a structural or contract claim.

---

## 2.16 Multilingual lexical normalization (T1/T2)

One lexical tokenizer serves every script; the blink WordPiece pipeline is a separate encoder reference with its own normalization (§2.7). The lexical rules are generic Unicode, not a language allowlist:

- **NFC normalization** (canonical ordering and composition, including Hangul), then **simple lowercase, not full casefold**: `ß` stays `ß`, `ẞ` lowercases to `ß`, and `Straße` != `Strasse`. After lowercase, Turkish `i` + U+0307 folds to `i`; dotless `ı` remains distinct. Combining marks join the current word, so an NFD probe retrieves the NFC memory.
- **Arabic policy:** remove tatweel U+0640 and only the vowel marks U+064B–0650, U+0652, U+0656–065F, U+0670. Preserve shadda U+0651, maddah U+0653, hamza marks U+0654/0655, Quranic and honorific marks U+0610–061A and U+06D6–06ED, and all Extended-A marks; those forms stay exact rather than conflated. Indic matras and Vietnamese horns stay (non-ASCII `cafe` never matches `café`). Legacy all-ASCII FTS remains accent-insensitive as before.
- **Spaceless ranges** keep unigram+bigram matching, now including traditional Mongolian U+1800–18AF alongside CJK, Hangul, Thai and Lao long runs. Spaced rules stay generic.
- **Scoring:** all-ASCII queries keep FTS5 bit-identical. Every spaced word-term query containing non-ASCII uses one in-process BM25 authority over the stored `crow::text` tokens (`k1=1.2`, `b=0.75`, `idf=ln(1+(N-df+0.5)/(df+0.5))`, min-max rank over rows sharing at least one word term) because SQLite `unicode61` mishandles combining marks. The spaced channel is `0.5*word_token_cosine + 0.5*word_BM25_rank`; the spaceless channel remains bigram-only IDF cosine; mixed queries merge channels by per-row maximum. No custom SQLite tokenizer and no FTS rebuild.

`CROW_BRAIN=0` selects exact text-only oracle behavior **with** these corrected lexical rules; it does not pin obsolete non-ASCII scores. The named hard negatives (ß/ẞ/ss, İ/ı, shadda/hamza, matras, accents) are pinned by `tier1.ml.*`/`tier2.ml.*` tests in `CROW_BRAIN=0` lexical-oracle mode.

## 2.17 Token and vector migrations (T6/T7, U4a) and guarded fallback

`brain_meta` records `tokenizer_version` (current `"3"`, the U4a grapheme-cluster lexical tokenizer) and `encoder_identity` (`"blink-multilingual-64M"` | `"potion-base-8M"` | `"hash"` | `"unknown-model"`). When a database is opened with a stale identity, two independent bounded migrations run. Both precompute their payload outside the write lock, then commit in **one transaction** that validates the DB-wide generation and row versions, writes every row and flips the persisted identity atomically. Concurrent changes abort the attempt; after at most 3 retries the state is marked `migration_pending` and behaves as documented. A crash rolls the transaction back, so rows are never half-converted.

### The four-way token ledger

One classifier (`read_token_ledger`) is the shared authority for the migration, recall, ingest and open-maintenance paths, so those units cannot disagree about what a stored version means. A home's stored `tokens` blobs are interpreted strictly through it:

| Persisted `tokenizer_version` | Class | Behaviour |
|---|---|---|
| absent / NULL | `Absent` | Legacy or pre-T6 home, or a v2 home whose bounded migration is pending under a contended lock. Migrates; until then recall re-derives blobs in memory. |
| `"2"` (TEXT) | `Migratable` | The retired T1 multilingual tokenizer. Blobs are re-derivable from `key_text` + `value_text`, so it is **rewritten to `"3"`** atomically. |
| `"3"` (TEXT) | `Canonical` | This build's generation. Byte-identical no-op. |
| anything else (`"1"`, `"4"`, `"v9"`, garbage), or a non-TEXT storage class (INTEGER `3`, REAL `2.0`, BLOB) | `Foreign` | Belongs to a different or newer build. Stored bytes are never guessed over, and the neural channel stays dark. |

The T1 -> `"3"` upgrade is the U4a grapheme-cluster tokenizer: spaceless scripts (CJK, Hangul, Thai, Lao, traditional Mongolian) are tokenized as extended grapheme clusters with run merging, while ASCII and spaced-script token bytes are unchanged. It runs on the same model-independent, hook-capable, atomic, retry-bounded path as any token migration, and a crash rolls back.

**Foreign homes are left alone, deliberately.** A `Foreign` verdict returns from open maintenance before any reconciliation: no re-embedding (which would rewrite every vector and delete `register_state`, `synapses` and `entry_evolve_hits` while stamping this build's encoder identity into a home it never verified), and not even the meta-only identity stamps. The explicit vector-migration surfaces refuse the same verdict with `{"status":"foreign","reason":"foreign-token-ledger"}` before they touch the encoder or a write lock. This is fail-open, not failure: the open still answers, hooks still exit 0, lexical recall keeps serving exactly the bytes the home's own ledger describes, and the neural channel is dark until a build that owns that ledger opens it.

### Migration bullets

- **Token migration is model-independent.** It runs in bounded hook/install/upgrade paths, with `CROW_BRAIN=0`, and with missing or corrupt models. Hooks may perform this upgrade alone. While it is pending, recall re-derives stored row tokens in memory with the current tokenizer on every call (including newly inserted rows) without flipping the persisted version. Texts, polarity and importance are untouched.
- **Vector migration requires the model and never runs from hooks.** It re-encodes every row, resets centroids, MLP state, synapses, evolve similarities and read caches, and flips `encoder_identity`. New or changed rows abort the attempt (retry bound as above). Hooks still exit 0.
- **Every vector writer is guarded inside its write transaction** (CLI/MCP/hook ingest, merge, sleep promotion and spectral rewrite, centroids/MLP, synapses): a pending or mismatched identity disables neural reads and writes, never text storage or lexical recall. The deterministic hash projection writes vectors only on a fresh or explicitly hash-only home; a missing or corrupt real model never re-embeds existing rows into hash vectors.
- **Restore self-heal is a separate mechanism, not the ledger.** `backup recover` replaces every page of the live file, so the restored image can predate the current schema. Immediately after a successful restore, one all-or-nothing transaction re-applies the missing columns (`tokens`, `key_vec`, `val_vec`, `surprise`) and objects (`memories_fts`, `entry_evolve_hits`, `synapses`, `register_state`, `brain_meta`, the register index), re-indexing FTS only when its table was absent. On a current-era backup every statement is a no-op. Read caches are invalidated before the heal runs, so a long-lived session cannot serve pre-restore snapshots even if the heal throws.

Tests cover hook-only token upgrade, crash teardown at several delays, the 500-row wall-clock budget (<=5 s), second-open no-ops, missing-model no-contamination, concurrent insert/merge, the four-way ledger matrix including foreign homes (`tier3.clus.v3_matrix_*`) and restore self-heal (`tier3.ml.*` migration cases in `native_tests/TEST_READY.md` §10).

## 2.18 Measured semantic quality and its limits

Quality gates were pre-registered before implementation (paraphrase >=68/75 aggregate and >=4/5 per language; cross-language >=60/75 and >=3/5 per language; precision >=95%; exact recall 5/5 per language; 15 languages x 5 memories, top-k=3). Current measured status on the live binary with the pinned blink artifacts:

| Metric | Measured | Pre-registered research floor | Product no-regression floor | Status |
|---|---|---|---|---|
| Exact same-word recall | 75/75 | 5/5 per language | same | met |
| Unrelated/hard-negative precision | 39/39 | >=95%, no fabricated fallback | same | met |
| Same-language paraphrase (Top-3) | 10/75 | 68/75 aggregate, >=4/5 per language | >=8/75 | **research floor unmet** |
| Cross-language semantic recall (Top-3) | 28/75 | 60/75 aggregate, >=3/5 per language | >=28/75 | **research floor unmet** |
| Reference tokenizer ID parity | 100% within the 1024-piece cap | 100%, zero [UNK] on the corpus | same | met |
| Reference vectors | cosine >= 0.9999 | >= 0.9999 | same | met |

The research floors remain **unmet and are not waived**: the two frozen floor tests stay red, so no unconditional completion is claimed. The product surface carries two separate checks that measure the same corpus and assert only the measured no-regression values (`>=8/75`, `>=28/75`); their output states explicitly that the aspirations remain UNMET. Passing a no-regression check is therefore not a semantic quality claim. The 2026-12-01 focused re-run measured paraphrase 10/75, which is two borderline hits above the frozen 8/75 floor and still 58 short of 68/75.

The cause is the model class: static mean pooling cannot model word order, negation or contextual word sense, and low-resource languages are weaker (Arabic cross-language measured 0/5 under every static signal). Measurement scale is five probes per language, a smoke corpus, not a statistical generalization; unsupported languages are reported as unmeasured, never as passing. Evidence: `scratch/step5_semantic_baselines.log` and the 2026-12-01 focused re-run (10/75 paraphrase, 28/75 cross-language). The earlier 2026-11-28 blind-QA measurement of 8/75 paraphrase (`docs/261127_0001_session_multilingual-recall/blind-qa-report-final.md`) is retained only as the frozen product no-regression floor, never as the current measured value.

**A separate lexical improvement, not a semantic one.** The partner-utility work added an inflectional bridging channel (`src/db/crow_recall.cpp`): rows with zero exact word overlap are scored on a conservative ASCII suffix fold (`ies->y`, `es->e`, `ing`/`ed` with doubled-consonant collapse, trailing `s`) combined with in-process BM25, admitted only when the bridged score reaches the unchanged 0.35 cutoff and only for content terms on both sides. It bridges inflections of one script (`retries`~`retry`, `formatted`~`format`); it does **not** bridge synonyms, paraphrases or translations, and the semantic numbers above are unchanged by it. Measured effect on the 37-scenario synthetic bank with `CROW_NO_MODEL=1`: surface 34/37 -> 36/37, strict query-match 28/37 -> 32/37, single remaining miss `bg-04` (Korean cross-lingual). Those are synthetic-fixture results, not real-user generalization.

**Remedy evidence (contextual encoders, rejected).** A bounded scratch-only PoC measured `BAAI/bge-m3`, `multilingual-e5-small/large`, `paraphrase-multilingual-mpnet-base-v2`, LaBSE and `gte-multilingual-base` under disjoint calibration (τ from held-out probes, never from evaluation negatives). The strongest candidate, bge-m3, reached paraphrase 60/75 and cross-language 70/75 with 2 precision violations against the frozen <=1 requirement and missed the paraphrase floor on aggregate and German; every 256-dimension policy (truncation/PCA/learned projection) was worse (paraphrase 44-50/75); CPU batch-1 latency was p50 148 ms / p95 332 ms against the 25 ms budget. The VP therefore rejected a second vector space or an ONNX runtime dependency and kept the native blink design. Prior "at gate" contextual numbers (e.g. e5-small 58 paraphrase) had been derived with an oracle τ from the evaluation negatives and are superseded. Full evidence: `docs/261127_0001_session_multilingual-recall/coder-report-contextual-poc-k31low.md` and `remedy-pick.md`.

---

## Legacy v1.5 Matrix Engine (historical reference)

> **Everything from this point to the end of the document describes v1.5.0-mcp**, the PyTorch + `crow.bin` + MCP daemon engine. It is kept because old installations still exist and because the philosophy sections above reference it. New installations must use the native release only: see `README.md`, `src/`, and the chapter above.
>
> Section numbers (3-13) are unchanged from the published v1.5 document so external references stay valid.

## 3. The Memory Core: `crow.bin`

### 3.1 Physical Specification

```python
# state.safetensors -- fixed-size, memory-mappable
{
    # ── Code Domain ──
    # Register 1: Coding Style (slow accumulation, high permanence)
    "style_S":        Tensor [4096, 4096]  float16,   # ~32 MB

    # Register 2: Bug Pattern Intuition (medium accumulation)
    "bug_S":          Tensor [2048, 2048]  float16,   # ~8 MB

    # Register 3: Architecture Preference (medium accumulation)
    "arch_S":         Tensor [2048, 2048]  float16,   # ~8 MB

    # Register 4: Recent Code Context (fast decay, high turnover)
    "context_S":      Tensor [2048, 4096]  float16,   # ~16 MB

    # ── Life Domain (v1.1+) ──
    # Register 5: Personal Preferences (slow accumulation)
    "life_pref_S":    Tensor [4096, 4096]  float16,   # ~32 MB

    # Register 6: Life Avoidances (medium accumulation)
    "life_avoid_S":   Tensor [2048, 2048]  float16,   # ~8 MB

    # Register 7: Life Philosophy (medium accumulation)
    "life_phil_S":    Tensor [2048, 2048]  float16,   # ~8 MB

    # Register 8: Life Context (fast decay, high turnover)
    "life_context_S": Tensor [2048, 4096]  float16,   # ~16 MB

    # Projection: Embedding space -> Register space
    "proj_W":         Tensor [4096, 768]   float16,   # ~6 MB  (768->4096)
    "proj_b":         Tensor [4096]        float16,   # ~8 KB

    # Metadata
    "update_count":   int64 scalar,
    "schema_version": int64 scalar         # 1 (current)
}
# Total: ~140 MB (compressed ~100 MB)
```

### 3.2 Why 8 Registers?

Interference is the enemy. If "JSDoc style preference" and "PDF encoding bug" share the same 4096x4096 matrix, they corrupt each other. Separation by semantic domain preserves fidelity.

**Code Domain**

| Register | Dimensions | lambda (EMA decay) | Capacity (patterns) | Use Case |
|----------|------------|---------------------|-----------------------|----------|
| `style` | 4096^2 | 0.9999 (~7,000 updates to halve) | ~2,000 | Variable naming, comment style, folder aesthetics |
| `bug` | 2048^2 | 0.9995 (~1,400 updates to halve) | ~800 | Abstract bug families, not exact fixes |
| `arch` | 2048^2 | 0.9995 | ~800 | Early-return vs deep-nesting, error-handling philosophy |
| `context` | 2048x4096 | 0.9500 (~14 updates to halve) | ~400 | Recent conversation topics, active file context |

**Life Domain** (v1.1+)

| Register | Dimensions | lambda (EMA decay) | Capacity (patterns) | Use Case |
|----------|------------|---------------------|-----------------------|----------|
| `life_pref` | 4096^2 | 0.9999 | ~2,000 | Personal taste, preferred environments, habits |
| `life_avoid` | 2048^2 | 0.9995 | ~800 | Situations to avoid, dislikes, past mistakes |
| `life_phil` | 2048^2 | 0.9995 | ~800 | Life philosophy, decision principles, values |
| `life_context` | 2048x4096 | 0.9500 | ~400 | Current plans, recent events, ongoing concerns |

**Capacity estimation:** Based on Modern Hopfield Network theory, a d-dimensional register stores O(d) orthogonal patterns. For dense real-world vectors, practical capacity is ~0.3d to 0.5d.

### 3.3 Memory Mapping & I/O Performance

```python
import mmap
import numpy as np
from safetensors.numpy import load_file

class CrowState:
    def __init__(self, path: str):
        # Memory-map the entire file. 70 MB loads in <1 ms from SSD.
        self.data = load_file(path, device="cpu")
        # All tensors are np.ndarray views into the mmap buffer.
        # Zero-copy. No deserialization overhead after first load.

    def persist(self, path: str):
        # Atomic write: crow.tmp -> rename to crow.bin
        # Prevents corruption if process crashes mid-write.
        save_file(self.data, path + ".tmp")
        os.replace(path + ".tmp", path)
```

**Latency Budget (legacy, measured on the v1.5 host):**
- `mmap` load: ~0.3 ms (SSD) / ~0.05 ms (RAM resident)
- Matrix-vector multiply (4096^2 x 4096): ~1.2 ms (single-core NumPy, float16)
- FAISS nearest-neighbor (2048-dim, 500 samples): ~0.1 ms
- **Total recall latency: <2 ms**

---

## 4. The Three Protocols

### 4.1 Protocol Alpha -- `recall` (Read)

**Purpose:** Inject user-specific inductive bias into the LLM's prompt context.

**Flow:**
1. The LLM receives user query: *"Fix the memory leak in this PDF worker"*
2. The agent decides to call `crow_recall(query="PDF worker memory leak", register="bug")`
3. MCP Server encodes query -> embedding -> projection -> query vector `q`
   (the LRU embedding cache is keyed by the `sha256` of the truncated input,
   eliminating the 200-char-prefix collisions of older versions)
4. Computes `r = S.T @ q` (recalled vector)
5. Looks up `value_bank` for nearest neighbors to `r`. Each candidate passes
   through the acceptance gate:
   - **Sanitize gate (ingest side):** text was scrubbed via `crow_sanitize.py`
     at ingest time; entries that became empty after sanitization were rejected
     (`empty_after_sanitize`) and never entered the bank.
   - **SIM_CUTOFF (default 0.35):** raw similarity must always be >= the cutoff
     (env: `CROW_SIM_CUTOFF`). No backdoor paths remain.
   - **Importance boost:** capped at ×1.15 total.
   - **Project tagging:** same-project entries get a ×`PROJECT_BOOST` (1.05)
     similarity boost; cross-project entries must clear the higher
     `CROSS_PROJECT_CUTOFF` (default 0.42); `strict_project=True` hard-filters
     cross-project entries out; untagged (`project=null`) entries are global.
6. When no specific register is given, `recall_multi()` queries the domain's
   registers and merges results by global effective similarity, with no
   per-register fillers; stats are tracked only for hit registers.
7. Returns hint strings sorted by effective similarity.

**Example Return:**
```json
{
  "hints": [
    "User consistently prefers explicit cleanup in useEffect over weakRef patterns.",
    "User favors abortSignal linkage for all async workers; missing signal = high rejection risk."
  ],
  "confidence": 0.82,
  "register": "bug"
}
```

**LLM Prompt Injection:**

These hints are prepended to the system prompt as a `[User Bias]` block:

```
[System Prompt]
... base instructions ...

[User Bias -- retrieved from Crow Memory]
- User consistently prefers explicit cleanup in useEffect over weakRef patterns.
- User favors abortSignal linkage for all async workers.

[User Query]
Fix the memory leak in this PDF worker...
```

### 4.2 Protocol Beta -- `ingest` (Write)

**Purpose:** Consolidate experience into synaptic weights.

**Trigger Conditions:**

| Event | Polarity | Register | Rationale |
|-------|----------|----------|-----------|
| Build success + user accepts unchanged | +1.5 | `style` or `arch` | Strong positive reinforcement |
| Build success + user edits slightly | +0.5 | `style` | Acceptable but not perfect |
| Build failure + user rewrites entirely | -1.0 | `bug` or `style` | Strong negative reinforcement |
| User explicitly says "Remember this style" | +2.0 | `style` | Explicit override |
| User explicitly says "Never do this again" | -2.0 | any | Explicit suppression |

**Mathematical Form:**

```python
def ingest(self, key_text: str, value_text: str, 
           polarity: float, register: str):
    S = self.registers[register]        # (dim_k, dim_v)
    lam = self.lambdas[register]        # EMA decay

    # 1. Encode
    k = self.encode(key_text)           # (dim_k,), L2-normalized
    v = self.encode(value_text)         # (dim_v,), L2-normalized

    # 2. Decay old memories
    S *= lam

    # 3. Hebbian update with polarity-scaled strength
    delta = np.outer(k, v) * (1 - lam) * polarity
    S += delta.astype(np.float16)

    # 4. Spectral clipping (every 1000 updates)
    if self.update_count % 1000 == 0:
        self._clip_spectrum(register, max_sv=2.0)

    # 5. Sanitize gate: reject pure-noise input before touching memory
    if not scrub_text(value_text):
        return {"status": "rejected", "reason": "empty_after_sanitize"}

    # 6. Append to value_bank (importance-based priority queue, max 500)
    self.value_bank.append({
        "key": key_text,
        "value": value_text,
        "vector": v.tobytes(),
        "timestamp": time.time(),
        "project": project   # optional project tag; None/absent = global
    })
```

**Spectral Clipping:**

Without clipping, repeated positive ingestions cause singular values to explode, turning the matrix into a projector onto a single dominant pattern. Clipping enforces `sigma_max <= 2.0`, preserving multi-pattern capacity.

```python
def _clip_spectrum(self, register: str, max_sv: float):
    S = self.registers[register].astype(np.float32)
    U, s, Vt = np.linalg.svd(S, full_matrices=False)
    s = np.clip(s, -max_sv, max_sv)
    self.registers[register] = (U @ np.diag(s) @ Vt).astype(np.float16)
```

### 4.3 Protocol Gamma -- `evolve` (Prompt Mutation)

**Purpose:** Propose system prompt mutations based on statistically significant Crow patterns.

**Trigger:** When `crow.bin` detects that the same hint has been retrieved >3 times in the last 10 sessions with >0.85 confidence, the MCP server flags it as a **candidate rule**.

**Flow:**
1. Crow MCP server emits candidate rule to Zoo Code
2. Zoo Code forwards it to the LLM with special meta-prompt:
   > "You are the Prompt Architect. Based on this observed user bias, draft a concise system prompt addition."
3. The LLM generates a proposed prompt fragment (<=100 tokens)
4. Zoo Code renders HITL UI: **"Adopt this bias as permanent prompt rule?"**
5. User approves -> appended to `system_prompt.md` (text file, version-controlled)
6. User rejects -> `ingest(polarity=-0.3)` to suppress future similar proposals

**Example Evolution:**
- **Observed (Crow):** 5 sessions retrieved "User prefers early return over nested if-else"
- **Proposed (V4):** `RULE: When generating TypeScript functions, prefer early return guards. Avoid nesting beyond 2 levels.`
- **Adopted:** Inserted into system prompt. Now V4 receives this bias *directly* without needing Crow recall, saving API tokens.

---

## 5. Legacy MCP Tool Schema (historical)

This is the exact schema exposed by the legacy local Python MCP server, `crow_mcp_server.py`, before the AD-5 consolidation. The current native server exposes the same three-tool surface over stdio; see §2.12.

### 3 MCP Tools (v1.5.0-mcp, AD-5 consolidation)

The former 10-tool surface was consolidated into 3 tools. Legacy capabilities are absorbed as parameters/actions.

```json
{
  "tools": [
    {
      "name": "crow_recall",
      "description": "Recall user-specific coding style, bug intuition, architectural preference, or personal context from the Crow synaptic memory. Call this BEFORE every response to align with user's inductive bias. By default (register=all or omitted, domain=all), queries all 8 registers and merges results by effective similarity.",
      "parameters": {
        "type": "object",
        "properties": {
          "query": {"type": "string", "description": "Natural language description of the current task."},
          "register": {"type": "string", "enum": ["style", "bug", "arch", "context", "life_pref", "life_avoid", "life_phil", "life_context", "all"], "description": "Which register. Use 'all' (or omit) to query every register in the selected domain."},
          "domain": {"type": "string", "enum": ["code", "life", "all"], "description": "Domain filter used when register is 'all' or omitted."},
          "top_k": {"type": "integer", "default": 2, "minimum": 1, "maximum": 5, "description": "Number of hints (1-5)."},
          "project": {"type": "string", "description": "Project tag used to boost same-project hints and filter/penalize cross-project ones."},
          "strict_project": {"type": "boolean", "description": "When true, hard-filters cross-project hints out of the results."},
          "format": {"type": "string", "enum": ["hint", "bias_block"], "description": "Output format. 'hint' returns JSON hints (default); 'bias_block' returns the [User Bias] text block for system prompt injection (absorbs crow_get_user_bias)."}
        },
        "required": ["query"]
      }
    },
    {
      "name": "crow_ingest",
      "description": "Ingest a coding experience into Crow's long-term synaptic memory. Call AFTER build/test results or user explicit feedback. Provide either an explicit polarity or a build exit_code for automatic polarity mapping. Content is sanitized first; pure-noise input is rejected without touching the memory.",
      "parameters": {
        "type": "object",
        "properties": {
          "key": {"type": "string", "description": "Abstract description of the situation."},
          "value": {"type": "string", "description": "Code pattern or decision applied."},
          "register": {"type": "string", "enum": ["style", "bug", "arch", "context", "life_pref", "life_avoid", "life_phil", "life_context"], "description": "Which register to write to."},
          "polarity": {"type": "number", "description": "Reinforcement strength [-2.0, 2.0]. Optional if exit_code is given; explicit polarity wins when both are provided."},
          "exit_code": {"type": "integer", "description": "Build exit code (0 = success). Maps automatically to polarity (+1.5/+0.5 on success, -0.5/-1.0 on failure) unless an explicit polarity is given (absorbs crow_ingest_from_build)."},
          "user_edited": {"type": "boolean", "description": "Whether the user edited the AI's output. Adjusts the exit_code-derived polarity."},
          "project": {"type": "string", "description": "Project tag stored with the memory entry for later project-aware recall."}
        },
        "required": ["key", "value", "register"]
      }
    },
    {
      "name": "crow_admin",
      "description": "Crow administrative operations in one tool.",
      "parameters": {
        "type": "object",
        "properties": {
          "action": {"type": "string", "enum": ["diagnostics", "drift", "prompt", "backup", "evolve", "project_info", "delete", "purge"], "description": "Which admin operation."},
          "args": {"type": "object", "description": "Action-specific arguments, e.g. {\"threshold\": 0.5} for drift, {\"action\": \"append\", \"rule\": \"...\"} for prompt, {\"action\": \"create\", \"tag\": \"daily\"} for backup, {\"min_confidence\": 0.85} for evolve, {\"action\": \"create\", \"project_name\": \"myapp\"} for project_info. Token-gated actions also take {\"token\": \"<CROW_ADMIN_TOKEN>\"}."}
        },
        "required": ["action"]
      }
    }
  ]
}
```

### Legacy Constants (recall precision, `crow_core.py`)

| Constant | Default | Env Override | Meaning |
|----------|---------|--------------|---------|
| `SIM_CUTOFF` | 0.35 | `CROW_SIM_CUTOFF` | Minimum raw similarity for any hint to be visible (no backdoor paths) |
| `CROSS_PROJECT_CUTOFF` | 0.42 | `CROW_SIM_CUTOFF_CROSS_PROJECT` | Higher cutoff for cross-project entries |
| `PROJECT_BOOST` | 1.05 | `CROW_PROJECT_BOOST` | Same-project effective-similarity boost (total importance boost capped at ×1.15) |
| `NEG_DAMPEN_BY_REGISTER` | `bug`=1.0, `life_avoid`=1.0, others 0.6 | — | Per-register negative-polarity dampening |
| `importance_boost` cap | ×1.15 | — | Total boost cap (importance + project combined) |

### 2 MCP Prompts (Auto-Loaded by Host)

| Prompt | Description |
|--------|-------------|
| `crow_memory_bias` | Full context: evolved rules + recent memory hints from all registers. Loaded automatically at session start. |
| `crow_evolved_rules` | Permanent rules from `memory/system_prompt.md`. Returns only the approved RULE lines. |

---

## 6. The Agent Loop: Recursive (but Bounded) Development

### 6.1 One Complete Cycle

```
+------------------------------------------------------------------+
| Step 1: User submits task in the coding agent                       |
|         "Implement EPUB metadata extraction in Bookviewer"         |
+------------------------------------------------------------------+
| Step 2: The LLM calls crow_recall(register="arch")                  |
|         -> Returns: "User prefers early validation + fail-fast     |
|            for file format parsers. Always check magic bytes       |
|            before full read."                                     |
+------------------------------------------------------------------+
| Step 3: The LLM generates code with bias injected into prompt       |
+------------------------------------------------------------------+
| Step 4: The agent runs the build + tests                            |
|         -> Exit 0, user accepts without edits                      |
+------------------------------------------------------------------+
| Step 5: The agent auto-triggers crow_ingest(                        |
|           key="EPUB metadata parser architecture",                 |
|           value="magic byte check -> early return if invalid",     |
|           polarity=+1.5, register="arch")                           |
+------------------------------------------------------------------+
| Step 6: Crow detects this pattern has hit confidence 0.91 over     |
|         4 sessions. Emits candidate rule.                           |
+------------------------------------------------------------------+
| Step 7: The LLM (via crow_admin action="evolve") drafts:          |
|         "RULE: For all binary format parsers, validate magic      |
|          bytes in the first 8 bytes and early-return on mismatch" |
+------------------------------------------------------------------+
| Step 8: HITL Gate -- User sees the proposal:                        |
|         "Adopt 'magic-byte validation' as permanent prompt rule?"   |
|         -> User approves with the human-held token                 |
+------------------------------------------------------------------+
| Step 9: Rule promoted in system_prompt.md. Next cycle, the LLM      |
|         receives this rule natively, no recall needed.            |
+------------------------------------------------------------------+
                              |
                    [Next Task -- Loop Continues]
```

### 6.2 Boundedness -- Why This Is Not AGI

The loop is **recursive but bounded**:
- **Upper bound:** The LLM's base capability. Crow cannot make the LLM smarter than it is.
- **Convergence:** Prompt space has diminishing returns. After ~20 high-quality rules, marginal utility drops.
- **Cost cap:** Each `evolve` consumes API tokens. Hard limit: 1 proposal per day, max 5 API calls per cycle.
- **Human veto:** Every prompt mutation requires human approval. The agent cannot modify its own genotype.

**This is a feature, not a bug.** The goal is not transcendence; it is **habituation**, making the agent feel like a senior developer who has pair-programmed with you for 1,000 hours.

---

## 7. Safety, Guardrails & Anti-Runaway

### 7.1 The HITL Mandate

| Action | Automation Level | Human Gate |
|--------|------------------|------------|
| `crow_recall` | 100% auto | None needed (read-only) |
| `crow_ingest` | Auto-triggered by build hooks | User can review/undo through `admin --action delete` |
| `crow_admin action="evolve"` | Auto-detected, auto-drafted | **Mandatory approval** before prompt promotion |
| Prompts are never auto-adopted | Never auto | `admin prompt approve` promotes a staged line, gated by `CROW_ADMIN_TOKEN` |
| `crow_admin action="purge"` with `confirm_all=true` | Never auto | Same token gate |
| `crow_admin action="backup"` with `args.action="recover"` | Never auto | Same token gate, enforced before path confinement |

In the native release the `evolve` action runs CLS consolidation directly: its writes (cluster promotions into `memories`, synapse pruning, recentering, homeostasis) land in `crow.db` registers inside one short write transaction, with no token and no deadline gate, and the promoted rows remain removable through `delete`/`purge`. What stays staged is only the prompt channel: a model-written rule waits under `[Unreviewed Model Suggestions]` and does not become standing context until a human runs `admin prompt approve`. That action, plus `purge` with `confirm_all=true` and `backup recover`, is token-gated: the token is held in the environment and passed as `args.token`; an agent without shell access cannot read it, so it cannot promote its own line. (Caveat per the recorded design limitation: a shell-capable agent could read the environment, so the gate is a workflow control, not a sandbox.)

### 7.2 Drift Detection

If `crow_recall` returns hints with confidence <0.5 for `min_low_confidence_count` (default 5) or more stat records across all registers, the system enters **drift alert**:
1. Pause auto-ingest
2. Notify user: "Crow memory seems confused. Recent tasks are too novel or memory is saturated."
3. Offer: **Spectral reset** or **Register archive**

Verified live shape: `crow admin --action drift` on a small database returns
`{"checked":0,"low_quality":[],"threshold_avg_sim":0.35,"threshold_hits":3}`.

### 7.3 Negative Ingestion Ceiling

To prevent a single bad session from poisoning memory:
- `polarity` is clamped to [-2.0, 2.0]
- Negative ingestions are dampened per-register by `NEG_DAMPEN_BY_REGISTER`
  (`bug` = 1.0, `life_avoid` = 1.0, all other registers use the 0.6 default)
- A single negative event cannot erase more than 40% of a pattern's accumulated weight (0.6-dampened registers)

Polarity changes the **stance** only, never the sign of the semantic vector. A negative row is retrieved exactly like a positive one and rendered with an `AVOID` label.

### 7.4 Backup & Versioning

```
~/.crow-memory/
|-- crow.db                              # Active memory
|-- backups/crow-<tag>-<ts>.db           # `admin --action backup`, rotate keeps 10
|-- system_prompt.md                     # Active prompt
|-- system_prompt.md.bak.<timestamp>     # Pre-promotion backup
```

`backup recover` is token-gated (the human-held `CROW_ADMIN_TOKEN` passed as `args.token`), reads only inside `<CROW_HOME>/backups/`, opens the file read-only, and validates tables before restoring. A displaced live database is kept as a timestamped `.bak`.

---

## 8. Implementation Roadmap

### Phase 0: Prototype — ✅ Implemented
- [x] Implement `CrowState` class (8 registers, EMA, spectral clip)
- [x] Integrate `nomic-embed-text-v1.5` encoder
- [x] Build MCP server exposing 3 tools (AD-5) + 2 prompts
- [x] Manual test: `recall` -> `ingest` -> `recall` cycle with dummy data

### Phase 1: Zoo Code Hook — ✅ Implemented
- [x] Capture build exit code via `crow_ingest(exit_code=...)`
- [x] Auto-trigger `crow_ingest` on build success/failure
- [x] Inject `[User Bias]` block into the LLM system prompt before generation

### Phase 2: Feedback Loop — ✅ Implemented
- [x] Track user edit distance (accepted vs rewritten) via polarity auto-detection
- [x] Polarity modulation based on build exit code + user edits
- [x] `value_bank` importance-weighted priority queue + FAISS index for text retrieval

### Phase 3: Evolution — ✅ Implemented
- [x] Implement evolve proposals (`crow_admin action="evolve"`) with confidence/occurrence thresholds
- [x] Build HITL UI (`hitl_panel.html`) for rule approval
- [x] Connect to `system_prompt.md` append workflow with auto-backup

### Phase 4: Hardening — ✅ Implemented
- [x] Drift detection (`crow_admin action="drift"`) & auto-recovery (`recover_from_drift`)
- [x] Backup rotation (`crow_admin action="backup"`) & rollback
- [x] Project tagging (`project` parameter + `crow_admin action="project_info"`)

### Phase 5: Native C++20 rewrite — ✅ Implemented (v1.5.0, current)
- [x] One binary `crow`/`crow.exe`; no Python build, test, install, hook, CLI, MCP or runtime dependency
- [x] Vendored SQLite (FTS5, THREADSAFE=1) and nlohmann/json with provenance and offline verification
- [x] Model2Vec `potion-base-8M` 256-dimensional encoder with documented hash fallback
- [x] Sparse Modern Hopfield, SYNAPSE plasticity, Titans surprise, CLS sleep consolidation
- [x] Native installer with eight adapter targets and in-process migration
- [x] CTest suite with zero skipped tests and fixed performance protocol

### Phase 6: Multilingual recall overhaul — ✅ Implemented, semantic floors unmet (2026-11-27/28)
- [x] Generic Unicode lexical normalization and script-routed lexical scoring (T1/T2)
- [x] blink-multilingual-64M encoder with pinned artifacts, no runtime `tokenizer.json`, no network (T4/T5)
- [x] Atomic token and vector migrations with guarded fallback and writer guards (T3/T6/T7)
- [x] `bug`/`life_avoid` negative-lesson lifecycle exemption (T3)
- [x] Unscoped semantic evidence through the decoded value-vector cache (T8/T8-cache)
- [x] Contextual-encoder remedy measured and rejected on frozen-gate evidence (bge-m3 60/70, 2 precision violations, p50/p95 148/332 ms)
- [ ] Pre-registered semantic floors: paraphrase 10/75 vs 68/75 and cross-language 28/75 vs 60/75 remain **unmet**; the frozen floor tests stay red and the shortfall is reported, not waived. These now live on the `research` test surface (§2.15) and are no longer a product completion gate.

### Phase 7: Product-first completion closure — ✅ Product surface delivered, performance gate red on this host (2026-12-01)
- [x] Product and research test surfaces separated (`--surface all|product|research`, 18 product / 2 research CTest entries, `@pytest.mark.research`), no test deleted, skipped or weakened
- [x] Semantic disclosure: product checks assert the measured no-regression values (8/75, 28/75) and print the aspiration as UNMET; research floors 68/75 and 60/75 stay red
- [x] Partner-utility white-box measurement on a 37-scenario synthetic bank: surface 36/37, strict 32/37, no fabrication 2/2, AVOID-render 0 failures
- [x] Inflectional bridging channel for zero-overlap rows (one production file, no schema or threshold change)
- [ ] Two `tier4` performance budgets red under host load; unchanged thresholds, environmental reds recorded (quiet-host run met both)

---

## 9. Appendix A: Mathematical Details

### 9.1 Linear Associative Memory

Given query vector `q in R^d`, state matrix `S in R^{dxd}`, recalled vector `r`:

```
r = S^T q
```

If `S = sum_i k_i v_i^T` (sum of outer products), then:

```
r = sum_i v_i (k_i^T q)
```

This is a **weighted sum of all stored values**, where weights are query-key similarities. No softmax, no attention heads: pure linear superposition.

### 9.2 Modern Hopfield Retrieval (native)

The native engine replaces the single linear read with a Sparse Modern Hopfield update. Given stored patterns `X in R^{n x d}` and query `q`, the association weights are an entmax allocation rather than a softmax:

```
z_i     = beta * <x_i, q>                       # beta = clamp(1/(var(z)+1e-6), 1, 64)
p       = entmax_alpha(z), alpha = 1.5         # sparse support, at most 64 bisection steps
anchor  = || sum_i p_i * x_i ||                 # association strength in [0,1]
```

At most three iterations are taken, each of which must not increase the energy, so the result is deterministic and bounded.

### 9.3 Titans Surprise Gate

Titans maintains a small MLP that predicts the next event's vector from the register's recent centroid. The surprise is the normalized prediction error:

```
predicted = MLP(state, centroid)
error     = Huber(predicted, actual), delta = 1
surprise  = error / (running_mean_error + eps)
```

The surprise feeds three frozen bands: below 0.15 an automatic post-tool ingest is dropped as noise; between 0.15 and 3.0 importance is scaled; above 3.0 the event's incoming synapses receive an eligibility bonus of 0.2. Explicit CLI and MCP ingest always store.

### 9.4 EMA Update Rule (legacy)

```
S_{t+1} = lambda S_t + (1-lambda) polarity_t * k_t v_t^T
```

For `lambda = 0.9999`, the half-life of a memory is:

```
n_{1/2} = ln(0.5) / ln(lambda) ~~ 6930 updates
```

For the `context` register with `lambda = 0.95`:

```
n_{1/2} ~~ 14 updates
```

### 9.5 Capacity Bound

Modern Hopfield Network capacity for `d`-dimensional vectors with correlation `c`:

```
C ~~ 0.14 d^2 / (ln(d) * (1-c))
```

For `d=4096`, `c=0.3` (moderate correlation between coding styles):

```
C ~~ 0.14 * 16,777,216 / (8.3 * 0.7) ~~ 400,000 patterns (theoretical)
```

**Practical capacity** (accounting for non-orthogonality, noise, EMA decay): **~2,000 distinct style patterns** in the `style` register before recall fidelity drops below 0.7.

---

## 10. Appendix B: Why "Crow (까마귀)"?

> *The crow is not a repository. It is not a librarian.*
> *The crow is a companion that flies beside you, watching your hands,*
> *remembering not what you built, but how you breathed while building it.*
> *It cannot read blueprints, but it knows you always reach for the same hammer.*
> *It forgets the nail, but never forgets the swing.*

**Biological Homology:**
- **Tool Crafting:** New Caledonian crows manufacture compound tools. Crow Memory manufactures compound prompt biases.
- **Episodic Memory:** Crows remember specific past events (who, what, where). Crow Memory remembers specific past *outcomes* (build success/failure context).
- **Social Learning:** Crows learn from observing others' mistakes. Crow Memory learns from observing the user's corrections.
- **Neural Density:** Crow brains are dense with associative neurons relative to body size. Crow's `crow.db` is dense with associative state, vectors, synapses and sleep counters, relative to file size.

The name is not merely poetic. It is a **behavioral contract**: we are not building an oracle that knows everything. We are building a bird that recognizes your silhouette.

---

## 11. Appendix C: Legacy Minimal Viable Server (Python)

> **Note:** this appendix is historical. The production server it describes, `crow_mcp_server.py`, was retired with the native release. The current equivalent is `crow serve-stdio` (see §2.12), which has no HTTP transport, no port and no dependency.

### C.1 stdio Transport (single client)

```python
#!/usr/bin/env python3
"""
crow_mcp_server.py -- Minimal viable Crow Memory MCP server (legacy).
Run: python crow_mcp_server.py --state ./memory/crow.bin
"""

import asyncio
import numpy as np
import torch
import torch.nn as nn
from sentence_transformers import SentenceTransformer
from safetensors.numpy import load_file, save_file
from mcp.server import Server
from mcp.server.stdio import stdio_server

DIM = 4096
REGISTERS = {
    # Code domain
    "style":   (DIM, DIM,    0.9999),
    "bug":     (2048, 2048,  0.9995),
    "arch":    (2048, 2048,  0.9995),
    "context": (2048, DIM,   0.9500),
    # Life domain (v1.1+)
    "life_pref":    (DIM, DIM,    0.9999),
    "life_avoid":   (2048, 2048,  0.9995),
    "life_phil":    (2048, 2048,  0.9995),
    "life_context": (2048, DIM,   0.9500),
}

class CrowMemory:
    def __init__(self, path: str):
        self.path = path
        try:
            self.data = load_file(path)
        except FileNotFoundError:
            self.data = self._init_blank()
        self.encoder = SentenceTransformer("nomic-ai/nomic-embed-text-v1.5")
        self.proj = nn.Linear(768, DIM).half().eval()
        if "proj_W" in self.data:
            self.proj.weight.data = torch.from_numpy(self.data["proj_W"])
            self.proj.bias.data = torch.from_numpy(self.data["proj_b"])

    def _init_blank(self):
        data = {}
        for name, (d_k, d_v, _) in REGISTERS.items():
            data[f"{name}_S"] = np.zeros((d_k, d_v), dtype=np.float16)
        data["proj_W"] = np.random.randn(DIM, 768).astype(np.float16) * 0.01
        data["proj_b"] = np.zeros(DIM).astype(np.float16)
        data["update_count"] = np.array(0, dtype=np.int64)
        return data

    def encode(self, text: str) -> np.ndarray:
        vec = self.encoder.encode(text, normalize_embeddings=True)
        vec = torch.from_numpy(vec).half()
        with torch.no_grad():
            projected = self.proj(vec).numpy()
        projected /= (np.linalg.norm(projected) + 1e-8)
        return projected.astype(np.float16)

    def recall(self, query: str, register: str) -> dict:
        q = self.encode(query)
        S = self.data[f"{register}_S"]
        r = S.T.astype(np.float32) @ q.astype(np.float32)
        conf = float(np.linalg.norm(r) / (np.linalg.norm(S) + 1e-8))
        return {
            "hints": [f"Crow recalls a strong {register} bias for: {query}"],
            "confidence": round(min(conf, 1.0), 2),
            "register": register
        }

    def ingest(self, key: str, value: str, polarity: float, register: str):
        k = self.encode(key)
        v = self.encode(value)[:REGISTERS[register][1]]
        S = self.data[f"{register}_S"]
        lam = REGISTERS[register][2]
        S *= lam
        delta = np.outer(k[:S.shape[0]], v) * (1 - lam) * polarity
        S += delta.astype(np.float16)
        self.data["update_count"] += 1
        self._maybe_clip(register)
        self._persist()

    def _maybe_clip(self, register: str):
        if int(self.data["update_count"]) % 1000 == 0:
            S = self.data[f"{register}_S"].astype(np.float32)
            U, s, Vt = np.linalg.svd(S, full_matrices=False)
            s = np.clip(s, -2.0, 2.0)
            self.data[f"{register}_S"] = (U @ np.diag(s) @ Vt).astype(np.float16)

    def _persist(self):
        save_file(self.data, self.path + ".tmp")
        import os
        os.replace(self.path + ".tmp", self.path)

app = Server("crow_memory")
crow = CrowMemory("./memory/crow.bin")

@app.call_tool()
async def handle_tool(name: str, arguments: dict):
    if name == "crow_recall":
        return crow.recall(arguments["query"], arguments.get("register"))
    elif name == "crow_ingest":
        crow.ingest(arguments["key"], arguments["value"],
                    arguments["polarity"], arguments["register"])
        return {"status": "ingested"}
    elif name == "crow_admin":
        # AD-5 dispatch: diagnostics/drift/prompt/backup/evolve/project_info
        if arguments.get("action") == "evolve":
            return {"proposal": "RULE: Prefer early return guards in all async functions.",
                    "confidence": 0.91, "requires_human_approval": True}
        return crow.diagnostics() if arguments.get("action") == "diagnostics" else {}
    raise ValueError(f"Unknown tool: {name}")

async def main():
    async with stdio_server() as streams:
        await app.run(streams[0], streams[1], app.create_initialization_options())

if __name__ == "__main__":
    asyncio.run(main())
```

### C.2 Dual Transport (SSE + Streamable HTTP), retired

```bash
python crow_mcp_server.py --transport dual --port 9020 --http-port 9021
```

This command is retired. The native release has no HTTP transport and no port, and `crow install` removes any legacy `crow_memory` HTTP/SSE entry it finds in the client's MCP configuration.

> ⚠️ **Do not use stdio mode with multiple editors** was the legacy warning for the Python server: each editor spawned its own process and concurrent writes to `crow.bin` caused silent data loss. The native release has no such constraint: SQLite WAL serializes writers safely.

---

## 12. Fork Files & State Tagging

### 12.1 `-myk1yt` Consolidation (v1.5.0-mcp)

All `-myk1yt` file copies (docs, code shims, bats, requirements) have been **fully merged into the canonical originals and removed** — the untagged files are the single source of truth.

The `-myk1yt` **data files** under `memory/` remain as a **historical archive snapshot** — the active memory of that era was the untagged set (`memory/crow.bin`, `memory/value_bank.json`). The current engine reads neither.

### 12.2 `CROW_STATE_TAG` (AD-8.2, legacy)

The legacy `crow_mcp_server.py` `resolve_state_path()` honored the `CROW_STATE_TAG` environment variable: when set, the default state path `memory/crow.bin` became `memory/crow-<tag>.bin`.

**Current status: retired.** The native release has one database per `CROW_HOME`, so an isolated instance is made by pointing `CROW_HOME` at a different directory.

---

## 13. Version History

| Version | Date | Change |
|---------|------|--------|
| 1.4.2 | 2026-06-01 | 8-register spec, i18n, REST API documentation |
| 1.4.5 | 2026-08-30 | MCP SDK 2.1.1 migration (`MCPServer` high-level API) |
| 1.5.0-mcp | 2026-09-02 | **Recall precision overhaul**: `crow_sanitize.py` sanitize gate, `SIM_CUTOFF` 0.35 (env-overridable), `recall_multi()` global eff_sim merge, project tagging (`project`/`strict_project`), importance boost cap ×1.15, `NEG_DAMPEN_BY_REGISTER`, sha256 encode-cache keys. **AD-5 tool consolidation**: 10 → 3 tools (`crow_recall`/`crow_ingest`/`crow_admin`). Maintenance scripts with dry-run default. 231 tests. |
| 1.5.0 (Python, superseded) | 2026-11-24 | **Serverless rewrite**: `core/crow_db.py` SQLite WAL + FTS5 engine replaces the matrix daemon; BM25 + token-cosine scoring; signed `polarity_net`; half-life effective importance; grace shield and register quotas; semantic upsert; 2-Tier bias block; lifecycle hook adapters; optional stdlib stdio MCP; one-click installer; 96 locales; `migrate_from_v1.py`. |
| 1.5.0 (native, current) | 2026-11-26 | **Native C++20 rewrite**: one binary `crow`/`crow.exe` with no Python build, test, install, hook, CLI, MCP or runtime dependency. Vendored SQLite FTS5 + THREADSAFE=1 and nlohmann/json. Model2Vec `potion-base-8M` 256-dimensional mmap encoder with FNV-1a/splitmix64 hash fallback. Five neural mechanisms: Sparse Modern Hopfield (entmax alpha 1.5, adaptive beta), SYNAPSE plasticity (Oja/STDP/temporal/co-fire, two-hop LIF diffusion, k-WTA), Titans surprise (256→256→256 MLP, Huber, persisted checkpoints), CLS sleep consolidation (clustering, promotion, pruning, spectral homeostasis). Honest additive neural admission: neural-only rows surface with their true text similarity, capped at two extra rows. Native installer with eight adapter targets, SHA-256-verified model manifest, in-process migration. CTest suite, zero skipped tests, fixed performance protocol. |
| 1.5.0 (native, multilingual overhaul) | 2026-11-27/28 | **Multilingual recall overhaul** on the same 1.5.0 line: `blink-multilingual-64M` replaces `potion-base-8M` as the primary encoder (hash-pinned derived tokenizer artifacts, FixedLength(100) pre-tokenizer, WordPiece, 1024-piece cap; no runtime `tokenizer.json`, no network). Generic Unicode lexical normalization (NFC + simple lowercase, Turkish İ/ı, Arabic mark policy, expanded spaceless ranges) with script-routed lexical scoring: all-ASCII keeps FTS5, non-ASCII spaced queries use one in-process BM25 authority over stored tokens, spaceless keeps bigram IDF, mixed merges by maximum. Atomic token and vector migrations with generation validation, bounded retries, pending re-derivation and guarded fallback across every vector writer (§2.17). `bug`/`life_avoid` negative lessons exempt from auto-supersession and archived-reactivation. Unscoped semantic evidence served through the decoded value-vector cache. Measured on the frozen corpus: exact 75/75 and precision 39/39 met; paraphrase and cross-language against pre-registered floors 68/75 and 60/75 remain **unmet** (§2.18; 10/75 and 28/75 measured 2026-12-01, superseding the recorded 8/75 and 28/75). A contextual-encoder remedy was measured under frozen gates (best bge-m3 60/70 with 2 precision violations, p50/p95 148/332 ms) and rejected; no second vector space and no ONNX dependency. |
| 1.5.0 (native, product-first closure) | 2026-12-01 | **Product/research surface separation.** Every native registration carries a `product` or `research` surface; 18 product and 2 research CTest entries, `@pytest.mark.research` on the 13 U5 classes. Product-gated completion covers durable cross-session partner utility, exact recall, no fabrication, performance, easy install, migration and recovery. Partner utility measured on a 37-scenario synthetic bank with `CROW_NO_MODEL=1`: surface 36/37 (97.3%), strict query-match 32/37 (86.5%), no fabrication 2/2, AVOID-render 0 failures (from 34/37 and 28/37 after the inflectional bridging channel in `src/db/crow_recall.cpp`). Semantic disclosure: product checks assert only the measured no-regression values 8/75 and 28/75 and print the aspiration as UNMET; the research floors 68/75 and 60/75 stay red. Two `tier4` performance budgets are red under host load with unchanged thresholds. No schema or vector migration was introduced by this closure; the U4a `tokenizer_version` `"2"` -> `"3"` generation and its foreign-home rule are documented in §2.17. |

*Note: the version table is chronological. §2 through §2.15 describe the current native engine; §3 onward describes the legacy matrix engine.*

---

*End of Document.*
*Crow remembers not the code, but the hand that wrote it.*
