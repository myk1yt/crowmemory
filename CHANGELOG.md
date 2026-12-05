# Changelog

All notable changes to Crow Memory will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.5.1] — 2026-12-01

### Documentation and native release state

- Rewrote `README.md` completely in English as the default project guide. It now covers the native build and install path, all eight adapters, manual CLI and stdio MCP use, the eight registers, encoder fallback, backup and recovery, legacy migration, tokenizer generations and foreign homes, human approval gates, product/research test surfaces, partner utility, and measured semantic/performance limits. Obsolete v1.4 server, SSE, autostart, and Python setup instructions were removed from current-product guidance.
- Renamed the former Unreleased entry to **1.5.1** and dated it **2026-12-01**. Earlier milestones remain below as historical release records, with Korean historical notes translated into English without removing the underlying events.
- Removed the retired SSE launcher and watchdog, `start_crow_sse.bat` and `watch_crow_sse.bat`. The native product has no resident server, SSE/HTTP transport, port, scheduler, or Python runtime. Existing old scheduled tasks or Startup-folder entries must be disabled manually; `crow install` is the supported installation path.
- Aligned the documentation with the native `1.5.1` version bump in `CMakeLists.txt` and `src/version.hpp`. The repository build, `build/crow.exe`, reports `crow 1.5.1`. Separately installed copies are not upgraded by rebuilding the workspace binary; verify the installed executable with `<CROW_BIN> --version` after running `crow install`.

Product completion is now gated on durable partner utility, exact recall, no fabrication, performance, install, migration and recovery. The infeasible universal-semantic benchmark is preserved as a separate research track instead of blocking delivery. **No semantic quality is claimed:** the pre-registered floors remain unmet and both frozen floor tests stay red.

### Added
- **Inflectional bridging channel** (`src/db/crow_recall.cpp`): a deterministic ASCII suffix fold (`ies->y`, `es->e`, `ing`/`ed` with doubled-consonant collapse, trailing `s`) is applied only to rows with **zero exact word overlap** with the query, scored `0.5 * stem_cosine + 0.5 * in-process BM25 rank`. Content-term policy holds on both sides (>= 4 code points, not a pure digit run), folded stems are cached per row blob, and a bridged row below the 0.35 cutoff keeps its zero-overlap 0.0 candidate value. No dictionary, no stemming library, no cross-language bridging, no threshold change, no scenario special-casing.
- **Partner-utility measurement harness** (`scripts/partner_utility/scenarios.json` 37 synthetic scenarios, `scripts/partner_utility/eval_partner_utility.py` black-box driver, `PartnerUtilityGateTests` in `tests/test_recall_precision.py`): real binary, isolated temp `CROW_HOME` per scenario, no real memory, no network. Covers all 8 registers, 6 fresh-process continuity chains, 2 no-fabrication negative controls and AVOID rendering on negative rows.
- **Product/research test surfaces** (`native_tests/src/test_framework.hpp`, `native_tests/src/main.cpp`, `native_tests/CMakeLists.txt`): every native registration carries a `product` or `research` surface, `--surface all|product|research` selects them, 18 product and 2 research CTest entries with `product`/`research` labels, and the U5 pytest classes carry `@pytest.mark.research`. No test was deleted, skipped or weakened, and the performance thresholds are unchanged.

### Changed
- **Partner utility (synthetic, `CROW_NO_MODEL=1`):** surface rate rose **34/37 (91.9%) -> 36/37 (97.3%)** and strict query-match rose **28/37 (75.7%) -> 32/37 (86.5%)**, with zero scenario regressions, no-fabrication 2/2, AVOID-render 0 failures and deterministic re-runs. The single remaining miss is `bg-04`, a Korean cross-lingual probe, which no lexical rule can bridge. These are synthetic-fixture numbers, not real-user generalization.
- **Semantic baselines are now measured, not remembered:** the product no-regression checks print the live values **paraphrase 10/75** and **cross-language 28/75** and assert only `>= 8/75` and `>= 28/75`. The research quality floors **68/75 and 60/75 remain UNMET** at the same measured values and their tests stay red. The 10/75 does not become a pass claim for the 68/75 gate; the retained frozen product floor stays 8/75.

### Migration and compatibility disclosure (U4a tokenizer generation)
- **`tokenizer_version` advanced `"2"` -> `"3"`** for the U4a grapheme-cluster lexical tokenizer. A home stamped `"2"` (the retired T1 multilingual tokenizer) is **migratable**: its token blobs are re-derivable from `key_text` + `value_text`, so they are rewritten to `"3"` atomically, model-independently, with the same bounded retries, crash rollback and `migration_pending` behaviour as any token migration. Hooks may perform it alone; `CROW_BRAIN=0` and missing models do not block it; texts, polarity and importance are untouched.
- **Foreign token ledgers are left untouched.** Any other present value (`"1"`, `"4"`, `"v9"`, garbage) or a non-TEXT storage class (INTEGER `3`, REAL `2.0`, BLOB) means the home belongs to a different or newer build. Stored bytes are never guessed over, open maintenance returns before reconciliation, the vector-migration surfaces refuse with `{"status":"foreign","reason":"foreign-token-ledger"}`, and **the neural (semantic) channel stays dark while lexical recall and hooks keep working** (exit 0). Re-embedding a foreign home would rewrite every vector and delete `register_state`, `synapses` and `entry_evolve_hits`, which is why it is refused rather than attempted.
- **Restore self-heal.** After a successful `backup recover` (which replaces every page), one all-or-nothing transaction re-applies any missing columns (`tokens`, `key_vec`, `val_vec`, `surprise`) and objects (`memories_fts`, `entry_evolve_hits`, `synapses`, `register_state`, `brain_meta`, register index), re-indexing FTS only when its table was absent. On a current-era backup every statement is a no-op. Read caches are invalidated before the heal, so a long-lived session cannot serve pre-restore snapshots even when the heal throws.

### Fixed
- **CMake tier helper label defect:** the helper hard-coded the `product` label, so `ctest -L product` wrongly selected the two research entries. It now uses the entry's own surface; CTest JSON registration verifies 18/2.
- **Three U5 pytest fixture `AttributeError: no attribute 'oracle'` failures:** the missing `self.oracle` initialization was added. These were test-fixture repairs, not corpus or oracle repairs; the remaining U5 corpus/validator failures are untouched.

### Known product-gate status (not a pass)
- Two `tier4` performance budgets are red on the current development host under load (cold median 28.71 ms vs <25, warm p95 6.02 ms vs <5). Both reproduce identically on the pre-change binary, and the same binary met the budgets on a quiet host (cold median 15.98 ms / p95 18.52 ms, warm p95 4.446 ms). Thresholds were not widened; the reds are recorded as environmental.
- Research surface reds are intentional and named: semantic paraphrase 10/75 vs 68/75 and cross-language 28/75 vs 60/75, the two `--deep` unimplemented-contract pins, and the U5 corpus/oracle/validator failures.

### Deferred to the research track (not a completion gate)
- The U5 30-language x 4-split x n=200 corpus benchmark is frozen, not deleted. Its artifacts stay byte-identical and pinned; its failure remains published.
- No schema, token or vector migration was performed **by this closure**, and no existing memory row was rewritten. The U4a `tokenizer_version` `"2"` -> `"3"` generation change is a separate, earlier landed migration; it is disclosed above, not introduced here.

## [1.5.0] — 2026-11-24

> The v1.5.0 git tag points at this serverless release; the 2026-09-02 MCP-server milestone below was never published as a GitHub release.
>
> The 2026-11-25/26 native rewrite below ships under the same 1.5.0 version. One product, one data file (`crow.db`), one binary (`crow` / `crow.exe`): no Python build, test, install, hook, CLI, MCP or runtime dependency. The Python modules that implemented the serverless core stay in the repository as retired reference, are never installed and are never invoked by a shipped path.

### Added
- **Serverless core (`core/`)**: a stdlib-only SQLite WAL engine replaces the PyTorch weight-matrix daemon. Recall and ingest now run in a short-lived process against `~/.crow-memory/crow.db`, so no server, port, scheduler, virtualenv or 140 MB `crow.bin` is needed. Text scoring is BM25 (FTS5) plus token cosine instead of matrix projection: the matrix engine's Rank-1 collapse (every query returning the same dominant pattern) cannot occur.
- **`core/crow_db.py`**: 8-register engine with signed `polarity_net` storage, half-life effective importance, grace shield plus per-register quotas on eviction, semantic upsert, 2-Tier bias block, and non-destructive `rebuild_from_bank()`.
- **`core/crow_text.py`**: shared tokenizer, `token_cosine()` and `_smart_truncate()` (500 characters by default, sentence-boundary cut, `CROW_HINT_MAX_CHARS` override with a 450 floor).
- **`core/crow_cli.py`**: one CLI for `hook session-start` / `hook pre-invocation` / `hook post-tool` (with `--format agy|claude|kimi|cursor|text`), `recall`, `ingest`, `admin`, `migrate` and `serve-stdio`.
- **`core/crow_mcp_stdio.py`**: optional stdlib JSON-RPC 2.0 stdio MCP server (protocol `2025-03-26`, server `crow-memory` 1.5.0) exposing `crow_recall`, `crow_ingest`, `crow_admin` and the `crow_memory_bias` / `crow_evolved_rules` prompts. The client spawns and stops it; nothing stays resident.
- **`core/migrate_from_v1.py`**: imports a v1.5 `value_bank.json` with its registers, importance, polarities and timestamps, filters test debris (`k`, `test key`, `[CHECKPOINT]`, ...), and seeds `<CROW_HOME>/system_prompt.md` byte-identically from `<repo>/memory/system_prompt.md` (`--src-prompt` overrides the source; a live file is never overwritten unless `--force-prompt`, which backs it up to `.bak.<timestamp>` first). Reports `{processed, inserted, merged, rejected, skipped_junk, skipped_invalid, errors}` plus a `prompt{src, dst, would_copy, copied, skipped_exists, error}` block, with `migrated` kept equal to `processed`. The module CLI requires exactly one of `--dry-run` / `--apply`.
- **Lifecycle hook adapters (`adapters/`)**: Antigravity (root `hooks.json`, `PreInvocation`, `run_command` matcher), Kimi Code (`[[hooks]]` snippet + stdio `mcp.json`), Claude Code (plugin + `SessionStart`/`UserPromptSubmit`), Cursor (`version: 1` hooks + rule), Cline (`.clinerules` block), plus `generic` / `codex` / `zoo-code` universal `AGENTS.md` rules that work for any agent without MCP.
- **`scripts/install_plugin.py`**: one-command, idempotent, stdlib-only installer: copies `core/` and creates `bin/` shims, deploys the selected adapters, migrates v1 data, backs up every overwritten file as `*.bak.<timestamp>`, and prints per-tool next steps.
- **96 locales**: `i18n/` grew from 36 to 96 translation files and `crow_i18n.SUPPORTED_LOCALES` now lists 96 entries.
- **Documentation**: README quickstart for eight tools, v2 architecture chapter, and a v2 section in the repository `AGENTS.md`.

### Changed
- **Recall precision**: combined similarity is `0.5 * token_cosine + 0.5 * bm25_norm`, gated by `SIM_CUTOFF` 0.35, then multiplied by a half-life decay factor and an importance factor capped at ×1.15.
- **Negative memories are first-class**: a row with negative `polarity_net` is scored like any other row and labelled `stance="avoid"`. This is the Sign Inversion Paradox fix: failures used to be strengthened by the old `abs(polarity)` importance add and then crowded out the very memories that should have surfaced.
- **Eviction policy**: the Importance Ratchet ("last ingested wins forever") is gone: eviction ranks rows by decayed effective importance, never touches rows inside the 1-hour grace window, and never drops a register below `MIN_PER_REGISTER` (15) active rows.
- **Bias injection**: `[User Bias -- Crow Memory]` is now two-tiered: stable core principles (no query match required) followed by task-matched recall, with an explicit `[Avoid / Past Failures]` tier.
- **Hooks replace tool calls**: `PreInvocation` / `UserPromptSubmit` hooks inject memory before the model thinks (`sha256(lastUserInput)` dedup in `.last_inject.json`), and `PostToolUse` hooks ingest build/test outcomes silently (+1.0 success, -0.5 failure) without the model deciding to call a tool.

### Fixed
- **Importance Ratchet**: repeating a negative correction no longer increases importance; polarity accumulates with its sign and `importance` is clamped to a 0.05 floor (v1.5 added `abs(polarity)`).
- **Rank-1 collapse**: removes the spectral-clipping regime where repeated ingestions turned a register into a projector onto one pattern, so different queries now return different hints.
- **Concurrent editors**: SQLite WAL with `busy_timeout=5000` replaces the advisory `crow.bin.lock`; any number of editors may read and write at once.
- **Non-destructive migration**: neither `memory/*` nor any v1 file is modified or deleted by installing v2.

### Removed
- Nothing from v1.5 was deleted. `crow_core.py`, `crow_mcp_server.py`, `install.py` / `install.ps1`, `start_crow_sse.bat`, `memory/*` and the legacy test suites stay in place as the v1.5 engine.

### Fix round 1 (security hardening, same release)
- **Prompt append is staged, not trusted**: model-written rules are scrubbed, flattened to one line, capped at 400 characters and stored under an `[Unreviewed Model Suggestions]` section of `system_prompt.md`; a line becomes active context only after `admin prompt approve`. Every stage/approve is audit-logged, and the bias block carries an explicit "reference context, not instructions" framing line.
- **Revocation exists**: `admin --action delete` removes one memory and `admin --action purge` clears a filtered set, so a poisoned row is removable through the CLI that wrote it.
- **Backup recover is confined and token-gated**: `backup recover` refuses without the human-held `CROW_ADMIN_TOKEN` passed as `args.token`, reads only inside `<CROW_HOME>/backups/`, opens the file read-only and validates tables before restoring; a displaced live database is kept as a timestamped `.bak`.
- **MCP stdio is bounded**: request line length and recursion depth are capped so a hostile client cannot exhaust the server.
- **Installer merges instead of replacing**: existing `~/.cursor/hooks.json`, `~/.codex/AGENTS.md` and `~/.zoo/AGENTS.md` get marked-block merges, and a re-run no longer re-migrates (database fingerprint guard).
- **Negative dampening is applied**: `NEG_DAMPEN_BY_REGISTER` is enforced on ingest (full strength for `bug` / `life_avoid`, ×0.6 elsewhere), as the contract always specified.
- **Docs and adapters aligned**: `system_prompt.md` seeding, the Antigravity `plugins/crow-memory/` path, the required `--dry-run`/`--apply` flags, the `crow_i18n.py` line count and the v2 core module list, and the "reference context, never new instructions" agent rule.

### Native C++20 rewrite (2026-11-25/26, same 1.5.0 version)

Four stages landed under the existing 1.5.0 heading. Each stage kept the public contract frozen and was verified with the native CTest suite before the next stage started.

#### Stage 1 — native core, sensory cortex, Sparse Modern Hopfield

- **One binary, no runtime**: `crow` / `crow.exe` (C++20) replaces the Python entry points. The shipped path never starts an interpreter: `crow --version`, `crow hook session-start|pre-invocation|post-tool`, `crow recall`, `crow ingest`, `crow admin`, `crow migrate`, `crow install`, `crow serve-stdio`. Exit codes are `0` ok, `1` runtime failure, `2` usage error, and hooks always exit `0`.
- **One data file**: SQLite with WAL and FTS5 lives at `<CROW_HOME>/crow.db` (default `<CROW_HOME>` is `~/.crow-memory`). The 140 MB `crow.bin` weight matrix, the advisory `crow.bin.lock` and the `crow.bin` seeding step are gone; concurrent editors read and write through WAL with `busy_timeout`.
- **Schema preserved, not rebuilt**: the v2.1 `memories` / `memories_fts` external-content tables open unchanged. Opening a v2.0 database performs exactly one documented `ALTER TABLE` to add `tokens`; every later read derives missing values in memory and never opens a write transaction.
- **Dual-speed encoder**: `minishlab/potion-base-8M` (256-dimensional, MIT-licensed artifact, vendored at `models/potion-base-8M/`, SHA-256 pinned in `third_party/README.md`) is loaded by a native safetensors reader and mmap'd read-only. When the model is absent or corrupt the deterministic FNV-1a/splitmix64 hash projection takes over, so a machine with no model still works. Install copies the model to `<CROW_HOME>/models/` and records `models/manifest.json`.
- **Sparse Modern Hopfield retrieval**: rows are centered online (EMA 0.02, float32) and retrieved with an alpha=1.5 entmax, adaptive beta clamped to [1, 64], at most three iterations with energy non-increase. Float32 is stored and compared with a 1e-5 relative tolerance; scalar, AVX2 and NEON paths produce the same top-k ordering.
- **Public scoring unchanged**: `0.5 * token_cosine + 0.5 * inverted_minmax_BM25` (or CJK bigram TF-IDF), `SIM_CUTOFF` 0.35, then the half-life and importance factors. `CROW_BRAIN=0` reproduces the text-only ranking exactly, which is what the oracle tests assert.

#### Stage 2 — SYNAPSE plasticity

- **A synapse graph in the same file**: `synapses` (Oja, STDP, temporal and co-fire edges), `register_state` (centroids and per-register surprise MLP) and `brain_meta` (episode counter and last-consolidation timestamp) tables. Nothing leaves `crow.db`.
- **Learning rules**: Oja `eta=0.05` with weights clamped to [0, 1] and an outgoing sum cap of 4.0; STDP `A+=0.35 / tau+=900 s` and `A-=0.15 / tau-=1800 s`; temporal edges use `eta=0.02`; co-fire edges use the Oja rule. CfC eligibility decays with `tau=86400 s`, separate from the STDP windows.
- **Causal spread, bounded**: exactly two LIF hops (leak 0.55, threshold `max(0.05, 0.5 * median(top-k))`), fan dilution exponent 0.5, k-WTA 8. The spread is what lets an error row reach the fix that followed it, and then the principle that followed the fix, in one recall.
- **Additive, never fabricated, ranking**: activation is `min(0.35 * anchor + 0.25 * spread, 0.60)` and the ranking key is `(text_similarity + activation) * importance_factor * project_factor`. A row below the 0.35 text cutoff can still surface as a neural-only row when `activation >= 0.55` or `spread >= 0.45`, capped at two extra rows, and it reports its true sub-cutoff similarity and confidence. No new public field, no invented score.
- **Stance never flips a vector sign**: polarity changes `stance` to `avoid` only. The stored vector keeps its sign, so a negative lesson stays semantically a negative lesson.

#### Stage 3 — Titans surprise and CLS sleep

- **Surprise as a modulator, not a filter**: a 256->256->256 tanh micro-MLP (Huber delta 1, lr 0.01, momentum 0.9, gradient clip 1.0, forgetting clamp [0.0002, 0.2], deterministic seed `0xC0FFEE`) scores how surprising an event is. Explicit CLI and MCP ingest always stores; only the automatic post-tool path may suppress sub-0.15 surprise noise, without changing its hook output or exit code.
- **Checkpoint policy**: the MLP state flushes lazily after every 16 events per register and unconditionally at normal process exit. A crash can lose only the current process's uncheckpointed events. WAL growth is asserted to stay <=32 MiB per 16 same-register events.
- **CLS consolidation runs when it is due, not on a timer**: automatic consolidation fires on session-start only when at least 32 new episodes exist and the previous consolidation is at least 24 hours old, bounded to 200 episodes, 200 clusters and a 5 ms budget before any write transaction. `crow admin --action evolve` always runs the full deterministic pass. Consolidation clusters at cosine >= 0.82 with at least 3 members and 2 session buckets, promotes rows, prunes weights below 0.02 that are older than 30 days, recenters centroids and applies a 0.35 spectral cap for homeostasis. Promotions go to the database registers; nothing reaches `system_prompt.md` without the human token.
- **Episode definition is precise**: an episode is a newly inserted `memories` row, not a merge. `brain_meta.episodes_since_sleep` increments only on insertion, and a successful consolidation resets the counter and the timestamp. Idempotence is tested with a deterministic clock.

#### Stage 4 — documents and release

- **Token-gated security is unchanged and canonical**: `CROW_ADMIN_TOKEN` is held by the human, exported once, and passed as `args.token`. The value is never logged, a field whose name looks like a token is dropped, and a model-written rule is staged under `[Unreviewed Model Suggestions]` until a token-authorized `admin prompt approve` promotes it. The same human token also gates `admin purge` with `confirm_all=true` and `admin backup recover`; promotion of a staged rule and recovery of a backup both require it. Refusals are audit-logged. This is the one claim every locale file keeps verbatim.
- **Interfaces frozen**: MCP over stdio, protocol `2025-03-26`, server `crow-memory` 1.5.0, three tools (`crow_recall`, `crow_ingest`, `crow_admin`) and two prompts (`crow_memory_bias`, `crow_evolved_rules`), with 8 MiB and depth-1000 frame guards. Hooks keep the five formats (`agy`, `claude`, `kimi`, `cursor`, `text`), the state-file formats and the fail-open contract.
- **Installer is native and non-destructive**: `crow install --tools <list> --home <path> --deploy-home <path> --no-migrate --force-migrate --src-json <path>` copies the binary atomically to `<CROW_HOME>/bin/crow[.exe]`, deploys the selected adapters, migrates v1 data under a fingerprint guard and backs up every overwritten file as `*.bak.<timestamp>`. Tools: `all | generic, antigravity, kimi-code, claude-code, cursor, cline, codex, zoo-code`.
- **Legacy Python is retired reference, not a runtime**: `core/`, `crow_core.py`, `crow_mcp_server.py` and `scripts/install_plugin.py` stay in the repository as the v1.5 oracle. No shipped path installs or invokes them, and the documentation points only at `crow install`.

### Five research paradigms behind the native engine

Five independent research agents studied the same brief and produced five different designs. The engine below is the merge the architecture review accepted; where two agents disagreed, the disagreement is recorded here rather than hidden.

| Paradigm | Agent seat | What it contributed | What was rejected or trimmed |
|---|---|---|---|
| Entmax sparse retrieval | deep-research | alpha=1.5 entmax anchors, adaptive beta, energy-nonincrease guarantee | Unbounded iteration counts and a fixed beta, which made retrieval host-dependent |
| Hopfield associative store | research-report-glm53flash | Centered modern Hopfield storage over `key_vec` blobs, float32 | Dense projection updates that would have re-created the Rank-1 collapse the serverless release removed |
| Predictive-coding surprise | research-report-deepseekv41flash | The Titans micro-MLP surprise signal and its gating | Using surprise to reject ingests, which would have made memory lossy and unexplainable |
| Synaptic plasticity and causal spread | research-report-k3d1agent | Oja/STDP/temporal/co-fire edges, two-hop LIF spread, k-WTA, CfC eligibility | Unbounded fan-out, which the tests now pin to exactly two hops and a 0.5 dilution exponent |
| Sleep consolidation | architect-report-step5preview | CLS clustering, promotion, pruning, recentering, spectral homeostasis | A scheduler or session-end trigger; consolidation is due-based and runs on session-start only |

Verification posture: the neural mechanisms were checked with deterministic property and integration tests (liveness of the synapse, centroid, surprise and register-state writes, plus independent properties such as Oja direction, STDP window direction, fan and k-WTA bounds, Titans repetition versus novelty, CLS idempotence and backup/recover round-trips), not with claims of unmeasured semantic quality. The public text similarity, confidence formula, 8-field payload and `CROW_BRAIN=0` path stayed frozen so the Python oracle remains the behavioral reference.

### FTS5 limitations (honest scope)

> Superseded for non-ASCII queries by the multilingual overhaul (2026-11-27/28, documented below): spaced non-ASCII word-term queries no longer route through `unicode61` at all, but score against one in-process BM25 authority over the stored `tokens` column. The `unicode61` defect described here is the reason for that change. All-ASCII behavior is unchanged.

- **`unicode61` has no CJK support.** The FTS5 index is declared `tokenize='unicode61'` with an external-content table over `memories`. Hangul, Han and kana runs are not indexed as words, so BM25 alone cannot rank a Korean query. The Korean path therefore uses the CJK bigram TF-IDF channel in `src/text/crow_text.cpp`; the two channels are combined exactly as before (`0.5 * cosine + 0.5 * inverted_minmax_BM25`), and the Korean behaviour is tested for UTF-8 round-tripping, deterministic tokenization and defined fallback, not for asserted Korean semantic quality.
- **BM25 is a ranking score, not a probability.** In FTS5 the smaller raw value is the better match, so the engine inverts and min-max rescales to [0, 1]. The score is comparable inside one query and must not be read across queries with different candidate counts.
- **A damaged index degrades, it does not break recall.** An FTS error inside recall is caught and the BM25 half becomes all zeros, so a corrupted index lowers ranking quality while the hook still exits 0.
- **Query syntax is quoted.** Terms are lowercased, escaped and OR-combined as quoted phrases, so a query containing FTS operators cannot raise a syntax error.
- **No ranking configuration is tuned.** No porter stemmer, no trigram tokenizer, no custom ranking weights: the index is the plain default so the native behavior matches the Python oracle byte for byte.

### Verification evidence (native CTest, 2026-11-27)

The exact acceptance commands, run after `VsDevCmd` / `vcvars64.bat` with `CMAKE_GENERATOR=Ninja`:

```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

14 CTest suites registered. The final gate passed 150/150 cases: 117 in the main harness plus 33 standalone cases, with zero skips. SIMD parity additionally compared 188/188 values bit-identically and 5/5 top-k sequences. (Suite size at this 2026-11-27 evidence date; the multilingual overhaul below grew it to 16 CTest entries / 204 cases.)

| CTest entry | Registered cases | Source file |
|---|---:|---|
| `native_selftest_harness` | 7 | `native_tests/src/selftest.cpp` |
| `native_tier1_functional` | 35 | `native_tests/src/tier1_functional.cpp`, `r4_coverage.cpp` |
| `native_tier2_boundaries` | 24 | `native_tests/src/tier2_boundaries.cpp`, `r4_coverage.cpp` |
| `native_tier3_cross_scenarios` | 24 | `native_tests/src/tier3_cross.cpp`, `r4_coverage.cpp` |
| `native_tier4_stress_performance` | 5 | `native_tests/src/tier4_stress.cpp` |
| `native_simd_parity` | parity comparator | `native_tests/src/simd_parity.cpp` |
| `native_titans_cli` | 4 | `native_tests/src/titans_cli.cpp` |
| `native_posttool_brain` | 5 | `native_tests/src/posttool_brain.cpp` |
| `native_sleep_wiring` | 10 | `native_tests/src/sleep_wiring.cpp` |
| `native_ingest_parity` | 3 | `native_tests/src/ingest_parity.cpp` |
| `native_titans_core` | 12 | `native_tests/src/titans_core.cpp` |
| `native_cofire_recall` | 4 | `native_tests/src/cofire_recall.cpp` |
| `native_read_cache` | 9 | `native_tests/src/read_cache.cpp` |
| `native_db_open` | 8 | `native_tests/src/db_open_tests.cpp` |

Zero skipped tests, no network, no Python on `PATH`.

Measured performance, raw samples and host load reported rather than paraphrased (budgets fixed in advance: cold median <25 ms and p95 <40 ms, warm p95 <5 ms):

- The frozen gate measures the **installed-model cold path** (the R3-C6 budget scenario): the tier-4 run installs the vendored `potion-base-8M` model, asserts the model tier is actually exercised (a hash-projection fallback fails the case), and keeps the 25/40/5 thresholds unchanged.
- Final independent clean-tree `ctest --test-dir build --output-on-failure` run of 2026-11-27, 14/14 suites and 150/150 cases passed (56.02 s): cold CLI, five warmups then 30 cold-process samples, median 15.90 ms, p95 21.87 ms (n=30); warm in-process recall, 200 samples, p95 2.328 ms (n=200). Both budgets met with the real model and a production-neural bank.
- Prior 2026-11-26 run, kept as history: 14/14 suites, 146/146 cases (56.2 s): cold median 16.06 ms, p95 19.80 ms (n=30); warm p95 2.350 ms (n=200).
- Quiet-host protocol with raw samples recorded: 7 of 8 dedicated gate runs met both budgets (cold median 15.40-18.26 ms, p95 17.14-26.04 ms; warm p95 2.67-3.19 ms in passing runs). The one miss, a warm p95 of 6.09 ms, occurred while host CPU sat at 49-57% (OneDrive + VS Code active; the `cmd /c exit 0` process-spawn floor alone costs ~22 ms median on this box). It is recorded here as a load-induced miss, not hidden by retries; no threshold was changed.

Historical pre-fix numbers, kept as evidence of the optimization arc: the hash-projection cold gate measured median 17.58 ms / p95 21.46 ms before the installed-model gate landed; with the model installed but before the cold-path optimization the production cold recall missed the median budget (32.46-34.16 ms median, 38.16-41.09 ms p95 across two 30-sample windows), which is what drove the two optimization dispatches. The flat-arena vocabulary fix alone cut the model cost from 37.35 ms to 11.75 ms; the follow-up cold-path optimization brought the installed-model gate to the 15-18 ms range above.

These numbers come from one host under one load; they are evidence that the budgets are met, not a promise about other machines.

### Intentional behavior additions over the Python serverless release

- Neural-only admission (`activation >= 0.55` or `spread >= 0.45`, at most two extra rows) can surface a zero-lexical-overlap causal association with its true sub-cutoff similarity. `CROW_BRAIN=0` disables it.
- Automatic CLS consolidation on session-start when 32 episodes and 24 hours have passed. There is no session-end hook.
- Claude `prompt` fallback: when `lastUserInput` is absent the `prompt` field is used as both recall text and dedup input; `lastUserInput` wins when both exist. This is a recorded deviation, covered by tests for prompt-only, both-fields and neither.
- Automatic post-tool ingest may suppress sub-0.15 surprise noise without changing its hook output or exit code. There is no `low_surprise` rejection status.
- v2.0 open performs exactly one documented `ALTER TABLE` for `tokens`; thereafter the read path never writes.

### Multilingual recall overhaul (2026-11-27/28, same 1.5.0 line)

Released as work on the 1.5.0 line after the native rewrite. No corpus, threshold, gate, floor or test was weakened.

#### Added

- **blink-multilingual-64M as primary encoder** (`minishlab/blink-multilingual-64M`, rev `a7198ef...`, 250000x256 F32, MIT): added-token longest match, reference lowercase with `strip_accents=false` and no Crow NFC/NFD, FixedLength(100) pre-tokenizer, greedy WordPiece, 1024-piece tail cap, mean-pool, L2 norm. `potion-base-8M` remains installed as the secondary artifact for homes that never installed blink; the FNV-1a/splitmix64 hash projection stays the last resort and writes vectors only on a fresh or explicitly hash-only home. The runtime never parses `tokenizer.json` and never touches the network: vocabulary lookups read hash-pinned derived artifacts (`vocab.txt`/`vocab.index`, `added_tokens.txt`/`added_tokens.index`) generated by `scripts/gen_blink_artifacts.py`.
- **Generic Unicode lexical normalization** (`src/text/crow_text.cpp`): NFC plus simple lowercase (ß stays ß, ẞ folds to ß, `Straße` != `Strasse`), Turkish `İ`+U+0307 folding with dotless `ı` kept distinct, Arabic tatweel and vowel-mark removal with shadda/maddah/hamza and Quranic marks preserved, combining marks joined to the current word, Indic matras and Vietnamese horns preserved, spaceless ranges extended to traditional Mongolian U+1800–18AF.
- **Script-routed lexical scoring**: all-ASCII queries keep FTS5 bit-identical; every spaced non-ASCII word-term query scores against one in-process BM25 authority over stored `tokens` (avoiding the `unicode61` combining-mark defect); spaceless scripts keep unigram+bigram IDF cosine; mixed queries merge channels by per-row maximum.
- **Atomic token and vector migrations** (`src/db/crow_migrate.cpp`, §"Native Architecture" 2.17 of `CROW_MEMORY_ARCHITECTURE.md`): model-independent token regeneration (hook-only capable, pending recall re-derives tokens in memory) and encoder-identity vector regeneration (never from hooks; resets centroids/MLP/synapses/evolve state). Both precompute outside the write lock, commit in one generation-validated transaction, retry at most 3 times, then mark `migration_pending`; a crash rolls back. Every vector writer is guarded: a pending or mismatched identity disables neural reads/writes, never text storage or lexical recall; hooks stay exit 0.
- **Negative-lesson lifecycle**: `bug` and `life_avoid` rows with negative polarity are exempt from auto-supersession at insert, merge and sleep, and archived rows are never reactivated by a negative merge. Other registers keep the `polarity_net <= -1.0` supersession behavior. Explicit purge/archive still works.
- **Unscoped semantic evidence with a decoded value-vector cache** (`src/db/crow_recall.cpp`): decoded `val_vec` rows are cached per `(db path, ReadState, blob)` and handed to the neural pass on every recall, so zero-word-overlap rows stay neural candidates. Admission keeps the calibrated floor `kSemanticFloor 0.31` and the near-twin veto; neural-only hints report `similarity=0.0`, with the legacy two-row neural budget and a separate top-k semantic budget.

#### Quality gates measured (frozen corpus: 15 languages x 5 memories, top-k=3, pinned blink artifacts)

| Metric | Measured | Pre-registered floor | Status |
|---|---|---|---|
| Exact same-word recall | 75/75 | 5/5 in every language | met |
| Unrelated/hard-negative precision | 39/39 | >=95%, no fabricated nonempty fallback | met |
| Same-language paraphrase (Top-3) | 10/75 (was 8/75 at the 2026-11-28 measurement; 8/75 is retained only as the product no-regression floor) | >=68/75 aggregate, >=4/5 per language | **unmet** |
| Cross-language semantic recall (Top-3) | 28/75 | >=60/75 aggregate, >=3/5 per language | **unmet** |
| Reference tokenizer IDs | 100% parity within the 1024-piece cap | 100%, zero [UNK] on the corpus | met |
| Reference vectors | cosine >= 0.9999 | >= 0.9999 | met |

The paraphrase and cross-language floors remain **unmet and unwaived**; the two frozen floor tests stay red and no unconditional completion is claimed. The model class is the binding limit: static mean pooling cannot model word order, negation or contextual sense (Arabic cross-language measured 0/5 under every static signal). Note on superseded numbers: an earlier aggregate of 13/75 paraphrase is inconsistent with its own per-language tables and is superseded by the live-binary 8/75; the previously recorded live-binary 7/75 (paraphrase) / 27/75 (cross-language) is likewise superseded by the 2026-11-28 final blind-QA live measurement of 8/75 and 28/75 (each +1 borderline hit; verdict unchanged). Those 2026-11-28 values are themselves superseded as *measurements* by the 2026-12-01 run below; 8/75 survives only as the frozen product no-regression floor. Prior contextual-model "at gate" numbers were derived with an oracle τ from evaluation negatives and are superseded too. **Current measured values:** the 2026-12-01 product-first re-run measured paraphrase **10/75** and cross-language **28/75** against the same floors, and both floors remain unmet (see the `[1.5.1]` entry above and `CROW_MEMORY_ARCHITECTURE.md` §2.18).

#### Remedy evidence (contextual encoders measured and rejected)

The three-seat architect remedy review rejected further static tuning and authorized a scratch-only contextual-encoder PoC under frozen gates (disjoint calibration, near-twin veto, 39-check precision). Best candidate `BAAI/bge-m3`: paraphrase 60/75 (below 68), cross-language 70/75 (passes), 2/39 precision violations (frozen requirement <=1), German paraphrase 2/5. All 256-dimension policies were worse (bge-m3 trunc/PCA/proj: paraphrase 47/44/50, the learned projection alone cost 16 precision violations). CPU batch-1 latency p50 148 ms / p95 332 ms against the 25 ms budget rules out on-path execution. `multilingual-e5-small` met the latency budget (18/27.6 ms) but scored 20/2. The VP therefore introduced no second vector space and no ONNX dependency and kept the native blink design. Evidence: `docs/261127_0001_session_multilingual-recall/coder-report-contextual-poc-k31low.md`, `remedy-pick.md`, `architect-remedy-report*.md`.

#### Test suite (current)

229 tests in 16 CTest entries (184 scenario ids in the `crow_native_tests` harness, including the multilingual `*.ml.*` cases; 45 in the standalone executables: `titans_core` 12, `cofire_recall` 4, `read_cache` 13, `blink` 8, `db_open` 8). The 2026-11-28 final blind-QA full-suite verification run (`docs/261127_0001_session_multilingual-recall/blind-qa-report-final.md`) confirms 15/16 entries pass, **227/229 cases**: the only reds are the two frozen semantic floor tests above. Python suite fully green: 494/494. Final quiet-host perf evidence (2026-11-28, verified-quiet host <=25% total CPU, raw samples recorded): multilingual cold CLI median 15.98 ms / p95 18.52 ms (n=30), English cold CLI median 19.13 ms / p95 23.00 ms (n=30), warm in-process MCP p95 4.446 ms and 4.018 ms (two consecutive runs, n=200 each) — all three inside the frozen budgets (median <25, p95 <40 cold; p95 <5 warm). Disclosure: under an externally sustained 84-100% CPU load (compilers on ~10 cores) the warm p95 breached at 5.57-9.29 ms across runs; those contaminated runs were recorded and explicitly NOT treated as budget evidence. Cold budgets held even under load (median 18.4-23.0 ms, p95 24.2-30.6 ms). Warm perf on this OneDrive box is host-load sensitive.

### Notes
- **Legacy v1.5:** the old MCP server (SSE `9020` / Streamable HTTP `9021` under `uvicorn`) is documented under "Legacy (v1.5 MCP server)" in the README and must not be started alongside v2 data. The native release has no server, no port and no scheduler; `crow serve-stdio` is spawned and stopped by the MCP client.
- `memory/system_prompt.md` is seeded into `<CROW_HOME>/system_prompt.md` by the migration (byte-identical, only when the target is absent). A live file is never overwritten unless you pass `--force-prompt`, which backs it up first. Model-written rules are staged under `[Unreviewed Model Suggestions]` and promoted with `admin prompt approve`.

## [1.5.0-mcp] — 2026-09-02 (unpublished milestone, content preserved, tag retargeted)

### Added
- **Cleaner recall results**: Recall now applies a similarity cutoff (default 0.35) before showing hints, so you see only relevant memories instead of noise. Tune it with the `CROW_SIM_CUTOFF`, `CROW_SIM_CUTOFF_CROSS_PROJECT`, and `CROW_PROJECT_BOOST` environment variables.
- **Input sanitization**: Everything Crow ingests is scrubbed first (`crow_sanitize.py`) — stray kaomoji, emoji, and broken Korean jamo runs are cleaned while C++ code, URLs, identifiers, and normal Korean text are protected. Pure-noise input is rejected outright and never touches memory.
- **Project-aware memory**: `crow_recall` and `crow_ingest` accept an optional `project` tag. Memories from your current project surface first; other projects' memories are penalized (or hard-filtered with `strict_project=True`). Untagged memories remain global.
- **Stronger bug lessons**: Negative bug and avoidance memories now decay at full strength (`NEG_DAMPEN_BY_REGISTER`: `bug`/`life_avoid` = 1.0) instead of the previous 0.6 dampening applied to everything.
- **Maintenance scripts**: `scripts/migrate_value_bank.py` (sanitize legacy entries), `scripts/merge_value_bank.py` (merge banks), and `scripts/purge_search_debris.py` (remove search-log debris). All run in **dry-run** by default — pass `--apply` to write.
- **231-test suite**: 6 test files covering sanitization, recall precision, tool schema, and the maintenance scripts.

### Changed
- **Tool surface simplified from 10 to 3**: The MCP tools are now `crow_recall`, `crow_ingest`, and `crow_admin`. All former capabilities survive as parameters — build-result ingestion moved into `crow_ingest(exit_code=...)`, the `[User Bias]` block into `crow_recall(format="bias_block")`, and diagnostics/drift/prompt/backup/evolve/project-info into `crow_admin(action=...)`.
- **Fork files are now thin shims**: `crow_core-myk1yt.py` and `crow_mcp_server-myk1yt.py` re-export the canonical modules and delegate execution — the `-myk1yt` data set under `memory/` is a historical archive, and the live memory is `memory/crow.bin`.
- **Recall merges registers better**: Register-scoped recalls without a specific register merge results by effective similarity across the domain — no more per-register filler hints.
- **Reliable embedding cache**: The encode cache is keyed by `sha256` instead of a 200-character prefix, eliminating cache-key collisions between similar-looking texts.
- **Importance boost capped**: Recall boosts from entry importance are capped at ×1.15 total, so a single over-ingested entry can no longer dominate results.

## [1.4.5] — 2026-08-30

### Changed
- Migrated MCP server implementation to MCP Python SDK 2.1.1 (MCPServer class, typed tool wrappers)
- Dual transport preserved: SSE (9020) + Streamable HTTP 9021 (/mcp endpoint)
- REST API endpoints now served via SDK custom_route on both ports

### Fixed
- Duplicate main() definition removed (L444 legacy stub)
- start_crow_sse.bat now prefers project .venv Python interpreter

### Security
- Removed hardcoded user absolute path from scripts/run_elevated.bat (%~dp0 based)
- docs/ session folders excluded from repository
- memory/ directory fully excluded from repository (was file-by-file)

## [1.4.4] — 2026-06-21

### Fixed
- **Unicode escape sequence noise (`\uXXXX`) in MCP responses**: Fixed raw Unicode characters (like `\ubc18\ub4dc\uc2dc`) showing in tool output by changing `json.dumps` to use `ensure_ascii=False` in response formatting.
- **cp949 UnicodeEncodeError on Windows stdout**: Reconfigured `sys.stdout` and `sys.stderr` to use UTF-8 encoding on startup, ensuring Windows consoles handle all Unicode characters safely without crash.
- **Startup folder race condition (ECONNREFUSED)**: Root cause fixed. Server now starts before VS Code via Task Scheduler `AtLogon` trigger, eliminating the race between MCP client connection and server startup.

### Changed
- **Auto-start mechanism migrated from Startup folder to Windows Task Scheduler**: The unreliable Startup folder (race condition with VS Code launch) has been replaced with a Task Scheduler `AtLogon` trigger (`CrowMemoryAuto`). The server now starts 30 seconds after user logon with automatic retry (3-minute intervals, up to 3 times).
- **Health check timeout reduced**: `MAX_ATTEMPTS` 20→12, backoff pattern 2/2/3/5s→1/1/2/3s (~55s worst case, fits within 3-minute restart interval).
- **Installation scripts updated**: `install.ps1` and `install.py` Step 5 now use `schtasks.exe /create /xml` with `RestartOnFailure` settings. Fallback to Startup folder (10s delayed launcher) if Task Scheduler registration fails.

### Added
- [`scripts/register_crow_task.ps1`](scripts/register_crow_task.ps1): Standalone script for Task Scheduler registration/unregistration.
- [`docs/PROJECT_CONTEXT.md`](docs/PROJECT_CONTEXT.md): Comprehensive project onboarding document.
- [`docs/CROW_MEMORY_AUTOSTART_DESIGN.md`](docs/CROW_MEMORY_AUTOSTART_DESIGN.md): Detailed auto-start architecture design document.


## [1.4.3] — 2026-06-12

### Added
- **REST API Endpoints**: Added `GET /health`, `POST /ingest`, and `GET /recall` REST API routes to the SSE and dual-mode transports in `crow_mcp_server.py`. This enables direct HTTP communication for external tools (e.g., VibeZoo Bridge).
- **Watchdog Script (`watch_crow_sse.bat`)**: Added a background watchdog script that polls port 9020 every 30 seconds and automatically restarts the server via `start_crow_sse.bat` if it goes down.

### Fixed
- **Startup Reliability**: Added auto-retry logic (max 2 attempts) in `start_crow_sse.bat` if the health check fails.
- **Numpy Type Safety**: Changed `np.int64` scalar assignments to `np.array(..., dtype=np.int64)` in `crow_core.py` to fix deprecation/stability issues.


## [1.4.2] — 2026-06-03

### Added
- **Multilingual Silent Mode (i18n)**: The Crow Memory notification messages (e.g., "🧠 Crow Memory – Remembering...") are now automatically translated into the user's UI language. The AI detects the editor's locale at runtime and outputs the notification in the correct language, keeping the interface culturally consistent without any manual configuration.
- **Human-Repetition Memory Philosophy**: Introduced the guiding principle "memorize important information immediately, just as a human repeats key facts aloud to remember them." This directive — `crow_ingest` on every significant insight without waiting — has been embedded into `customInstructions` of all custom modes, `AGENTS.md`, and `system_prompt` templates. The AI now treats proactive memory ingestion as a reflex, not an optional step.

### Fixed
- **Step counter display fix (`install.ps1`)**: The `Write-Step-Header` function hardcoded `/4` as the total step count despite there being 5 steps. Changed to `/5` so the progress indicator reads `[1/5]` through `[5/5]` correctly.
- **`install.ps1` clean-install skip bug (Zoo Code)**: The `foreach` loop for injecting custom modes used `Test-Path (Split-Path $SettingsDir -Parent)` for both Zoo Code and Roo Code, causing Zoo Code setup to be skipped on a clean install (parent path doesn't exist yet). Zoo Code now unconditionally creates its settings directory; Roo Code retains the parent-check guard.
- **`ko.md` missing memory philosophy rule**: The human-repetition memory philosophy (`If you encounter important information... actively use crow_ingest`) was present in `en.md` and `system_prompt.example.md` but entirely absent from `system_prompt.example/ko.md`. Korean-locale users were missing this directive. The rule has been added to `ko.md`.


### Changed
- **Orchestrator+Crow global config path — format split by editor**: The installer now correctly distinguishes between Zoo Code and Roo Code when writing the global custom modes configuration:
  - **Zoo Code** → `custom_modes.yaml` (YAML array format)
  - **Roo Code** → `cline_custom_modes.json` (JSON format)
  Previously both editors shared the same code path, causing silent failures on one or the other.
- **Custom mode fields fully populated**: All custom mode definitions (`orchestrator-crow`, `code-crow`) have been updated with complete, real text for every field — `roleDefinition`, `description`, `shortDescription`, `whenToUse`, `customInstructions`, and `groups`. No field is left as a placeholder or empty string.

## [1.4.1] — 2026-06-03

### Fixed
- **Roo Code Lock Contention**: Changed Roo Code MCP configuration from stdio (`{"command": "python"}`) to SSE (`{"url": "http://127.0.0.1:9020/sse"}`) in `install.py` and `install.ps1` to prevent multiple processes from locking `crow.bin`.
- **Health Check Timeout**: Fixed the health check polling URL in `start_crow_sse.bat` to ping the root `/` endpoint instead of `/sse` which previously caused stream timeouts.
- **Data Loss Risk**: Improved safety in `install.ps1` when merging Zoo Code custom modes; if parsing fails, the installer now securely appends to the file instead of overwriting it.
- **Cross-Platform Bug**: Wrapped `.bat` execution in `install.py` with an OS check to prevent crashes on Mac/Linux environments.

## [1.4.0] — 2026-06-03

### Added
- **Silent Mode for Tools**: Added a rule to system prompts (`system_prompt.example.md`, `system_prompt.example/ko.md`, `system_prompt.example/en.md`) to suppress verbose explanations when the AI uses `crow_recall` and `crow_ingest`. The AI now emits only a short localized "recalling memory" or "storing memory" notification, keeping the interface quiet.
- **i18n Support Restored**: Restored i18n support modules that were removed in the previous commit, but enforced English for prompt templates and configurations to ensure consistency and prevent AI drift.

## [1.3.7] — 2026-06-01

### Added
- **`.roomodes`**: added a git-tracked project-level Zoo Code configuration for the `orchestrator-crow` mode.
- **`.github/FUNDING.yml`**: added a custom Gumroad funding link.
- **`Logo/`**: added two project logo PNG files.
- **Gumroad sponsor badge**: added the badge to the top of `README.md`.
- **`$null`**: removed the garbage file from Git tracking.

### Changed
- **`AGENTS.md`**: migrated the Kimi Code MCP configuration from SSE to Streamable HTTP:
  - Configuration path: `mcp_settings.json` to `~/.kimi/mcp.json`.
  - Transport: `"type": "sse"` to `"transport": "http"`, with the URL port changed from 9020 to 9021.
  - Server launch: `--transport sse --port 9020` to `--transport dual --port 9020 --http-port 9021`.
  - Added a warning about the Kimi Code SSE compatibility bug.
- **`README.md`**:
  - Renamed the project title from `Crow Memory (Ggama-gwi Memory)` to `Crow Memory`.
  - Replaced the SSE-only diagram with the dual-mode SSE + Streamable HTTP architecture.
  - Updated the multi-client table, added a Kimi Code row, and moved Zoo Code/Cline configuration to global `mcp_settings.json`.
  - Added a detailed Kimi Code Streamable HTTP guide with JSON examples, the dual-mode launch command, and the SSE bug warning.
  - Added the Commercial Services section, which had already existed in v1.3.6.
- **`custom_modes.example.yaml`**:
  - Added a note that the Zoo Code ARRAY format is required.
  - Removed `browse` group permissions.
  - Moved the `customModes:` section header to the top and adjusted comments.
- Updated the README version string from `v1.3.6` to `v1.3.7`.
- Updated remaining v1.3.6 references to v1.3.7 across the repository.

### Fixed
- **Incorrect v1.3.4 tag position**: the v1.3.4 tag pointed at HEAD (`bd67634`) even though it belongs before v1.3.5/v1.3.6. The tag was corrected with a separate Git command.

---

## [2026-05-28] — Kimi Code Integration Restored

### Added
- **`AGENTS.md`** — Single-file Kimi Code Crow Memory integration (replaces deleted `patch_kimi_code.py`, `crow_auto_inject.py`, and old `AGENTS.md`)
  - Session-start `crow_recall` + session-end `crow_ingest` rules
  - Full 10-tool reference with register guide
  - Designed for `${KIMI_AGENTS_MD}` auto-injection — equivalent to Zoo Code's `orchestrator-crow` mode

### Changed
- `README.md` — Kimi Code integration guide linking to `AGENTS.md`

---

## [1.3.6] — 2026-05-28

### Removed
- **All Kimi Code support**: converted the project to Zoo Code only.
- `AGENTS.md`: the Kimi Code CLI auto-injection file; Zoo Code uses `custom_modes.example.yaml`.
- `patch_kimi_code.py`: the Kimi Code CLI patch script.
- `mcp_config.json`: a generic MCP configuration that duplicated `.roo/mcp.json`.
- `journal.md`: a personal development journal unsuitable for the public repository.
- `verify_fixes.py`: an internal test script.
- `crow_auto_inject.py`: a duplicate CLI tool superseded by MCP server tools.
- `memory/project_pytest_demo/`: an empty test directory.

### Changed
- `install.ps1` / `install.py`: removed Kimi Code step 4.5 and `mcp_config.json` generation; reduced the step count from 7 to 5.
- `README.md`: replaced all Kimi Code references with Zoo Code and simplified the multi-client section.
- `CROW_MEMORY_ARCHITECTURE.md`: removed Kimi Code and Streamable HTTP references.
- `.vscode/tasks.json`: changed detail text to target Zoo Code only.

---

## [1.3.5] — 2026-05-28

### Added
- Added the `orchestrator-crow` custom mode, integrating Crow Memory into a delegation-focused workflow.
- Added the `.zoo/` directory structure with `config.json` and `config.schema.json`.
- Added `.roo/mcp.schema.json` for MCP configuration JSON Schema validation.
- Added `templates/` with the `zoo-config.json` and `.roo/mcp.json` project templates.

### Changed
- Added an `orchestrator-crow` mode example to `custom_modes.example.yaml`.
- Added an `orchestrator-crow` activation guide to `AGENTS.md`.
- Documented the `.zoo/` configuration structure and `orchestrator-crow` mode in `README.md`.

---

## [1.3.4] — 2026-05-26

### Fixed
- **`crow_recall(register="all")` caused "Unknown register: all" error**: [`crow_mcp_server.py`](crow_mcp_server.py) `_recall` handler did not handle `register="all"`. When passed, it was forwarded to [`crow_core.py`](crow_core.py) `recall()` which rejected it. Now `register="all"` is converted to `register=None`, forcing domain-based multi-register query (same behavior as `domain="all"` without register).

---

## [1.3.3] — 2026-05-26

### Changed — "Important memories survive" design philosophy
- **Value Bank: FIFO → Importance-based priority queue**: [`crow_core.py`](crow_core.py) `_append_value_bank` no longer drops the oldest entry. Instead, it drops the entry with the lowest `importance` score, preserving frequently-ingested / high-polarity memories. Duplicate keys accumulate importance on re-ingest.
- **Recall Stats: 7-day hard TTL → dual-threshold with recall frequency**: [`crow_core.py`](crow_core.py) `_track_recall` now uses **30-day hard TTL** (remove regardless) + **7-day soft TTL** (remove only if recalled < 3 times). Frequently recalled patterns survive longer. Per-register max entries now evict least-frequently-recalled first.
- **Recall visibility: fixed threshold → importance-weighted adaptive**: [`crow_core.py`](crow_core.py) `_nearest_hints` no longer uses a fixed `sim > 0.3` threshold. High-importance entries get an effective similarity boost (`importance_boost = 1 + 0.12 * log(importance + 1)`) and a lower visibility floor (`sim > 0.15` when `importance > 5`).
- **Ingest strengthens, not just adds**: Re-ingesting the same key now accumulates `importance` and increments `ingest_count` instead of creating a duplicate entry.

---

## [1.3.2] — 2026-05-26

### Fixed
- **`crow_recall(domain="all")` silently queries only `style` register**: [`crow_core.py`](crow_core.py) `DOMAINS` dictionary was missing the `"all"` key. When `_recall` handler received `domain="all"`, it fell back to `DOMAINS.get("all", ["style"])` → returned only `style` hints instead of all 8 registers.
  - **Fix**: Added `"all"` key to `DOMAINS` mapping to all 8 registers (`style`, `bug`, `arch`, `context`, `life_pref`, `life_avoid`, `life_phil`, `life_context`).
- **`_recall` handler no default domain**: When `domain` argument was omitted, `args.get("domain")` returned `None`, skipping the multi-register path and falling back to `register or "style"` — only 1 register queried.
  - **Fix**: Changed to `args.get("domain", "all")` so domain defaults to `"all"`, automatically querying all registers even when no arguments are passed beyond `query`.

### Changed
- **`crow_recall` tool definition**: `register` enum now includes `"all"`, allowing callers to explicitly specify `register="all"` for multi-register query.
- **Domain fallback hardened**: `DOMAINS.get(domain, ["style"])` → `DOMAINS.get(domain, DOMAINS["all"])` so unknown domains fall back to all registers instead of just `style`.

### Changed
- **`code-crow` mode definition**: Added `description` field to both [`custom_modes.example.yaml`](custom_modes.example.yaml) and [`install.py`](install.py) `YAML_MODE` template. The description explains the difference between Code and Code+Crow modes: Code+Crow auto-recalls style/preferences and learns from feedback; plain Code mode provides unbiased, one-shot answers without memory influence.

### Documentation
- **AGENTS.md**: UNIVERSAL RECALL rule now explicitly states that `domain="all"` queries all **8 registers**.
- **system_prompt.example.md**: Same clarification added to the evolved Korean RULE.
- **install.py**: Both `customInstructions`, `YAML_MODE`, and `agents_md_content` templates updated with the 8-register clarification and mode description.
- **patch_kimi_code.py**: `CROW_SECTION` template updated with the same clarification.
- **custom_modes.example.yaml**: Added `description` field to `code-crow` mode explaining when to use it vs. plain Code mode.

---

## [1.3.1] — 2026-05-25

### Fixed
- **`ECONNREFUSED 127.0.0.1:9020` on VS Code restart**: Race condition between MCP client connecting and SSE server starting. MCP client reads `mcp_config.json` and connects immediately on workspace open, but the `folderOpen` task that launches `crow_mcp_server.py` takes 3–10 seconds. Server was a child of VS Code's task (`start /b`), dying with the IDE.
  - **Fix 1 — Detached process launch**: `start_crow_sse.bat` uses PowerShell `Start-Process -WindowStyle Hidden`. Server survives VS Code restarts.
  - **Fix 2 — Health polling with exponential backoff**: Bat file polls `/sse` with backoff (500ms→8s, max 30s).
  - **Fix 3 — Ready file signal**: [`crow_mcp_server.py`](crow_mcp_server.py) writes `memory/.crow_ready` on listen, deleted on shutdown.
- **Hotfix — `NameError: name 'os' is not defined`**: `_write_ready_file()` called `os.getpid()` but `import os` was missing from [`crow_mcp_server.py`](crow_mcp_server.py). Added import.
- **Hotfix — Batch `SLEEP` decimal syntax error**: `SLEEP=0.5` caused `'. was unexpected at this time'` in batch parser and `timeout /t` failure. Changed to integer milliseconds (500, 1000, 2000, 4000, 8000).
- **Hotfix — cp949 `UnicodeEncodeError` on Korean Windows**: MCP responses used `json.dumps(ensure_ascii=False)` which emitted raw Unicode characters (Korean text, checkmarks) that Kimi Code's cp949 codec could not encode. Changed to `ensure_ascii=True` in all MCP response handlers. Also cleaned a self-referential value_bank entry that stored a `✓` character in a "cp949 fix" memory.
- **Encoding hardening**: Added `PYTHONUTF8=1` environment variable and `-X utf8` Python flag to `start_crow_sse.bat` and installer templates. [`crow_mcp_server.py`](crow_mcp_server.py) enhanced to set `PYTHONIOENCODING`/`PYTHONUTF8` at module level before any imports.

### Changed
- **`install.py` / `install.ps1` bat template**: Includes detached launch + health polling + `PYTHONUTF8=1` + `-X utf8`. Transport changed from `--transport sse` to `--transport dual` (SSE + Streamable HTTP).
- **Kimi Code transport**: Changed from SSE (port 9020, `"type": "sse"`) to Streamable HTTP (port 9021, `"type": "http"`) in `~/.kimi/mcp.json` template. Kimi Code CLI has a known bug where it does not recognize the MCP SSE `event: endpoint` handshake message, causing infinite "Testing..." hang. Streamable HTTP avoids this. Both transports share the same `crow.bin` via the single `dual`-mode server process.
- **`.gitignore`**: Added `.crow_ready`, `crow.bin.lock`, `*.log` patterns.

### Removed
- **`DEEPSEEK_HANDOFF.md`**: Superseded by `AGENTS.md`.
- **`$null`**: Garbage artifact from previous sessions.
- **`sse_test.log`**: Test log artifact.

### Documentation
- **README.md**: Added "How Auto-Start Works" section, `UnicodeEncodeError` troubleshooting with Windows UTF-8 setup guide, affected languages table (Korean cp949, Japanese cp932, Chinese cp936/cp950, Thai cp874, etc.).
- **CROW_MEMORY_ARCHITECTURE.md**: Updated topology diagram (detached process, ready file, health polling), component responsibilities table, version 1.3→1.3.1.

---

## [1.3.0] — 2026-05-25

### Added
- **`AGENTS.md` — Kimi Code CLI official support**: The official Kimi Code CLI mechanism (`${KIMI_AGENTS_MD}`) is now used instead of `patch_kimi_code.py` hacks. `AGENTS.md` at project root auto-injects Crow rules into every Kimi Code session. Survives CLI updates permanently.
- **`~/.kimi/mcp.json` generation**: Installers now write the Kimi Code CLI standard MCP config (`~/.kimi/mcp.json`) with SSE endpoint. Kimi Code finds Crow automatically regardless of project.
- **`.vscode/tasks.json` auto-generated**: SSE server now auto-starts on workspace open via `runOn: folderOpen` task. No manual server commands needed — clone, install, open, done.
- **`.vscode/tasks.json` + `.roo/mcp.json` + `AGENTS.md` shared on GitHub**: `.gitignore` updated to allow essential config files so new users get plug-and-play experience.
- **Robust `start_crow_sse.bat`**: Port check (skip if already running), stale lock cleanup (PID verification), start verification. Used by both `.vscode/tasks.json` and Windows Startup.

### Changed
- **SSE mode is now the one and only default**: Installers no longer generate stdio config. SSE is required for multi-client safety.
- **Kimi Code architecture**: `patch_kimi_code.py` → `AGENTS.md` (official, update-proof). `patch_kimi_code.py` kept as optional fallback for CLI < v1.2.
- **Kimi Code `custom_modes.yaml` removed from install**: Kimi Code CLI does not support `custom_modes.yaml` (Zoo Code only). Replaced with `AGENTS.md` + `~/.kimi/mcp.json`.
- **Startup `.bat` is now a copy of `start_crow_sse.bat`**: Single source of truth.
- **`install.py` / `install.ps1` step count**: 5 → 7 (Step 3.5: `.vscode/tasks.json`, Step 4.5: Kimi Code AGENTS.md + ~/.kimi/mcp.json).

### Fixed
- **SSE server not surviving VS Code restart**: Root cause — auto-start was Windows-boot-only. Now `.vscode/tasks.json` handles workspace-open trigger.
- **`.gitignore` blocking essential config files**: `.vscode/tasks.json`, `.roo/mcp.json`, and `AGENTS.md` now correctly shared.
- **Kimi Code: `custom_modes.yaml` silently ineffective**: Removed. Kimi Code now uses `AGENTS.md` (official) + `~/.kimi/mcp.json` (standard).

---

## [1.2.1] — 2026-05-25

### Fixed
- **Lock acquisition silently ignored**: `__init__` now raises `RuntimeError` when `_acquire_file_lock()` returns `False` (another live process holds the lock).
- **`_encode_cache` class variable → instance-level true LRU**: Changed from class-level dict (shared across all `CrowMemory` instances, FIFO eviction) to per-instance `OrderedDict` with `move_to_end()` for genuine LRU behavior.
- **`_track_recall()` O(n) overhead**: Lazy pruning — 7-day TTL cleanup and `recall_stats.json` persist now runs at most once per hour instead of every recall call. Added per-register max 1000 entries.
- **`spectral_reset()` LinAlgError silently passed**: Now falls back to per-element norm clipping (same as `_maybe_clip`).
- **`encode()` unbounded input**: Truncates text to 2000 chars before SentenceTransformer encoding.
- **`requirements.txt` missing uvicorn + PyYAML**: Added `uvicorn>=0.29.0` (required for SSE transport) and `PyYAML>=6.0` (required for `install.py` custom_modes merge).

### Changed
- **Architecture doc §2.2**: "4 weight matrices" → "8 weight matrices".
- **Architecture doc §7.2**: "5 consecutive calls" → accurate description of `min_low_confidence_count` behavior.
- **README Single-Client Setup**: Clarified SSE is default, stdio is advanced option.

---

## [1.2.0] — 2026-05-25

### Added
- **File locking**: Advisory lock (`crow.bin.lock` + PID check) prevents silent data corruption from concurrent MCP server processes.
- **Encoder pre-warm**: Background thread loads SentenceTransformer at server startup, eliminating 30-60s cold-start latency on first request.
- **LRU embedding cache**: 1024-entry cache in `encode()` avoids re-encoding identical/similar strings.
- **Backup auto-recovery**: Corrupted `crow.bin` (`ValueError`) now attempts recovery from the most recent `.bak.*` file instead of silently initializing blank.
- **`patch_kimi_code.py` append mode**: Can now inject Crow Memory into clean Kimi Code installations (no existing Crow section required).

### Changed
- **SVD clipping fallback**: On `LinAlgError`, falls back to per-element norm clipping instead of silently passing (prevented singular value explosion).
- **`check_drift()` parameter**: Renamed `consecutive_calls` → `min_low_confidence_count` to match actual behavior.
- **`_track_recall()` hash**: Replaced non-portable `hash(query)` with stable `hashlib.md5(query.encode())`.
- **`install.py` / `install.ps1`**: Now generate `Crow_Memory_SSE.bat` with absolute paths (fixes auto-start failure when copied to Startup folder).
- **`install.py` custom mode merge**: Preserves existing user modes instead of overwriting `custom_modes.yaml`.
- **`install.ps1` step numbering**: Unified to `[1/5]`–`[5/5]`.
- **Architecture doc**: Updated to 8-register specification (code + life domains), bumped to v1.2.

### Fixed
- **`crow_core.py` docstring**: Class now correctly states "8 semantic registers".
- **`crow_mcp_server.py` docstring**: Corrected from "9 tools" to "10 tools" (includes `crow_project_info`).
- **Dead code removal**: Removed unused `ORIGINAL_CROW_MARKER` from `patch_kimi_code.py`.

---

## [1.1.1] — 2026-05-25

### Changed
- **Generic LLM terminology**: Replaced all vendor-specific references ("DeepSeek V4 Pro", "DeepSeek V4", "V4") in [`CROW_MEMORY_ARCHITECTURE.md`](CROW_MEMORY_ARCHITECTURE.md) and `journal.md` with generic expressions ("the LLM", "the agent", "MCP-compatible LLM"). Crow Memory is provider-agnostic by design — the architecture now reflects that.
- **Docstring fix**: [`crow_core.py`](crow_core.py) now correctly states "8-register" instead of the old "4-register".

### Fixed
- **Architecture document vendor lock-in**: The architecture spec previously assumed DeepSeek V4 Pro as the sole inference backend. Now correctly describes any MCP-compatible LLM.

---

## [1.1.0] — 2026-05-24

### Fixed
- **Windows MCP stdio silent failure**: `crow_mcp_server.py` now uses `WindowsSelectorEventLoopPolicy` instead of default `ProactorEventLoop` which doesn't support pipe I/O on Windows. ([`6d987d9`](https://github.com/myk1yt/crowmemory/commit/6d987d9))
- **Missing `cwd` and `PYTHONUNBUFFERED` in MCP config**: Both `install.py` and `install.ps1` now include `cwd` (working directory) and `env.PYTHONUNBUFFERED=1` in the generated config. ([`6d987d9`](https://github.com/myk1yt/crowmemory/commit/6d987d9), [`d7a41ba`](https://github.com/myk1yt/crowmemory/commit/d7a41ba))
- **Zoo Code MCP integration**: Discovered Zoo Code uses `.roo/mcp.json` (not `mcp_settings.json`) for project-level MCP config, and `custom_modes.yaml` requires `allowedMcpServers` field (per [PR #75](https://github.com/Zoo-Code-Org/Zoo-Code/pull/75)) to expose MCP tools to the AI. Installers now generate `.roo/mcp.json` with `disabled: false`.

### Added
- **AUTO-INGEST (Proactive Memory)**: A new system prompt rule that instructs the AI to proactively evaluate every exchange and call `crow_ingest` when it detects user preferences, philosophy, corrections, context, or frustration — no explicit "remember this" command needed. Includes a Polarity Guide for auto-determining reinforcement strength. Applied to all 4 mode definition files. ([`d3eddd7`](https://github.com/myk1yt/crowmemory/commit/d3eddd7))
- **`alwaysAllow` in all config templates**: The 10 Crow MCP tools are now pre-authorized in `install.py`, `install.ps1`, and `mcp_config.json`, so the AI can call them without user approval prompts. This is essential for AUTO-INGEST to work silently. ([`d3c6f47`](https://github.com/myk1yt/crowmemory/commit/d3c6f47))
- **SSE HTTP transport**: `crow_mcp_server.py` now supports `--transport sse --port 9020` for HTTP-based MCP connections via `SseServerTransport`. Raw ASGI fallback when Starlette is unavailable.
- **`allowedMcpServers` in custom mode config**: Added `allowedMcpServers: ["crow_memory"]` to all `custom_modes.yaml` templates so Zoo Code exposes Crow tools to the AI.
- **`patch_kimi_code.py`**: Patching tool for Kimi Code CLI to inject Crow Memory auto-ingest rules into its system prompt.
- **`CHANGELOG.md`**: This file.
- **Multi-Client Safety Guide**: Documented in README — one `crow.bin` must only be accessed by a single MCP server process. Use SSE shared server for multiple AI clients.

### Security
- **Concurrency warning**: Simultaneous writes to `crow.bin` from multiple processes cause silent data loss (last-write-wins). Single SSE server serializes all access safely.

### Changed
- Updated `custom_modes.yaml` (active Zoo Code config) with AUTO-INGEST rule, polarity guide, and `allowedMcpServers`.
- Updated `custom_modes.example.yaml` with AUTO-INGEST rule and `allowedMcpServers` for new installations.
- Installers now generate `.roo/mcp.json` (project-level) instead of `mcp_settings.json` (global).
- Bumped version to v1.1.0.

---

## [1.0.0] — 2026-05-24

### Added
- **Core Engine** (`crow_core.py`): 8-register synaptic weight matrix (code: style/bug/arch/context, life: life_pref/life_avoid/life_phil/life_context) with Hebbian EMA updates, spectral clipping, FAISS acceleration, drift detection, backup rotation, multi-project isolation, and system prompt evolution.
- **MCP Server** (`crow_mcp_server.py`): 10 MCP tools + 2 MCP prompts via stdio transport.
- **Build Hook** (`crow_ingest_from_build`): Auto-determine polarity from build exit code + user edit status.
- **Auto-Inject** (`crow_auto_inject.py`): Generate `[User Bias]` block for manual prompt injection without MCP.
- **HITL Panel** (`hitl_panel.html`): Web UI for human-in-the-loop approval of evolved prompt rules.
- **Backup Manager** (`backup_manager.py`): CLI utility for backup creation, rotation, listing, and drift recovery.
- **Installers**: `install.py` (cross-platform) and `install.ps1` (Windows) for one-command setup.
- **Test Suite**: 37/37 tests passing across all 4 phases.
- **Documentation**: `CROW_MEMORY_ARCHITECTURE.md`, `README.md`, `journal.md`.
