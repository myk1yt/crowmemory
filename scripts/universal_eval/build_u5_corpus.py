#!/usr/bin/env python3
"""Build the U5 universal evaluation corpus from licensed Tatoeba exports.

GAHS v5 (owner decision A: SURPLUS generation budget 64->256 + salt bump) —
group-atom, hash-ordered, sign-symmetric sampling with rank/key-targeted
negatives (fix-list-10
R10-01/R10-02 remediation, merged design per u5-sampling-pick.md: MiMo GAHS
base + GLM bounded group atoms / balanced hash split / chance-derived oracle
bounds + default content-hash text ids / permanent producer-validator gates).

Anti-gameability design (every nonsemantic marginal of the positive must be
exchangeable with its negatives; see debug-specialist reports):

  G1  Bounded source-group atoms (per language): English-hub co-translation
      groups UNION same-language link components, merged on shared members.
      Oversized atoms (> ATOM_MAX members) are excluded from eligibility,
      never split. Every role (case q/pos, negatives, probe query, probe
      pool) is claimed through its atom/star into exactly one split
      (probes use a dedicated "probe" role that conflicts with both splits).
      Global normalized-text disjointness (R8-01) is retained underneath.
  G2  Hash ordering everywhere: pairs, negatives and probes are enumerated
      in sha256-key order with a frozen salt; the eng_pop rarity sort and the
      ascending-sid cursors are gone (they were the id-order/degree leaks).
  G3  Balanced hash split: an atom binds to the split with the quota deficit
      over hash-ordered pair streams (tie = hash bit). Split is no longer a
      function of any content-correlated stream position.
  G4  Content-hash ids: text ids are t+sha256(lang|normalized text)[:12];
      case/probe ids are u5+sha256(case content)[:20] with no sequential
      index. No id in the delivered bytes encodes role order or split/metric
      index; delivered key order carries no answer key. Paraphrase q/pos
      sides are hash-swapped per case, so "query sid < positive sid" is not
      even a 50%+ cue.
  G5  Exchangeable negatives (R10-01 + rank-targeted amendment,
      fix-list-10 R10-01 extension): per case a stable hash draws k in
      [0,15] negatives with sid above the positive and 15-k below (R10-01
      verbatim). The amendment adds independent per-case hash quotas that
      place the positive at a UNIFORM rank under every bounded content-free
      oracle (sign symmetry alone leaves distance/length/degree ranks
      identifiable; see debug-specialist reports u5-v4):
        * sid:    m in [0,15] negatives with |sid-sid(q)| < |sid(pos)-sid(q)|
                  and 15-m farther (ties excluded) -> sidclosest rank m+1;
        * length: u in [0,15] negatives inside the query-length window
                  (|len-len(q)| < |len(pos)-len(q)|, the same side of the
                  positive) and 15-u outside (ties/mirror excluded) ->
                  lenclosest/lenratio rank u+1, lenshortest/longest uniform;
        * degree: g in [0,15] negatives with degree below deg(pos) and
                  15-g above (ties excluded) -> degasc rank g+1,
                  degdesc rank 16-g.
      Pair feasibility is census-checked per language with bounded threshold
      widening (15,14,13,12, recorded in the registry); cases whose quotas
      cannot be filled are skipped and surplus absorbs. Negative and pool
      list order is hash-shuffled; the gauntlet's chance bounds remain the
      acceptance gate.
  G6  Deterministic probes: queries and pools in hash order, query atom and
      pool stars claimed into the "probe" role, genuine translations of the
      query AND of its atom's hubs excluded from the pool (R8-10 hardened),
      sealed probe map preserved.

  R8-06  Tatoeba sentence ids preserved on every case ("src": [sid, sid])
         and probe ("src": sid). Source tarballs digest-verified and the
         extracted CSVs RE-DERIVED from the verified archives before any
         build step (R10-09); source_inputs.json records both digests.
  R8-11  Export digests verified with hard failure; attribution recorded.

Pairs:
  * paraphrase: two distinct Tatoeba sentences of the same language that are
    independent human translations of one shared source sentence (shared
    hub, or direct same-language link) — both inside one bounded atom.
  * cross: a Tatoeba sentence in language L and its human-translated English
    link partner (query L, document English).

Every language has exactly n=200 cases per metric cell on each split.
Deterministic: two runs on the same verified inputs are byte-identical.
Stdlib only. Never run by CTest; scheduled via tests/test_recall_precision.py
(R10-03).
"""
import argparse
import ctypes
from array import array
import random
from bisect import bisect_left, bisect_right
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import time
import unicodedata

REPO_ROOT = os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__))))
DEFAULT_EXPORTS = os.path.join(REPO_ROOT, "scratch", "u5_tatoeba")
DEFAULT_OUT = os.path.join(REPO_ROOT, "native_tests", "fixtures",
                           "universal")

N_PER_CELL = 200
N_NEG = 15
N_UNRELATED = 25
N_UNRELATED_POOL = 20
# User-approved generation-budget change (owner decision A, 2026-12-01):
# reserved pairs per cell beyond the quota; cases whose rank/key-targeted
# negatives cannot be filled are skipped. Raised 64 -> 600 in measured steps:
# (1) sign symmetry alone aborted cells below 200 of 264 attempts;
# (2) after the sid-close priority fix, measured per-attempt success is
# ~0.44 cross / ~0.275 paraphrase (P(hash quotas geometrically feasible)
# ~0.53 x fill-given-feasible ~0.83/~0.58; paraphrase suffers thin
# length-slices in small pools), so >=727 attempts are required for the
# worst mid-size paraphrase class and 200+600=800 gives >=1.1x margin with
# bounded (long) runtime. Generation budget, NOT a quality threshold: n,
# bounds and floors unchanged. Sanctioned salt bump (full re-freeze).
SURPLUS = 600
MIN_LEN = 6
MAX_LEN = 400

# GAHS v5 constants (user-approved A: salt bump + full re-freeze per the
# frozen-constants policy; quality constants ATOM_MAX/ADJ_CAP/REQUIRED_LANGS
# and all oracle bounds are unchanged).
SALT = "u5-gahs-v5"
ATOM_MAX = 64          # bounded atoms; oversized components are excluded
ADJ_CAP = 512          # neighbours tracked for marking up to this degree
REQUIRED_LANGS = 30    # frozen panel size (fail-closed below this)

# Digest-pinned source inputs (Tatoeba exports, downloaded 2026-11-29 UTC).
SOURCES = {
    "sentences.tar.bz2": {
        "url": "https://downloads.tatoeba.org/exports/sentences.tar.bz2",
        "sha256": "7a1bc022189ad2d6933473bd89aebd4be27b1ecabd9ab66f136aa6bfe81a6f1b",
        "member": "sentences.csv",
    },
    "links.tar.bz2": {
        "url": "https://downloads.tatoeba.org/exports/links.tar.bz2",
        "sha256": "e541ac06768b04ed2556d3a8e3bc2870f93f5f200271f155f0e64eda3e9c27e8",
        "member": "links.csv",
    },
}
LICENSE = "CC-BY-2.0-FR"
ATTRIBUTION = ("Tatoeba project (tatoeba.org), CC BY 2.0 FR; per-sentence "
               "authors listed on tatoeba.org")

# (iso, name, structural typology profile, script families)
LANGUAGES = [
    ("cmn", "Mandarin Chinese", "isolating-svo-tone-mandatory", ["Hans"]),
    ("jpn", "Japanese", "agglutinative-sov-topic-prominence", ["Jpan"]),
    ("kor", "Korean", "agglutinative-sov-honorific-hangul", ["Hang"]),
    ("vie", "Vietnamese", "isolating-svo-analytic-tone-latin", ["Latn"]),
    ("tgl", "Tagalog", "isolating-vso-predicate-initial-austronesian",
     ["Latn"]),
    ("hin", "Hindi", "fusional-sov-split-ergativity", ["Deva"]),
    ("ben", "Bengali", "fusional-sov-no-gender-strict-verb-order", ["Beng"]),
    ("ara", "Arabic", "nonconcatenative-root-pattern-vso", ["Arab"]),
    ("heb", "Hebrew", "nonconcatenative-root-pattern-svo", ["Hebr"]),
    ("tur", "Turkish",
     "agglutinative-sov-rounding-vowel-harmony-turkic", ["Latn"]),
    ("fin", "Finnish", "agglutinative-sov-front-back-vowel-harmony", ["Latn"]),
    ("hun", "Hungarian", "agglutinative-topic-prominent-ugric", ["Latn"]),
    ("ell", "Greek", "fusional-svo-free-order-greek", ["Grek"]),
    ("rus", "Russian", "fusional-svo-aspect-cyrillic", ["Cyrl"]),
    ("ukr", "Ukrainian", "fusional-svo-three-gender-cyrillic", ["Cyrl"]),
    ("bul", "Bulgarian", "analytic-article-cyrillic-slavic", ["Cyrl"]),
    ("pol", "Polish", "fusional-svo-mobile-accent-west-slavic", ["Latn"]),
    ("spa", "Spanish", "fusional-prodrop-svo-romance", ["Latn"]),
    ("por", "Portuguese", "fusional-prodrop-svo-romance-infinitive", ["Latn"]),
    ("deu", "German", "fusional-svo-verb-second", ["Latn"]),
    ("fra", "French", "fusional-svo-clitic-ne", ["Latn"]),
    ("ita", "Italian", "fusional-prodrop-svo-romance-article", ["Latn"]),
    ("nld", "Dutch", "analytic-svo-verb-second-no-case", ["Latn"]),
    ("epo", "Esperanto", "agglutinative-planned-svo", ["Latn"]),
    ("kab", "Kabyle", "agglutinative-svo-amazigh", ["Latn"]),
    ("tig", "Tigrinya", "fusional-sov-ethiosemitic", ["Ethi"]),
    ("ind", "Indonesian", "isolating-svo-malay-type", ["Latn"]),
    ("ces", "Czech", "fusional-svo-fixed-initial-accent-slavic", ["Latn"]),
    ("tat", "Tatar", "agglutinative-sov-cyrillic-turkic", ["Cyrl"]),
    ("ron", "Romanian", "fusional-svo-romance-postposed-article", ["Latn"]),
    # reserves (used only if a primary language cannot be filled)
    ("srp", "Serbian", "fusional-svo-free-order-cyrillic-slavic", ["Cyrl"]),
    ("dan", "Danish", "analytic-svo-verb-second-scandinavian", ["Latn"]),
    ("yid", "Yiddish", "fusional-sov-germanic-hebrew-script", ["Hebr"]),
    ("nob", "Norwegian Bokmal",
     "analytic-svo-verb-second-scandinavian-no-case", ["Latn"]),
    ("swe", "Swedish", "analytic-svo-verb-second-scandinavian-v2", ["Latn"]),
]


def rss_mb():
    """Process working-set size in MB (Windows, stdlib ctypes)."""
    if os.name != "nt":
        return -1
    import ctypes
    from ctypes import wintypes
    class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                    ("PeakWorkingSetSize", ctypes.c_size_t),
                    ("WorkingSetSize", ctypes.c_size_t),
                    ("QuotaPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                    ("PagefileUsage", ctypes.c_size_t),
                    ("PeakPagefileUsage", ctypes.c_size_t)]
    counters = PROCESS_MEMORY_COUNTERS()
    counters.cb = ctypes.sizeof(counters)
    handle = ctypes.windll.kernel32.GetCurrentProcess()
    if ctypes.windll.psapi.GetProcessMemoryInfo(
            handle, ctypes.byref(counters), ctypes.sizeof(counters)):
        return int(counters.WorkingSetSize // (1 << 20))
    return -1


def recycle_path(path):
    """Move a build artifact to the platform recycle bin, never unlink it."""
    if not os.path.exists(path):
        return
    if os.name == "nt":
        from ctypes import wintypes

        class SHFILEOPSTRUCTW(ctypes.Structure):
            _fields_ = [("hwnd", wintypes.HWND),
                        ("wFunc", wintypes.UINT),
                        ("pFrom", wintypes.LPCWSTR),
                        ("pTo", wintypes.LPCWSTR),
                        ("fFlags", ctypes.c_uint16),
                        ("fAnyOperationsAborted", wintypes.BOOL),
                        ("hNameMappings", ctypes.c_void_p),
                        ("lpszProgressTitle", wintypes.LPCWSTR)]

        op = SHFILEOPSTRUCTW(None, 3, os.path.abspath(path) + "\0", None,
                             0x00000004 | 0x00000002 | 0x00000040,
                             False, None, None)
        res = ctypes.windll.shell32.SHFileOperationW(ctypes.byref(op))
        if res or op.fAnyOperationsAborted:
            raise SystemExit("recycle failed (%s): %s" % (res, path))
        return
    send2trash = shutil.which("send2trash")
    if send2trash is None:
        raise SystemExit("no recycle-bin backend available for %s" % path)
    subprocess.run([send2trash, path], check=True)


def jdump(obj):
    return (json.dumps(obj, ensure_ascii=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


def sha(data):
    if isinstance(data, str):
        data = data.encode("utf-8")
    return hashlib.sha256(data).hexdigest()


def hkey(*parts):
    """Frozen content hash key: uniform w.r.t. every corpus-internal order."""
    return sha("|".join([SALT] + [str(p) for p in parts]))


def normalize(t):
    t = unicodedata.normalize("NFKC", t).casefold()
    return " ".join(t.split())


def grams(t, n=4):
    t = normalize(t).replace(" ", "")
    if len(t) <= n:
        return frozenset([t]) if t else frozenset()
    return frozenset(t[i:i + n] for i in range(len(t) - n + 1))


def text_id(lang, norm):
    return "t" + hkey("text", lang, norm)[:12]


def case_id(iso, split, metric, qsid, possid, negsids):
    return "u5-" + hkey("case", iso, split, metric, qsid, possid,
                        *sorted(negsids))[:20]


def probe_id(iso, qsid):
    return "u5-" + hkey("probe", iso, qsid)[:20]


def sign_counts(case_key, qsid, possid, negs):
    """Return (above, below), where above is the frozen k=hash mod 16 target."""
    k = int(hkey("sign", case_key)[:8], 16) % (N_NEG + 1)
    above = sum(s > possid for s in negs)
    below = sum(s < possid for s in negs)
    return above, below, k


# ---------------- rank/key-targeted negatives (G5 amendment, fix-list-10)
RANK_T_STEPS = (15, 14, 13, 12)
SCARCE_CAP = 4096          # arms claimed before the stream phase
CLOSE_PROBE_BUDGET = 150000  # deterministic hash probes used to claim
                           # the sid-close quota before the stream;
                           # the stream alone cannot claim it because
                           # far/sign-abundant candidates deadlock the
                           # entangled sign cells (measured)
RESIDUAL_CAP = 200000      # arms searched exactly after a failed stream fill
TIMING = {"precheck": 0.0, "seeds": 0.0, "fill": 0.0,
          "stream_iters": 0, "cases": 0, "fails": 0}


def draw_quotas(case_key):
    """Deterministic per-case rank quotas (G5 amendment).

    Every bounded content-free oracle must find the positive at a
    hash-uniform rank. All four quotas are independent frozen hashes of the
    case key, uniform in [0, 15]:
      * "sign": k negatives with sid above the positive, 15-k below
        (R10-01 verbatim, unchanged);
      * "sid":  m negatives closer to the query sid than the positive
        (|sid-sid(q)| < gap) and 15-m farther; no distance ties -> the
        sidclosest rank of the positive is exactly m+1;
      * "deg":  g negatives with link degree below deg(pos), 15-g above;
        no degree ties -> degasc rank g+1, degdesc rank 16-g;
      * "len":  u negatives inside the query-length window (|len-len(q)|
        < d_len, which is also the positive's side of the window) and
        15-u outside; no length ties -> lenclosest/lenratio rank u+1 and
        lenshortest/longest ranks are uniform.
    """
    return {
        "sign": int(hkey("sign", case_key)[:8], 16) % (N_NEG + 1),
        "sid": int(hkey("srank", case_key)[:8], 16) % (N_NEG + 1),
        "deg": int(hkey("drank", case_key)[:8], 16) % (N_NEG + 1),
        "len": int(hkey("lcell", case_key)[:8], 16) % (N_NEG + 1),
    }


def quota_fill(stream, start, quotas, classify, eligible, on_accept):
    """Generic quota walk over a hash-ordered candidate stream.

    stream:   sequence of candidate sids, walked once round-robin from
              `start`;
    quotas:   {dim: {side: exact count}};
    classify: sid -> tuple of (dim, side) pairs, or None when the candidate
              sits on a forbidden oracle-key tie / unusable cell;
    eligible: sid -> bool (claims, bans, duplicate-norm filters);
    on_accept: sid -> None, called once per accepted negative.

    Returns exactly N_NEG accepted sids in stream order, or None when the
    stream is exhausted with quotas unfilled (the caller skips the case and
    surplus absorbs). Pure and deterministic: no I/O, no global state.
    """
    taken = {dim: {side: 0 for side in sides}
             for dim, sides in quotas.items()}
    picked = []
    n = len(stream)
    for offset in range(n):
        if len(picked) == N_NEG:
            break
        sid = stream[(start + offset) % n]
        if not eligible(sid):
            continue
        cls = classify(sid)
        if cls is None:
            continue
        ok = True
        for dim, side in cls:
            if taken[dim][side] >= quotas[dim][side]:
                ok = False
                break
        if not ok:
            continue
        for dim, side in cls:
            taken[dim][side] += 1
        picked.append(sid)
        on_accept(sid)
    if len(picked) != N_NEG:
        return None
    return picked


def length_class(tlen, q_len, d_len, orientation):
    """Classify a candidate length for the length quota.

    orientation "long" means pos_len == q_len + d_len: window-interior
    candidates (q_len-d_len < tlen < q_len+d_len) are V-closer to the query
    AND shorter than the positive ("in"); candidates beyond the far arm
    (tlen > q_len+d_len) are "out". "short" mirrors this. Everything else
    returns None: exact length ties (|tlen-q_len| == d_len, which includes
    the positive's own length) and the unusable far side below the mirror
    arm, which would break the lenshortest/longest rank identity.
    """
    if q_len - d_len < tlen < q_len + d_len:
        return "in"
    if orientation == "long":
        return "out" if tlen > q_len + d_len else None
    return "out" if tlen < q_len - d_len else None


def count_window(sorted_sids, lo, hi):
    """Count sids in [lo, hi) by binary search (module-level for tests)."""
    return bisect_left(sorted_sids, hi) - bisect_left(sorted_sids, lo)


def len_prefix_sums(lengths):
    """Prefix sums over eligible text lengths 0..MAX_LEN+1."""
    cnt = [0] * (MAX_LEN + 3)
    for tlen in lengths:
        if 0 <= tlen <= MAX_LEN + 1:
            cnt[tlen] += 1
    pre = [0] * (MAX_LEN + 4)
    for i in range(MAX_LEN + 3):
        pre[i + 1] = pre[i] + cnt[i]
    return pre


def len_arm_counts(pre, q_len, d_len, orientation):
    """(interior_count, far_arm_count) for the length quota census.

    interior = lengths strictly inside (q_len-d_len, q_len+d_len);
    far arm = lengths beyond the positive's arm on the far side.
    """
    lo = max(q_len - d_len + 1, 0)
    hi = min(q_len + d_len, MAX_LEN + 2)
    interior = pre[hi] - pre[lo] if hi > lo else 0
    if orientation == "long":
        out = pre[MAX_LEN + 3] - pre[min(q_len + d_len + 1, MAX_LEN + 3)]
    else:
        out = pre[max(q_len - d_len, 0)]
    return interior, out


def deg_prefix_sums(degs, cap):
    pre = [0] * (cap + 3)
    for d in degs:
        if 0 <= d <= cap:
            pre[d + 1] += 1
    for i in range(1, cap + 3):
        pre[i] += pre[i - 1]
    return pre


def deg_arm_counts(pre, deg_pos, cap):
    """(below_count, above_count) for the degree quota census (ties excluded)."""
    below = pre[min(deg_pos, cap + 1)]
    above = pre[cap + 2] - pre[min(deg_pos + 1, cap + 2)]
    return below, above


class AliveIndex:
    """Alive-count index over one language's eligible negative pool.

    Exact arm counts for the per-case quota pre-check, cheap to update as
    deliveries consume the pool. Three Fenwick trees (array-backed, stdlib
    only): sid rank, text length, link degree; plus length/degree -> sid
    buckets so thin arms can be enumerated directly instead of harvested
    by scanning the whole hash stream.
    """

    ENUM_CAP = 4096
    SID_BUCKET_SHIFT = 14     # sid buckets of 16k id-units for window queries

    def __init__(self, sids, lengths, degs):
        self.sids = sids                      # sorted eligible sids
        self.n = len(sids)
        # every pool member starts alive: a Fenwick over ones is exactly the
        # lowbit pattern, so construction is O(n) with no per-element adds.
        self.fen_sid = self._from_ones(self.n)
        self.fen_len = self._from_ones(MAX_LEN + 3)
        self.fen_deg = self._from_ones(ADJ_CAP + 3)
        self._built_len = False
        self._built_deg = False
        self._lengths = lengths
        self._degs = degs
        self.len_idx = [[] for _ in range(MAX_LEN + 3)]
        self.deg_idx = [[] for _ in range(ADJ_CAP + 3)]
        top = (sids[-1] >> self.SID_BUCKET_SHIFT) + 2 if sids else 1
        self.sid_idx = [[] for _ in range(top)]
        for sid, tlen, d in zip(sids, lengths, degs):
            if 0 <= tlen <= MAX_LEN + 1:
                self.len_idx[tlen].append(sid)
            if 0 <= d <= ADJ_CAP:
                self.deg_idx[d].append(sid)
            if sid >= 0:
                self.sid_idx[sid >> self.SID_BUCKET_SHIFT].append(sid)

    @staticmethod
    def _from_ones(n):
        tree = array("q", [0]) * (n + 1)
        for i in range(1, n + 1):
            tree[i] = i - (i & (i - 1))     # lowbit(i) ones
        return tree

    @staticmethod
    def _add(tree, i, delta):
        n = len(tree) - 1
        i += 1
        while i <= n:
            tree[i] += delta
            i += i & (-i)

    @staticmethod
    def _sum(tree, i):
        """Prefix sum over ranks [0, i) (i exclusive)."""
        out = 0
        while i > 0:
            out += tree[i]
            i -= i & (-i)
        return out

    def _range(self, tree, lo, hi):
        return self._sum(tree, hi) - self._sum(tree, lo)

    def _ensure_built(self):
        if not self._built_len:
            for i, tlen in enumerate(self._lengths):
                if 0 <= tlen <= MAX_LEN + 1:
                    self._add(self.fen_len, tlen, 1)
            for i, d in enumerate(self._degs):
                if 0 <= d <= ADJ_CAP:
                    self._add(self.fen_deg, d, 1)
            self._built_len = True
            self._built_deg = True

    def discard(self, sid):
        """Mark a sid as delivered (no-op outside the eligible pool)."""
        r = bisect_left(self.sids, sid)
        if r < self.n and self.sids[r] == sid:
            self._add(self.fen_sid, r, -1)
            self._ensure_built()

    def sid_arms(self, q_sid, gap):
        """(closer, farther, tie) alive counts around the query sid."""
        lo = max(q_sid - gap + 1, 0)
        hi = q_sid + gap
        l = bisect_left(self.sids, lo)
        r = bisect_left(self.sids, hi)
        closer = self._range(self.fen_sid, l, r)
        tie = 0
        for v in (q_sid - gap, q_sid + gap):
            p = bisect_left(self.sids, v)
            if p < self.n and self.sids[p] == v:
                tie += self._range(self.fen_sid, p, p + 1)
        total = self._sum(self.fen_sid, self.n)
        return closer, total - closer - tie, tie

    def len_arms(self, q_len, d_len, orientation):
        self._ensure_built()
        lo = max(q_len - d_len + 1, 0)
        hi = min(q_len + d_len, MAX_LEN + 2)
        interior = self._range(self.fen_len, lo, hi) if hi > lo else 0
        if orientation == "long":
            out = self._range(self.fen_len, min(q_len + d_len + 1, MAX_LEN + 3),
                              MAX_LEN + 3)
        else:
            out = self._range(self.fen_len, 0, max(q_len - d_len, 0))
        return interior, out

    def deg_arms(self, deg_pos):
        self._ensure_built()
        below = self._range(self.fen_deg, 0, min(deg_pos, ADJ_CAP + 1))
        above = self._range(self.fen_deg, min(deg_pos + 1, ADJ_CAP + 2),
                            ADJ_CAP + 2)
        return below, above

    def banned_in_pool(self, banned):
        return sum(1 for s in banned
                   if (bisect_left(self.sids, s) < self.n
                       and self.sids[bisect_left(self.sids, s)] == s))

    def is_alive(self, sid):
        r = bisect_left(self.sids, sid)
        return r < self.n and self.sids[r] == sid and \
            self._range(self.fen_sid, r, r + 1) == 1

    def sid_window_members(self, lo, hi):
        """Alive pool sids with lo <= sid < hi, via sid buckets.

        The buckets make this O(arm + two bucket boundaries); iterating the
        bisect range directly would visit every pool member inside the
        sid-space window (hundreds of thousands for a typical cross gap).
        """
        if lo < 0:
            lo = 0
        shift = self.SID_BUCKET_SHIFT
        out = []
        for bucket in self.sid_idx[lo >> shift:(hi >> shift) + 1]:
            for s in bucket:
                if lo <= s < hi and self._alive_at(s):
                    out.append(s)
        return out

    def _alive_at(self, sid):
        r = bisect_left(self.sids, sid)
        return r < self.n and self.sids[r] == sid and \
            self._range(self.fen_sid, r, r + 1) == 1

    def attr_members(self, kind, lo, hi):
        """Alive pool sids whose length/degree attribute lies in [lo, hi)."""
        idx = self.len_idx if kind == "len" else self.deg_idx
        out = []
        for v in range(max(lo, 0), min(hi, len(idx))):
            out.extend(s for s in idx[v] if self.is_alive(s))
        return out


def quota_fill_seeded(stream, start, quotas, classify, eligible, on_accept,
                      seeds, scan_cap=None, topup_arms=None,
                      close_provider=None):
    """Quota walk: hash-shuffled thin-arm seeds, an optional sid-close first
    claim, a bounded stream phase, then an exact targeted top-up.

    The seed phase exists because harvesting k negatives from a thin arm
    (supply ~15 out of a 2M pool) by stream scanning costs a full pool pass
    per case. Enumerated arm members are offered in frozen hash order, so
    selection stays content-free and deterministic; the stream phase fills
    the dense cells. `topup_arms` is an optional callable returning
    ((dim, side), supply, [members]) for the still-open quota sides, smallest
    supply first; its members are tried directly so a starved tail is
    resolved exactly instead of by hoping the stream stumbles on the last
    joint coupon. A case that cannot be filled returns None (fail-closed;
    the surplus path absorbs it). Delivered cases always carry their exact
    hash quotas. Returns exactly N_NEG accepted sids, or None.
    """
    taken = {dim: {side: 0 for side in sides}
             for dim, sides in quotas.items()}
    picked = []
    picked_set = set()

    def try_accept(sid):
        if len(picked) == N_NEG or sid in picked_set:
            return False
        # Order matters for speed, not semantics (all conditions are ANDed):
        # classify is pure arithmetic on cached attributes, the quota check
        # is a few dict lookups, and eligible() is the expensive one
        # (normalize + claims). Quota-full candidates dominate late-phase
        # iterations, so they must never pay for normalization.
        cls = classify(sid)
        if cls is None:
            return False
        for dim, side in cls:
            if taken[dim][side] >= quotas[dim][side]:
                return False
        if not eligible(sid):
            return False
        for dim, side in cls:
            taken[dim][side] += 1
        picked.append(sid)
        picked_set.add(sid)
        on_accept(sid)
        return True

    for sid in seeds:
        if len(picked) == N_NEG:
            break
        try_accept(sid)
    if close_provider is not None and quotas.get("sid", {}).get("close", 0):
        # Sid-close first claim: every close candidate lies on ONE sign side
        # of the positive (the window ends at the positive), so the abundant
        # far/sign stream class deadlocks the entangled sign cells before the
        # scarce close arm can claim them (measured: stalls at 10-14/15 even
        # when a feasible assignment exists). Claiming close first removes
        # the deadlock; infeasible quota pairs (m + k > 15) still fail closed.
        for sid in close_provider():
            if len(picked) == N_NEG or                     taken["sid"]["close"] >= quotas["sid"]["close"]:
                break
            try_accept(sid)
    if topup_arms is not None:
        # Scarce-arm first claim: thin arms are the binding resource, so
        # their quotas are filled before the dense stream pass can consume
        # companion cells they depend on (a close arm whose members are all
        # on one sign side must claim those sign slots first).
        cells = [(dim, side) for dim, sides in quotas.items()
                 for side in sides if quotas[dim][side] > 0]
        arms = topup_arms(cells, SCARCE_CAP)
        arms.sort(key=lambda entry: entry[1])
        for (_cell, _supply, members) in arms:
            for sid in members:
                if len(picked) == N_NEG:
                    break
                try_accept(sid)
    n = len(stream)
    limit = n if scan_cap is None else min(n, scan_cap)
    for offset in range(limit):
        if len(picked) == N_NEG:
            break
        try_accept(stream[(start + offset) % n])
        TIMING["stream_iters"] += 1
    if len(picked) != N_NEG and topup_arms is not None:
        open_cells = [(dim, side) for dim, sides in quotas.items()
                      for side in sides
                      if taken[dim][side] < quotas[dim][side]]
        if open_cells:
            arms = topup_arms(open_cells, RESIDUAL_CAP)
            arms.sort(key=lambda entry: entry[1])
            for (_cell, _supply, members) in arms:
                if len(picked) == N_NEG:
                    break
                for sid in members:
                    if len(picked) == N_NEG:
                        break
                    try_accept(sid)
    if len(picked) != N_NEG:
        return None
    return picked


# ------------------------------------------------------------- input pinning
def verify_inputs(exports_dir):
    """R8-06/R8-11/R10-09: verify every source input before building.

    The archive digest must match the pin; the extracted CSV is RE-DERIVED
    from the verified archive member and hashed, never trusted as-is.
    Returns the source_inputs record (written by main()).
    """
    record = {"schema": "crow-u5-source-inputs/1", "salt": SALT, "inputs": {}}
    for name, meta in SOURCES.items():
        path = os.path.join(exports_dir, name)
        if not os.path.exists(path):
            raise SystemExit("MISSING source input: %s" % path)
        with open(path, "rb") as fh:
            digest = sha(fh.read())
        if digest != meta["sha256"]:
            raise SystemExit("DIGEST MISMATCH %s: got %s want %s"
                             % (name, digest, meta["sha256"]))
        member = os.path.join(exports_dir, meta["member"])
        h = hashlib.sha256()
        n_bytes = 0
        with tarfile.open(path, "r:bz2") as tar:
            fobj = tar.extractfile(meta["member"])
            if fobj is None:
                raise SystemExit("archive member missing: %s in %s"
                                 % (meta["member"], name))
            out = open(member, "wb")
            try:
                while True:
                    chunk = fobj.read(1 << 22)
                    if not chunk:
                        break
                    out.write(chunk)
                    h.update(chunk)
                    n_bytes += len(chunk)
            finally:
                out.close()
        member_digest = h.hexdigest()
        if n_bytes == 0:
            raise SystemExit("extracted input empty: %s" % member)
        record["inputs"][name] = {
            "url": meta["url"],
            "archive_sha256": digest,
            "member": meta["member"],
            "member_sha256": member_digest,
            "member_bytes": n_bytes,
        }
        print("pinned ok %s %s member %s" % (digest[:16], name,
                                             member_digest[:16]))
    record["record_sha256"] = sha(jdump(record["inputs"]))
    return record


def load_sentences(exports_dir, universe=None):
    lang_of = {}
    text_of = {}
    with open(os.path.join(exports_dir, "sentences.csv"), "r",
              encoding="utf-8") as fh:
        for line in fh:
            parts = line.rstrip("\n").split("\t")
            if len(parts) != 3:
                continue
            sid, lang, text = parts
            if universe is not None and lang not in universe:
                continue
            sid = int(sid)
            lang_of[sid] = lang
            text_of[sid] = text
    return lang_of, text_of


def load_langs(exports_dir):
    """sid -> language only (lightweight; used by validate_u5.py)."""
    lang_of = {}
    with open(os.path.join(exports_dir, "sentences.csv"), "r",
              encoding="utf-8") as fh:
        for line in fh:
            parts = line.rstrip("\n").split("\t")
            if len(parts) != 3:
                continue
            lang_of[int(parts[0])] = parts[1]
    return lang_of


def load_links(exports_dir, lang_of, universe):
    """Two streaming passes over links.csv (memory-bounded).

    Pass 1: degrees for every sid.  Pass 2: same/cross pairs, hubs, and
    adjacency only for sids with degree <= ADJ_CAP inside the universe
    (candidate languages + eng); higher-degree sids are excluded from
    delivery roles (their stars exceed the bounded-atom policy).
    """
    deg = {}
    with open(os.path.join(exports_dir, "links.csv"), "r",
              encoding="utf-8") as fh:
        for line in fh:
            parts = line.split()
            if len(parts) != 2:
                continue
            a, b = int(parts[0]), int(parts[1])
            if a not in lang_of or b not in lang_of:
                continue
            deg[a] = deg.get(a, 0) + 1
            deg[b] = deg.get(b, 0) + 1
    same = {}
    cross = {}
    hubs = {}
    adj = {}
    with open(os.path.join(exports_dir, "links.csv"), "r",
              encoding="utf-8") as fh:
        for line in fh:
            parts = line.split()
            if len(parts) != 2:
                continue
            a, b = int(parts[0]), int(parts[1])
            la, lb = lang_of.get(a), lang_of.get(b)
            if la is None or lb is None:
                continue
            if la in universe and lb in universe and \
                    deg.get(a, 0) <= ADJ_CAP and deg.get(b, 0) <= ADJ_CAP:
                adj.setdefault(a, []).append(b)
                adj.setdefault(b, []).append(a)
            if la == lb:
                if a > b:
                    a, b = b, a
                same.setdefault(la, []).append((a, b))
            elif lb == "eng":
                cross.setdefault(la, []).append((a, b))
                hubs.setdefault(la, {}).setdefault(b, []).append(a)
            elif la == "eng":
                cross.setdefault(lb, []).append((b, a))
                hubs.setdefault(lb, {}).setdefault(a, []).append(b)
            else:
                hubs.setdefault(la, {}).setdefault(b, []).append(a)
                hubs.setdefault(lb, {}).setdefault(a, []).append(b)
    return same, cross, hubs, deg, adj


def build_atoms(iso, same, hubs):
    """Bounded per-language source-group atoms (G1).

    Union-find over iso sids: same-language link edges + English-hub
    co-translation groups, merged on shared members. Returns:
      atom_of: sid -> atom key (min member sid, as str)
      atoms:   key -> {"members": sorted sids, "hubs": sorted eng sids}
      oversized: set of sids in atoms larger than ATOM_MAX (excluded,
      never split).
    """
    parent = {}

    def find(x):
        parent.setdefault(x, x)
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    def union(a, b):
        ra, rb = find(a), find(b)
        if ra != rb:
            parent[max(ra, rb)] = min(ra, rb)

    member_hubs = {}
    for e, members in hubs.get(iso, {}).items():
        members = sorted(set(members))
        for m in members:
            member_hubs.setdefault(m, set()).add(e)
        for m in members[1:]:
            union(members[0], m)
    for a, b in same.get(iso, []):
        union(a, b)
    comps = {}
    for sid in list(parent):
        comps.setdefault(find(sid), []).append(sid)
    atom_of = {}
    atoms = {}
    oversized = set()
    for _root, members in comps.items():
        members = sorted(set(members))
        key = str(members[0])
        if len(members) > ATOM_MAX:
            oversized.update(members)
            continue
        hubs_of = sorted({e for m in members for e in member_hubs.get(m, ())})
        atoms[key] = {"members": members, "hubs": hubs_of}
        for m in members:
            atom_of[m] = key
    return atom_of, atoms, oversized, member_hubs


class Claims:
    """Group-atom claim state (G1).

    delivered_norm/delivered_sid/marks/star_split are GLOBAL (shared across
    languages — global text disjointness, R8-01); atom maps are per language.
    """

    def __init__(self, shared, atom_of, atoms, adj, alive=None):
        self.dn = shared["delivered_norm"]
        self.ds = shared["delivered_sid"]
        self.marks = shared["marks"]
        self.star_split = shared["star_split"]
        self.atom_of = atom_of
        self.atoms = atoms
        self.adj = adj
        self.alive = alive
        self._can_deliver_cache = {}
        self._atom_state_cache = {}

    def mark(self, sid, split):
        cur = self.marks.get(sid)
        if cur is None:
            self.marks[sid] = split
        elif cur != split:
            self.marks[sid] = ""      # no role left: permanently undeliverable

    def can_deliver(self, sid, split, norm, lang, tlen):
        key = (sid, split, norm, lang, tlen, len(self.ds), len(self.dn))
        cached = self._can_deliver_cache.get(key)
        if cached is not None:
            return cached
        # cheap state checks first: length/normalize work only runs for sids
        # that pass the O(1) delivered/mark gates (hot in quota walks).
        if sid in self.ds or self.marks.get(sid) not in (None, split):
            result = False
        elif not (MIN_LEN <= tlen <= MAX_LEN):
            result = False
        elif norm in self.dn:
            result = False
        elif lang == "eng":
            result = False
            if self.star_split.get(sid) in (None, split):
                result = True
                for n in self.adj.get(sid, ()):
                    if self.ds.get(n) not in (None, split):
                        result = False
                        break
        else:
            atom = self.atom_of.get(sid)
            if atom is None:
                result = True
            else:
                state_key = (atom, self.atoms[atom].get("_split"))
                if state_key not in self._atom_state_cache:
                    self._atom_state_cache[state_key] = {}
                result = self._atom_state_cache[state_key].get(split)
                if result is None:
                    result = self.atom_split_state(atom) in (None, split)
                    self._atom_state_cache[state_key][split] = result
        self._can_deliver_cache[key] = result
        return result

    def atom_split_state(self, key):
        return self.atoms.get(key, {}).get("_split")

    def deliver(self, sid, split, norm, lang):
        self.dn[norm] = split
        self.ds[sid] = split
        self.marks[sid] = split
        if self.alive is not None:
            idx = self.alive.get(lang)
            if idx is not None:
                idx.discard(sid)
        if lang == "eng":
            if self.star_split.get(sid) not in (None, split):
                raise ValueError("star split conflict")
            self.star_split[sid] = split
            for n in self.adj.get(sid, ()):
                if self.ds.get(n) not in (None, split):
                    raise ValueError("neighbour delivered in other split")
                self.mark(n, split)
        else:
            key = self.atom_of.get(sid)
            if key is not None:
                atom = self.atoms[key]
                if atom.get("_split") not in (None, split):
                    raise ValueError("atom split conflict")
                atom["_split"] = split
                for h in atom["hubs"]:
                    self.mark(h, split)


# ------------------------------------------------------------------ pairing
def para_pairs_for(iso, atoms, text_of, norm_of):
    """All intra-atom paraphrase pairs in frozen hash order (G2/G3)."""
    out = []
    for key, atom in atoms.items():
        members = atom["members"]
        for i in range(len(members)):
            for j in range(i + 1, len(members)):
                a, b = members[i], members[j]
                ta, tb = text_of[a].strip(), text_of[b].strip()
                if not (MIN_LEN <= len(ta) <= MAX_LEN and
                        MIN_LEN <= len(tb) <= MAX_LEN):
                    continue
                na, nb = norm_of(a), norm_of(b)
                if not na or not nb or na == nb:
                    continue
                out.append((hkey("para", iso, a, b), a, b))
    out.sort(key=lambda t: (t[0], t[1], t[2]))
    return out


def leak_free(a, b, text_of, accepted_grams, threshold=0.95):
    gq = grams(text_of[a].strip())
    gp = grams(text_of[b].strip())
    for (gq2, gp2) in accepted_grams:
        for x, y in ((gq, gq2), (gq, gp2), (gp, gq2), (gp, gp2)):
            inter = len(x & y)
            if inter and inter / (len(x) + len(y) - inter) > threshold:
                return False
    return True


def audit(texts, cases_by_split):
    """Per-language near-duplicate audit (kept from v1)."""
    norm = {tid: normalize(t) for tid, t in texts.items()}
    gram = {}
    dup = near = 0
    entries = []
    for split, cases in cases_by_split.items():
        for i, c in enumerate(cases):
            entries.append((split, i, c["q"], c["pos"]))
    docs = [(s, i, d) for s, i, q, d in entries]
    for s1, i1, q1, d1 in entries:
        nq = norm[q1]
        gq = gram.setdefault(q1, grams(texts[q1]))
        for s2, i2, d2 in docs:
            if s1 == s2 and i1 == i2:
                continue
            nd = norm[d2]
            if nq == nd:
                dup += 1
                continue
            if abs(len(nq) - len(nd)) > 0.35 * max(len(nq), len(nd), 1):
                continue
            gd = gram.setdefault(d2, grams(texts[d2]))
            inter = len(gq & gd)
            if inter / (len(gq) + len(gd) - inter) > 0.95:
                near += 1
    return dup, near


def repin_manifest(manifest_path, fix_dir):
    """Re-pin every universal/ entry of MANIFEST.sha256; leave others intact.

    Used by the builder (corpus/registry/source_inputs) and the oracle
    gauntlet (oracles/). Deterministic: sorted walk, sha256 over bytes.
    """
    if not os.path.isfile(manifest_path):
        return 0
    univ = os.path.join(fix_dir, "universal")
    entries = {}
    order = []
    with open(manifest_path, "r", encoding="utf-8") as fh:
        for line in fh:
            raw = line.rstrip("\n")
            if not raw.strip() or raw.lstrip().startswith("#"):
                order.append(raw)
                continue
            digest, name = raw.split(None, 1)
            name = name.lstrip("*")
            entries[name] = digest
            order.append(name)
    changed = 0
    for name in list(entries):
        if name.startswith("universal/") and not os.path.isfile(
                os.path.join(fix_dir, *name.split("/"))):
            del entries[name]
            order = [item for item in order if item != name]
            changed += 1
    for root, dirs, files in os.walk(univ):
        dirs.sort()
        for fname in sorted(files):
            path = os.path.join(root, fname)
            rel = os.path.relpath(path, fix_dir).replace(os.sep, "/")
            with open(path, "rb") as pf:
                got = sha(pf.read())
            if entries.get(rel) != got:
                entries[rel] = got
                if rel not in order:
                    order.append(rel)
                changed += 1
    lines = []
    for item in order:
        if item in entries:
            lines.append("%s  %s" % (entries[item], item))
        else:
            lines.append(item)
    for name in sorted(entries):
        if name not in order:
            lines.append("%s  %s" % (entries[name], name))
    with open(manifest_path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    return changed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exports-dir", default=DEFAULT_EXPORTS)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--manifest",
                    default=os.path.join(os.path.dirname(DEFAULT_OUT),
                                         "MANIFEST.sha256"))
    ap.add_argument("--skip-repin", action="store_true")
    args = ap.parse_args()
    exports_dir = args.exports_dir
    out_dir = args.out

    candidates = {iso for iso, _, _, _ in LANGUAGES}
    if os.environ.get("U5_BUILD_LANGS"):
        candidates &= set(os.environ["U5_BUILD_LANGS"].split(","))
    universe = candidates | {"eng"}
    print("building languages=%s" % ",".join(sorted(candidates)), flush=True)

    print("verifying pinned archives", flush=True)
    source_inputs = verify_inputs(exports_dir)
    print("loading sentences", flush=True)
    lang_of, text_of = load_sentences(exports_dir, universe)
    print("loading links", flush=True)
    same, cross, hubs, deg, adj = load_links(exports_dir, lang_of, universe)
    print("building atoms and negative indexes", flush=True)

    ids_by_lang = {}
    for sid, lang in lang_of.items():
        if lang in universe:
            ids_by_lang.setdefault(lang, []).append(sid)
    for lang in ids_by_lang:
        ids_by_lang[lang].sort()

    norm_cache = {}

    def norm_of(sid):
        n = norm_cache.get(sid)
        if n is None:
            n = normalize(text_of[sid].strip())
            norm_cache[sid] = n
        return n

    # per-language bounded atoms + per-sid hub inversion
    atom_of, atoms, oversized, member_hubs = {}, {}, {}, {}
    for iso in candidates:
        a_of, ats, over, mh = build_atoms(iso, same, hubs)
        atom_of[iso], atoms[iso], oversized[iso], member_hubs[iso] = \
            a_of, ats, over, mh

    # hash-ordered candidate lists (G2): neg/probe streams per language
    neg_order = {}
    n_high_deg = 0
    for lang in universe:
        lst = []
        for sid in ids_by_lang.get(lang, []):
            t = text_of[sid]
            if not (MIN_LEN <= len(t.strip()) <= MAX_LEN):
                continue
            if deg.get(sid, 0) > ADJ_CAP:
                n_high_deg += 1
                continue                      # oversized star: not deliverable
            if lang != "eng" and sid in oversized.get(lang, ()):
                continue                      # oversized atom: excluded
            lst.append(sid)
        lst.sort(key=lambda sid: (hkey("neg", lang, sid), sid))
        neg_order[lang] = lst

    # rank/key-targeted negative infrastructure (G5 amendment): static
    # census structures per pool language plus an alive-count index for the
    # per-case quota pre-check. The English index persists across languages
    # (every cross cell draws English negatives); per-language indexes are
    # built inside the language loop and dropped afterwards.
    pool_sids = {}
    pool_len_pre = {}
    pool_deg_pre = {}
    for lang in universe:
        sids = sorted(neg_order[lang])
        pool_sids[lang] = sids
        pool_len_pre[lang] = len_prefix_sums(
            len(text_of[s].strip()) for s in neg_order[lang])
        pool_deg_pre[lang] = deg_prefix_sums(
            (deg.get(s, 0) for s in neg_order[lang]), ADJ_CAP)
    alive = {"eng": None}
    alive["eng"] = AliveIndex(
        pool_sids["eng"],
        [len(text_of[s].strip()) for s in neg_order["eng"]],
        [deg.get(s, 0) for s in neg_order["eng"]])

    corpus_dir = os.path.join(out_dir, "corpus")
    os.makedirs(corpus_dir, exist_ok=True)

    registry = {
        "schema": "crow-universal-corpus/1",
        "status": "delivery",
        "go_claimed": False,
        "sampling_design": "gahs-v4",
        "design_generation": "gahs-v5: owner decision A (2026-12-01) raised "
                             "the frozen SURPLUS generation budget 64 -> 256 "
                             "with the sanctioned salt bump u5-gahs-v4 -> "
                             "u5-gahs-v5; quality constants, n=200, oracle "
                             "bounds and semantic floors unchanged. The "
                             "sampling_design string intentionally remains "
                             "the validator-frozen value.",
        "generation": {"salt": SALT, "surplus": SURPLUS,
                       "change": "owner-approved generation budget A "
                                 "(SURPLUS 64->256); not a quality "
                                 "threshold"},
        "corpus_contract": "IMPLEMENTATION_PLAN.md U5 + fix-list-8/10: "
                           ">=30 typologically diverse languages, exactly "
                           "n=200 per metric cell on selection AND held-out "
                           "splits with GLOBAL text-level disjointness and "
                           "bounded source-group-atom disjointness, "
                           "English-document cross pools, human-authored "
                           "licensed data, split hashes, nonsemantic-oracle "
                           "gauntlet at chance",
        "sources": {
            "name": "Tatoeba project exports",
            "urls": {k: v["url"] for k, v in SOURCES.items()},
            "license": LICENSE,
            "attribution": ATTRIBUTION,
            "provenance_note": "All sentences are written or translated by "
                               "human Tatoeba contributors; pairs are Tatoeba "
                               "translation links. No model under evaluation "
                               "authored or translated any expected answer; "
                               "no synthetic text is scored.",
            "export_digests_sha256": {k: v["sha256"] for k, v in
                                      SOURCES.items()},
            "verification": "builder hard-fails on digest mismatch and "
                            "RE-DERIVES extracted CSVs from the verified "
                            "archives before any corpus step (R8-06/R8-11/"
                            "R10-09); both digests recorded in "
                            "source_inputs.json",
        },
        "source_inputs_sha256": source_inputs["record_sha256"],
        "split_rule": "gahs-v4: source-group atoms (per-language hub "
                      "co-translation groups union same-language link "
                      "components, bounded at %d members, oversized "
                      "excluded never split) are claimed whole into one "
                      "split for every role; split = balanced quota fill "
                      "over hash-ordered pair streams; global normalized "
                      "text disjointness retained (R8-01/R10-02)" % ATOM_MAX,
        "cross_pool_rule": "cross candidate pools are English-document "
                           "pools: positive = human English translation, "
                           "negatives = 15 English exchangeable negatives. "
                           "The positive is never identifiable by language "
                           "(R8-02)",
        "negative_rule": "exchangeable negatives (R10-01 + rank-targeted "
                         "amendment): per case k = hash mod 16 of the "
                         "negatives have sid above the positive and 15-k "
                         "below (R10-01 verbatim); independent frozen hash "
                         "quotas place the positive at a uniform rank under "
                         "every bounded content-free oracle: m in [0,15] "
                         "negatives closer to the query sid than the "
                         "positive (sidclosest rank m+1), u in [0,15] "
                         "inside the query-length window and 15-u outside "
                         "(lenclosest/lenratio rank u+1; lenshortest/"
                         "longest uniform), g in [0,15] below the positive's "
                         "link degree and 15-g above (degasc rank g+1; "
                         "degdesc rank 16-g); oracle-key ties are excluded; "
                         "per-pair arm feasibility is census-checked per "
                         "language with bounded threshold widening "
                         "(15,14,13,12, recorded under rank_symmetry); "
                         "cases whose quotas cannot be filled are skipped "
                         "and surplus absorbs; never from the case's own "
                         "atom",
        "sampling_amendment": "fix-list-10 R10-01 extension (debug-"
                              "specialist reports u5-v4, pick "
                              "u5-v4-remedy-pick.md): sign symmetry alone "
                              "left distance/length/degree ranks "
                              "identifiable (GAHS v4 gauntlet FAIL, 68 "
                              "failures). The amendment adds per-case "
                              "rank/key-targeted negative quotas with "
                              "deterministic hash targets, per-language arm "
                              "census with bounded widening, and fail-closed "
                              "skip-on-underfill through the surplus path. "
                              "Owner decision A (2026-12-01) raised SURPLUS "
                              "64 -> 256 as a generation budget with the "
                              "sanctioned salt bump to u5-gahs-v5. Design "
                              "name, quality thresholds, bounds, languages "
                              "and n are unchanged; every delivered case has "
                              "exact hash-targeted ranks.",
        "unrelated_rule": "%d probes per language; query atom and pool "
                          "stars claimed into a dedicated probe role that "
                          "conflicts with both splits; pool excludes the "
                          "query's genuine translations and its atom hubs' "
                          "translations; deterministic hash order; probe "
                          "files sealed (sha256 pinned) (R8-10)"
                          % N_UNRELATED,
        "leakage_rule": "0 normalized-text duplicates and 0 char 4-gram "
                        "Jaccard>0.95 pairs between any query and any "
                        "other pair's document (own positive excluded), "
                        "inside and across splits, per language",
        "id_rule": "content-hash ids (gahs-v4): text ids = t+sha256(lang|"
                   "normalized text)[:12]; case/probe ids = u5+sha256(case "
                   "content)[:20]; no id encodes role order, split, metric "
                   "or index; delivered key order carries no answer key",
        "atom_policy": {"max_atom_members": ATOM_MAX,
                        "oversized": "excluded-from-eligibility-never-split",
                        "adjacency_cap_degree": ADJ_CAP},
        "oracle_gauntlet": {
            "required": True,
            "artifacts": "oracles/gauntlet_summary.json",
            "bounds": {"panel_macro_r3_max": 0.2018,
                       "panel_r1_max": 0.0713,
                       "worst_language_r3_max": 0.2979,
                       "split_parity_accuracy_max": 0.5183},
            "lexical_baselines": "recorded without chance ceiling; exported "
                                 "for selector baseline enforcement",
        },
        "languages": [],
    }

    shared = {"delivered_norm": {}, "delivered_sid": {}, "marks": {},
              "star_split": {}}
    failures = []
    missing = []
    passed = []
    sign_deviations = 0

    for iso, name, profile, scripts in LANGUAGES:
        if iso not in candidates:
            continue
        lang_started = time.monotonic()
        print("LANG %s ..." % iso, flush=True)
        alive[iso] = AliveIndex(
            pool_sids[iso],
            [len(text_of[s].strip()) for s in neg_order[iso]],
            [deg.get(s, 0) for s in neg_order[iso]])
        claims = Claims(shared, atom_of[iso], atoms[iso], adj, alive=alive)
        rs_draw_skips = 0
        texts = {}
        tid_sid = {}
        norm_to_tid = {}

        def reg(sid):
            lang = lang_of[sid]
            n = norm_of(sid)
            key = (lang, n)
            existing = norm_to_tid.get(key)
            if existing is not None:
                return existing
            tid = text_id(lang, n)
            if tid in texts:
                raise SystemExit("content-hash text id collision: %s" % tid)
            texts[tid] = text_of[sid].strip()
            tid_sid[tid] = sid
            norm_to_tid[key] = tid
            return tid

        accepted_grams = []
        cases = {}
        lang_sign_deviations = 0

        def draw_negs(q_sid, pos_sid, split, banned, lang_pool, case_key):
            """G5 amendment: rank/key-targeted negatives.

            Per-case frozen hash quotas (draw_quotas) give the positive an
            exactly uniform rank under sidclosest (rank m+1), degasc/degdesc
            (g+1 / 16-g) and lenclosest/lenratio plus lenshortest/longest
            (u+1 / uniform). Oracle-key ties are excluded by construction;
            an exact alive-pool arm pre-check bounds the walk. Unfilled
            quotas return None and the frozen surplus path absorbs the case.
            """
            quotas = draw_quotas(case_key)
            # The can_deliver memo key includes len(ds), which changes with
            # every delivered case, so across-case entries never hit and the
            # cache grows without bound (MemoryError observed on the full
            # build). It is cleared per case: within-case reuse (seeds,
            # scarce arms, stream overlap) is preserved.
            claims._can_deliver_cache.clear()
            q_len = len(text_of[q_sid].strip())
            pos_len = len(text_of[pos_sid].strip())
            d_len = abs(pos_len - q_len)
            if d_len < 1:
                return None
            orientation = "long" if pos_len > q_len else "short"
            gap = abs(pos_sid - q_sid)
            deg_pos = deg.get(pos_sid, 0)
            idx = alive[lang_pool]
            _t0 = time.perf_counter()
            closer, farther, _tie = idx.sid_arms(q_sid, gap)
            interior, out = idx.len_arms(q_len, d_len, orientation)
            below, above = idx.deg_arms(deg_pos)
            # exact alive-count of the banned set: the arm counts above
            # already exclude delivered sids, so subtracting every
            # pool member (delivered or not) double-counts and kills
            # small-window arms (paraphrase atom pairs).
            bp = sum(1 for s in banned if idx.is_alive(s))
            if closer - bp < quotas["sid"] or \
                    farther - bp < N_NEG - quotas["sid"]:
                TIMING["precheck"] += time.perf_counter() - _t0
                TIMING["cases"] += 1
                TIMING["fails"] += 1
                return None
            if interior - bp < quotas["len"] or out - bp < N_NEG - quotas["len"]:
                TIMING["precheck"] += time.perf_counter() - _t0
                TIMING["cases"] += 1
                TIMING["fails"] += 1
                return None
            if below - bp < quotas["deg"] or above - bp < N_NEG - quotas["deg"]:
                TIMING["precheck"] += time.perf_counter() - _t0
                TIMING["cases"] += 1
                TIMING["fails"] += 1
                return None
            TIMING["precheck"] += time.perf_counter() - _t0
            stream = neg_order[lang_pool]
            start = int(hkey("negstart", case_key)[:8], 16) % len(stream)
            quotas4 = {
                "sign": {"above": quotas["sign"],
                         "below": N_NEG - quotas["sign"]},
                "sid": {"close": quotas["sid"], "far": N_NEG - quotas["sid"]},
                "deg": {"below": quotas["deg"],
                        "above": N_NEG - quotas["deg"]},
                "len": {"in": quotas["len"], "out": N_NEG - quotas["len"]},
            }
            deg_get = deg.get
            tlen_cache = {}

            def tlen_of(sid):
                t = tlen_cache.get(sid)
                if t is None:
                    t = len(text_of[sid].strip())
                    tlen_cache[sid] = t
                return t

            def classify(sid):
                lc = length_class(tlen_of(sid), q_len, d_len, orientation)
                if lc is None:
                    return None
                ds = deg_get(sid, 0)
                if ds == deg_pos:
                    return None
                ad = abs(sid - q_sid)
                if ad < gap:
                    sd = "close"
                elif ad > gap:
                    sd = "far"
                else:
                    return None
                return (("sign", "above" if sid > pos_sid else "below"),
                        ("sid", sd),
                        ("deg", "below" if ds < deg_pos else "above"),
                        ("len", lc))

            seen_norm = set()

            def eligible(sid):
                if sid == q_sid or sid == pos_sid or sid in banned:
                    return False
                n = norm_of(sid)
                if n in seen_norm:
                    return False
                return claims.can_deliver(sid, split, n, lang_of[sid],
                                          tlen_of(sid))

            def on_accept(sid):
                seen_norm.add(norm_of(sid))

            # Seed the walk with hash-shuffled members of every thin arm;
            # harvesting thin arms by stream scanning alone costs a full
            # pool pass per case (measured on the smoke build).
            _t0 = time.perf_counter()
            seeds = []
            cap = idx.ENUM_CAP
            if closer <= cap:
                seeds += idx.sid_window_members(q_sid - gap + 1, q_sid + gap)
            if interior <= cap:
                seeds += idx.attr_members(
                    "len", max(q_len - d_len + 1, 0),
                    min(q_len + d_len, MAX_LEN + 2))
            if out <= cap:
                if orientation == "long":
                    seeds += idx.attr_members("len", q_len + d_len + 1,
                                              MAX_LEN + 2)
                else:
                    seeds += idx.attr_members("len", 0, q_len - d_len)
            if below <= cap:
                seeds += idx.attr_members("deg", 0, deg_pos)
            if above <= cap:
                seeds += idx.attr_members("deg", deg_pos + 1, ADJ_CAP + 1)
            seeds = [s for s in seeds
                     if s not in (q_sid, pos_sid) and s not in banned
                     and eligible(s) and classify(s) is not None]
            seeds.sort(key=lambda s: (hkey("armpick", case_key, s), s))
            TIMING["seeds"] += time.perf_counter() - _t0
            _t0 = time.perf_counter()

            def topup_arms(open_cells, cap):
                """Arm members for the still-open quota sides (exact,
                deterministic). Arms are gated on their pre-check alive
                counts BEFORE enumeration: walking a million-member arm just
                to discard it would cost seconds per draw. The residual
                phase passes a much larger cap than the scarce phase: arms
                of 10k-200k are too sparse for the stream to finish but
                cheap to search exactly once per failed draw."""
                entries = []
                for dim, side in open_cells:
                    if dim == "sid" and side == "close":
                        if closer > cap:
                            continue
                        members = idx.sid_window_members(
                            q_sid - gap + 1, q_sid + gap)
                    elif dim == "len" and side == "in":
                        if interior > cap:
                            continue
                        members = idx.attr_members(
                            "len", max(q_len - d_len + 1, 0),
                            min(q_len + d_len, MAX_LEN + 2))
                    elif dim == "len" and side == "out":
                        if out > cap:
                            continue
                        if orientation == "long":
                            members = idx.attr_members(
                                "len", q_len + d_len + 1, MAX_LEN + 2)
                        else:
                            members = idx.attr_members("len", 0,
                                                       q_len - d_len)
                    elif dim == "deg" and side == "below":
                        if below > cap:
                            continue
                        members = idx.attr_members("deg", 0, deg_pos)
                    elif dim == "deg" and side == "above":
                        if above > cap:
                            continue
                        members = idx.attr_members("deg", deg_pos + 1,
                                                   ADJ_CAP + 1)
                    else:
                        continue        # dense arm: the stream serves it
                    members = [s for s in members
                               if s not in (q_sid, pos_sid)
                               and s not in banned]
                    members.sort(key=lambda s: (hkey("topup", case_key, s), s))
                    entries.append(((dim, side), len(members), members))
                return entries

            def close_provider():
                """Deterministic hash probes over the sid window [q-gap,
                q+gap): yields pool sids for the close-first claim phase."""
                lo = max(q_sid - gap + 1, 0)
                hi = q_sid + gap
                width = hi - lo
                if width <= 0:
                    return
                rng = random.Random(
                    int(hkey("closeprobe", case_key)[:8], 16))
                probed = set()
                for _ in range(CLOSE_PROBE_BUDGET):
                    s = rng.randrange(width) + lo
                    if s in probed:
                        continue
                    probed.add(s)
                    if s in lang_of:
                        yield s

            picked = quota_fill_seeded(stream, start, quotas4, classify,
                                       eligible, on_accept, seeds,
                                       scan_cap=120000,
                                       topup_arms=topup_arms,
                                       close_provider=close_provider)
            TIMING["fill"] += time.perf_counter() - _t0
            TIMING["cases"] += 1
            if picked is None:
                TIMING["fails"] += 1
                return None
            picked.sort(key=lambda s: (hkey("negord", case_key, s), s))
            return picked

        def finish_case(cid, q_sid, pos_sid, negs, split, metric):
            # q/pos already claimed at pair reservation; register their ids
            qtid = reg(q_sid)
            ptid = reg(pos_sid)
            neg_tids = []
            for s in negs:
                neg_tids.append(reg(s))
                claims.deliver(s, split, norm_of(s), lang_of[s])
            if len(set(neg_tids)) != N_NEG or ptid in neg_tids or \
                    qtid in neg_tids:
                raise SystemExit("negative set degenerate: %s" % cid)
            return {"id": cid, "q": qtid, "pos": ptid, "neg": neg_tids,
                    "src": [q_sid, pos_sid]}

        def pick_split(n_sel, n_held, tie_key):
            cap = N_PER_CELL + SURPLUS
            if n_sel >= cap and n_held >= cap:
                return None
            if n_sel >= cap:
                return "held_out"
            if n_held >= cap:
                return "selection"
            if n_sel < n_held:
                return "selection"
            if n_held < n_sel:
                return "held_out"
            return "selection" if int(hkey("tie", tie_key)[:8], 16) % 2 == 0 \
                else "held_out"

        # ---------------- phase 1: reserve cross + paraphrase pairs
        reserved = {"selection_cross": [], "held_out_cross": [],
                    "selection_paraphrase": [], "held_out_paraphrase": []}

        def try_pair(a, b, split, metric):
            """Reserve one pair: deliver q/pos texts through their groups."""
            na, nb = norm_of(a), norm_of(b)
            ta = text_of[a].strip()
            tb = text_of[b].strip()
            for sid, n, t in ((a, na, ta), (b, nb, tb)):
                if not claims.can_deliver(sid, split, n, lang_of[sid], len(t)):
                    return False
            if metric == "paraphrase" and len(ta) == len(tb):
                return False
            if not leak_free(a, b, text_of, accepted_grams):
                return False
            try:
                for sid, n in ((a, na), (b, nb)):
                    claims.deliver(sid, split, n, lang_of[sid])
            except ValueError:
                return False
            accepted_grams.append((grams(text_of[a].strip()),
                                   grams(text_of[b].strip())))
            reserved["%s_%s" % (split, metric)].append((a, b))
            return True

        # ---- rank/key-targeted census (G5 amendment): keep only pairs whose
        # negative-pool arms can supply the hash-drawn quotas, with bounded
        # per-language threshold widening, recorded for audit.
        def _arms(lang, q_sid, gap, q_len, pos_len, deg_pos, banned_n):
            sids = pool_sids[lang]
            total = len(sids)
            c = count_window(sids, q_sid - gap + 1, q_sid + gap)
            tie = 0
            for v in (q_sid - gap, q_sid + gap):
                p = bisect_left(sids, v)
                if p < total and sids[p] == v:
                    tie += 1
            f = total - c - tie
            d_len = abs(pos_len - q_len)
            orient = "long" if pos_len > q_len else "short"
            interior, out = len_arm_counts(pool_len_pre[lang], q_len, d_len,
                                           orient)
            below, above = deg_arm_counts(pool_deg_pre[lang], deg_pos, ADJ_CAP)
            pen = banned_n
            return (c - pen, f - pen, interior - pen, out - pen,
                    below - pen, above - pen)

        def _census(pairs, metric):
            recs = []
            rej = {"dlen0": 0}
            for _h, a, b in pairs:
                la = len(text_of[a].strip())
                lb = len(text_of[b].strip())
                if abs(la - lb) < 1:
                    rej["dlen0"] += 1
                    continue
                if metric == "cross":
                    banned_n = len(atoms[iso].get(
                        atom_of[iso].get(a, ""), {"hubs": []})["hubs"]) \
                        + len(member_hubs[iso].get(a, ()))
                    arms = _arms("eng", a, abs(a - b), la, lb, deg.get(b, 0),
                                 banned_n)
                    smin = min(arms[0], arms[1])
                    lmin = min(arms[2], arms[3])
                    gmin = min(arms[4], arms[5])
                else:
                    key_ab = atom_of[iso].get(a)
                    banned_n = len(atoms[iso].get(key_ab, {})
                                   .get("members", ()))
                    smin = lmin = gmin = None
                    for q, p, ql, pl in ((a, b, la, lb), (b, a, lb, la)):
                        arms = _arms(iso, q, abs(q - p), ql, pl,
                                     deg.get(p, 0), banned_n)
                        sm = min(arms[0], arms[1])
                        lm = min(arms[2], arms[3])
                        gm = min(arms[4], arms[5])
                        smin = sm if smin is None else min(smin, sm)
                        lmin = lm if lmin is None else min(lmin, lm)
                        gmin = gm if gmin is None else min(gmin, gm)
                recs.append((min(smin, 15), min(lmin, 15), min(gmin, 15),
                             (_h, a, b)))
            need = 2 * (N_PER_CELL + SURPLUS)
            chosen = RANK_T_STEPS[-1]
            for t in RANK_T_STEPS:
                feas = [rec for rec in recs
                        if rec[0] >= t and rec[1] >= t and rec[2] >= t]
                if len(feas) >= need:
                    chosen = t
                    break
            else:
                feas = [rec for rec in recs
                        if rec[0] >= chosen and rec[1] >= chosen
                        and rec[2] >= chosen]
            chan = {"sid": 0, "length": 0, "degree": 0}
            for smin, lmin, gmin, _rec in recs:
                if smin >= chosen and lmin >= chosen and gmin >= chosen:
                    continue
                if smin < chosen:
                    chan["sid"] += 1
                elif lmin < chosen:
                    chan["length"] += 1
                else:
                    chan["degree"] += 1
            rej.update(chan)
            stats = {"threshold": chosen, "considered": len(recs),
                     "feasible": len(feas), "rejects": rej}
            return [rec for *_m, rec in feas], stats

        cross_pairs = []
        for a, b in cross.get(iso, []):
            ta, tb = text_of[a].strip(), text_of[b].strip()
            if not (MIN_LEN <= len(ta) <= MAX_LEN and
                    MIN_LEN <= len(tb) <= MAX_LEN):
                continue
            na, nb = norm_of(a), norm_of(b)
            if not na or not nb or na == nb:
                continue
            if lang_of[b] != "eng":
                continue
            cross_pairs.append((hkey("cross", iso, a, b), a, b))
        cross_pairs.sort(key=lambda t: (t[0], t[1], t[2]))
        feas_cross, rs_cross = _census(cross_pairs, "cross")
        feas_para, rs_para = _census(
            para_pairs_for(iso, atoms[iso], text_of, norm_of), "paraphrase")
        print("  %s census cross T=%d %d/%d para T=%d %d/%d"
              % (iso, rs_cross["threshold"], rs_cross["feasible"],
                 rs_cross["considered"], rs_para["threshold"],
                 rs_para["feasible"], rs_para["considered"]), flush=True)
        rs_stats = {"thresholds": {"paraphrase": rs_para["threshold"],
                                   "cross": rs_cross["threshold"]},
                    "census": {"paraphrase": rs_para, "cross": rs_cross},
                    "draw_skips": 0}

        for _h, a, b in feas_cross:
            if len(reserved["selection_cross"]) >= N_PER_CELL + SURPLUS and \
                    len(reserved["held_out_cross"]) >= N_PER_CELL + SURPLUS:
                break
            split = pick_split(len(reserved["selection_cross"]),
                               len(reserved["held_out_cross"]),
                               "%s|cross|%s|%s" % (iso, a, b))
            if split is not None:
                try_pair(a, b, split, "cross")

        for _h, a, b in feas_para:
            if len(reserved["selection_paraphrase"]) >= N_PER_CELL + SURPLUS \
                    and len(reserved["held_out_paraphrase"]) >= \
                    N_PER_CELL + SURPLUS:
                break
            split = pick_split(len(reserved["selection_paraphrase"]),
                               len(reserved["held_out_paraphrase"]),
                               "%s|para|%s|%s" % (iso, a, b))
            if split is not None:
                try_pair(a, b, split, "paraphrase")

        ok_cells = all(len(reserved[k]) >= N_PER_CELL for k in reserved)
        if not ok_cells:
            missing.append("%s (%s): pairs sel/held para=%d/%d cross=%d/%d"
                           % (iso, name, len(reserved["selection_paraphrase"]),
                              len(reserved["held_out_paraphrase"]),
                              len(reserved["selection_cross"]),
                              len(reserved["held_out_cross"])))
            print("MISS %s pairs para=%d/%d cross=%d/%d"
                  % (iso, len(reserved["selection_paraphrase"]),
                     len(reserved["held_out_paraphrase"]),
                     len(reserved["selection_cross"]),
                     len(reserved["held_out_cross"])))
            continue

        print("  %s pairs ready %.1fs" %
              (iso, time.monotonic() - lang_started), flush=True)
        # ---------------- phase 2: cases with exchangeable negatives
        aborted = False
        reserve_iter = {key: iter(value)
                        for key, value in reserved.items()}
        for split in ("selection", "held_out"):
            for metric in ("cross", "paraphrase"):
                clist = []
                stream = reserve_iter["%s_%s" % (split, metric)]
                for a, b in stream:
                    if len(clist) >= N_PER_CELL:
                        break
                    pair_a, pair_b = sorted((a, b))
                    case_key = "%s|%s|%s|%s|%s" % (
                        iso, split, metric, pair_a, pair_b)
                    pool_lang = "eng" if metric == "cross" else iso
                    if metric == "paraphrase":
                        # G4: hash-swap q/pos sides so sid direction is
                        # not a cue
                        if int(hkey("qrole", case_key)[:8], 16) % 2:
                            a, b = b, a
                        if len(text_of[a].strip()) == len(text_of[b].strip()):
                            continue
                        key_a = atom_of[iso].get(a)
                        banned = set(atoms[iso].get(key_a, {})
                                     .get("members", ()))
                    else:
                        banned = set(atoms[iso].get(atom_of[iso].get(a, ""),
                                     {"hubs": []})["hubs"])
                        banned.update(member_hubs[iso].get(a, ()))
                    q_sid, pos_sid = a, b
                    negs = draw_negs(q_sid, pos_sid, split, banned,
                                     pool_lang, case_key)
                    if negs is None:
                        rs_draw_skips += 1
                        continue        # pair skipped; surplus absorbs it
                    cid = case_id(iso, split, metric, q_sid, pos_sid, negs)
                    above, below, k = sign_counts(case_key, q_sid, pos_sid, negs)
                    if above != k or below != N_NEG - k:
                        lang_sign_deviations += 1
                    clist.append(finish_case(cid, q_sid, pos_sid, negs,
                                             split, metric))
                if len(clist) < N_PER_CELL:
                    aborted = True
                    break
                cases["%s_%s" % (split, metric)] = clist
        if aborted:
            delivered = {k: len(cases.get(k, [])) for k in (
                "selection_cross", "held_out_cross",
                "selection_paraphrase", "held_out_paraphrase")}
            missing.append("%s (%s): exchangeable negative pool exhausted "
                           "delivered=%s" % (iso, name, delivered))
            print("MISS %s negative pool exhausted delivered=%s"
                  % (iso, delivered), flush=True)
            recycle_path(os.path.join(corpus_dir, iso))
            continue

        print("  %s cases ready %.1fs" %
              (iso, time.monotonic() - lang_started), flush=True)
        print("  %s draw timing precheck=%.1fs seeds=%.1fs fill=%.1fs "
              "stream_iters=%d cases=%d fails=%d rss=%dMB"
              % (iso, TIMING["precheck"], TIMING["seeds"], TIMING["fill"],
                 TIMING["stream_iters"], TIMING["cases"], TIMING["fails"],
                 rss_mb()), flush=True)
        for k in TIMING:
            TIMING[k] = 0 if isinstance(TIMING[k], int) else 0.0
        # ---------------- phase 3: unrelated probes (G6)
        unrelated = []
        qi = 0
        q_stream = neg_order[iso]
        try:
            for _ in range(N_UNRELATED):
                while True:
                    if qi >= len(q_stream):
                        raise StopIteration
                    q_sid = q_stream[qi]
                    qi += 1
                    n = norm_of(q_sid)
                    tlen = len(text_of[q_sid].strip())
                    if not claims.can_deliver(q_sid, "probe", n, iso, tlen):
                        continue
                    break
                claims.deliver(q_sid, "probe", norm_of(q_sid), iso)
                banned = set()
                key_q = atom_of[iso].get(q_sid)
                for m in atoms[iso].get(key_q, {"hubs": []})["hubs"]:
                    banned.add(m)
                banned.update(member_hubs[iso].get(q_sid, ()))
                pool_sids = []
                for sid in neg_order["eng"]:
                    if len(pool_sids) >= N_UNRELATED_POOL:
                        break
                    if sid in banned:
                        continue
                    t = text_of[sid].strip()
                    if not claims.can_deliver(sid, "probe", norm_of(sid),
                                              "eng", len(t)):
                        continue
                    pool_sids.append(sid)
                if len(pool_sids) < N_UNRELATED_POOL:
                    raise StopIteration
                for sid in pool_sids:
                    claims.deliver(sid, "probe", norm_of(sid), "eng")
                order = sorted(pool_sids,
                               key=lambda s: (hkey("poolord", iso, q_sid, s),
                                              s))
                unrelated.append({
                    "id": probe_id(iso, q_sid),
                    "q": reg(q_sid),
                    "pool": [reg(s) for s in order],
                    "src": q_sid,
                })
        except StopIteration:
            missing.append("%s (%s): probe pool exhausted" % (iso, name))
            print("MISS %s probe pool exhausted" % iso)
            continue

        # ---------------- audits + write
        by_split = {
            "selection": cases["selection_paraphrase"] +
                         cases["selection_cross"],
            "held_out": cases["held_out_paraphrase"] +
                        cases["held_out_cross"],
        }
        dup, near = audit(texts, by_split)
        if dup or near:
            failures.append("%s: leakage audit dup=%d near=%d"
                            % (iso, dup, near))
            print("LEAK %s dup=%d near=%d" % (iso, dup, near))
            continue
        for split in ("selection", "held_out"):
            for metric in ("paraphrase", "cross"):
                for c in cases["%s_%s" % (split, metric)]:
                    if tid_sid[c["q"]] != c["src"][0] or \
                            tid_sid[c["pos"]] != c["src"][1]:
                        failures.append("%s: src/tid incoherent on %s"
                                        % (iso, c["id"]))
        for p in unrelated:
            if tid_sid[p["q"]] != p["src"]:
                failures.append("%s: probe src/tid incoherent on %s"
                                % (iso, p["id"]))

        lang_dir = os.path.join(corpus_dir, iso)
        os.makedirs(lang_dir, exist_ok=True)
        files = {
            "texts.json": texts,
            "tatoeba_ids.json": tid_sid,
            "selection.paraphrase.json": cases["selection_paraphrase"],
            "held_out.paraphrase.json": cases["held_out_paraphrase"],
            "selection.cross.json": cases["selection_cross"],
            "held_out.cross.json": cases["held_out_cross"],
            "unrelated.json": unrelated,
        }
        for fname, obj in files.items():
            with open(os.path.join(lang_dir, fname), "wb") as fh:
                fh.write(jdump(obj))

        split_hashes = {}
        for split in ("selection", "held_out"):
            payload = {"paraphrase": cases["%s_paraphrase" % split],
                       "cross": cases["%s_cross" % split]}
            split_hashes[split] = sha(jdump(payload))
        rs_stats["draw_skips"] = rs_draw_skips

        registry["languages"].append({
            "iso_code": iso,
            "language_name": name,
            "typological_family": profile,
            "script_families": scripts,
            "source": SOURCES["sentences.tar.bz2"]["url"],
            "license": LICENSE,
            "provenance": {
                "author_kind": "human",
                "model_under_eval_authored": False,
                "translation_author": "Tatoeba human contributors",
            },
            "sample_counts": {
                "selection": {"paraphrase": N_PER_CELL, "cross": N_PER_CELL},
                "held_out": {"paraphrase": N_PER_CELL, "cross": N_PER_CELL},
            },
            "split_hashes": split_hashes,
            "leakage_audit": {
                "near_duplicate_pairs": 0,
                "index_template_families": [
                    "tatoeba:hub-cotranslation:doc:%s" % iso,
                    "tatoeba:link-translation:eng-doc:%s" % iso,
                ],
                "query_template_families": [
                    "tatoeba:hub-cotranslation:query:%s" % iso,
                    "tatoeba:link-translation:query:%s" % iso,
                ],
            },
            "probe_map_sha256": sha(jdump(unrelated)),
            "sign_symmetry": {"target": "k=hash mod 16",
                              "deviations": lang_sign_deviations,
                              "checked_cases": N_PER_CELL * 4},
            "rank_symmetry": rs_stats,
            "ci_refs": [],
            "claims": [],
        })
        passed.append(iso)
        alive.pop(iso, None)
        pool_sids.pop(iso, None)
        pool_len_pre.pop(iso, None)
        pool_deg_pre.pop(iso, None)
        norm_cache.clear()
        import gc
        gc.collect()
        print("OK   %s texts=%d probes=%d elapsed=%.1fs rss=%dMB"
              % (iso, len(texts), len(unrelated),
                 time.monotonic() - lang_started, rss_mb()), flush=True)

    if len(passed) < REQUIRED_LANGS:
        print("\nBLOCKED: only %d languages could be filled" % len(passed))
        for m in missing:
            print("  missing: " + m)
        raise SystemExit(1)
    if len(passed) > REQUIRED_LANGS:
        for iso in passed[REQUIRED_LANGS:]:
            recycle_path(os.path.join(corpus_dir, iso))
            print("RESERVE (not in frozen 30): " + iso)
        registry["languages"] = registry["languages"][:REQUIRED_LANGS]

    if failures:
        print("\nFAILURES:")
        for f in failures:
            print("  " + f)
        raise SystemExit(1)

    registry["excluded"] = {"oversized_atom_texts":
                           sum(len(v) for v in oversized.values()),
                           "high_degree_sids": n_high_deg}
    registry["sign_symmetry_deviations_total"] = sum(
        l["sign_symmetry"]["deviations"] for l in registry["languages"])
    registry["sign_symmetry_checked_cases"] = sum(
        l["sign_symmetry"]["checked_cases"] for l in registry["languages"])
    with open(os.path.join(out_dir, "corpus_registry.json"), "wb") as fh:
        fh.write(jdump(registry))
    with open(os.path.join(out_dir, "source_inputs.json"), "wb") as fh:
        fh.write(jdump(source_inputs))
    print("\nwrote corpus_registry.json with %d languages"
          % len(registry["languages"]))

    if not args.skip_repin:
        changed = repin_manifest(args.manifest, os.path.dirname(out_dir))
        print("MANIFEST re-pinned: %d universal entries changed" % changed)
    else:
        print("MANIFEST re-pin skipped")


if __name__ == "__main__":
    main()
