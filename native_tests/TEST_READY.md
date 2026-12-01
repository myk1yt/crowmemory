# TEST_READY - native black-box CTest suite for Crow Brain v2

Status: implemented and measured, with an explicit product/research surface
split (2026-12-01 B2/B3). No test was deleted or skipped. Unfiltered CTest still
executes both surfaces and reports research failures. Semantic quality remains
UNMET: 8/75 paraphrase and 28/75 cross-language against the original 68/75 and
60/75 research floors. The two product no-regression checks assert only
`>= 8/75` and `>= 28/75`; passing them is not a semantic-quality claim.

- 219 registered harness tests in 20 CTest entries (185 product, 34 research),
  plus standalone product executables. The `native_simd_parity` comparator is
  the twentieth entry. Product harness counts are 7
  selftest, 50 tier-1, 44 tier-2, 45 tier-3, 7 tier-4, plus 32 wiring/lifecycle
  cases. Research counts are 9 tier-2 and 25 tier-3. Earlier 229/252 counts
  predate the current surface split and additional U0 cases. The 2026-12-01
  product run executed 18/18 entries: 17 passed, 1 failed (tier-4 performance),
  0 skipped. Tier-4 was 5/7: multilingual cold p95 46.0047 ms (<40) and warm
  p95 5.678 ms (<5) were RED; the budgets were not changed. The separate
  research run executed 2/2 entries, both RED: tier-2 8/9 and tier-3 22/25.
  The four research failures are the two U7b `--deep` cases and the two
  original semantic quality floors (paraphrase 10/75 vs 68/75, cross-language
  28/75 vs 60/75 in this run). No research case was skipped.
- `native_tier2_boundaries` and `native_tier3_cross_scenarios` now pass
  `--surface product`; their research counterparts are explicit
  `research_tier2_boundaries` and `research_tier3_cross_scenarios` entries.
  Labels are `surface_product` or `surface_research`, plus the common
  `product` or `research` label. A bare `--tier tier3` still runs both surfaces.
- Every native test drives the real `crow` / `crow.exe` binary as a child process.
- No Python, no network, no shell (no `cmd.exe`, no `/bin/sh`), no reader of
  C++ implementation source, no access to the repository's `memory/` directory
  or the user's real `~/.crow-memory`.
- U5 pytest classes are explicitly marked `research`. Product selection is
  `-m 'not research'`; research selection is `-m research`. Both selectors
  execute tests normally and report failures. The U5 validator subprocess and
  all remaining corpus/oracle defects stay visible on the research surface.
  Full product pytest on 2026-12-01: 555 passed, 3 environment-dependent skips,
  116 research cases deselected, 10 subtests passed, exit 0. Precision-only
  product selection: 47 passed, 116 deselected. Research precision selection:
  112 passed, 3 failed, 1 existing conditional skip, 47 deselected. Remaining
  research failures are the U5 validator green-gate, frozen-oracle gauntlet and
  delivered id-symmetry drift. The three baseline `self.oracle` fixture errors
  were repaired and now pass.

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

Product gate and research gate (run separately to avoid timing contention):

```bat
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure -L product -j 1
ctest --test-dir build --output-on-failure -L research -j 1
```

Unfiltered audit gate, which deliberately includes visible research reds:

```bat
ctest --test-dir build --output-on-failure -j 1
```

Python gates:

```bat
.venv\Scripts\python.exe -m pytest tests -q -m "not research"
.venv\Scripts\python.exe -m pytest tests -q -m research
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

List every scenario id with its tier, surface, phase and summary:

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
| `tier2.gov.planted_home_adapters_refused` | 1 | adapters/models planted in the data home itself (a copied binary + planted `~/adapters` + identity marker) are refused with a WARN: nothing is deployed into the editor config and the planted source stays byte-identical (R4-S1) |
| `tier2.gov.symlinked_adapter_entry_skipped` | 1 | a symlinked adapter entry is skipped with a WARN and never followed out of the template tree; the pinned sibling files still deploy (R4-S4) |
| `tier2.gov.unknown_model_sidecar_excluded` | 1 | an unknown file inside the model tree is excluded with a WARN, not copied unpinned; the pinned artifacts (LICENSE included) land and the manifest has no sidecar entry (R4-S9) |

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
| `CROW_BRAIN` | `1` by default, `0` for the text-only oracle comparison (also the lexical-oracle mode of the multilingual normalization tests) |
| `CROW_TEST_BLINK_MODEL_DIR` | optional; where the multilingual semantic/migration tests find the hash-pinned blink artifacts (fallback `<repo>/models/blink-multilingual-64M`, copied verbatim into the private home) |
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
| `fixtures/multilingual/corpus.json` | 42279 | `4bac831f942ac576dbe87c0b233de80af3ccf3a81c0eb0b33a9cbf67a61a1051` | frozen T0 corpus: 75 memories (5 x 15 languages), exact/paraphrase/cross/unrelated expected pairs, 14 named normalization edge cases, 1 mixed-winner fixture; validated by `multilingual/validate_corpus.py` |
| `fixtures/multilingual/golden_metadata.json` | 3969 | `cc2bf3d06862c5a8c53e0894c5c3047ae0d396a072ad831c7f665b06729e137b` | pinned reference identity: blink-multilingual-64M rev `a7198ef...`, matrix sha256 `e5709f...`, tokenizer sha256 `169193...`, `tokenizers==0.23.3` + `model2vec==0.10.0`, fetch/generate/verify commands |
| `fixtures/multilingual/goldens_token_ids.json` | 152084 | `9265ddef5fdc4ebe25d82c6e52edeaa4ec6892e92661251e8c294bdd04024fc0` | 478 reference token-ID goldens (all corpus texts + queries + probes) and the >1024-piece truncation case; reference output, never native output |
| `fixtures/multilingual/goldens_vectors.json` | 723937 | `6d873b48820fcfa0190edd49d17e74814c4900ee201a29db186a0827891bea31` | 182 reference 256-f32 unit vectors (mean of ID rows over the hash-pinned F32 matrix, L2 normalized) |
| `fixtures/multilingual/legacy_native_v15/crow.db` | 6459392 | `2c91b02cc4b705f553fa2b57d60af8e616e35cca6a30433698517da4ae5342e9` | frozen pre-multilingual user home: the v1.5.0 binary + vendored potion-base-8M ingested the 75-row corpus through one MCP session (`multilingual/make_legacy_fixture.py`) |
| `fixtures/multilingual/validate_corpus.py` | 6645 | `06a6e417d2e7a915768c014c9061d454d9e84d5d8c341217c7eb94d1e10f6271` | authoring-time corpus policy validator (never run by CTest) |
| `fixtures/multilingual/generate_goldens.py` | 7773 | `d40fe5d231d578f140bcf83b92002d1a2205e8326f8d98ea9f31aec48cee43ae` | authoring-time golden generator; `--verify` re-encodes and diffs (0 diffs recorded) |
| `fixtures/multilingual/make_legacy_fixture.py` | 3568 | `dcebb0bfe95511e8ffcdc7e608aac2700c3f824eeef015df77ba637dec49e663` | authoring-time legacy fixture builder |
| `fixtures/MANIFEST.sha256` | - | - | verified by `tier3.fixtures.manifest_matches` |
| `models/blink-multilingual-64M/blink_manifest.json` | 2550 | `19d90a6a5bbaee94aa1770bcdaf176f0306bf41ff082cba9c2c2be57663be937` | T4 provenance manifest for `models/blink-multilingual-64M/`: the pinned reference identity, the derived-file hashes and the ID arithmetic (see the T4 regeneration recipe); re-patched by `gen_blink_artifacts.py`'s second pass, so the pin is the post-patch digest |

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

---

## 10. Multilingual T0 unit (tier1.ml.* .. tier4.ml.*)

24 tests authored spec-blind before the multilingual implementation, from
`docs/261127_0001_session_multilingual-recall/IMPLEMENTATION_PLAN.md` and the
frozen corpus only; later units (T5/T6/T7/T8 and the R4/R5 fix rounds)
appended their own rows to the
same table, which now lists 56 (the 45 authored units plus the four R4 lexical
regression tests and seven later additions, including the three R5 recall
regressions). `phase` names the production unit (T1..T8)
that turns the test green.

```bat
build\native_tests\crow_native_tests.exe --binary build\crow.exe --filter ".ml." -v
build\native_tests\crow_native_tests.exe --binary build\crow.exe --only tier1.ml.exact_recall_top1_all_15_languages -v
```

| Test id | Phase | Asserts |
|---|---|---|
| `tier1.ml.exact_recall_top1_all_15_languages` | T2 | all 75 exact same-word queries rank their own memory top-1 (5/5 per language), key/value byte-identical, strict UTF-8 stdout |
| `tier1.ml.case_policy_simple_lowercase` | T1 | ß stays ß and ẞ folds to ß (match FUẞ), ss/Fuss never match |
| `tier1.ml.nfc_composition_equivalence` | T1 | NFD probes (`cafe`+U+0301, decomposed Hangul jamo) retrieve NFC memories |
| `tier1.ml.arabic_mark_policy` | T1 | tatweel and vowel marks removed (match), shadda and hamza stay exact (forbid) |
| `tier2.ml.turkish_dotted_dotless` | T1 | İ≡i; dotless ı and ASCII-I forms never equal ı words |
| `tier2.ml.indic_matra_preserved` | T1 | missing or different matras never match |
| `tier2.ml.diacritics_stay_non_ascii` | T1 | Vietnamese horns stay; non-ASCII cafe never matches café |
| `tier1.ml.legacy_ascii_fts_accent_fold` | T2 | an ASCII `cafe` recalls the `café` row through FTS5 accent folding, `espresso` control recalls it, a function-word-only FTS match keeps the legacy population (R4-C1) |
| `tier1.ml.legacy_ascii_snake_case_identifier` | T2 | `snake_case` recalls its row top-1; an unrelated underscore identifier `zz_unknown_id` stays empty (R4-C1) |
| `tier1.ml.legacy_ascii_fts_multi_match_accent_fold` | T2 | a `cafe the` query over a bank whose content-only MATCH normalizes the folded café row to 0.0 keeps BOTH the better literal match (top-1, legacy 0.75) and the café row (legacy 0.4512); a bare `cafe` query keeps oracle parity (café row's legacy score 0.0 stays below the cutoff) (R5-C1) |
| `tier1.ml.cosine_stats_query_slot_space_similarity_parity` | T2 | a multi-term all-ASCII query over a shorter row reports the oracle similarity 0.7279 (confidence 0.5914) and the 0.6508 control, not the slot-space-inflated 0.8419; a zero-overlap query fabricates nothing (R5-C2/R5-C3) |
| `tier1.ml.cosine_stats_query_slot_space_ranking_control` | T2 | the row whose legacy blend is 0.109 (below the cutoff) stays out while the rank-0 row keeps its exact 0.7673; the slot-space defect surfaced it at 0.4364 (R5-C2) |
| `tier2.ml.spaceless_multi_run_one_run_match` | T2 | a multi-run CJK query keeps both full one-run matches and drops the partial-run near-superset forbid (R4-C3) |
| `tier2.ml.oversized_query_codepoint_budget` | T2 | a >4000-code-point query is clipped at the recall entry: the in-budget prefix recalls its row and the oversized call returns instead of scaling with the raw size (R4-S2) |
| `tier2.ml.spaceless_scripts_lexical` | T2 | Lao long runs and traditional Mongolian keep unigram+bigram matching |
| `tier2.ml.mixed_query_expected_winner` | T2 | mixed script query merges channels by per-row maximum with the fixed winner |
| `tier2.ml.unrelated_precision_no_fallback` | T2 | >=95% of 20 unrelated queries return zero rows over the 75-row bank; nothing below the 0.35 cutoff |
| `tier2.ml.long_multilingual_value_codepoint_safe_cap` | T1 | 2500-char mixed-script value; the 500-code-point hint cap (+ ellipsis) never splits a code point |
| `tier1.ml.hook_surfaces_multilingual` | T1 | hooks fail open on non-ASCII prompts, inject the matched memory, emit strict UTF-8 |
| `tier1.ml.mcp_recall_multilingual` | T2 | crow_ingest + crow_recall over one MCP session retrieve non-ASCII rows byte-identically |
| `tier3.ml.golden_fixture_integrity` | 1 | goldens cover the corpus, cap at exactly 1024 pieces, zero reference [UNK] on the recall corpus, 182 unit 256-f32 vectors, pinned hashes |
| `tier3.ml.legacy_home_exact_recall_all_languages` | T6 | frozen pre-multilingual home serves all 75 exact queries top-1 |
| `tier3.ml.hook_only_token_upgrade_atomic` | T6 | a hook alone converts 100% of legacy row tokens atomically; repeat opens are no-ops; changed-script recall passes |
| `tier3.ml.migration_crash_never_tears_state` | T6 | killing the hook migration trigger at 1/6/20/55/120 ms leaves all rows uniformly old or new, never mixed; recall keeps working |
| `tier3.ml.token_migration_wall_clock_500_rows` | T6 | a 500-row legacy bank converts within the 5 s old-bank budget and flips the persisted version for every row |
| `tier3.ml.token_migration_pending_under_lock` | T6 | a held write lock leaves the bounded hook fail-open (exit 0), writes nothing, and the next open completes the conversion |
| `tier3.ml.second_open_noop_persisted_bytes` | T6 | after conversion, further recalls leave crow.db byte-identical with both identities recorded |
| `tier3.ml.missing_model_no_hash_contamination` | T7 | without a model, existing vectors stay byte-identical and new ingests store text only |
| `tier3.ml.hash_projection_only_fresh_home` | T7 | hash tier writes vectors only on a fresh hash-only home |
| `tier3.ml.hook_bounded_cli_promotes_hash_home` | T7 | a hook leaves an explicit hash-identity home byte-untouched; the next CLI neural use promotes it into the installed model space |
| `tier3.ml.hook_post_tool_pending_stores_text_only` | T7 | post-tool ingest in a hash/model mismatch stores text only, keeps every vector byte-identical, never flips the identity, exits 0 |
| `tier3.ml.mcp_missing_model_guard` | T7 | an MCP session without a model stores text-only ingests, keeps the legacy vectors byte-identical and serves exact multilingual recall |
| `tier3.ml.pending_recall_rederives_stored_tokens` | T8 | while the token migration is pending under a contended write lock, recall re-derives stale stored tokens in memory: changed-script exact recalls hit rank 0, no byte is written, the version stays absent |
| `tier3.ml.spaceless_zero_overlap_neural_candidate` | T8 | a Korean query with zero shared bigrams keeps the vector-carrying row as a 0.0 candidate; the seeded spread admits it with hint similarity 0.0, and CROW_BRAIN=0 keeps the legacy drop |
| `tier3.ml.paraphrase_top3_floor_all_languages` | T8 | zero-overlap paraphrase top-3 >= 4/5 per language, >= 90% aggregate |
| `tier3.ml.cross_language_top3_floor_all_languages` | T8 | zero-overlap cross-language top-3 >= 3/5 per language, >= 80% aggregate |
| `tier3.ml.neural_admission_and_hard_negative_precision` | T8 | brain-on hard negatives + unrelated queries keep >= 95% precision |
| `tier4.ml.host_fingerprint_and_cold_samples` | T5 | prints hostname/CPU/OS/configure command/OneDrive status and raw cold samples |
| `tier4.ml.cold_cli_recall_budget_multilingual` | T2 | fixed cold protocol on a 240-row multilingual bank: median < 25 ms, p95 < 40 ms, raw samples printed |
| `tier2.ml.blink_artifact_discovery_and_persisted_vector_parity` | T4 | an installed blink artifact is found from the home alone and the persisted `key_vec` of five script samples equals the reference vector (cosine >= 0.9999) |
| `tier2.ml.install_blink_copies_pinned_artifacts_with_manifest` | T5 | `crow install` copies all five hash-pinned blink artifacts with the exact pinned SHA-256, writes `manifest.json` entries with `expected_sha256`/`verified`, and a re-run is byte-identical (no repeated copies) |
| `tier2.ml.blink_pin_mismatch_keeps_installed_copy` | T5 | a digest-mismatched blink source installs nothing when no copy exists and never overwrites a good installed copy (three-phase tamper) |
| `lifecycle.ml.exempt_negative_lessons_stay_active` | T3 | a negative lesson in `bug`/`life_avoid` is stored `active` from explicit polarity, the build-outcome ladder and the clamp path, never auto-superseded |
| `lifecycle.ml.other_registers_keep_supersession` | T3 | every register outside the two exempt ones keeps v1.5 auto-supersession at the damped threshold, including the exact -1.2 case |
| `lifecycle.ml.repeated_failure_semantic_upsert` | T3 | a repeated bug failure in a non-Latin script merges into the earlier lesson through semantic upsert; the exempt register keeps the merged lesson active |
| `lifecycle.ml.archived_never_reactivates` | T3 | a merge never changes `archived`, not even for an exempt register and not when polarity crosses the supersession threshold |
| `lifecycle.ml.purge_keeps_exempt_negative_lessons` | T3 | default purge removes only superseded non-exempt rows and leaves `bug`/`life_avoid` lessons in place; explicit delete/purge can still remove them |
| `lifecycle.ml.merge_refreshes_changed_text_vectors` | T3 | a merge that changes the value rewrites `val_vec` to exactly the blob an insert would store, keeps the CVEC format, and leaves `key_vec` consistent |
| `lifecycle.ml.merge_brain_off_leaves_vectors_untouched` | T3 | `CROW_BRAIN=0` keeps the legacy text-only merge: the value still wins and no vector byte changes |
| `lifecycle.ml.bank_overflow_evicts_exempt_lessons` | T3 | past `MAX_BANK` the retention ranking still evicts: grace shields fresh rows, then lowest effective importance goes, exemption is not a freeze |
| `lifecycle.ml.sleep_keeps_exempt_lessons_active` | T3 | a full consolidation pass keeps every `bug`/`life_avoid` negative lesson active and leaves non-exempt statuses untouched |
| `lifecycle.ml.sleep_promotion_negative_cluster_superseded` | T3 | a promoted cluster whose averaged polarity is negative lands `superseded` in the non-exempt registers, `active` in the exempt ones |

Design notes:

- The named hard negatives (ß/ẞ/ss, İ/ı, shadda/hamza, matras, accents) run
  with `CROW_BRAIN=0`, the documented lexical-oracle mode: they pin the lexical
  layer where the neural channel may legitimately conflate semantically
  identical forms. Brain-on precision for the same probes is pinned by
  `tier3.ml.neural_admission_and_hard_negative_precision` at the frozen >=95%
  floor.
- Guard tests (missing-model, hash projection) also assert exact recall on a
  sample of languages as their "lexical service survives" premise; they can
  stay red until the T2 exact floor is met even when the guard itself is
  correct.
- Golden regeneration (authoring-time only, never CTest):

  ```bat
  python native_tests\fixtures\multilingual\validate_corpus.py
  python native_tests\fixtures\multilingual\generate_goldens.py ^
      --tokenizer <hash-pinned tokenizer.json> ^
      --model <hash-pinned model.safetensors>
  python native_tests\fixtures\multilingual\generate_goldens.py ^
      --tokenizer <hash-pinned tokenizer.json> --verify goldens_token_ids.json
  python native_tests\fixtures\multilingual\make_legacy_fixture.py ^
      --binary build\crow.exe --models models\potion-base-8M
  ```

  Exact fetch URLs, pinned revisions and file hashes live in
  `fixtures/multilingual/golden_metadata.json`. Regeneration must print
  `0 diff(s)` for `--verify`. After regenerating, re-hash every file into
  `fixtures/MANIFEST.sha256`.
- The reference tokenizer emits one `[UNK]` on the decomposed-Hangul probe
  (`edge:nfc_hangul_composition:match:1`); the golden pins those IDs exactly
  and lists the probe in `texts_with_reference_unk`. The zero-[UNK] gate
  applies to the 75 memories and their exact/paraphrase/cross queries.
- Semantic tests need the hash-pinned blink artifacts; place or point
  `CROW_TEST_BLINK_MODEL_DIR` at the artifact directory (contents copied
  verbatim into the private home). T5 install governance ships the same
  pinned files into installed homes. Since the R4-S1 hardening, payload
  discovery also requires strong repository identity (CHANGELOG.md next to
  adapters/), so every fake repository the suite builds plants that marker.
  The derived files are rebuilt from the
  pinned reference at authoring time (never by CTest):

  ```bat
  python scripts\gen_blink_artifacts.py ^
      --tokenizer <hash-pinned tokenizer.json> ^
      --model <hash-pinned model.safetensors> ^
      --out models\blink-multilingual-64M --verify
  ```

  `--verify` prints `0 diff(s)`, and `models/blink-multilingual-64M/blink_manifest.json`
  records the pins. The runtime never opens `tokenizer.json`. `--print-tables`
  re-measures the Unicode tables the native blink normalizer carries.

### 10.1 Historical measured status (live binary, 2026-11-28)

Frozen corpus: 75 memories (5 per language, 15 languages), pinned
`blink-multilingual-64M` artifacts, top-k 3. No floor, gate, corpus or
threshold was weakened.

| Gate | Measured | Frozen requirement | Result |
|---|---|---|---|
| `tier1.ml.exact_recall_top1_all_15_languages` | 75/75 | 5/5 per language | PASS |
| `tier3.ml.neural_admission_and_hard_negative_precision` | 39/39 | >=95%, no fabricated nonempty fallback | PASS |
| `tier3.ml.paraphrase_top3_floor_all_languages` | 8/75 (aggregate) | >=68/75 aggregate and >=4/5 per language | **RED (unmet)** |
| `tier3.ml.cross_language_top3_floor_all_languages` | 28/75 (aggregate) | >=60/75 aggregate and >=3/5 per language | **RED (unmet)** |

- The 8/75 and 28/75 aggregates are the 2026-11-28 final blind-QA
  live-binary measurements (one borderline hit better each than the previously
  recorded 7/75 and 27/75, which they supersede; verdict unchanged). The
  7/75 paraphrase figure had itself superseded the earlier 13/75 print (that
  aggregate was inconsistent with its own per-language table). Live-binary
  per-language distribution at final measurement: paraphrase en1 ko1 ja0 zh3
  tr1 hi0 es0 de0 fr1 ar0 vi0 mn1 ru0 th0 pt0; cross-language en3 ko2 ja1 zh1
  tr0 hi2 es3 de2 fr4 ar0 vi2 mn2 ru1 th3 pt2.
- The two floor tests stay red on purpose on the research surface: the pinned
  64M static encoder cannot reach the pre-registered semantic floors
  (model-class limit, VP-escalated and recorded in
  `docs/261127_0001_session_multilingual-recall/`), so the suite reports the
  shortfall rather than hiding it. Since B2/B3 they run through
  `ctest -L research`, not `ctest -L product`. The product surface adds
  `tier3.ml.paraphrase_semantic_baseline_no_regression` and
  `tier3.ml.cross_language_semantic_baseline_no_regression`, which assert only
  the measured 8/75 and 28/75 floors and print `UNMET` plus the original 68/75
  and 60/75 requirements. They do not replace or relabel the red research tests.
- Resolved former red item: `tier2.ml.install_blink_copies_pinned_artifacts_with_manifest`
  failed closed because `scripts/gen_blink_artifacts.py`'s second pass re-patched
  `models/blink-multilingual-64M/blink_manifest.json` away from the pinned
  digest (`51e7a9ed...` -> `19d90a6a...`). The on-disk digest is `19d90a6a...`
  again and the installer pin table already carries it, so the case is green in
  the 2026-11-28 R4-S1/S4/S9 verification run.
- Final perf evidence (2026-11-28 blind QA, verified-quiet host <=25% total
  CPU, 240-row vector bank, raw samples recorded): warm in-process MCP p95
  4.446 ms and 4.018 ms (<5, two consecutive runs), multilingual cold CLI
  median 15.98 ms (<25) / p95 18.52 ms (<40), English cold CLI median
  19.13 ms / p95 23.00 ms. Load disclosure: under an externally sustained
  84-100% CPU load the warm p95 breached at 5.57-9.29 ms; those contaminated
  runs were recorded and NOT treated as budget evidence (cold budgets held
  even under load: median 18.4-23.0 ms, p95 24.2-30.6 ms). The 2026-11-28
  post-R5 full-suite verification run is complete: 15/16 CTest entries pass,
  227/229 cases, and the only red tests in the 229-case suite are the two
  documented semantic floors above; the R5 recall delta (membership exemption
  + slot-space fix) is green across the targeted regressions, the 20/20
  unrelated floor and the 39/39 hard-negative precision suite. Python suite:
  494/494. The 2026-11-27 pre-multilingual numbers (15.90 / 21.87 / 2.328 ms)
  remain valid for the English-bank protocol they were taken on; the T8-cache
  unit numbers (cold 20.22 / 28.29 ms, warm p95 4.111 ms) are superseded by
  the final quiet-host run above.


---

## 11. Universal language coverage + spaceless clusters U0 unit

23 tests authored spec-blind from
`docs/261128_0002_session_universal-language-semantic/IMPLEMENTATION_PLAN.md`
(v3 amendments bind) only. No production implementation and no
architect/research reasoning was read. `phase` names the production unit
(U1..U7b) that turns each test green.

```bat
build\native_tests\crow_native_tests.exe --binary build\crow.exe --filter ".cov." -v
build\native_tests\crow_native_tests.exe --binary build\crow.exe --filter ".u5." -v
build\native_tests\crow_native_tests.exe --binary build\crow.exe --filter ".clus." -v
build\native_tests\crow_native_tests.exe --binary build\crow.exe --filter ".deep." -v
```

### 11.1 Test manifest

| Test id | Phase | Asserts |
|---|---|---|
| `tier2.cov.admin_coverage_schema_shape` | U3 | `admin --action coverage` prints exactly `crow-language-coverage/1`: `{schema,snapshot:{source_note,counts,rejected_tags},locales:[{tag,scripts,source,rung,evidence}],summary:{by_rung}}`, strict UTF-8, no path/font/host/user leaks |
| `tier2.cov.rung_vocabulary_exact` | U3 | rungs are exactly `enumerated,encodable,tokenizable,model-declared,evaluated,gate-passing`; `by_rung` reconciles with the entries; `model-declared` never displayed as supported |
| `tier2.cov.tag_and_script_caps` | U1 | tag<=64B validated BCP-47 subset (no underscore, no empty subtags, <=8 subtags so 9-script stuffing is not a tag), scripts<=64B with <=8 ISO 15924 codes (an empty scripts field is contract-legal), unique tags, rejected_tags bounded (<=64B) and disjoint from accepted tags |
| `tier2.cov.output_caps_4096_entries_1mib` | U3 | <=4096 locale entries, <=1 MiB raw output |
| `tier2.cov.fallback_source_labels_deterministic` | U1 | every entry carries an explicit bounded source label (fallback tier, case-insensitive enum), non-empty strict-UTF-8 `source_note` (no invented byte bound; the 1 MiB output cap governs), two runs byte-identical (runtime data never persisted) |
| `tier2.cov.hostile_locale_env_attacks` | U1 | 7 hostile `LANG`/`LC_ALL`/`LC_CTYPE`/`LANGUAGE` payloads (4KiB tag, path traversal, JSON breaker, CRLF, 9-script stuffing, overlong primary, RTL-override+exe bait): the well-formed admin call still exits 0, stays valid strict-UTF-8 JSON, caps hold, hostile strings never become locale tags |
| `tier2.cov.explicit_input_adapter_tag_attacks` | U1 | R3-01 falsifiable adapter: synthetic tags NLS/CLDR cannot produce (`zz-Zzzz`, `qq-Qqqq-x-adapter`) appear only with `CROW_TEST_LOCALES`, exactly those tags (exclusive fallback-tier precedence), under one shared label distinct from every baseline label, and the adapter run is diffed against a baseline run without the env var; 9 attack payloads (underscore/path/JSON/CRLF/9-script stuffing/overlong/65B/empty-subtag shapes) are each explicitly absent from `locales`; 5000 explicit tags stay inside the 4096/1MiB caps |
| `tier2.cov.rung_ceiling_requires_n200_ci` | U5 | every rung stays between its evidence floor and ceiling: R3-03 floor (any evidence => >= encodable, `token:` => >= tokenizable, empty evidence may stay `enumerated`) and the ceiling (R3-10 cumulative ladder: L(n) implies evidence for all lower rungs; `evaluated`/`gate-passing` need n>=200 para+cross cells, CI refs and the model declaration; competing cells resolve to the lower cell; n parse is bounded); evidence refs match the bounded lowercase ref grammar |
| `tier3.cov.native_cli_mcp_parity` | U3 | the coverage document is dump-identical between CLI `admin --action coverage` and MCP `crow_admin {action:"coverage"}` |
| `tier3.cov.legacy_and_unknown_action_rejected` | U3 | the **native** CLI and native MCP reject legacy/unknown spellings (`language_coverage`, `coverage-v0`, `coverage_v0`, `crow-language-coverage`) as unknown; only the exact `coverage` spelling exists. R3-05: the retired-Python CLI/MCP/admin and translated-legacy rejection of `coverage` is a Python-surface pin owned by the U3/U8 track (this harness runs no Python by policy). R3-15: the case-only variant is not asserted |
| `tier3.u5.universal_corpus_registry_gates` | U5 | schema fixture pins the 30/200/12/0/CI/diff-hash/exact-200/template-family gates; the 30-slot template is placeholders only (empty text arrays); the reusable `registry_gate_check` (R3-12: the delivered-registry wiring at U5 consumes the same function) rejects 13 mutants (13 `expect_reject` call sites): 29 languages, n=199, n=5000 (exactly n=200), L4 without CI, identical split hashes, near-duplicate leakage, model-under-eval authorship, missing license, non-distinct families, shared template family across languages, GO claimed with 11 gate-passing languages, and two R3-23 malformed registries (missing `claims` member; provenance missing `model_under_eval_authored`) that must yield named rejections, never exceptions |
| `tier3.u5.evidence_rung_ceiling_cases` | U5 | the rung-ladder validator matches all 15 pinned evidence cases in both directions (ceiling + R3-03 floor) and the fixture's `ref_grammar` string is exactly what `valid_ref_id` implements (R3-16); n=150, missing CI, single metric, gate-without-eval, missing model declaration, model-without-lower-rungs, token-without-exemplar, competing cells lower-wins and >9-digit n tails all stay capped |
| `tier3.u5.frozen_corpus_byte_identity` | 1 | frozen 15-language `corpus.json`, both golden files and `legacy_native_v15/crow.db` keep their hard-coded SHA-256 pins (independent of MANIFEST edits) |
| `tier2.deep.default_off_surface_unchanged` | U7b | `--deep` accepted with the unchanged 8 hint fields; default output byte-stable around a deep call; MCP `deep:false` equals the no-flag call |
| `tier3.deep.cli_mcp_parity` | U7b | default and deep recall results are transport-identical CLI vs MCP (`--deep` equals `deep:true`) |
| `tier3.clus.spaceless_cluster_goldens` | U4a | 21 goldens: 8 full-run spaceless scripts (Lao/Khmer/Myanmar/Mongolian/Thai/CJK/Hangul/Devanagari), 3 NFD-to-NFC cluster retrievals, 2 mark-only + 2 zero-overlap no-fabrication, 2 whitespace-run invariances, 1 Persian ZWNJ format-linked round trip, and 3 R3-02 discriminating goldens (a sub-run ending inside a base+combining cluster, a torn format-linked Cf cluster, and the intact-Cf positive control) that keep a no-op U4a red |
| `tier3.clus.ascii_spaced_bytes_invariant_across_v3` | U4a | the v2-to-v3 migration leaves ASCII/spaced-script token blobs and all vectors byte-identical and keeps their recall hints unchanged |
| `tier3.clus.v3_matrix_absent_and_v2_migrate` | U4b | absent or `"2"` migrates atomically to `"3"`; exact recall survives both |
| `tier3.clus.v3_matrix_v3_noop` | U4b | `"3"` is a byte-identical no-op (crow.db digest unchanged, zero token rewrites) |
| `tier3.clus.v3_matrix_foreign_neural_dark` | U4b | any other marker (`7`, `v9`, `2.0`) is foreign: marker preserved, stored bytes untouched, and neural reads fully dark - brain-on is uid-set equal to the `CROW_BRAIN=0` oracle (no extra rows at any similarity, R3-04) with the exact lexical hit at rank 0 |
| `tier3.clus.v3_pending_lock_fail_open` | U4b | contended write lock: hook exits 0, writes nothing, pending reads re-derive or stay dark (empty or exact rank-0 only), the next open completes the migration |
| `tier3.clus.v3_crash_never_tears_state` | U4b | killing the trigger at 1/6/20/55/120 ms leaves the version `2` or `3`; an un-flipped state has zero rewritten rows (R3-13: at least one delay must observe the un-flipped state or the test fails loudly with "no interleaving observed"); a flipped state (R3-06) carries only canonical v3 tokens, byte-compared against a canonically migrated twin home; one pass completes and a verifying pass rewrites zero bytes; exact recall keeps working |
| `tier3.clus.v3_lexical_only_fixture_native_shadow` | U4c | the checked-in lexical-only `CROW_BRAIN=0` no-model v3 fixture has `tokenizer_version=3`, zero vector rows, zero encoder identity, nonempty `tokens` per row (R3-19), and the native surface still serves it |

### 11.2 U5 corpus validator inventory (Python completion gate)

| Test | Proves |
|---|---|
| `U5ValidatorGateTests::test_u5_validator_gate_green` | runs the full tracked validator as a subprocess; nonzero exit fails pytest |
| `U5ValidatorGateTests::test_u5_validator_rejects_flipped_byte` | a valid-JSON corpus byte edit without MANIFEST re-pinning is rejected |
| `U5ValidatorGateTests::test_u5_validator_rejects_repinned_src_mutant` | a MANIFEST-consistent `src` mutation is rejected by Tatoeba-id coherence |
| `U5ValidatorGateTests::test_u5_validator_rejects_malformed_archive_digest` | a re-pinned non-hex archive digest is rejected |
| `U5ValidatorGateTests::test_u5_validator_rejects_incoherent_translation_author` | a re-pinned model-authored translation claim is rejected |
| `U5CorpusSamplingTests::test_id_symmetric_negative_targets_on_delivered_corpus` | all 24,000 cases match their deterministic above/below target |
| `U5CorpusSamplingTests::test_oversized_atom_is_excluded_not_split` | oversized bounded atoms are wholly excluded |
| `U5CorpusSamplingTests::test_frozen_oracle_baselines_are_real_and_digest_bound` | shipped id/lexical baselines re-score and match frozen digests |
| `U5CorpusSamplingTests::test_candidate_must_strictly_beat_oracle_on_both_metrics` | equality or failure on either metric yields `NO_CANDIDATE` |
| `U5CorpusSamplingTests::test_missing_oracle_baseline_fails_closed` | missing baselines raise `SelectionError` |
| `U5CorpusSamplingTests::test_stale_oracle_baseline_fails_closed` | a baseline bound to another corpus is refused |

The full validator is not a CTest test. Native `tier3.u5.*` tests validate the
registry contract and frozen legacy fixtures without invoking Python.

### 11.3 GAHS v4 corpus regeneration and validation

Authoring-time only. CTest never runs Python; the tracked pytest gate runs
`validate_u5.py` as a subprocess.

```bat
python scripts\universal_eval\build_u5_corpus.py
python scripts\universal_eval\oracle_gauntlet.py
python scripts\universal_eval\validate_u5.py
python -m pytest tests/test_recall_precision.py -q
```

The builder re-verifies both Tatoeba archive SHA-256 pins and re-extracts their
CSV members before sampling. It freezes exactly 30 languages x 200 cases x
2 metrics x 2 splits, with 15 negatives per case. GAHS v4 draws each negative
direction from a global hash order and fixes `k = hash mod 16` above / `15-k`
below the positive. Source-group atoms are claimed for every role and oversized
atoms are excluded, never split. The oracle gauntlet freezes every run and
`gauntlet_summary.json`; the selector re-scores them and refuses a candidate
that does not strictly beat the best frozen baseline on both metrics.

### 11.4 U5 fixture manifest (all pinned in `fixtures/MANIFEST.sha256`)

| File | Bytes | SHA-256 | Origin |
|---|---|---|---|
| `fixtures/universal/cluster_goldens.json` | 7149 | `92a640ae9f4eb432c6f9a1f3becf30bd5aeef8cab7eb3a682e1f8f5c296bbdf1` | behavioural goldens generated by `make_universal_fixtures.py` (21 cases incl. the 3 R3-02 discriminating goldens, deterministic) |
| `fixtures/universal/corpus_registry_schema.json` | 1441 | `6afa2dd8b76aa49814e017e5dd71eeb5d1435432c45c14410cb1682568f3e152` | machine-readable universal corpus gates (30 languages, exactly n=200 per metric cell, CI, split/leakage/template-family rules, GO claim field) |
| `fixtures/universal/authoring_template.json` | 31433 | `64042f65f2be1a77be9af3e85ab6c73c015bdead57ce95fab1c9e30e160c2be9` | deterministic 30-slot placeholder template (no fabricated language data) |
| `fixtures/universal/evidence_rung_cases.json` | 6474 | `81516fa0a225759d132ac7586ff040439b48606c5f27f838d1a9ad132a2227d9` | 15 rung ceiling+floor evidence cases (R3-03 `min_rung`) incl. n>=200+CI mutants, cumulative-ladder, lower-cell-wins and bounded-n mutants |
| `fixtures/universal/lexical_v3_home/crow.db` | 81920 | `e7b220c0973e20f03b5e78dadc30da324af2feb2cbf0115479bf3cc558b02824` | **U4c:** shared artifact the U4c Python refusal suite (`core/crow_db.py` refusing v3 native homes for reads and writes) consumes; lexical-only v3 home built by the real binary (`CROW_BRAIN=0`, `CROW_NO_MODEL=1`) under a minimal explicit environment (R3-21), then `tokenizer_version` set to `3`; shape-verified, not byte-regenerated |
| `fixtures/universal/make_universal_fixtures.py` | 24813 | `7bfcb790a4b72f0e1261d8f482f8f6c774eafdef9e92c22baa5c86feb0aa9004` | authoring-time generator/verifier (never run by CTest) |

Regeneration recipe (authoring-time only):

```bat
python native_tests\fixtures\universal\make_universal_fixtures.py ^
    --binary build\crow.exe
python native_tests\fixtures\universal\make_universal_fixtures.py --verify
```

`--verify` must print `0 diff(s)` (byte-identical regeneration of the four
JSON files plus the v3 home shape check). The v3 home is shape-verified, not
byte-regenerated: `--verify` never rebuilds that binary artifact (R3-21).
After regenerating, re-hash every file into `fixtures/MANIFEST.sha256`.

### 11.5 Contract spellings pinned by this unit

The plan leaves these unnamed; the suite pins them per the section 6 policy
(a different implementation spelling fails loudly):

| Surface | Pinned spelling |
|---|---|
| coverage admin action | CLI `admin --action coverage`, MCP `crow_admin {action:"coverage"}` |
| explicit test/operator input (fallback tier 1) | env `CROW_TEST_LOCALES`, comma-separated BCP-47 tags (`enumerate()` has no parameters); the tier has exclusive precedence when it enumerates, carries its own source label distinct from the ambient tiers, and is proven by synthetic tags NLS/CLDR cannot produce plus a baseline diff (R3-01). Exclusivity is intentional (R3-26): fallback tier 1 wins; merging tiers would contradict the plan's fallback-order sentence and requires adjudication first |
| evidence ref grammar | `[a-z0-9][a-z0-9._:-]{0,62}` lowercase ref-ids with kinds `exemplar:`, `token:`, `model:`, `eval:<para-or-cross>:n<N>`, `ci:`, `gate:pass` (normative table: `evidence_rung_cases.json`; R3-16: the fixture's `ref_grammar` string is machine-checked to equal what `valid_ref_id` implements) |
| rung ladder | cumulative (L(n) implies evidence for all lower rungs), lower rung wins conflicts (competing eval cells resolve to the lower cell), evaluated/gate-passing require n>=200 para+cross + CI + model declaration; R3-03 floor: any evidence => >= encodable, `token:` => >= tokenizable (R3-10) |
| locale entry fields | `{tag,scripts,source,rung,evidence}` (the v3 amendment supersedes the v2 `{tag,scripts,rung,evidence}` line); an empty `scripts` field is contract-legal (R3-09); `source` labels are a case-insensitive bounded enum - first character alphabetic, letters/digits/`_`/`-` only, <=32B (R3-15; intentional, R3-26) |
| typological_family | pairwise-distinct explicit structural typology-PROFILE label for diversity accounting, NOT a genetic language family (VP intent confirmed, R3-25). U5 documents each profile so diversity stays auditable; the pairwise-distinct gate is retained and never relaxed |
| deep surface | CLI `recall --deep`, MCP `crow_recall` argument `deep:true` / `deep:false` |
| counts shape | `snapshot.counts` accepts nested count objects; every leaf is a non-negative integer and population leaves reconcile with `locales`/`rejected_tags` (R3-22); `source_note` carries no invented byte bound |

### 11.6 Measured status (2026-11-28 R3 inventory, research surface)

The 2026-12-01 B2/B3 run is recorded in
`docs/261128_0002_session_universal-language-semantic/coder-report-product-gates-step5.md`.
The older R3 inventory below is retained as history; expected-red counts are
never preserved as a target:

| Filter | Tests | Green | Red | Red owners |
|---|---|---|---|---|
| `.cov.` | 10 | 1 | 9 | U1/U3/U5 (coverage action, `CROW_TEST_LOCALES`) |
| `.u5.` | 3 | 3 | 0 | fixture-driven negative controls (green by design) |
| `.deep.` | 2 | 0 | 2 | U7b (`--deep` / `deep:true`) |
| `.clus.` | 8 | 2 | 6 | U4b (`tokenizer_version` `3` flip) + U4a discriminating goldens |

Green today: `tier3.cov.legacy_and_unknown_action_rejected` (frozen native
legacy boundary), the three `tier3.u5.*` validator pins,
`tier3.clus.v3_matrix_v3_noop`, `tier3.clus.v3_lexical_only_fixture_native_shadow`.
The 17 red tests demand unimplemented contract surfaces; no assertion was
tuned to current behaviour. Two of the reds are the R3 discriminating pins
that were green before remediation and must stay red until their units land:

- `tier3.clus.spaceless_cluster_goldens` fails at
  `torn_cluster_subrun_no_match: expected no fabricated rows, got 1` - a no-op
  U4a is red by construction (R3-02).
- `tier3.clus.v3_matrix_foreign_neural_dark` fails at
  `expected on.size() == off.size(), got "2" vs "1"` - the un-gated binary
  (neural still enabled on a foreign version) is caught by the uid-set pin
  (R3-04).

Full-tier regression on the same run: `--tier selftest` 7/7, `--tier tier1`
50/50, `--tier tier2` 44 passed / 9 failed (all 9 are U0 expected reds, zero
pre-existing regressions), `--tier tier3` 48 passed / 10 failed (8 U0 expected
reds + the 2 frozen semantic floor reds of section 10.1). `tier3.fixtures.manifest_matches`
green with 16/16 pins; `tier3.u5.frozen_corpus_byte_identity` green;
`make_universal_fixtures.py --verify` prints `0 diff(s)`.

Stub falsification (the suite must be able to fail): a 10-line stub that only
prints `1.5.0` was built in `%TEMP%` and used as `--binary`. Result (authoring
run, unchanged fixture-driven split):
**20 failed / 3 passed**. The three passes are the pure fixture-validator
tests in `.u5.`, which never spawn a binary by design. The runner's own
deliberate-failure self-test (`ctest -R native_selftest_harness`) also stays
7/7 green.

Python refusal note: U4c requires the retired Python reader
(`core/crow_db.py`) to refuse v3 native homes for reads and writes, proven
with the lexical-only v3 fixture. This harness runs no Python by policy, so
that assertion lives on the Python test surface (U3/U8 track); the shared
fixture and its exact adversarial shape (nonempty `tokens` per row, R3-19) are
pinned here by `tier3.clus.v3_lexical_only_fixture_native_shadow`. The same
track owns the explicit Python `coverage`-rejection pins (R3-05).
