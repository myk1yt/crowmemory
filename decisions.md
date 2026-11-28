# decisions.md — Crow Memory engineering decision log (append-only)

## 2026-11-24 — v2.0.0 Serverless rebuild (VP-orchestrated, user full authority incl. commit/push)

1. **Adopted spec Track B (Option C) as the master strategy**: SQLite WAL core + lifecycle hooks + optional thin stdio MCP; v1.5 PyTorch/crow.bin stack kept as legacy, untouched. Rationale: user asked for "lighter than MCP server, works everywhere"; audit spec §6.1 names it the master recommendation.
2. **Delegated build via contract-first swarm**: binding CONTRACT.md pinned APIs before parallel workers; all interfaces landed without drift (only recorded deviations).
3. **i18n: 96 locales (36 baseline + 60 new), full Google Translate coverage per user request.** Contract §11 freeze later overridden for the 34 stale legacy files after the reviewer swarm confirmed requirement "key-parity" (fix-list-1 CR-7); re-keyed in a 6-agent swarm.
4. **Trust-boundary hardening (security gate)**: `prompt approve` + `purge confirm_all` gated behind human-held `CROW_ADMIN_TOKEN`; model-appended rules render only in `[Unreviewed Model Suggestions]`; false "approved via HITL" claims removed (fix-list-2 R2-1/R2-3). Fail-closed by default.
5. **NEG_DAMPEN_BY_REGISTER wired per spec** (negative polarity dampened x0.6 except bug/life_avoid) after mechanical verification that it was declared-but-unused (fix-list-1 CR-3).
6. **Perf posture**: write-time tokenization (schema v2.1 tokens column); honest measured numbers documented (in-engine warm p95 ~6ms; fresh-process engine ~15-17ms; end-to-end hook dominated by interpreter start-up). Perf regression bound set to 20ms to guard the ~41ms re-tokenization regression without flaking under host load.
7. **Deferred (user-visible)**: `.vscode/tasks.json` legacy SSE-daemon autostart left in place (v1.5 dev tooling; decide at v1.5 teardown). JSON-RPC batch array responses documented-but-not-implemented (MCP clients do not batch).
8. **Session working folder `docs/261124_0001_session_crow-v2-serverless/` intentionally NOT committed** per AGENTS.md §5 (contains worker/reviewer reports, contract, fix-lists).
9. **Committed the user's audit spec + reports/ research files** as the v2.0 design rationale trail.
10. **Known incident**: a FIX-B probe created the real `~/.crow-memory/` (empty schema, 0 rows) during testing; left in place — it is the canonical v2 install location and will be populated by the user's first real install/migration.

## 2026-11-24 — CEO rename: release renumbered 2.0.0 → 1.5.0

The CEO ordered the serverless release versioned **v1.5.0** (not 2.0.0). Every product-version reference in the repo was renamed: the 2026-11-24 CHANGELOG entry is now `[1.5.0]`, and the old 2026-09-02 MCP-server milestone is kept as `[1.5.0-mcp]` (unpublished, content preserved). The `v1.5.0` git tag will be retargeted to the serverless commit after this rename lands (orchestrator action; no git mutation here). Code constants (`SERVER_VERSION`, installer `VERSION`), adapters, docs and tests were aligned in the same pass.

## 2026-11-26 — User-requested pause of native Crow Brain work

The user requested that no further work begin after the currently active agents and asked for a frank comparison of the three builder models. No new implementation agents are to be launched during the pause. Resume state is recorded in `docs/context/context-handoff-20261126-0840.md`; Titans agent-16 remained active at the snapshot and must be reconciled before any later wiring phase.

## 2026-11-26 — Session-only builder pin

The user limited builder dispatches in this resumed session to `hopscotch/gpt-6.2-sol` only. This is session-local routing, not a `config.toml` change. The orchestrator's unauthorized global pin was reverted to the original three-entry `builder_models` list; no builder configuration change is authorized.

## 2026-11-26 — Titans unit completed, session paused

The provider credit issue was resolved and the same `agent-1` instance was resumed on the session-only builder `hopscotch/gpt-6.2-sol`. The Titans core unit completed with five reproduced defects fixed and 11/11 targeted tests passing in both AVX2 and forced-scalar builds. The user ordered an immediate pause after this unit. No integration, review, QA, documentation, or further agent work is authorized until the user resumes the session.

## 2026-11-26 — Full native completion and source-control cleanup authorized

The user removed `hopscotch/gpt-6.2-sol` and restored `builder_models = [ "Stepfun/step-5-preview", "MiMo/mimo-v2.6-flash" ]`. Normal builder round-robin resumes. The user authorized completing the entire native conversion through reviews, QA, docs, cleanup, and local commits. Session working folders remain uncommitted; no push or PR is authorized. The interrupted hopscotch Titans CLI instance cannot be resumed because its model was removed, so the same narrow unit was reassigned to Stepfun with instructions to inspect and preserve correct partial work.

## 2026-11-27 — Builder rotation and Stepfun exclusion updated

The user set `builder_models = [ "MiMo/mimo-v2.6-flash", "kimi-gw/k3.1-low" ]`; subsequent builder dispatches use that order. During final review, the user marked `Stepfun/step-5-preview` and then `alibabacloud/qwen4-max` as `[Don't use]`. No new or resumed dispatch is allowed on either alias. Incomplete or superseded Stepfun/Qwen r4 review seats are excluded; with no unused distinct-brand replacement available, r4 proceeds on MiMo and DeepSeek with the reduction disclosed.

## 2026-11-27 — Native Crow Brain v2 architectural decision records (plan-mandated ADRs)

Appended per plan binding decision: "decisions.md records the native C++ decision, float32 storage, prompt alias, neural admission semantics, real model vendoring and CLS trigger policy; only the literal EOF/echo done artifact is removed." (The artifact lines were removed in this same pass.)

1. **ADR-NATIVE-01 — 100% native C++20 single binary, zero Python.** The entire product (build, test, install, hooks, CLI, MCP server, runtime) ships as one `crow`/`crow.exe` built from C++20 sources with vendored SQLite (WAL + FTS5 + THREADSAFE=1) and nlohmann/json. Rationale: the Python serverless release still paid an interpreter boot of ~140-180 ms p95 on every hook event, and the PyTorch matrix daemon before it needed a resident server, a port and gigabytes of dependencies. Legacy Python files stay in the repository as retired oracle reference; no shipped path installs or invokes them. Consequence: hooks spawn one short-lived process per event and must stay fail-open with exit 0.
2. **ADR-F32-02 — float32 storage and math for all neural state.** Row vectors (`key_vec`/`val_vec`), centroids, Titans MLP state and synapse weights are stored and compared in float32 with a 1e-5 relative tolerance; scalar, AVX2 and NEON paths must produce identical top-k ordering. Rationale: the legacy float16 matrix engine suffered Rank-1 collapse and the Sign Inversion Paradox; float32 keeps the Hopfield energy landscape well-conditioned and cross-platform deterministic. SIMD uses /fp:precise or -ffp-contract=off.
3. **ADR-ALIAS-03 — Claude `prompt` field alias.** For the `claude` hook format, when `lastUserInput` is absent the `prompt` field is accepted as both the recall text and the SHA-256 dedup input; `lastUserInput` wins when both exist. This is an intentional, recorded deviation from a strict one-field contract, covered by tests for prompt-only, both-fields and neither.
4. **ADR-ADMIT-04 — honest additive neural admission.** Neural-only rows (activation >= 0.55 or spread >= 0.45, at most two extra rows, final = (actual_text_similarity + activation) * factors) may surface zero-lexical-overlap associations with their true sub-cutoff text similarity and confidence. No new public field and no fabricated score. `CROW_BRAIN=0` disables the whole neural layer for exact Python-oracle behavior, and polarity changes stance only, never a vector sign.
5. **ADR-MODEL-05 — vendored real Model2Vec artifact as primary encoder.** `minishlab/potion-base-8M` (256-dimensional, MIT, pinned revision bf8b056, SHA-256 recorded in third_party/README.md) is parsed natively from safetensors and mmap'd read-only; install verifies SHA-256 into models/manifest.json; a deterministic FNV-1a/splitmix64 hash projection is the documented fallback when the model is absent or corrupt. Rationale: Korean semantic quality of this artifact is measured as insufficient for assertions, so Korean tests cover UTF-8/tokenization/determinism/defined fallback only, while English association margins are artifact-specific.
6. **ADR-CLS-06 — due-based CLS trigger policy.** Automatic consolidation runs on session-start only when >= 32 new episodes exist and the last consolidation is >= 24 hours old, bounded to 200 episodes / 200 clusters / a 5 ms pre-write computation budget inside a short write transaction; `admin --action evolve` always runs the full deterministic pass. There is no scheduler and no session-end hook. Promotions go to `crow.db` registers (marked `[sleep] `), never to `system_prompt.md` without the human token.

## 2026-11-27 — Builder routing for round 4 and eligibility_delta scope

- **Builder routing:** the user set `builder_models = [ "MiMo/mimo-v2.6-flash", "kimi-gw/k3.1-low" ]` (already recorded above). During the r4 docs/security-contract fix unit, MiMo flash failed before edits; the same unit was re-dispatched fresh on `kimi-gw/k3.1-low`, preserving any correct partial work. No config change is implied beyond the user's two-entry list.
- **eligibility_delta is post-tool-only:** the hook (post-tool auto-ingest) path sets `options.eligibility_delta` and applies the sub-0.15 surprise noise gate; the explicit CLI and MCP ingest paths set only `surprise` and always store. This asymmetry is intentional per plan line: explicit ingest always stores, and only the automatic post-tool path may suppress low-surprise noise without changing its hook output or exit code. Any future shared-ingest refactor must preserve this split.


## 2026-11-27 — Native Crow Brain final gates completed

The native C++20 conversion completed final R4/R5 remediation. Independent MiMo+DeepSeek code and security swarms returned unconditional PASS, and blind QA passed the exact clean configure/build/CTest gate plus real CLI/hook/MCP/install/migrate/backup scenarios. Final evidence: 14 CTest suites, 150/150 cases, zero skips; cold recall median 15.90 ms / p95 21.87 ms; warm p95 2.328 ms; AVX2/scalar parity 188/188 bit-identical and 5/5 top-k. Thresholds were not changed. R4-C1 read-lock regression, R4-C2 explicit extension disable, recall-cache invalidation including recover/heal failure, JSON bounds, token documentation and test gaps were closed. Session report folders and build outputs remain uncommitted. Deferred owner decisions are recorded in fix-list-4.md: R3-S6, R3-S7, R4-F7 and R5-F2.


## 2026-11-27 — Workspace artifact cleanup approved

The user authorized classification, deletion, commits and .gitignore changes for source-control clutter. Recycled 22 reproducible native-session scratch directories (1096 files, 714 MB) plus untracked CTest Testing output. Preserved all non-scratch reports/contracts/fix-lists, docs/context handoff, and build/crow.exe. Added ignore rules for build/, Testing/, docs/context/ and docs/*_session_*/; ordinary documentation remains tracked. The cleanup report remains on disk under the ignored native session folder.


## 2026-11-27 — Multilingual recall overhaul (user delegated technical decisions to VP)

1. **Selected `minishlab/blink-multilingual-64M` over `potion-multilingual-128M`.** Three independent Verify seats confirmed blink's 250k WordPiece, 256 dimensions, 256 MB F32 artifact and MIT terms; potion needs a new Unigram stack and a 512 MB matrix. Selection remains subject to native token/vector parity and Crow runtime quality gates.
2. **Picked Kimi architect Option B with cross-seat amendments.** Reuse the existing Unicode-aware FTS5 `unicode61` index; only repair spaced-script tokenization and query extraction. Preserve CJK/Thai bigram routing. No custom FTS5 tokenizer or second BM25 implementation.
3. **Automatic, all-or-nothing vector-space migration.** Old and new vectors are incompatible despite equal dimensions. Non-hook paths re-encode all memories and reset space-dependent learned state in one transaction; pending/missing model states disable unsafe neural operations but preserve lexical storage/recall and hook fail-open behavior.
4. **Negative `bug`/`life_avoid` lessons are exempt from auto-supersession** at insert, merge and sleep. Negative polarity is their intended Avoid stance, not evidence that the lesson is obsolete. Other registers retain current behavior.
5. **No promise of uniform semantic scores across all natural languages.** The implementation will use generic script rules and measure at least 15 languages, including Mongolian and Vietnamese. Static mean-pooling limitations and low-resource results will be reported honestly.
6. Existing user edits in `reports/research-report.md` and `scratch/` are preserved. No commit, push, PR or installation into the real user memory home is authorized by this entry.


## 2026-11-27 — Multilingual plan audit amendments

1. **Supersedes the prior single-FTS decision.** Adversarial review proved SQLite `unicode61` mishandles combining marks. All-ASCII queries retain FTS5; non-ASCII/mixed queries use candidate-scoped BM25 over the single `crow::text` stored-token authority. Mixed channels merge by maximum.
2. **Split token and encoder migrations.** Token backfill is model-independent and runs even with `CROW_BRAIN=0` or missing/corrupt artifacts. Vector migration remains atomic and guarded across every writer.
3. **Separated lexical NFC from blink normalization.** Lexical tokens use NFC/casefold with explicit Arabic harakat and Turkish İ policies; blink follows its reference lowercase/no-accent-strip/no-NFD tokenizer exactly.
4. **Pre-registered quality floors and retained existing performance budgets.** No post-hoc waiver is assumed. The 9 pre-existing installer pytest failures are included in the install/baseline repair unit because final unconditional green is required.


## 2026-11-27 — Builder rotation updated by user

The user set `builder_models = [ "MiMo/mimo-v2.6-flash", "openscale/deepseek-v4.1-flash", "kimi-gw/k3.1-low" ]`. Future builder dispatches resolve against this live order. The already-running T0 fallback remains MiMo pro; the next round-robin builder entry is `openscale/deepseek-v4.1-flash`.

## 2026-11-27 — T2 delegated decisions (VP-ratified plan v4, executed by builder kimi-gw/k3.1-low)

- Spaceless channel candidate admission = whole-run exact match (every query bigram present in the row). Rejects the near-superset Lao/Mongolian forbids without touching the 0.35 cutoff.
- Content-term admission (>= 4 code points, not pure digits) applied to the word channel and the all-ASCII FTS admission layer; definition copied verbatim from the corpus authority validate_corpus.py content_tokens. Queries with no content terms (short words like Fuß/phở) admit on any shared term.
- Hash-tier boundary: when the shared encoder is the hash projection, anchors stay out of the ranking key and SYNAPSE diffusion seeds are restricted to content-anchored matches (or any match for content-less queries). Gates, cap, spread admission and model-tier behavior unchanged; semantic admission remains T8.
- Rationale (all three): the executable DoD pins (mixed winner, >=95% unrelated precision, cofire/zero-overlap contracts) conflict with legacy scoring/admission; the tests are the contract. Details: docs/261127_0001_session_multilingual-recall/coder-report-t2-k31low.md sections 2, 8.


## 2026-11-27 — User instruction on interrupted agents

Because server disconnects are frequent, resume the same interrupted agent and finish its unit whenever a disconnect occurs. Preserve partial output and verification evidence. Current interrupted units already have completed fallback replacements (code scan, T3 lifecycle, T5-B report); no unfinished replacement is abandoned.


## 2026-11-27 — Builder rotation reset by user

The user set `builder_models = [ "Stepfun/step-5-preview", "MiMo/mimo-v2.6-flash", "kimi-gw/k3.1-low" ]`. Future builder dispatches follow this order, starting with Stepfun. This explicit builder membership applies to implementation; routine reviewer draws still follow live hint exclusions.


## 2026-11-27 — Builder rotation updated to cheapllm

The user set `builder_models = [ "cheapllm/deepseek-v4.1-flash-1017", "MiMo/mimo-v2.6-flash", "kimi-gw/k3.1-low" ]`. The running k3.1-low cache unit continues; the next new builder dispatch starts with cheapllm.


## 2026-11-28 — Contextual-encoder remedy NO-GO and completion scope

The user delegated technical decisions to the VP and specialist agents while away. A three-seat architect swarm rejected further static/model2vec tuning as a floor-closing strategy and recommended a bounded contextual-encoder PoC. The PoC measured bge-m3, e5-small/large, mpnet, LaBSE and 256-dimension projection policies under disjoint calibration. No candidate met the frozen paraphrase, cross-language and precision gates. Best bge-m3: 60/75 paraphrase, 70/75 cross-language, 2/39 precision violations; 256-dim policies were worse, and CPU batch-1 latency was p50 148 ms / p95 332 ms. The VP rejected the native second-space/ONNX implementation and retained the existing native blink design. No corpus, threshold, gate, floor or test was weakened. Final documentation must report the live-binary paraphrase result (7/75 in the PoC rerun), cross-language 27/75 and the unmet floors explicitly. Evidence: `coder-report-contextual-poc-k31low.md`, `remedy-pick.md`.


## 2026-11-28 — Final builder rotation update

The user set `builder_models = [ "MiMo/mimo-v2.6-pro", "kimi-gw/k3.1-low" ]` for subsequent builder dispatches. The final prompt-symlink regression and any remaining implementation cleanup use this order. MiMo flash is now marked `[Don't use]` in live hints and is excluded from future draws.


## 2026-11-28 — Final runtime QA PASS accepted; semantic floors remain UNMET (distinct verdicts)

The independent final blind-QA run (`docs/261127_0001_session_multilingual-recall/blind-qa-report-final.md`, 13:05-13:45) was accepted as the completion gate for runtime/build/security quality: clean configure with the fail-closed model-hash gate, Release build 116/116, native 227/229 cases in 16/16 entries (sole red entry `native_tier3_cross_scenarios`, 42/44, failures exactly the two frozen semantic floors), Python 494/494, all nine live scenario groups pass (9/9 exact multilingual recall, 6/6 hard negatives, R5 parity replicas exact, hooks 4/4 fail-open, MCP 5/5, install manifest 11/11 + idempotent, security refusals 4/4, oversized query bounded, audit 8/8 lines, heal rollback exact). Perf on a verified-quiet host (<=25% total CPU): multilingual cold 15.98/18.52 ms, English cold 19.13/23.00 ms, warm p95 4.446/4.018 ms, all within frozen budgets; warm breaches of 5.57-9.29 ms under an external 84-100% CPU load were recorded and explicitly not certified. Two verdicts are kept distinct: runtime QA = PASS (accepted); semantic product quality = UNMET, live-measured paraphrase 8/75 and cross-language 28/75 vs frozen floors 68/75 and 60/75, reported not waived. The live aggregates supersede the previously recorded 7/75 and 27/75 (+1 borderline hit each; verdict unchanged); the two floor tests stay red by design. Documentation was reconciled to these final numbers (README, CHANGELOG, CROW_MEMORY_ARCHITECTURE, docs/PROJECT_CONTEXT, native_tests/TEST_READY, decisions.md); no threshold, floor, corpus or test was weakened. Handed to the orchestrator: a concurrent external process wrote the product's own `memory/` bank at 13:23:51 during QA (foreign OCR-project hints in recall_stats.json; crow.db and system_prompt.md stayed byte-identical); confirm single-agent ownership of `memory/`.
