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
