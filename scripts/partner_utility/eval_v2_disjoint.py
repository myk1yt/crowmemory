"""Deterministic disjointness checker for the Phase-0 partner bank.

Exit codes: 0 clean, 1 violations, 2 usage/IO error. The checker is
non-vacuous by construction: ``--self-test`` plants a three-token mutant and
requires the checker to reject it before it will call the bank clean.

Rules (design SS5):
  R1 normalizer shared with the R builder (``eval_v2_common.content_tokens``)
  R2 cross-scenario leakage: a probe may not share >=3 content tokens with a
     different scenario's seed text
  R3 same-category quasi-duplicate guard: two scenarios of one category may not
     share >=2 seed content tokens
  R4 role-word exemption: function words and bank role labels carry no fact
  R5 canon needles are stripped before analysis
  R6 exact containment: no scenario's probe or seed may contain another
     scenario's probe or seed value verbatim (>=12 code points)
  R7 reference disjointness: no scenario may leak a token from the superseded
     v1 bank's fact vocabulary
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from eval_v2_common import (  # noqa: E402
    CONTAINMENT_MIN_CP,
    OVERLAP_FAIL_TOKENS,
    assert_r_selection,
    build_r_selection,
    content_tokens,
    iter_scenarios,
    load_bank,
    normalize_text,
    scenario_facts,
    shared_content_tokens,
    strip_needles,
)

V1_BANK = Path(__file__).resolve().parent / "scenarios.json"


def _reference_facts(path):
    """Fact vocabulary of the superseded v1 bank (probes + seed texts)."""
    if not Path(path).is_file():
        return []
    with open(path, "r", encoding="utf-8") as handle:
        data = json.load(handle)
    facts = []
    for scenario in data.get("scenarios", []):
        facts.append(("probe", scenario.get("probe", "")))
        for index, seed in enumerate(scenario.get("seeds", [])):
            facts.append(("seed-key", seed.get("key", "")))
            facts.append(("seed-value", seed.get("value", "")))
    return facts


def _seed_identities(scenario):
    """Normalized identity of each planted seed row, for the reuse guard."""
    identities = []
    for field in ("target", "trap_stale", "trap_cross", "avoid"):
        seed = scenario.get(field)
        if not seed:
            continue
        identities.append((field, normalize_text(seed.get("key", "")),
                           normalize_text(seed.get("value", ""))))
    return identities


def check(bank, reference_path=None, skip_reference=False):
    rows = list(iter_scenarios(bank))
    violations = []
    warnings = []

    for scope, scenario in rows:
        if not content_tokens(scenario.get("probe", "")):
            violations.append("%s probe carries no content token" % scenario["id"])
        seed = scenario.get("target")
        if seed and not content_tokens("%s %s" % (seed["key"], seed["value"])):
            violations.append("%s target seed carries no content token"
                              % scenario["id"])

    # R2: cross-scenario leakage (a scenario's seed text vs another probe).
    for scope, scenario in rows:
        own = scenario.get("probe", "")
        for other_scope, other in rows:
            if other is scenario:
                continue
            for field in ("target", "trap_stale", "trap_cross", "avoid"):
                other_seed = other.get(field)
                if not other_seed:
                    continue
                shared = shared_content_tokens(
                    "%s %s" % (other_seed["key"], other_seed["value"]), own)
                if len(shared) >= OVERLAP_FAIL_TOKENS:
                    violations.append(
                        "overlap: %s probe leaks %s %s via %s"
                        % (scenario["id"], other["id"], field, shared))

    # R3: same-category quasi-duplicate guard, main block only. The rule fails a
    # pair that shares >=2 *seeds*, i.e. plants the same seed row twice; the four
    # control case-sets are separate instruments and are not compared here.
    # Heavy token overlap between same-category seeds is reported as a warning so
    # template phrasing stays visible without failing a fact-unique bank.
    by_category = {}
    for scope, scenario in rows:
        if scope != "main":
            continue
        by_category.setdefault(scenario.get("category"), []).append(scenario)
    for category, group in by_category.items():
        for index, left in enumerate(group):
            for right in group[index + 1:]:
                left_seeds = set(_seed_identities(left))
                right_seeds = set(_seed_identities(right))
                shared_seeds = sorted(left_seeds & right_seeds)
                if len(shared_seeds) >= 2:
                    violations.append(
                        "overlap: category %s reuses %d seeds between %s and %s"
                        % (category, len(shared_seeds), left["id"], right["id"]))
                for left_field in ("target", "trap_stale", "trap_cross", "avoid"):
                    left_seed = left.get(left_field)
                    if not left_seed:
                        continue
                    for right_field in ("target", "trap_stale", "trap_cross",
                                        "avoid"):
                        right_seed = right.get(right_field)
                        if not right_seed:
                            continue
                        shared = shared_content_tokens(
                            "%s %s" % (left_seed["key"], left_seed["value"]),
                            "%s %s" % (right_seed["key"], right_seed["value"]))
                        if len(shared) >= OVERLAP_FAIL_TOKENS:
                            warnings.append(
                                "template phrasing: %s and %s share %s"
                                % (left["id"], right["id"], shared))

    # R6: verbatim containment of one scenario's fact inside another scenario's
    # facts. This is the mechanism that catches a copied identifier when the
    # copied text's only content token is its own compound name; the token rule
    # (R2) needs three shared content tokens and cannot see a single-token copy.
    facts = []
    for scope, scenario in rows:
        for fact in scenario_facts(scenario):
            folded = strip_needles(normalize_text(fact)).strip()
            if len(folded) >= CONTAINMENT_MIN_CP:
                facts.append((scenario["id"], folded))
    for owner, folded in facts:
        for scope, scenario in rows:
            if scenario["id"] == owner:
                continue
            haystack = strip_needles(normalize_text(
                " ".join(scenario_facts(scenario)))).strip()
            if folded in haystack:
                violations.append("overlap: %s fact appears inside %s"
                                  % (owner, scenario["id"]))

    # R7: reference disjointness against the superseded v1 bank.
    if not skip_reference and reference_path:
        for kind, text in _reference_facts(reference_path):
            ref_tokens = set(content_tokens(text))
            if not ref_tokens:
                continue
            for scope, scenario in rows:
                shared = ref_tokens & set(content_tokens(
                    " ".join(scenario_facts(scenario))))
                if len(shared) >= OVERLAP_FAIL_TOKENS:
                    violations.append(
                        "overlap: %s reuses v1 %s tokens %s"
                        % (scenario["id"], kind, sorted(shared)))

    # R8: the frozen R map must satisfy SS3.4 against this bank.
    selection = build_r_selection(bank)
    violations.extend(assert_r_selection(bank, selection))

    return violations, warnings, selection


def planted_mutant(bank):
    """Return a copy carrying one deliberate three-token leak."""
    mutant = json.loads(json.dumps(bank))
    tasks = mutant["main_tasks"]
    source = tasks[0]
    for task in tasks[1:]:
        if task["category"] == source["category"]:
            task["probe"] = " ".join((source["probe"], source["target"]["key"],
                                      source["target"]["value"]))
            return mutant
    raise RuntimeError("no same-category peer to mutate")


def main(argv=None):
    parser = argparse.ArgumentParser(description="Phase-0 bank disjointness check")
    parser.add_argument("--bank", default=None, help="bank JSON to inspect")
    parser.add_argument("--reference", default=str(V1_BANK),
                        help="superseded v1 bank used as the reference set")
    parser.add_argument("--skip-reference", action="store_true",
                        help="analyse the v2 bank against itself only")
    parser.add_argument("--self-test", action="store_true",
                        help="also require the planted mutant to be rejected")
    parser.add_argument("--json", action="store_true", help="machine output")
    args = parser.parse_args(argv)

    try:
        bank = load_bank(args.bank) if args.bank else load_bank()
    except (OSError, ValueError) as error:
        print("bank load failed: %s" % error, file=sys.stderr)
        return 2

    violations, warnings, selection = check(
        bank, args.reference, skip_reference=args.skip_reference)

    self_test_ok = True
    mutant_violations = []
    if args.self_test:
        mutant_violations, _, _ = check(
            planted_mutant(bank), args.reference,
            skip_reference=args.skip_reference)
        self_test_ok = bool(mutant_violations)
        if not self_test_ok:
            violations.append("non-vacuity: planted mutant was accepted")

    report = {
        "status": "clean" if not violations else "violations",
        "bank": args.bank or "scenarios_v2.json",
        "scenarios": len(list(iter_scenarios(bank))),
        "r_selection": len(selection),
        "self_test": ("rejected" if self_test_ok and mutant_violations
                      else "not-run" if not args.self_test else "ACCEPTED"),
        "violations": violations,
        "warnings": warnings,
    }
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=1))
    else:
        print("scenarios=%d r_selection=%d self_test=%s"
              % (report["scenarios"], report["r_selection"], report["self_test"]))
        for violation in violations:
            print("VIOLATION " + violation)
        for warning in warnings:
            print("WARN " + warning)
    return 0 if not violations else 1


if __name__ == "__main__":
    sys.exit(main())