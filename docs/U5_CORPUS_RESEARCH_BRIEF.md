# U5 Universal Semantic Corpus: Research Brief for an External Agent

## 1. Research objective

Find a technically sound and empirically testable way to construct Crow Memory's U5 multilingual semantic-evaluation corpus with all of the following properties:

- Exactly 30 primary languages, with the current language identities preserved.
- Four cells per language: `selection.paraphrase`, `selection.cross`, `held_out.paraphrase`, `held_out.cross`.
- Exactly 200 delivered cases in every cell, for 30 x 4 x 200 = 24,000 cases.
- Sixteen candidates per case: one positive and 15 negatives.
- Source-group-disjoint data splits, with no held-out text or source-group leakage.
- Negatives that cannot be identified through nonsemantic shortcuts such as sentence ID, sentence length, link degree, source membership, domain, position, split parity or language identity.
- No weakening of existing semantic floors, precision floors, coverage rules or oracle chance bounds.
- Reproducible generation, pinned source bytes, deterministic ordering, complete provenance and redistribution-compatible licensing.

The immediate goal is not to tune a semantic model. It is to produce a trustworthy evaluation corpus on which semantic models can be measured without learning dataset artifacts.

## 2. Why this is unresolved

The original corpus could be generated, but it was gameable. Models or trivial nonsemantic rankers could select the positive by exploiting construction artifacts. Successive repairs removed individual leaks but eventually made the corpus infeasible to generate for all 30 languages.

The current blocker is the conjunction of two requirements:

1. Rich exchangeability controls for negatives: each case attempts to match the positive's sentence-ID distance rank, length relation and link-degree relation.
2. Strict source-group claiming and disjointness across cells and splits.

For many languages, the available Tatoeba link graph does not contain enough independent co-translation groups satisfying the joint controls. One split's paraphrase cell consumes nearly all usable atoms, leaving the other split empty. Increasing the attempt budget does not fix this structural scarcity.

The current measured ceiling is 24 of 30 languages. The remaining languages are:

- `cmn` Chinese
- `ara` Arabic
- `vie` Vietnamese
- `bul` Bulgarian
- `hin` Hindi
- `ben` Bengali
- `kor` Korean
- `ind` Indonesian
- `ron` Romanian
- `yid` Yiddish
- `nob` Norwegian Bokmal

## 3. Binding constraints that must not be silently changed

### 3.1 Corpus scope

- 30 languages, not a reduced convenient subset.
- Four cells per language.
- Exactly n=200 delivered cases per cell.
- Fifteen negatives per case.
- Existing held-out discipline and disjoint global text/hub splits.
- Sealed case identifiers and corpus/model identity binding in evaluation.

### 3.2 Quality and anti-shortcut gates

- Existing semantic paraphrase and cross-language floors remain unchanged.
- Existing precision and fabrication gates remain unchanged.
- Nonsemantic oracles use frozen chance-derived rejection bounds.
- A semantic candidate must strictly beat the best frozen nonsemantic/oracle baseline on both metrics.
- Failure to fill a cell is a hard failure, never a smaller sample or omitted language.
- No post-hoc threshold changes to obtain a PASS.

### 3.3 Source-group rule from R10-02

The intended rule is source-group-level split separation: all roles related to a source group belong to one split. Hub disjointness must be recomputed from Tatoeba IDs and pinned links. Oversized connected components are excluded from eligibility rather than split.

A key research question is whether this rule is stricter than necessary for negatives, and whether a narrower rule can prevent substantive leakage without causing combinatorial exhaustion. Any amendment must be justified by leakage analysis, not convenience.

### 3.4 Provenance and licensing

New public sources require:

- Explicit text-level redistribution terms, not merely a license for database packaging.
- Stable URLs and pinned byte hashes.
- Per-row source, author/translation attribution where required, and language mapping.
- Human-authorship and near-duplicate audits.
- A recorded decision if CC-BY-SA share-alike terms propagate to generated fixtures.

Do not assume that a Hugging Face license tag clears the underlying text. Do not use gated, NC, ND, unknown-license or taken-down sources without a separate owner decision.

## 4. Corpus design and important definitions

### 4.1 Paraphrase cells

Paraphrase positives are same-language sentence pairs linked directly or through an English hub in Tatoeba. Related sentences form source-group atoms. Negatives must belong to the same language and satisfy the current anti-shortcut controls.

### 4.2 Cross-language cells

Cross positives use language-to-English hub pairs. Negatives are drawn from the English pool with ID, length and degree controls. Cross cells are generally easier to fill than paraphrase cells.

### 4.3 Atoms

An atom is a bounded connected component of same-language sentences connected through same-language or English-hub translation edges. Atoms are intended to keep paraphrase families and their related text within one split.

The generation pipeline imposes minimum atom and paraphrase-pair availability. The present implementation uses thresholds including at least 6,000 atoms and 1,600 paraphrase pairs per language under the expanded attempt budget.

### 4.4 Split reservation and claiming

Cases are reserved before negatives are delivered. When a negative is selected from an atom, the current implementation claims or marks related group members to preserve split separation. This prevents reuse but can exhaust the group supply.

The critical observed behavior is that `selection.paraphrase` may consume almost all available atoms before `held_out.paraphrase` is filled.

## 5. Measured failure history

### 5.1 Original corpus failures

Independent reviewers found:

- Cross-language panels could be solved through language identification rather than semantics. A nonsemantic language-ID baseline initially reached macro R@3 around 0.920 before corpus rebuilding.
- Global text splits and source-group splits were insufficiently disjoint.
- Sentence-ID order revealed the positive. In one earlier freeze, a descending-ID ranker scored approximately 0.9992.
- Selection could report a WINNER against an insufficient or improperly bound baseline.

These reviewer findings were reproduced and accepted. They were not false positives.

### 5.2 GAHS v4

GAHS v4 introduced deterministic above/below ID-sign balancing. This fixed a one-bit marginal distribution but not full-rank exchangeability.

The corrected real gauntlet produced 68 failures. Representative pooled R@3 values were:

- `sidclosest`: paraphrase 0.8095, cross 0.5737.
- `lenclosest`: paraphrase 0.5853, cross 0.5092.
- `lenratio`: effectively the same ranking as `lenclosest` for a fixed query.
- `degdesc`: paraphrase 0.2682, cross 0.5062.

Three independent diagnostic agents reached the same root cause:

- Linked/co-translated positives have much smaller sentence-ID distances to the query than random negatives.
- Translation lengths are correlated.
- Positives necessarily have links, while many negatives have degree zero or low degree.
- Balancing only the sign of `positive_sid - query_sid` does not balance distance, length or degree.

### 5.3 Exact-quota GAHS v5 experiment

A per-case quota design attempted to match:

- ID-distance rank/side.
- Length-window side and inside/outside relation.
- Degree-rank side.
- Existing above/below sign control.

Implementation lessons:

- Sign and ID-close quotas are geometrically entangled: all sufficiently close IDs often lie on one side of the positive.
- Greedy filling deadlocks unless scarce arms claim their quotas before abundant classes.
- Exact per-case controls create joint-cell sparsity even when one-dimensional censuses show enough candidates.
- Naive enumeration caused long runtimes and memory growth; several performance defects were fixed, but feasibility remained inadequate.

With the original surplus of 64 attempts beyond 200 deliveries, 11 consecutive languages failed and none passed in the initial v5 trial.

### 5.4 Owner-approved A path: increased surplus

The user approved increasing generation budget without weakening quality gates. The surplus was increased in measured steps to 600, allowing 800 attempts per cell for 200 deliveries.

Additional correctness fixes included:

- Claiming the scarce ID-close quota before generic filling.
- Computing alive banned-pool counts rather than double-counting already excluded atom members.
- Removing diagnostic instrumentation and preserving fail-closed behavior.

Result:

- 24 languages passed the deterministic screen.
- Chinese cross cells reached 200/200.
- Chinese `selection.paraphrase` reached 200/200.
- Chinese `held_out.paraphrase` remained at zero despite 800 attempts.
- In Chinese, approximately 4,880 atoms were available and one split's roughly 3,000 paraphrase negatives could claim essentially all usable atoms.

Conclusion: more attempts cannot overcome exclusive atom claiming. A further surplus increase is not a promising solution.

### 5.5 Owner-approved C path: supplemental public sources

Research shortlisted FLORES-200/+, WikiMatrix, HPLT, MASSIVE, Samanantar, Common Voice and others. Licensing and coverage differ by source; see the research reports.

The implementation first tried CC0 HPLT to avoid share-alike propagation. A bounded ingestion tool, source/domain oracles and seven offline tests were completed.

Measured result:

- HPLT adds monolingual web text but no translation links.
- It adds zero co-translation atoms and zero paraphrase pairs.
- Therefore it cannot close any of the 11 languages' atom deficits.
- Yiddish is absent from the tested HPLT inventory.
- Raw HPLT records are often whole web documents exceeding the sentence-length limit, so sentence segmentation would also be required for ordinary pool membership.

Conclusion: generic monolingual text supplementation does not address the binding constraint. Only new translation-linked structure or a changed group-allocation design can help.

## 6. Exact remaining gaps

All 11 remaining languages fail the atom-availability gate. Approximate atom deficits reported by the C unit are:

| Language | Atom deficit |
|---|---:|
| yid | 627 |
| cmn | 1,120 |
| ara | 1,387 |
| vie | 2,191 |
| bul | 2,390 |
| ron | 2,585 |
| hin | 3,759 |
| ind | 4,284 |
| kor | 4,566 |
| ben | 4,949 |
| nob | 4,966 |

Norwegian Bokmal also has a paraphrase-pair deficit of approximately 27 under the current reservation rules.

These numbers describe the current generator and frozen candidate inventory, not a universal property of the languages.

## 7. Primary research questions

### RQ1. Can atom exclusivity be relaxed without reintroducing leakage?

Investigate whether the same source atom may provide negatives to both splits when:

- No text string is shared across splits.
- No positive or query appears in another split.
- No translation-linked positive family crosses splits.
- Only disjoint negative sentences from the atom are used.
- Every cross-split relationship is recomputed and audited.

Define precisely which relationships cause target leakage and which only indicate topical or linguistic relatedness. Propose executable invariants and adversarial tests.

### RQ2. Can negative claiming be separated from positive/source splitting?

A possible design is:

- Assign all queries and positives to splits at source-group level.
- Allow negative-only roles to draw from disjoint members of an atom across splits.
- Never allow the same sentence, translated pair or duplicate text to serve both splits.
- Add group-level contribution limits so one large atom cannot dominate a cell.

Determine whether this preserves the original anti-leakage purpose. Compare against strict atom exclusivity using leakage oracles.

### RQ3. Is per-case exact rank matching necessary?

Current exact quotas are difficult to jointly satisfy. Investigate alternatives such as:

- Optimal matching or min-cost flow across the whole cell rather than greedy per-case filling.
- Global distributional balance with per-case feasibility checks.
- Propensity-score or Mahalanobis matching on ID distance, length and degree.
- Joint negative-set assignment across all four cells before delivery.
- Randomized assignment with deterministic seeds and whole-corpus exchangeability tests.

Any alternative must pass the existing oracles and additional unseen covariate oracles. Do not merely remove oracles that fail.

### RQ4. Can the problem be formulated as constrained bipartite matching?

Variables would represent whether candidate sentence j serves as negative k for case i. Constraints would include:

- Exactly 15 negatives per case.
- Disjoint text and forbidden atom/hub relations.
- Per-cell quotas or global balance constraints.
- Atom capacity and split assignment.
- Deterministic tie-breaking.

Assess problem size, memory and solver requirements. Prefer a standard-library or already-available implementation unless a new dependency is explicitly justified.

### RQ5. Can new parallel sources supply the missing structure?

WikiMatrix is a candidate because it supplies translation pairs, but it is CC-BY-SA 4.0. Research:

- Whether its mined pairs satisfy the human-authorship policy.
- Whether adding pair edges creates useful bounded atoms rather than giant components.
- Whether source membership/domain becomes a new shortcut, and how to balance it.
- Exact coverage for the 11 languages, especially Yiddish.
- Attribution and share-alike obligations for generated fixtures.

Other sources should be assessed at text-license level. Do not recommend a source solely because it has many sentences.

### RQ6. Can synthetic links be used honestly?

Investigate whether high-confidence translation alignment can create evaluation groups without pretending that synthetic links are human-authored. Address circularity: using a semantic model to build the benchmark can bias later model comparisons. If synthetic links are allowed, they require an independent builder, frozen version, provenance and a separate bias analysis.

### RQ7. Is the current benchmark definition itself the right research object?

Consider whether strict atom-level isolation is more appropriate for positives than for negatives, and whether a retrieval benchmark should use unrelated negatives from a controlled population rather than attempting to force every case into identical covariate ranks. The goal is semantic validity, not maximal sampler complexity.

## 8. Recommended experiment sequence

1. Freeze the current v4 and v5 experimental states separately. Do not overwrite shipped v4 fixtures.
2. Build a census of atom capacity by language, split, cell and role.
3. Prototype negative-only atom reuse with disjoint sentence membership and no positive/query crossing.
4. Run all current oracles plus source-membership, domain and group-frequency oracles.
5. Measure whether all 30 x 4 cells fill at n=200 without increasing semantic leakage.
6. If scarcity remains, prototype joint assignment/min-cost flow rather than more greedy retries.
7. Only then evaluate translation-linked supplemental sources for the remaining deficits.
8. Re-freeze all hashes and provenance, run the validator, full oracle gauntlet, full pytest and native gates.
9. Invalidate and rerun all previous U6 model measurements against the accepted corpus.

## 9. Approaches not worth repeating without new evidence

- Increasing surplus again while exclusive atom claiming remains unchanged.
- Adding monolingual HPLT documents to solve a translation-link shortage.
- Balancing only above/below sentence-ID signs.
- Removing `lenratio` or another oracle merely because it fails; de-duplicate reporting without hiding the underlying channel.
- Splitting oversized connected components to make them eligible.
- Reducing n=200 or the 30-language scope silently.
- Accepting a corpus while the oracle gauntlet fails.
- Re-pinning MANIFEST on a failed gauntlet.
- Using prior U6 model runs, which are invalid under the new corpus requirements.

## 10. Useful existing implementation assets

The current work already contains:

- Deterministic GAHS/v5 quota-walk machinery and arm censuses.
- Alive-pool indexing and fail-closed underfill behavior.
- Oracle gauntlet with PASS-gated shipping/re-pinning after the latest experiment.
- Source-membership and domain oracle prototypes with known-answer tests.
- Bounded HPLT ingestion with hashes and provenance, even though HPLT does not solve the structural problem.
- Validator, selection re-derivation, artifact digest binding and sealed-case evaluation controls.

These assets can be reused, but none constitutes an accepted 30-language corpus.

## 11. Evidence and artifact map

Primary task folder:

`docs/261128_0002_session_universal-language-semantic/`

Start with:

- `IMPLEMENTATION_PLAN.md` — binding implementation plan.
- `fix-list-10.md` — R10 findings and verbatim remediation requirements.
- `u5-sampling-pick.md` — previous selected GAHS design.
- `coder-report-u5-corpus-step5.md` — v4 implementation and 68-failure gauntlet.
- `debug-specialist-report-u5-v4-k3d1agent.md` — independent root-cause analysis.
- `debug-specialist-report-u5-v4-mimov26pro.md` — independent root-cause analysis and remedy.
- `debug-specialist-report-u5-v4-deepseekv41flash1017.md` — independent feasibility and counterfactual probes.
- `debug-specialist-report-u5-v4-remedy-k3d1agent.md` — exact-quota implementation and initial infeasibility.
- `coder-report-u5-surplus-k3d1agent.md` — owner-approved A path, 24/30 result and exact C list.
- `coder-report-u5-supplements-mimov26pro.md` — HPLT C path, zero structural improvement and source/domain tests.
- `research-report-k3d1agent.md`, `research-report-mimov26pro.md`, `research-report-glm53flash.md`, `research-report-qwen38flash.md` — external source and licensing research. These reports disagree on some source mappings and licenses; use primary sources before adoption.

Relevant code:

- `scripts/universal_eval/build_u5_corpus.py`
- `scripts/universal_eval/oracle_gauntlet.py`
- `scripts/universal_eval/validate_u5.py`
- `scripts/universal_eval/select_u6a.py`
- `scripts/universal_eval/ingest_u5_sources.py`
- `scripts/universal_eval/src_domain_oracles.py`
- `tests/test_recall_precision.py`
- `tests/test_u5c_sources.py`
- `native_tests/fixtures/universal/`

Important logs are under `scratch/`, including the A-path language tally and v5 build logs. Treat scratch as experimental evidence, never as an accepted shipped corpus.

## 12. Required research output

A useful answer should provide:

1. A precise recommended design, not a list of generic corpus names.
2. A proof or argument explaining which leakage channels it prevents.
3. A fillability analysis for all 11 blocked languages.
4. A deterministic algorithm and complexity estimate.
5. Exact changes to atom/split/negative-claiming rules, if any.
6. New adversarial oracles and tests that could falsify the design.
7. Source and licensing requirements if external data is necessary.
8. Explicit trade-offs and remaining failure modes.
9. A small executable proof of concept or pseudocode detailed enough to implement.
10. A clear statement if the constraints appear mathematically incompatible.

Do not solve the problem by weakening the benchmark, hiding a failed metric, reducing language coverage or relabeling a failed run as success.
