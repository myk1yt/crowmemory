#!/usr/bin/env python3
"""Source-membership and domain oracle gates for mixed-source U5 pools.

Owner decision C ingests a *second* corpus source (HPLT CC0 web text) alongside
the pinned Tatoeba exports. Mixing sources introduces two new leakage channels a
naive ranker could exploit without looking at content at all:

  * srcmember : which source-group / provenance a candidate sentence came from,
  * domain    : which register/domain a candidate belongs to (web / curated /
                bible / news ...).

If the positive is systematically from a different source or domain than the
negatives (or than the query), a ranker that sees only that label can pick the
positive above chance. Per the frozen-oracle discipline these two channels are
added as *content-free* oracles with a **chance-derived frozen bound**
(chance + 4 sigma binomial over the 16-id pool) and **fail-closed** selection:
if either channel exceeds its bound the mixed pool is REJECTED, never shipped.

The oracles rank the 16-id pool using ONLY the label (same-source/same-domain as
the query first, deterministic id tiebreak), then measure whether the true
positive lands in rank 1 / rank 3 more often than chance allows. On a
single-source pool every label matches so the key has no discrimination and the
oracle sits at chance (PASS). On a source/domain-correlated pool the oracle
surges past the bound and the gate fails closed (REJECT).

Self-contained and offline: no network, no corpus fixtures. Deterministic.
"""

from __future__ import annotations

import hashlib
import json
import math

POOL = 16                     # frozen 16-id pool
SIGMA_MULT = 4                # frozen "chance + 4 sigma" derivation
R1_CHANCE = 1.0 / POOL        # 0.0625
R3_CHANCE = 3.0 / POOL        # 0.1875


def _det_key(sid, salt):
    return hashlib.sha256(("%s|%s" % (salt, sid)).encode()).hexdigest()


def chance_bounds(n):
    """Chance + SIGMA_MULT*sigma binomial ceiling for rank-1 / rank-3 accuracy.

    n = number of scored cases. This matches the frozen gauntlet derivation
    ("chance + 4 sigma binomial"). n must be > 0 or the bound is fail-closed.
    """
    if n <= 0:
        return {"r1_max": 0.0, "r3_max": 0.0, "n": 0}
    def bound(p):
        sigma = math.sqrt(p * (1.0 - p) / n)
        return p + SIGMA_MULT * sigma
    return {"r1_max": bound(R1_CHANCE), "r3_max": bound(R3_CHANCE), "n": n}


def _label_rank(case, labels, field, salt):
    """Rank the 16-id pool by label match to the query, deterministic tiebreak.

    Returns the pool ordered so that candidates sharing the query's ``field``
    label come first. If the true positive preferentially shares that label it
    will be ranked above chance -> leakage.
    """
    pool = [case["pos"]] + list(case["neg"])
    q_label = labels.get(case["q"], {}).get(field)
    def sort_key(sid):
        match = 0 if labels.get(sid, {}).get(field) == q_label else 1
        return (match, _det_key(sid, salt))
    return sorted(pool, key=sort_key)


def srcmember_rank(case, labels):
    return _label_rank(case, labels, "source", "srcmember")


def domain_rank(case, labels):
    return _label_rank(case, labels, "domain", "domain")


def evaluate(cases, labels, rank_fn):
    """macro_r1 / macro_r3 = fraction of cases with the positive at rank 1 / <=3."""
    if not cases:
        return {"macro_r1": 0.0, "macro_r3": 0.0, "n": 0}
    r1 = r3 = 0
    for case in cases:
        ranked = rank_fn(case, labels)
        idx = ranked.index(case["pos"]) + 1
        if idx == 1:
            r1 += 1
        if idx <= 3:
            r3 += 1
    n = len(cases)
    return {"macro_r1": r1 / n, "macro_r3": r3 / n, "n": n}


def gate(cases, labels):
    """Fail-closed srcmember + domain oracle gate.

    Returns a verdict dict. FAIL if either channel exceeds its chance-derived
    bound. Any error (missing labels, empty cases) also fails closed.
    """
    n = len(cases)
    bounds = chance_bounds(n)
    out = {
        "schema": "crow-u5c-src-domain-gate/1",
        "pool": POOL,
        "sigma_mult": SIGMA_MULT,
        "derivation": "chance + %d sigma binomial over a %d-id pool"
                      % (SIGMA_MULT, POOL),
        "bounds": bounds,
        "oracles": {},
        "verdict": "PASS",
        "failures": [],
    }
    if n == 0:
        out["verdict"] = "FAIL"
        out["failures"].append("empty_cases")
        return out
    for name, fn in (("srcmember", srcmember_rank), ("domain", domain_rank)):
        try:
            m = evaluate(cases, labels, fn)
        except Exception as e:  # noqa: BLE001
            m = {"macro_r1": 1.0, "macro_r3": 1.0, "n": n, "error": repr(e)}
        exceeded = (m["macro_r3"] > bounds["r3_max"] or
                    m["macro_r1"] > bounds["r1_max"])
        m["r1_max"] = bounds["r1_max"]
        m["r3_max"] = bounds["r3_max"]
        m["gated"] = True
        m["status"] = "FAIL" if exceeded else "PASS"
        out["oracles"][name] = m
        if exceeded:
            out["verdict"] = "FAIL"
            out["failures"].append(
                "%s_leak macro_r1=%.4f>r1_max=%.4f or macro_r3=%.4f>r3_max=%.4f"
                % (name, m["macro_r1"], bounds["r1_max"],
                   m["macro_r3"], bounds["r3_max"]))
    return out


# ------------------------------------------------------------------ demo
def _demo():
    # single-source pool: every candidate shares the query label -> at chance.
    single = [{"q": 0, "pos": 1, "neg": list(range(2, 17))} for _ in range(200)]
    for i, c in enumerate(single):
        c["q"], c["pos"] = 1000 + 2 * i, 1000 + 2 * i + 1
        c["neg"] = [5000 + 16 * i + j for j in range(15)]
    single_labels = {}
    for c in single:
        for sid in [c["q"], c["pos"]] + c["neg"]:
            single_labels[sid] = {"source": "tatoeba", "domain": "curated"}
    g1 = gate(single, single_labels)

    # mixed-source leak: positive + query from tatoeba, negatives from hplt.
    mixed = [{"q": 0, "pos": 0, "neg": []} for _ in range(200)]
    for i, c in enumerate(mixed):
        c["q"], c["pos"] = 1000 + 2 * i, 1000 + 2 * i + 1
        c["neg"] = [5000 + 16 * i + j for j in range(15)]
    mixed_labels = {}
    for c in mixed:
        mixed_labels[c["q"]] = {"source": "tatoeba", "domain": "curated"}
        mixed_labels[c["pos"]] = {"source": "tatoeba", "domain": "curated"}
        for sid in c["neg"]:
            mixed_labels[sid] = {"source": "hplt", "domain": "web"}
    g2 = gate(mixed, mixed_labels)
    print("single-source :", g1["verdict"], g1["oracles"]["srcmember"]["status"],
          "r3=%.3f" % g1["oracles"]["srcmember"]["macro_r3"])
    print("mixed-leak    :", g2["verdict"], g2["oracles"]["srcmember"]["status"],
          "r3=%.3f" % g2["oracles"]["srcmember"]["macro_r3"])
    return g1, g2


if __name__ == "__main__":
    _demo()
