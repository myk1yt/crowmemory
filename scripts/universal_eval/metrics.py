#!/usr/bin/env python3
"""Statistics for the U5/U6 universal evaluation harness. Stdlib only.

Implements exactly the procedures frozen in IMPLEMENTATION_PLAN.md v3
("Computable semantic selection and statistics"):

  * Wilson score 95% interval for a single proportion. Descriptive only;
    it never decides selection or GO.
  * Recall@k over a per-query ranked list, and hard-negative precision@1.
  * Paired bootstrap over per-query hit indicators: resample queries, 10,000
    paired replicates, one-sided p-value for "candidate improvement <= 0".
  * Holm step-down across the 30 languages of one metric family at alpha=0.05.

Every function here is called by `harness.py`. There is deliberately no
standalone Recall@k helper that slices a flat list: that shape computed
"fraction of the first k queries that hit" and was removed (fix-list-8 R8-14)
because the name and the quantity disagreed and no scored path used it.
Recall is always per query, then averaged:

    recall_at(series, k) == sum(any(series[q][:k]) for q) / len(series)
"""
Z95 = 1.959963984540054
BOOTSTRAP_SEED = 0x00C0FFEE


class Lcg:
    """Explicit 64-bit LCG. Used instead of `random` so a replicate stream is
    reproducible byte-for-byte across Python builds and versions: a frozen
    evaluation number must not move because the interpreter changed."""

    def __init__(self, seed):
        self.state = seed & 0xFFFFFFFFFFFFFFFF

    def randbelow(self, n):
        self.state = (self.state * 6364136223846793005 + 1442695040888963407) \
            & 0xFFFFFFFFFFFFFFFF
        return (self.state >> 33) % n


def wilson95(hits, n, z=Z95):
    """Wilson score interval for a binomial proportion. Returns (lo, hi)."""
    if n <= 0:
        raise ValueError("wilson95 requires n>0")
    if hits < 0 or hits > n:
        raise ValueError("wilson95 requires 0<=hits<=n")
    p = hits / n
    denom = 1 + z * z / n
    centre = (p + z * z / (2 * n)) / denom
    half = (z / denom) * (p * (1 - p) / n + z * z / (4 * n * n)) ** 0.5
    return (max(0.0, centre - half), min(1.0, centre + half))


def hit_series(ranked, positive):
    """Per-position 1/0 hit indicator for one query's ranked list."""
    return [1 if tid == positive else 0 for tid in ranked]


def recall_at(series, k):
    """Mean over queries of "the positive appears within the first k ranks".

    `series` is a list of per-query hit indicator lists, all of equal length.
    A query whose list is empty is a miss, never a dropped query.
    """
    if not series:
        raise ValueError("recall_at requires >=1 query")
    return sum(1 for hits in series if any(hits[:k])) / len(series)


def precision_at1(series):
    """Fraction of queries whose first ranked id is the positive."""
    if not series:
        raise ValueError("precision_at1 requires >=1 query")
    return sum(1 for hits in series if hits[:1] == [1]) / len(series)


def paired_bootstrap_1sided(cand_hits, base_hits, n_replicates=10000,
                            seed=BOOTSTRAP_SEED, alpha=0.05):
    """Paired per-query hit indicators of equal length.

    Returns:
      p_value   : (ge+1)/(B+1) where ge counts replicates whose mean paired
                  difference is <= 0. One-sided, candidate minus baseline.
      mean_diff : observed mean paired difference.
      lb        : (1-alpha) percentile of the replicate differences.
                  Descriptive only; it is not a second gate.
      seed, n_replicates, n_queries : recorded so the number is reproducible.
    """
    n = len(cand_hits)
    if n == 0 or n != len(base_hits):
        raise ValueError("paired bootstrap needs equal nonzero lengths")
    diffs = [int(c) - int(b) for c, b in zip(cand_hits, base_hits)]
    observed = sum(diffs) / n
    rng = Lcg(seed)
    reps = []
    ge = 0
    for _ in range(n_replicates):
        total = 0
        for _ in range(n):
            total += diffs[rng.randbelow(n)]
        reps.append(total / n)
        if total <= 0:
            ge += 1
    reps.sort()
    idx = min(max(int(alpha * n_replicates), 0), n_replicates - 1)
    return {
        "p_value": (ge + 1) / (n_replicates + 1),
        "mean_diff": observed,
        "lb": reps[idx],
        "alpha": alpha,
        "n_replicates": n_replicates,
        "n_queries": n,
        "seed": seed,
    }


def holm(p_values, alpha=0.05):
    """Holm step-down. p_values: {name: p}. Returns {name: rejected}.

    The family size is the number of supplied p-values; the harness refuses
    to call this with fewer than the frozen 30 languages.
    """
    if not p_values:
        raise ValueError("holm requires >=1 p-value")
    items = sorted(p_values.items(), key=lambda kv: kv[1])
    m = len(items)
    rejected = {}
    running_max = 0.0
    for rank, (name, p) in enumerate(items):
        threshold = alpha / (m - rank)
        running_max = max(running_max, p / threshold)
        rejected[name] = running_max <= 1.0
    return rejected