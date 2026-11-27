# TEST_READY - native black-box CTest suite for Crow Brain v2

Status: authored and compile-verified. The suite deliberately **fails** until the
implementation lands; that is the point of writing it before the code.

- 77 tests in 5 CTest entries (7 harness self-tests, 30 tier-1, 18 tier-2,
  17 tier-3, 5 tier-4).
- Every test drives the real `crow` / `crow.exe` binary as a child process.
- No Python, no network, no shell (no `cmd.exe`, no `/bin/sh`), no reader of
  C++ implementation source, no access to the repository's `memory/` directory
  or the user's real `~/.crow-memory`.

---

## 1. Exact commands

Prerequisite (Windows, once per shell): the acceptance build runs after
`VsDevCmd` / `vcvars64.bat`, because the default multi-config Visual Studio
generator does not honour `cmake -B build -DCMAKE_BUILD_TYPE=Release` in the
no-`--config` form.

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set CMAKE_GENERATOR=Ninja
```

DoD command (unchanged from the implementation plan):

```bat
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

Per tier (fast triage):

```bat
ctest --test-dir build --output-on-failure -R native_selftest_harness
ctest --test-dir build --output-on-failure -R native_tier1_functional
ctest --test-dir build --output-on-failure -R native_tier2_boundaries
ctest --test-dir build --output-on-failure -R native_tier3_cross_scenarios
ctest --test-dir build --output-on-failure -R native_tier4_stress_performance
```

One scenario, with its full assertion detail:

```bat
build\native_tests\crow_native_tests.exe --binary build\crow.exe ^
    --only tier1.hook.pre_invocation_dedup_state -v
```

Everything in one process (useful while developing the suite itself):

```bat
build\native_tests\crow_native_tests.exe --binary build\crow.exe -v
```

List every scenario id with its tier and phase:

```bat
build\native_tests\crow_native_tests.exe --binary build\crow.exe --list
```

The runner's exit codes: `0` all selected tests passed, `1` at least one
failed, `2` usage/configuration error (including **an empty selection** - a
mistyped `--tier`/`--only` must never look green).

## 2. How the root CMakeLists must wire it

`native_tests/CMakeLists.txt` is self-contained and owns only `native_tests/**`.
The root file (owned by the bootstrap unit) needs exactly three things:

```cmake
add_executable(crow ...)        # the implementation target, defined first
enable_testing()
add_subdirectory(native_tests)  # after the target exists
```

The suite finds the subject by target name (`crow`, then `crow_exe`, `crow_cli`,
`crowmemory`); `-DCROW_TEST_UNDER_TEST=<path>` overrides the lookup. It never
adds implementation sources and never downloads anything.

## 3. What each tier proves

### Tier 1 - functional contract (phase 1)

| Test id | Phase | Asserts |
|---|---|---|
| `tier1.cli.version_reports_pinned_1_5_0` | 1 | `--version` prints `1.5.0`, one LF-terminated line, no BOM |
| `tier1.ingest.creates_row_and_reports_state` | 1 | ingest JSON payload + `diagnostics` agreement (`db_path`, `home`, counts) |
| `tier1.ingest.merge_keeps_polarity_sign` | 1 | same register+key merges with a **signed** sum (anti-"abs bug") |
| `tier1.ingest.negative_damping_per_register` | 1 | `-1.0` becomes `-0.6` except `bug`/`life_avoid` |
| `tier1.ingest.exit_code_polarity_mapping` | 1 | `exit_code` 0/1 with and without `--user-edited`; explicit polarity wins |
| `tier1.ingest.polarity_clamped_to_band` | 1 | clamp to `[-2, 2]` and importance from `|pol|` |
| `tier1.ingest.register_state_centroid_persisted` | 1 | fresh home has no `CCTR` centroid; one ingest writes `sample_count == 1`, a second insert ratchets it to 2 with a nonzero finite 256-f32 payload, and the observation survives a fresh process (pins brain F-1: the ingest path must call `observe_ingest`) |
| `tier1.recall.hint_shape_and_confidence` | 1 | exactly the 8 public hint fields; `confidence = sim*(0.75+0.25*min(count,4)/4)` |
| `tier1.recall.exact_text_scores_one` | 1 | text-similarity 1.0 for an exact key+value query |
| `tier1.recall.negative_row_uses_avoid_stance` | 1 | `stance:"avoid"` and `[life_avoid:AVOID] AVOID:` rendering |
| `tier1.recall.korean_utf8_roundtrip` | 1 | Hangul survives ingest -> recall byte-identically (no `U+FFFD`) |
| `tier1.recall.bias_block_two_tier_structure` | 1 | header, framing line, `[Core Principles]`, `[Avoid / Past Failures]`, `[Task Recall]` |
| `tier1.recall.bias_block_empty_without_tier1` | 1 | no tier-1 rows and no query => empty block (never fabricated text) |
| `tier1.recall.project_boost_and_strict_filter` | 1 | same-project boost and `--strict-project` hard filter |
| `tier1.admin.prompt_append_and_token_approve` | 1 | `[model]` quarantine, token-gated approve, audit lines, token never logged |
| `tier1.admin.backup_create_list_recover` | 1 | create/list/recover round trip and the timestamped guard file |
| `tier1.admin.delete_then_purge_gate` | 1 | delete by register+key; active purge needs `confirm_all` + token |
| `tier1.admin.project_info_and_evolve_shape` | 1 | slug derivation; evolve keeps `candidates`/thresholds |
| `tier1.hook.session_start_emits_tier1_block` | 1 | session-start raw text block |
| `tier1.hook.format_envelopes` | 1 | `agy`/`claude` envelopes, `kimi`/`cursor`/`text` raw, `SessionStart` vs `UserPromptSubmit` |
| `tier1.hook.pre_invocation_dedup_state` | 1 | one injection per prompt; `.last_inject.json` fields and `input_sha256` |
| `tier1.hook.claude_prompt_fallback_precedence` | 1 | `prompt`-only injects, `lastUserInput` wins, empty prompt hashes `""` |
| `tier1.hook.post_tool_auto_ingest` | 1 | success `+1.0`, failure `-0.3` in `context`, `.last_ingest.json` key shape, `{}` for agy/claude |
| `tier1.hook.non_build_command_ignored` | 1 | `git status` writes nothing |
| `tier1.migrate.dry_run_then_apply` | 1 | junk/invalid counts, no DB on dry-run, counts identity, prompt seeding |
| `tier1.migrate.fingerprint_guard_and_force` | 1 | fingerprint skip and `--force-migrate` re-apply |
| `tier1.mcp.handshake_tools_and_prompts` | 1 | `2025-03-26`, `crow-memory 1.5.0`, 3 tools, 2 prompts, notification silent |
| `tier1.mcp.tool_calls_roundtrip` | 1 | ingest/recall/admin/prompts-get over one session |
| `tier1.install.layout_and_idempotence` | 1 | `<home>/bin/crow[.exe]` + model tree + `models/manifest.json`, byte-identical re-run |
| `tier1.install.deploys_no_python_payload` | 1 | installed home has no `.py`/`.pyc`/`python*`/`crow.bin` |
| `tier1.install.spaced_home_deploy_quoted_commands` | 1 | spaced `--home`/`--deploy-home`: hook commands are shell-quoted inside TOML/JSON, argv values unquoted, the decoded command launches the installed binary, re-run byte-identical (R3-C2) |
| `tier1.install.symlinked_target_written_through` | 1 | a symlinked `<home>/bin` target keeps the link and receives the new binary bytes (R3-S5) |
| `tier1.install.model_pin_mismatch_keeps_installed_copy` | 1 | a digest-mismatched model source installs nothing when no copy exists and never overwrites a good installed copy (R3-S5) |

### Tier 2 - boundaries and hostile input

| Test id | Phase | Asserts |
|---|---|---|
| `tier2.recall.empty_query_returns_empty` | 1 | `[]` and `""`, never a nearest-row fallback |
| `tier2.recall.unrelated_query_has_no_fallback` | 1 | below-cutoff query returns nothing |
| `tier2.ingest.pure_noise_rejected_without_writing` | 1 | `empty_after_sanitize` and zero rows |
| `tier2.ingest.empty_key_rejected` | 1 | empty key rejected |
| `tier2.ingest.key_length_limit` | 1 | 500 accepted, 501 `key_too_long` |
| `tier2.ingest.long_value_accepted_then_capped` | 1 | 2500-char value accepted; hint capped at 500 |
| `tier2.recall.hint_max_chars_env_floor` | 1 | `CROW_HINT_MAX_CHARS` 100 -> 450 floor, 900 honoured, `not-a-number` -> 500 |
| `tier2.ingest.non_finite_polarity_rejected` | 1 | `nan`/`inf`/`-inf` exit 1 with a JSON error |
| `tier2.cli.usage_errors_exit_2` | 1 | 10 argument-error shapes all exit 2 |
| `tier2.migrate.bom_bank_rejected_and_bom_guard_reads_absent` | 1 | a BOM-prefixed bank exits 1 with a `BOM` error and writes no DB/guard; a BOM-prefixed `.migrated_v1.json` with a byte-identical fingerprint reads as absent, so the re-apply runs unguarded and rewrites a clean guard |
| `tier2.admin.backup_recover_is_confined` | 1 | recover refuses outside-`backups/` source, non-Crow DB, missing `src` |
| `tier2.admin.backup_recover_refuses_symlink_escape` | 1 | a `backups/` symlink whose target resolves outside is refused and the live bank stays byte-identical (R3-S5) |
| `tier2.admin.token_gate_matrix` | 1 | unset / empty / wrong / correct token, nothing promoted on refusal |
| `tier2.admin.prompt_append_rejects_forgery` | 1 | `RULE:`/`[Permanent`/`===`/401 chars rejected; newlines folded |
| `tier2.hook.malformed_stdin_fails_open` | 1 | 3 events x 3 formats x 8 payload shapes all exit 0 |
| `tier2.hook.unwritable_home_fails_open` | 1 | hooks exit 0 on an uncreatable home; admin still fails loudly |
| `tier2.mcp.parse_and_method_errors` | 1 | `-32700` garbage, `-32600` batch, `-32601` unknown, notification silent |
| `tier2.mcp.hostile_frames_keep_server_alive` | 1 | 9 MiB frame and 200k-deep nesting -> `-32700`, then ping works |
| `tier2.mcp.tool_argument_errors` | 1 | `-32602` vs `isError:true` boundary |

### Tier 3 - cross-scenario integration

| Test id | Phase | Asserts |
|---|---|---|
| `tier3.fixtures.manifest_matches` | 1 | every fixture matches `MANIFEST.sha256` |
| `tier3.legacy_db.reads_v2_0_and_stops_writing` | 1 | v2.0 DB (no `tokens`) recalls; after the first open, size and mtime never change |
| `tier3.migrate_then_recall_end_to_end` | 1 | v1 bank -> recall (English, Korean, negative stance) |
| `tier3.install_then_only_installed_binary` | 1 | after install, only the installed binary is launched |
| `tier3.nopython.path_without_python` | 1 | PATH has no interpreter (verified) and all surfaces still work |
| `tier3.backup_recover_preserves_recall` | 1 | purge -> recover -> recall round trip |
| `tier3.state.python_written_dedup_state` | 1 | Python-shaped `.last_inject.json`/`.last_ingest.json` produce the same decision |
| `tier3.brain.text_only_mode_is_the_oracle_path` | 1 | `CROW_BRAIN=0` keeps text scores and admits nothing below the cutoff |
| `tier3.brain.encoding_is_deterministic_across_processes` | 1 | two cold processes return byte-identical hints |
| `tier3.brain.negative_polarity_only_changes_stance` | 1 | same text, opposite polarity: identical similarity, `use` vs `avoid` |
| `tier3.brain.model2vec_multi_vector_register_readout` | 1 | two rows with bit-identical text scores in **one** register: the vendored Model2Vec artifact (SHA-256 + safetensors header) is copied into the private home, two distinct `CVEC` vectors land, the text-only order equals the clock-computed `entry_uid` tie-break, and across a second home whose tie-break order is forced to flip the brain-on winner stays fixed - so the centered Hopfield readout is observable, not the single-row all-zero degenerate case (pins brain F-2) |
| `tier3.brain.zero_overlap_causal_association` | **2** | a zero-lexical-overlap row is admitted with its true similarity; at most 2 extra rows; 1-hop before 2-hop |
| `tier3.sleep.consolidation_is_idempotent` | **3** | 32 episodes + 25 h => due; repeated `evolve` is byte-identical |
| `tier3.install.adapters_preserve_user_content` | 1 | cursor hooks/mcp merge, marked blocks once, re-run byte-identical |
| `tier3.install.broken_user_config_is_isolated` | 1 | corrupt `hooks.json` backed up + rewritten, other targets still deploy |
| `tier3.install.writes_no_legacy_crow_bin` | 1 | no `crow.bin` anywhere |
| `tier3.concurrency.concurrent_hooks_stay_fail_open` | 1 | 8 simultaneous post-tool hooks exit 0, bank stays readable |

### Tier 4 - stress and the fixed performance protocol

| Test id | Phase | Asserts |
|---|---|---|
| `tier4.perf.cold_cli_recall_budget` | 1 | 5 warmups + 30 cold processes: median < 25 ms, p95 < 40 ms (raw samples printed) |
| `tier4.perf.warm_inprocess_recall_budget` | 1 | 5 warmups + 200 recalls in one MCP session: p95 < 5 ms (raw samples printed) |
| `tier4.stress.bank_overflow_evicts_by_clock` | 1 | 505 rows + a 2-day clock jump => `total_rows <= 500`, bank still recallable |
| `tier4.stress.wal_growth_is_bounded` | 1 | 16 same-register events keep `crow.db-wal` <= 32 MiB (measured bytes printed) |
| `tier4.stress.hostile_burst_keeps_server_serving` | 1 | 9 MiB frame + 100k nesting + 50 pings in one session |

### Harness self-tests (CTest entry `native_selftest_harness`)

| Test id | Asserts |
|---|---|
| `selftest.deliberate_failure_child_exits_nonzero` | a child running a broken test exits 42, prints the failing id, the assertion detail and a `1 failed` summary; a passing child exits 0 |
| `selftest.empty_selection_is_an_error` | unknown `--tier` and unknown `--only` exit 2 |
| `selftest.isolation_guard_rejects_unsafe_home` | a `CROW_HOME` outside the temp root is refused by the harness |
| `selftest.json_reader_rejects_malformed_input` | 7 malformed documents and 2000-deep nesting throw; valid UTF-8 parses |
| `selftest.registry_is_complete_and_unique` | >= 60 unique ids, every tier and every phase known |
| `selftest.scratch_paths_distinguish_files_and_directories` | `scratch_file()` creates only the parent (a write succeeds); `scratch_dir()` creates a directory; asking `scratch_file()` for an existing directory is refused with a pointer to `scratch_dir()` |
| `selftest.sha256_known_vectors` | SHA-256 matches the published `""`/`"abc"`/56-byte vectors |

## 4. Fixed performance protocol

Copied verbatim from the plan; nothing here may be tuned at run time.

```
cold CLI : 5 warmups, then 30 samples of a FRESH `crow recall --query
           "how do I run the test suite" --top-k 3 --no-stats` process.
           Assert median < 25 ms and p95 < 40 ms.
warm     : 5 warmups, then 200 `crow_recall` requests inside ONE long-lived
           `crow serve-stdio` process. Assert p95 < 5 ms.
```

- Percentile definition: nearest rank over the sorted samples (`round(p*(n-1))`).
  Median is the usual even/odd median.
- The in-process vehicle is the MCP stdio session: it is the only long-lived
  process surface the public contract defines, and it is exactly the shape a
  host agent uses.
- No retries. No threshold relaxed after a miss. A miss is a defect to fix.
- Every raw sample is printed as `# report  : cold-cli samples_ms=...` /
  `# report  : warm-session samples_ms=...`, with median, p95 and `n` beside
  the budget, so a reviewer can see host load and variance instead of arguing
  about one number.
- The bank used for both measurements is 240 deterministic rows built through
  one MCP session, then checkpointed with `crow admin --action backup`
  (checkpointing before measuring is what the oracle does).

## 5. Deliberate-failure harness self-test protocol

A green run only means something if the harness can go red. Three mechanisms,
all executed on every acceptance run:

1. **`--selftest` mode** (also reachable as `ctest -R native_selftest_harness`).
   It spawns itself three times and requires:
   - `--selftest-child-fail` -> exit **42**, stdout contains
     `FAILED  ] selftest.deliberate_failure`, the assertion detail
     (`expected 2 + 2 == 5`) and `1 failed`;
   - `--selftest-child-pass` -> exit **0** (the assertion path is not
     "always fail");
   - `--tier no_such_tier` -> exit **2** (an empty selection is an error);
   - `--only no.such.test` -> exit **2**.
2. **`selftest.*` tests** (see table) run the same child-process checks from
   inside CTest, plus the isolation guard, JSON reader and SHA-256 vectors.
3. **Stub falsification, done once at authoring time** (recorded in the coder
   report): the suite was built against a 10-line stub that only prints
   `1.5.0`. Result: **7 passed, 66 failed** - 6 harness self-tests and
   `tier1.cli.version_reports_pinned_1_5_0`. A suite that passed against the
   stub would be tautological.

No test contains a skip. The framework has no skip API: `TestCase` carries
`id`, `tier`, `phase`, `summary`, `fn` and nothing else, and the runner prints
`0 skipped` only because the concept does not exist.

## 6. Environment contract these tests rely on

Each of these is a documented contract element; if the implementation chooses a
different spelling, the corresponding test fails loudly rather than silently
passing.

| Item | Value the suite uses |
|---|---|
| `CROW_HOME` | always a fresh temp dir; set for every child |
| `CROW_DEPLOY_HOME` | always a fresh temp dir; set for every child |
| `USERPROFILE` / `HOME` | redirected into the same temp root, as a second safety net |
| `PATH` | system directory only (`%SystemRoot%\System32`, or `/usr/bin:/bin`) - so a Python dependency cannot hide |
| `CROW_TEST_NOW` | decimal Unix epoch **seconds** (e.g. `1763000000`); advanced per test to drive grace/decay/sleep |
| `CROW_BRAIN` | `1` by default, `0` for the text-only oracle comparison |
| `CROW_HINT_MAX_CHARS` | set only in `tier2.recall.hint_max_chars_env_floor` |
| `CROW_ADMIN_TOKEN` | absent unless a test is exercising the human gate |
| MCP entry point | `crow serve-stdio` (newline-delimited JSON-RPC 2.0 on stdio) |
| Installer flags | `install --tools <list> --no-migrate` (also `--home`, `--src-json`, `--force-migrate`) |
| Migrator flags | `migrate --dry-run|--apply --src-json <p> --src-prompt <p> [--keep-junk] [--force-prompt] [--force-migrate]` |
| Install layout | `<CROW_HOME>/bin/crow.exe`, `<CROW_HOME>/models/potion-base-8M/{model.safetensors,vocab.txt,config.json}`, `<CROW_HOME>/models/manifest.json` |
| State files | `<CROW_HOME>/.last_inject.json`, `<CROW_HOME>/.last_ingest.json`, `<CROW_HOME>/.migrated_v1.json`, `<CROW_HOME>/admin_audit.log` |

Phase-gated scenarios: `tier3.brain.zero_overlap_causal_association` needs the
Phase 2 synapse/spread layer and `tier3.sleep.consolidation_is_idempotent`
needs Phase 3 CLS. Every other test is expected to be green at the end of
Phase 1. While working on Phase 1, run `--tier tier1`, `--tier tier2` or
`--tier tier4` and leave `--tier tier3` for last.

## 7. Fixtures and provenance

| File | Bytes | SHA-256 | Origin |
|---|---|---|---|
| `fixtures/legacy_v20.db` | 49152 | `fa4a59fce6728945d95b1fe9e0d710a7f4ffe57040292c91f013c2208fb5a24c` | hand-built v2.0 schema (no `tokens` column), 5 rows, FTS5 external-content index populated |
| `fixtures/MANIFEST.sha256` | - | - | verified by `tier3.fixtures.manifest_matches` |

Everything else is generated deterministically **in C++** at run time
(`make_v1_value_bank_json()`, `make_legacy_system_prompt()`), so no checked-in
JSON can drift.

Regeneration recipe for the legacy DB (authoring-time only; CTest never runs
this and never invokes any interpreter):

```sql
CREATE TABLE memories (id INTEGER PRIMARY KEY AUTOINCREMENT,
  entry_uid TEXT NOT NULL UNIQUE, register TEXT NOT NULL,
  key_text TEXT NOT NULL, value_text TEXT NOT NULL, project TEXT,
  polarity_net REAL NOT NULL, importance REAL NOT NULL DEFAULT 1.0,
  ingest_count INTEGER NOT NULL DEFAULT 1, recall_hits INTEGER NOT NULL DEFAULT 0,
  status TEXT NOT NULL DEFAULT 'active', supersedes_uid TEXT,
  created_at REAL NOT NULL, updated_at REAL NOT NULL,
  last_recalled_at REAL NOT NULL DEFAULT 0.0, UNIQUE(register, key_text));
-- NO tokens column: this fixture is the v2.0 shape on purpose.
CREATE VIRTUAL TABLE memories_fts USING fts5(key_text, value_text,
  content='memories', content_rowid='id', tokenize='unicode61');
CREATE TABLE entry_evolve_hits (entry_uid TEXT PRIMARY KEY,
  distinct_queries TEXT NOT NULL DEFAULT '[]',
  session_buckets TEXT NOT NULL DEFAULT '[]',
  sim_sum REAL NOT NULL DEFAULT 0.0, last_seen REAL NOT NULL);
CREATE INDEX idx_memories_register_status ON memories(register, status);
-- 5 rows at created_at = updated_at = 1763000000:
--   (legacy000001 arch         'legacy daemon architecture' 'the SSE daemon served port 9020 before serverless'  0.9   0.9 1)
--   (legacy000002 style        'legacy naming rule'         'use snake_case for python names'                    1.2   1.2 1)
--   (legacy000003 life_avoid   'legacy force push'          'never force push to main'                          -1.5  1.5 1)
--   (legacy000004 context      'legacy build note'          'run pytest before release'                          0.5   0.5 1)
--   (legacy000005 bug          'legacy import cycle'        'circular import broke the server'                    0.8   0.8 2)
INSERT INTO memories_fts(rowid, key_text, value_text)
  SELECT id, key_text, value_text FROM memories;
VACUUM;
-- then: sha256sum legacy_v20.db and update MANIFEST.sha256
```

## 8. No-mock / no-leak policy

- The suite links nothing from the implementation: it includes only
  `native_tests/src/*.hpp` and the platform SDK.
- Every scenario spawns `crow.exe`/`crow` through `CreateProcessW` (Windows) or
  `fork`+`execv` (POSIX) with an explicitly built environment. `cmd.exe` and
  `/bin/sh` are never used, so no PATH or shell-quoting surprise can mask a
  result.
- `Context::run` validates the child environment on every spawn: `CROW_HOME`,
  `CROW_DEPLOY_HOME`, `USERPROFILE` and `HOME` must resolve inside the per-test
  temp root, otherwise the test fails before the binary is even started.
- Scratch paths are typed: `scratch_dir(name)` creates `root/<name>/` and
  `scratch_file(name)` creates only the parent directory, never the path
  itself. A file path handed to the wrong helper fails the test immediately
  instead of producing a writer error before the binary is spawned.
- All temp directories are created under the system temp directory and removed
  in the `TempDir` destructor (retry with 250/500/1000/2000 ms backoff for
  Windows and OneDrive handle races).

## 9. Reading a failure

| Symptom | Most likely owner |
|---|---|
| `binary under test not found` | root CMakeLists wiring (target name / `CROW_TEST_UNDER_TEST`) |
| `expected exit 0, got N: <argv>` with stub-like stdout | the unit owning that command |
| `stdout of ... is not valid JSON` | CLI/MCP output formatting |
| `isolation guard: ... outside the per-test temp root` | a test bug, not the implementation - report it, do not loosen the guard |
| `cold-cli median_ms=... p95_ms=...` | recall read path cost (re-tokenization, full scan) |
| `missing fixture` | `native_tests/fixtures/` was not kept in the checkout |
