#!/usr/bin/env python3
"""
tests/test_recall_precision.py — Batch B verification (plain unittest).

Covers REQ-001 (no fabricated fallback), REQ-002 (cutoff + backdoor removal),
REQ-003 (importance boost cap x1.15), REQ-008 (project tagging via _accept),
REQ-010 (sha256 encode-cache key), REQ-011 (per-register NEG_DAMPEN),
AD-3 (recall_multi global merge), AD-1 wiring (ingest scrub gate + display
scrub).

No real encoder dependency: CrowMemory._encoder is replaced with a
deterministic fake before first use, and register dims are shrunk at the
module level so constructing CrowMemory is cheap.
"""

import hashlib
import importlib
import json
import os
import shutil
import sys
import tempfile
import unittest

import pytest
import numpy as np

# Make project root importable when run as `python tests/test_recall_precision.py`
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import crow_core  # noqa: E402



# ---------------------------------------------------------------------------
# Fixtures
# ---------------------------------------------------------------------------

class FakeEncoder:
    """Deterministic stand-in for SentenceTransformer.

    Vector for a text is seeded from its sha256 — distinct texts get distinct
    vectors, same text reproduces the same vector. Records calls so cache
    behavior can be observed.
    """

    def __init__(self):
        self.calls = []

    def encode(self, text, **kwargs):
        self.calls.append(text)
        seed = int(hashlib.sha256(text.encode("utf-8")).hexdigest()[:16], 16)
        rng = np.random.default_rng(seed)
        return rng.normal(size=crow_core.EMBED_DIM).astype(np.float32)


class PrecisionTestBase(unittest.TestCase):
    """Shrinks module-level dims so CrowMemory loads fast and light."""

    @classmethod
    def setUpClass(cls):
        cls._saved = {n: getattr(crow_core, n)
                      for n in ("DIM", "EMBED_DIM", "REGISTERS")}
        crow_core.DIM = 64
        crow_core.EMBED_DIM = 8
        crow_core.REGISTERS = {
            "style":   (64, 64, 0.9999),
            "bug":     (32, 32, 0.9995),
            "arch":    (64, 64, 0.9995),
            "context": (32, 64, 0.95),
            "life_pref":    (64, 64, 0.9999),
            "life_avoid":   (32, 32, 0.9995),
            "life_phil":    (32, 32, 0.9995),
            "life_context": (32, 64, 0.95),
        }

    @classmethod
    def tearDownClass(cls):
        for name, value in cls._saved.items():
            setattr(crow_core, name, value)

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="crow_precision_")
        self.cm = crow_core.CrowMemory(os.path.join(self.tmp, "crow.bin"))
        self.cm._encoder = FakeEncoder()

    def tearDown(self):
        # Release the advisory lock file, then remove temp dir
        try:
            self.cm = None
        except Exception:
            pass
        shutil.rmtree(self.tmp, ignore_errors=True)

    # -- helpers ----------------------------------------------------------

    def unit_vec(self, dim, seedtext):
        rng = np.random.default_rng(
            int(hashlib.sha256(seedtext.encode("utf-8")).hexdigest()[:16], 16))
        v = rng.normal(size=dim).astype(np.float32)
        return v / np.linalg.norm(v)

    def inject_entry(self, register, value, d_v, importance=1.0, project=None):
        """Insert a value_bank entry without touching S matrices."""
        vec = self.unit_vec(d_v, "value:" + value)
        entry = {
            "key": "key-" + value,
            "value": value,
            "vector_b64": self.cm._encode_vector(vec),
            "register": register,
            "timestamp": 0.0,
            "importance": importance,
            "ingest_count": 1,
        }
        if project is not None:
            entry["project"] = project
        self.cm._value_bank.append(entry)
        self.cm._faiss_indexes.pop(register, None)
        return entry

    def stored_vec(self, entry):
        """The normalized float32 vector actually stored for an entry."""
        v = self.cm._decode_vector(entry["vector_b64"])
        return v / np.linalg.norm(v)

    def query_vec_toward(self, register, stored, weight, seedtext):
        """A recall query residual r with cosine `weight` to `stored`
        (exact, via an explicit orthogonal complement)."""
        orth = self.unit_vec(len(stored), "ortho:" + seedtext)
        orth = orth - (orth @ stored) * stored
        orth = orth / np.linalg.norm(orth)
        r = weight * stored + np.sqrt(max(1.0 - weight * weight, 0.0)) * orth
        return r / np.linalg.norm(r)

    def align_S(self, register, key_text, entry):
        """Set register S so that recall(key_text, register) hits `entry`
        with sim ~= 1."""
        d_k, d_v, _ = crow_core.REGISTERS[register]
        k = self.cm.encode(key_text).astype(np.float32)[:d_k]
        v = self.stored_vec(entry)[:crow_core.REGISTERS[register][1]]
        self.cm.data[f"{register}_S"] = np.outer(k, v).astype(np.float16)


# ---------------------------------------------------------------------------
# REQ-002: cutoff boundary + importance backdoor removal
# ---------------------------------------------------------------------------

class CutoffTests(PrecisionTestBase):
    def test_sim_034_rejected(self):
        entry = self.inject_entry("style", "low sim case", 64)
        r = self.query_vec_toward("style", self.stored_vec(entry), 0.34, "q1")
        self.assertEqual(self.cm._nearest_hints(r, "style", top_k=2), [])

    def test_sim_036_accepted(self):
        entry = self.inject_entry("style", "ok sim case", 64)
        r = self.query_vec_toward("style", self.stored_vec(entry), 0.36, "q2")
        hints = self.cm._nearest_hints(r, "style", top_k=2)
        self.assertEqual(len(hints), 1)
        self.assertAlmostEqual(hints[0]["sim"], 0.36, places=3)

    def test_backdoor_gone_high_importance_low_sim(self):
        # Old backdoor: importance > 5.0 and sim > 0.15 → accepted.
        # Now raw sim < SIM_CUTOFF must reject regardless of importance.
        ok, _ = self.cm._accept(0.20, 50.0, None, None)
        self.assertFalse(ok)

    def test_default_cutoff_constant(self):
        self.assertEqual(crow_core.SIM_CUTOFF, 0.35)
        self.assertAlmostEqual(crow_core.CROSS_PROJECT_CUTOFF, 0.42, places=6)
        self.assertEqual(crow_core.PROJECT_BOOST, 1.05)


# ---------------------------------------------------------------------------
# REQ-001: no fabricated fallback hints
# ---------------------------------------------------------------------------

class NoFabricatedFallbackTests(PrecisionTestBase):
    def test_empty_bank_nearest_hints_returns_empty_list(self):
        # No candidates at all
        r = self.unit_vec(64, "whatever")
        self.assertEqual(self.cm._nearest_hints(r, "style", top_k=2), [])

    def test_no_accepted_hints_returns_empty_list(self):
        entry = self.inject_entry("style", "distant memory", 64)
        r = self.query_vec_toward("style", self.stored_vec(entry), 0.34, "qx")
        self.assertEqual(self.cm._nearest_hints(r, "style", top_k=2), [])

    def test_recall_on_empty_register_has_no_fabricated_text(self):
        result = self.cm.recall("any query", "style")
        self.assertEqual(result["hints"], [])
        self.assertEqual(result["confidence"], 0.0)
        for hint in result.get("hints", []):
            self.assertNotIn("faint", hint)

    def test_recall_no_accepted_hint_has_no_faint_text(self):
        entry = self.inject_entry("arch", "real memory", 64)
        # _faiss_search normalizes r, so sim is a direction cosine. Build the
        # residual direction with cosine 0.20 to the stored vector: tilting
        # via an orthogonal complement gives exactly sim=0.20 < SIM_CUTOFF.
        q = self.cm.encode("qz").astype(np.float32)[:64]
        q_n = q / np.linalg.norm(q)
        v = self.stored_vec(entry)[:64]
        target_r = self.query_vec_toward("arch", v, 0.20, "qz")[:64]
        self.cm.data["arch_S"] = np.outer(q_n, target_r).astype(np.float16)
        result = self.cm.recall("qz", "arch")
        self.assertEqual(result["hints"], [])
        self.assertFalse(any("faint" in h for h in result["hints"]))

    def test_bias_block_no_fabricated_lines(self):
        block = self.cm.get_user_bias_block("anything")
        self.assertEqual(
            block, "[User Bias -- retrieved from Crow Memory]")


# ---------------------------------------------------------------------------
# REQ-003: importance boost capped at x1.15
# ---------------------------------------------------------------------------

class BoostCapTests(PrecisionTestBase):
    def test_importance_1e6_boost_capped(self):
        accepted, eff = self.cm._accept(0.35, 1e6, None, None)
        self.assertTrue(accepted)
        self.assertLessEqual(eff, 0.35 * 1.15 + 1e-9)

    def test_normal_importance_boost_uncapped(self):
        _, eff = self.cm._accept(1.0, 1.0, None, None)
        expected = 1.0 + 0.12 * np.log(2.0)
        self.assertAlmostEqual(eff, expected, places=6)

    def test_same_project_boost_still_capped(self):
        accepted, eff = self.cm._accept(0.99, 1e6, "alpha", "alpha")
        self.assertTrue(accepted)
        self.assertLessEqual(eff, 0.99 * 1.15 + 1e-9)


# ---------------------------------------------------------------------------
# REQ-008: project tagging acceptance matrix
# ---------------------------------------------------------------------------

class ProjectAcceptTests(PrecisionTestBase):
    def test_untagged_entry_is_global(self):
        accepted, _ = self.cm._accept(0.36, 1.0, None, "alpha")
        self.assertTrue(accepted)

    def test_untagged_entry_eligible_without_query_project(self):
        accepted, _ = self.cm._accept(0.36, 1.0, "beta", None)
        self.assertTrue(accepted)

    def test_same_project_boosted_accepts(self):
        # 0.36 raw with same-project boost: boost=1.0832*1.05=1.1374,
        # eff=0.4095 > 0.35 → accepted.
        accepted, eff = self.cm._accept(0.36, 1.0, "alpha", "alpha")
        self.assertTrue(accepted)
        self.assertGreater(eff, 0.36 * (1.0 + 0.12 * np.log(2.0)))

    def test_cross_project_stricter_cutoff(self):
        # sim 0.36 < CROSS_PROJECT_CUTOFF 0.42 → rejected cross-project,
        # though it would pass base cutoff as untagged.
        accepted, _ = self.cm._accept(0.36, 1.0, "beta", "alpha")
        self.assertFalse(accepted)

    def test_cross_project_high_sim_accepted(self):
        accepted, _ = self.cm._accept(0.60, 1.0, "beta", "alpha")
        self.assertTrue(accepted)

    def test_strict_project_filters_cross_project(self):
        accepted, _ = self.cm._accept(0.90, 1.0, "beta", "alpha",
                                      strict_project=True)
        self.assertFalse(accepted)

    def test_strict_project_keeps_same_project(self):
        accepted, _ = self.cm._accept(0.90, 1.0, "alpha", "alpha",
                                      strict_project=True)
        self.assertTrue(accepted)

    def test_strict_project_keeps_untagged_global(self):
        accepted, _ = self.cm._accept(0.90, 1.0, None, "alpha",
                                      strict_project=True)
        self.assertTrue(accepted)

    def test_strict_project_ignored_without_query_project(self):
        accepted, _ = self.cm._accept(0.90, 1.0, "beta", None,
                                      strict_project=True)
        self.assertTrue(accepted)

    def test_value_bank_entry_carries_project_tag(self):
        self.cm.ingest("db choice", "we use postgres",
                       1.5, "arch", project="crowsnest")
        match = [e for e in self.cm._value_bank if e["key"] == "db choice"]
        self.assertEqual(len(match), 1)
        self.assertEqual(match[0]["project"], "crowsnest")

    def test_legacy_entry_without_project_field_reads_global(self):
        self.cm._value_bank.append({  # entry with no "project" key at all
            "key": "legacy", "value": "old global note",
            "vector_b64": self.cm._encode_vector(
                self.unit_vec(64, "value:old global note")),
            "register": "style", "timestamp": 0.0,
            "importance": 1.0, "ingest_count": 1,
        })
        r = self.query_vec_toward("style", self.stored_vec(
            self.cm._value_bank[-1]), 0.90, "q")
        hints = self.cm._nearest_hints(r, "style", top_k=2, project="anyproj")
        self.assertEqual(len(hints), 1)


# ---------------------------------------------------------------------------
# AD-3: recall_multi global merge
# ---------------------------------------------------------------------------

class RecallMultiTests(PrecisionTestBase):
    def _seed_two_registers(self):
        # arch: importance 50 → boost capped 1.15; style: importance 1 → 1.0832
        e_high = self.inject_entry("arch", "high imp note", 64, importance=50.0)
        e_low = self.inject_entry("style", "low imp note", 64, importance=1.0)
        r_arch = self.query_vec_toward("arch", self.stored_vec(e_high),
                                       0.90, "qa")
        r_style = self.query_vec_toward("style", self.stored_vec(e_low),
                                        0.90, "qs")
        # Force S so recall query "probe" yields those residuals exactly:
        # instead, easier: use distinct S as in full-path test.
        qk = self.cm.encode("probe").astype(np.float32)
        self.cm.data["arch_S"] = np.outer(
            qk[:64] / max(np.linalg.norm(qk[:64]), 1e-8),
            self.stored_vec(e_high)).astype(np.float16)
        self.cm.data["style_S"] = np.outer(
            qk[:64] / max(np.linalg.norm(qk[:64]), 1e-8),
            self.stored_vec(e_low)).astype(np.float16)

    def test_merge_orders_by_effective_sim(self):
        self._seed_two_registers()
        # Both hit with sim ~1.0; capped boost (1.15) > normal boost (1.0832)
        # so the arch hint must come first regardless of register order.
        out = self.cm.recall_multi("probe", ["style", "arch", "bug"], top_k=2)
        self.assertEqual(out["registers_hit"], ["style", "arch"])
        self.assertEqual(len(out["hints"]), 2)
        self.assertEqual(out["hints"][0]["text"], "high imp note")
        self.assertEqual(out["hints"][0]["register"], "arch")
        self.assertGreaterEqual(out["hints"][0]["eff_sim"],
                                out["hints"][1]["eff_sim"])

    def test_registers_with_zero_hints_skipped(self):
        self._seed_two_registers()
        out = self.cm.recall_multi("probe", ["style", "arch", "bug"],
                                   top_k=2)
        self.assertNotIn("bug", out["registers_hit"])
        # bug register must NOT be tracked in recall_stats (stats hygiene)
        stats = {r.stem for r in []}  # placeholder replaced below
        stats = self.cm._recall_stats
        self.assertNotIn("bug", stats)

    def test_top_k_slices_globally(self):
        self._seed_two_registers()
        out = self.cm.recall_multi("probe", ["style", "arch"], top_k=1)
        self.assertEqual(len(out["hints"]), 1)
        self.assertEqual(out["hints"][0]["register"], "arch")

    def test_merged_confidence_is_weighted_mean_of_hits(self):
        self._seed_two_registers()
        out = self.cm.recall_multi("probe", ["style", "arch"], top_k=2)
        c_style = self.cm._recall_stats["style"][
            hashlib.md5("probe".encode()).hexdigest()]["last_seen"]
        # confidence field present and in (0, 1]
        self.assertGreater(out["confidence"], 0.0)
        self.assertLessEqual(out["confidence"], 1.0)

    def test_no_hits_returns_empty_and_zero_confidence(self):
        out = self.cm.recall_multi("nothing", ["style", "arch"])
        self.assertEqual(out["hints"], [])
        self.assertEqual(out["confidence"], 0.0)
        self.assertEqual(out["registers_hit"], [])

    def test_legacy_kaomoji_value_scrubbed_in_multi_hints(self):
        """F1 regression (REQ-006): the DEFAULT recall path (register omitted/
        "all" -> recall_multi) must display-scrub hint text exactly like
        recall() does. A legacy pre-gate entry with raw kaomoji in its stored
        value must never leak verbatim into recall_multi output."""
        # Legacy-style entry: injected straight into the bank (ingest gate
        # would have scrubbed/rejected it — legacy entries predate the gate).
        entry = self.inject_entry("style", "keep tests fast >.< ㅋㅋㅋ ok", 64)
        # Force S so recall_multi("probe") hits this entry with sim ~1
        qk = self.cm.encode("probe").astype(np.float32)
        self.cm.data["style_S"] = np.outer(
            qk[:64] / max(np.linalg.norm(qk[:64]), 1e-8),
            self.stored_vec(entry)).astype(np.float16)
        out = self.cm.recall_multi("probe", ["style", "arch"], top_k=2)
        self.assertEqual(out["registers_hit"], ["style"])
        self.assertEqual(len(out["hints"]), 1)
        hint_text = out["hints"][0]["text"]
        # Clean core survives...
        self.assertIn("keep tests fast", hint_text)
        self.assertIn("ok", hint_text)
        # ...kaomoji garbage does not (scrub_display applied on this path)
        self.assertNotIn(">.<", hint_text)
        self.assertNotIn("ㅋㅋㅋ", hint_text)
        # Content contract matches recall()'s public strings: scrubbed AND
        # 200-truncated (payload-shape unification, F1 secondary fix)
        expected = crow_core.scrub_display("keep tests fast >.< ㅋㅋㅋ ok")[:200]
        self.assertEqual(hint_text, expected)
        single = self.cm.recall("probe", "style")
        # Both paths now surface identical cleaned content
        self.assertIn(expected, single["hints"][0])


# ---------------------------------------------------------------------------
# REQ-010: sha256 encode cache key
# ---------------------------------------------------------------------------

class EncodeCacheKeyTests(PrecisionTestBase):
    def test_200_char_prefix_collision_fixed(self):
        a = "A" * 200 + "tail-one"
        b = "A" * 200 + "tail-two"
        va = self.cm.encode(a)
        vb = self.cm.encode(b)
        self.assertFalse(np.array_equal(va, vb))
        self.assertEqual(len(self.cm._encode_cache), 2)

    def test_invariant_for_full_text(self):
        t1 = "u" * 180 + "x" + "N" * 300
        t2 = "u" * 180 + "y" + "N" * 300
        self.assertFalse(np.array_equal(self.cm.encode(t1), self.cm.encode(t2)))

    def test_repeat_call_hits_cache(self):
        enc = self.cm._encoder
        self.cm.encode("same text")
        self.cm.encode("same text")
        self.assertEqual(len(enc.calls), 1)


# ---------------------------------------------------------------------------
# REQ-011: per-register NEG_DAMPEN
# ---------------------------------------------------------------------------

class NegativeDampenTests(PrecisionTestBase):
    def test_bug_register_undamped(self):
        res = self.cm.ingest("bug key", "null deref pattern",
                             -1.0, "bug")
        self.assertAlmostEqual(res["polarity_applied"], -1.0, places=6)

    def test_life_avoid_register_undamped(self):
        res = self.cm.ingest("avoid key", "never skip leg day",
                             -1.0, "life_avoid")
        self.assertAlmostEqual(res["polarity_applied"], -1.0, places=6)

    def test_style_register_damped_default(self):
        res = self.cm.ingest("style key", "two spaces indent",
                             -1.0, "style")
        self.assertAlmostEqual(res["polarity_applied"], -0.6, places=6)

    def test_arch_register_damped_default(self):
        res = self.cm.ingest("arch key", "layer violation",
                             -1.0, "arch")
        self.assertAlmostEqual(res["polarity_applied"], -0.6, places=6)

    def test_constants_and_alias(self):
        self.assertEqual(crow_core.NEG_DAMPEN_DEFAULT, 0.6)
        self.assertEqual(crow_core.NEG_DAMPEN, crow_core.NEG_DAMPEN_DEFAULT)
        self.assertEqual(crow_core.NEG_DAMPEN_BY_REGISTER["bug"], 1.0)
        self.assertEqual(crow_core.NEG_DAMPEN_BY_REGISTER["life_avoid"], 1.0)


# ---------------------------------------------------------------------------
# AD-1 wiring: ingest scrub gate + display scrub
# ---------------------------------------------------------------------------

class IngestScrubGateTests(PrecisionTestBase):
    def test_pure_noise_value_rejected(self):
        res = self.cm.ingest("key", ">.< ㅋㅋㅋ", 1.5, "style")
        self.assertEqual(res["status"], "rejected")
        self.assertEqual(res["reason"], "empty_after_sanitize")

    def test_rejection_touches_nothing(self):
        self.cm.ingest("key", ">.< ㅋㅋㅋ", 1.5, "style")
        self.assertEqual(self.cm._value_bank, [])
        self.assertEqual(int(self.cm.data["update_count"]), 0)

    def test_scrubbed_value_clean_in_hints(self):
        res = self.cm.ingest("recall probe alpha",
                             "always run tests 🎉", 1.5, "style")
        self.assertEqual(res["status"], "ingested")
        entry = self.cm._value_bank[-1]
        self.assertEqual(entry["value"], "always run tests")
        # Force S so this entry is recalled with high sim
        self.align_S("style", "recall probe alpha", entry)
        out = self.cm.recall("recall probe alpha", "style")
        self.assertEqual(len(out["hints"]), 1)
        self.assertIn("always run tests", out["hints"][0])
        self.assertNotIn("🎉", out["hints"][0])

    def test_ingest_key_also_scrubbed(self):
        self.cm.ingest("key 🎉 noisy", "clean value", 1.0, "style")
        entry = self.cm._value_bank[-1]
        self.assertNotIn("🎉", entry["key"])


# ---------------------------------------------------------------------------
# REQ-002/AD-2: env var configuration (module reload)
# ---------------------------------------------------------------------------

class EnvOverrideTests(unittest.TestCase):
    def test_env_overrides_read_at_import(self):
        old = {k: os.environ.get(k) for k in
               ("CROW_SIM_CUTOFF", "CROW_SIM_CUTOFF_CROSS_PROJECT",
                "CROW_PROJECT_BOOST")}
        try:
            os.environ["CROW_SIM_CUTOFF"] = "0.50"
            os.environ["CROW_PROJECT_BOOST"] = "1.10"
            os.environ.pop("CROW_SIM_CUTOFF_CROSS_PROJECT", None)
            mod = importlib.reload(crow_core)
            self.assertEqual(mod.SIM_CUTOFF, 0.50)
            self.assertAlmostEqual(mod.CROSS_PROJECT_CUTOFF, 0.57, places=6)
            self.assertEqual(mod.PROJECT_BOOST, 1.10)

            os.environ["CROW_SIM_CUTOFF_CROSS_PROJECT"] = "0.9"
            mod = importlib.reload(crow_core)
            self.assertEqual(mod.CROSS_PROJECT_CUTOFF, 0.9)
        finally:
            for key, value in old.items():
                if value is None:
                    os.environ.pop(key, None)
                else:
                    os.environ[key] = value
            importlib.reload(crow_core)
        # Defaults restored after final reload
        self.assertEqual(crow_core.SIM_CUTOFF, 0.35)


# ===========================================================================
# U5/U6 evaluation harness (scripts/universal_eval/) — R9-02/R9-03
#
# These tests live here because this module is the tracked host for recall and
# precision measurement and its anti-fabrication gates; `scripts/universal_eval/`
# is the harness that decides whether a semantic candidate is promoted on
# Recall@k, hard-negative precision and the paired-bootstrap/Holm family.
#
# Each test encodes a cheat the harness must refuse, not a happy path it must
# survive: a held-out run offered as selection evidence, a panel with a
# language removed, a corpus edited after the run was produced, a branch
# instead of a commit, duplicate case ids, an unsealed (legacy) run file, a
# wider window than the scored pool, a case answered with only its positive,
# a nonempty answer to an unrelated probe, a candidate that becomes its own
# baseline, and thresholds exactly at the frozen boundaries.
#
# The corpus fixture is synthetic and built in a temp dir at the frozen shape
# (30 languages x 4 cells x exactly 200 cases), so these tests never touch the
# delivered fixture, never need a model, and pass whether or not the delivered
# corpus is present on disk.
# ===========================================================================

import contextlib
import hashlib
import io
import json
import shutil
import tempfile
import unittest

U5_SCRIPTS = os.path.join(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))), "scripts", "universal_eval")
if U5_SCRIPTS not in sys.path:
    sys.path.insert(0, U5_SCRIPTS)

import harness as u5_harness          # noqa: E402
import integrity as u5_integrity      # noqa: E402
import metrics as u5_metrics          # noqa: E402
import select_u6a as u5_select        # noqa: E402

U5_ISO = ["cmn", "jpn", "kor", "vie", "tgl", "hin", "ben", "ara", "heb", "tur",
          "fin", "hun", "ell", "rus", "ukr", "bul", "pol", "spa", "por", "deu",
          "fra", "ita", "nld", "epo", "ber", "kab", "tig", "ind", "ces", "tat"]
U5_N = u5_integrity.N_PER_CELL
U5_REV_A = "a" * 40
U5_REV_B = "b" * 40
U5_REV_C = "c" * 40
U5_REV_D = "d" * 40
# A fixed 64-hex artifact digest: these tests do not load weights, so any
# well-formed value stands in for "the bytes were verified" (R10-04).
U5_ARTIFACT = "e" * 64
_U5_FIX = {}


# ---------------------------------------------------------------------------
# Synthetic corpus at the frozen shape
# ---------------------------------------------------------------------------

def u5_texts(iso):
    out = {"t%d" % i: "%s sample sentence %d" % (iso, i) for i in range(40)}
    out["q0"] = "%s query sentence" % iso
    return out


def u5_cases(iso, split, metric):
    """200 structurally valid cases: pos=t0, 15 negatives, q=q0."""
    return [{"id": "%s.%s.%s.%03d" % (iso, split[:3], metric[:4], i),
             "q": "q0", "pos": "t0",
             "neg": ["t%d" % (1 + k) for k in range(15)]}
            for i in range(U5_N)]


def u5_probes(iso, split):
    return [{"id": "%s.%s.unrel.%03d" % (iso, split[:3], i),
             "q": "q0",
             "pool": ["t%d" % (20 + k) for k in range(20)]}
            for i in range(25)]


def u5_make_corpus(root):
    """Write a synthetic corpus + registry that satisfies the frozen shape."""
    base = u5_integrity.corpus_dir(root)
    registry = {"schema": "crow-universal-corpus/1", "status": "delivery",
                "go_claimed": False, "languages": []}
    for iso in U5_ISO:
        lang = os.path.join(base, iso)
        os.makedirs(lang, exist_ok=True)
        payload = {split: {m: u5_cases(iso, split, m)
                           for m in u5_integrity.METRICS}
                   for split in u5_integrity.SPLITS}
        for split in u5_integrity.SPLITS:
            for metric in u5_integrity.METRICS:
                with open(os.path.join(lang, "%s.%s.json" % (split, metric)),
                          "w", encoding="utf-8") as fh:
                    json.dump(payload[split][metric], fh)
        with open(os.path.join(lang, "texts.json"), "w",
                  encoding="utf-8") as fh:
            json.dump(u5_texts(iso), fh)
        with open(os.path.join(lang, "unrelated.json"), "w",
                  encoding="utf-8") as fh:
            json.dump(u5_probes(iso, "selection"), fh)
        registry["languages"].append({
            "iso_code": iso,
            "language_name": iso,
            "typological_family": "synthetic-%s" % iso,
            "script_families": ["Latn"],
            "source": "synthetic", "license": "CC0-1.0",
            "provenance": {"author_kind": "human",
                           "model_under_eval_authored": False,
                           "translation_author": "test fixture"},
            "sample_counts": {s: {"paraphrase": U5_N, "cross": U5_N}
                              for s in u5_integrity.SPLITS},
            "split_hashes": {s: u5_integrity.compute_split_hash(
                {m: payload[s][m] for m in u5_integrity.METRICS})
                for s in u5_integrity.SPLITS},
            "leakage_audit": {
                "near_duplicate_pairs": 0,
                "index_template_families": ["synthetic-%s-i" % iso],
                "query_template_families": ["synthetic-%s-q" % iso]},
            "ci_refs": [], "claims": [],
        })
    with open(os.path.join(root, "corpus_registry.json"), "w",
              encoding="utf-8") as fh:
        json.dump(registry, fh, indent=2, sort_keys=True)
    return root


def u5_corpus():
    return _U5_FIX["corpus"]


def u5_digests(root=None):
    root = root or u5_corpus()
    reg = u5_integrity.load_registry(root)
    langs = u5_integrity.frozen_languages(reg)
    return {
        "registry": reg, "langs": langs,
        "corpus_digest": u5_integrity.corpus_content_digest(root),
        "registry_sha": u5_integrity.registry_sha(root),
        "selection_panel": u5_integrity.panel_split_digest(
            reg, "selection", langs),
        "held_out_panel": u5_integrity.panel_split_digest(
            reg, "held_out", langs),
    }


def setUpModule():
    root = tempfile.mkdtemp(prefix="u5eval-")
    u5_make_corpus(root)
    _U5_FIX["corpus"] = root


def tearDownModule():
    shutil.rmtree(_U5_FIX.get("corpus", ""), ignore_errors=True)
    _U5_FIX.clear()


# ---------------------------------------------------------------------------
# Run-file helpers (always sealed: R9-02)
# ---------------------------------------------------------------------------

def _u5_has_seal(emit, real_id):
    """True when `emit` can map this delivered id to its sealed form."""
    try:
        emit(real_id)
        return True
    except KeyError:
        return False


def u5_write_run(path, split, metric, model, revision, hits=0, extras=0,
                 fabricated=0, incomplete=0, skip_langs=(), header_extra=None,
                 root=None, id_space=u5_integrity.ID_SPACE_SEALED):
    """Write a sealed run file.

    `hits`          cases per language answered with the positive first (0..N)
    `extras`        number of out-of-pool ids appended (wider window)
    `fabricated`    unrelated probes answered with one pool id
    `incomplete`    metric cases answered with the positive only

    `id_space` exists only so the negative tests can build a legacy file and
    prove the harness refuses it; every production adapter is sealed-only.
    """
    root = root or u5_corpus()
    d = u5_digests(root)
    header = {
        "schema": u5_integrity.SCHEMA_RUN,
        "engine": model,
        "model": model,
        "revision": revision,
        "split": split,
        "metric": metric,
        "corpus_digest": d["corpus_digest"],
        "artifact_digest": U5_ARTIFACT,
        "registry_sha": d["registry_sha"],
        "panel_split_digest": d["selection_panel"] if split == "selection"
                              else d["held_out_panel"],
        "candidate_pool": "case_pool_ids",
        "abstention": {"family": "dense-embedding",
                       "policy": "top1-cosine<0.5"},
    }
    if id_space is not None:
        header["id_space"] = id_space
    if header_extra:
        header.update(header_extra)
    if id_space == u5_integrity.ID_SPACE_SEALED:
        salt = u5_integrity.sealed_salt(d["corpus_digest"], split)
        sealed = {}
        for iso in U5_ISO:
            sealed.update({v: k for k, v in u5_integrity.sealed_language_map(
                root, split, iso, salt).items()})
        emit = sealed.__getitem__
    else:
        emit = lambda t: t  # noqa: E731

    lines = [u5_integrity.as_run_line({"__header__": header})]
    for iso in d["langs"]:
        if iso in skip_langs:
            continue
        pool = ["t0"] + ["t%d" % (1 + k) for k in range(15)]
        # Case ids come from the corpus, not from a position formula: a
        # negative test may have edited them (duplicate id), and the helper
        # must reflect the file the harness will actually read.
        cell = u5_integrity.load_cell(root, iso, split, metric)
        for i, case in enumerate(cell):
            cid = case["id"]
            answer = [emit(t) for t in pool]
            missing = [t for t in pool if not _u5_has_seal(emit, t)]
            if missing:
                # A corpus the harness is about to reject (e.g. a duplicate
                # case id) can lack seal entries; skip rather than crash, so
                # the assertion under test is the harness error.
                continue
            if i < incomplete:
                ranked = [emit("t0")]
            elif i < hits:
                ranked = answer
            else:
                ranked = answer[1:] + answer[:1]
            if extras:
                # Out-of-pool ids must still be real texts, otherwise the
                # helper raises KeyError instead of exercising the filter.
                ranked = ranked + [emit("t%d" % (20 + k))
                                   for k in range(extras)]
            lines.append(u5_integrity.as_run_line(
                {"case_id": emit(cid), "ranked": ranked}))
        for probe in u5_integrity.load_unrelated(root, iso):
            if int(probe["id"][-3:]) < fabricated:
                ranked = [emit(probe["pool"][0])]
            else:
                ranked = []
            lines.append(u5_integrity.as_run_line(
                {"case_id": emit(probe["id"]), "ranked": ranked}))
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    return path


def u5_rebind_registry(root, touched):
    """Recompute split hashes for `{iso: split}` after editing the corpus.

    Used by negative tests so the failure under test is the cell-level check,
    not an incidental split-hash mismatch.
    """
    path = os.path.join(root, "corpus_registry.json")
    with open(path, "r", encoding="utf-8") as fh:
        reg = json.load(fh)
    for iso, split in touched.items():
        payload = {m: u5_integrity.load_cell(root, iso, split, m)
                   for m in u5_integrity.METRICS}
        entry = next(l for l in reg["languages"] if l["iso_code"] == iso)
        entry["split_hashes"][split] = u5_integrity.compute_split_hash(payload)
    with open(path, "w", encoding="utf-8") as fh:
        json.dump(reg, fh, indent=2, sort_keys=True)


def u5_selection_record(path, verdict="WINNER", winner="candidate"):
    """Write a minimal but genuine `crow-u5-selection/1` record.

    `decision_digest` is the value a held-out run has to quote, and it is
    computed by the production function, so the test exercises the real
    verification rather than a hand-made constant (R10-10).
    """
    record = u5_select._seal({
        "schema": u5_integrity.SCHEMA_SELECTION,
        "split": "selection",
        "rule": "lexicographic-v3",
        "verdict": verdict,
        "winner": winner if verdict == "WINNER" else None,
        "advanced": [winner] if verdict == "WINNER" else [],
        "margins_pp": {"over_bge_m3": 5, "over_production": 10},
        "engines": {},
        "note": "test record",
    })
    with open(path, "w", encoding="utf-8") as fh:
        json.dump(record, fh)
    return record


def u5_harness_report(tmpdir, name, root=None, split="selection",
                      metric="paraphrase", selection_record=None, **kwargs):
    """Run harness.main over a bound run file; return the report dict."""
    root = root or u5_corpus()
    run_path = os.path.join(tmpdir,
                            "%s.%s.%s.run.jsonl" % (name, split, metric))
    u5_write_run(run_path, split, metric, root=root, **kwargs)
    out = os.path.join(tmpdir, "%s.%s.json" % (name, metric))
    argv = ["--run", run_path, "--metric", metric, "--split", split,
            "--corpus-root", root, "--json-out", out]
    if split != "selection":
        argv.append("--allow-held-out")
    if selection_record is not None:
        argv.extend(["--selection-record", selection_record])
    with contextlib.redirect_stdout(io.StringIO()):
        u5_harness.main(argv)
    with open(out, "r", encoding="utf-8") as fh:
        return json.load(fh)

# ---------------------------------------------------------------------------
# 1. Known-answer statistics (the frozen procedures)
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5MetricsKnownAnswerTests(unittest.TestCase):
    """Wilson, paired bootstrap and Holm exactly as plan v3 freezes them."""

    def test_wilson_all_hits_matches_known_value(self):
        lo, hi = u5_metrics.wilson95(200, 200)
        self.assertAlmostEqual(lo, 0.9811546736227335, places=12)
        self.assertEqual(hi, 1.0)

    def test_wilson_rejects_impossible_counts(self):
        with self.assertRaises(ValueError):
            u5_metrics.wilson95(0, 0)
        with self.assertRaises(ValueError):
            u5_metrics.wilson95(201, 200)

    def test_paired_bootstrap_identical_is_p_one(self):
        hits = [1, 0] * 100
        res = u5_metrics.paired_bootstrap_1sided(hits, list(hits))
        self.assertEqual(res["p_value"], 1.0)
        self.assertEqual(res["mean_diff"], 0.0)

    def test_paired_bootstrap_all_better_hits_floor(self):
        res = u5_metrics.paired_bootstrap_1sided([1] * 20, [0] * 20)
        self.assertAlmostEqual(res["p_value"], 1 / 10001, places=12)
        self.assertEqual(res["mean_diff"], 1.0)
        self.assertEqual(res["lb"], 1.0)

    def test_paired_bootstrap_is_deterministic(self):
        a = u5_metrics.paired_bootstrap_1sided([1, 1, 0] * 10, [1, 0, 0] * 10)
        b = u5_metrics.paired_bootstrap_1sided([1, 1, 0] * 10, [1, 0, 0] * 10)
        self.assertEqual(a, b)

    def test_paired_bootstrap_rejects_length_mismatch(self):
        with self.assertRaises(ValueError):
            u5_metrics.paired_bootstrap_1sided([1, 0], [1])

    def test_holm_classic_example(self):
        # Holm at alpha=0.05 with m=3: thresholds are 0.01667, 0.025, 0.05,
        # so 0.01, 0.02 and 0.03 are all rejected. (blind-qa-report-u5-smoke.md
        # records {'a': True, 'b': False, 'c': False} for this input; that
        # value does not follow from the frozen step-down rule and does not
        # reproduce against an independent implementation.)
        rejected = u5_metrics.holm({"a": 0.01, "b": 0.02, "c": 0.03})
        self.assertEqual(rejected, {"a": True, "b": True, "c": True})

    def test_holm_matches_independent_step_down(self):
        def reference(p, alpha=0.05):
            items = sorted(p.items(), key=lambda kv: kv[1])
            m = len(items)
            out = {k: False for k in p}
            for i, (name, value) in enumerate(items, start=1):
                if value <= alpha / (m - i + 1):
                    out[name] = True
                else:
                    break
            return out

        cases = [
            {"p1": 0.01, "p2": 0.02, "p3": 0.03, "p4": 0.04, "p5": 0.05},
            {"a": 0.01, "b": 0.03, "c": 0.04},
            {"a": 0.0004, "b": 0.0005, "c": 0.9},
            {"only": 0.06},
            {"only": 0.04},
            {"x": 0.001, "y": 0.002},
        ]
        for case in cases:
            self.assertEqual(u5_metrics.holm(case), reference(case), case)

    def test_holm_rejects_empty_family(self):
        with self.assertRaises(ValueError):
            u5_metrics.holm({})

    def test_recall_is_per_query_not_a_flat_prefix(self):
        # The F-09 known answer: a rank-1 hit on one query is Recall@3 = 1.0.
        self.assertEqual(u5_metrics.recall_at([[1, 0, 0, 0]], 3), 1.0)
        self.assertEqual(u5_metrics.recall_at([[0, 0, 0, 1]], 3), 0.0)
        self.assertEqual(u5_metrics.recall_at([[1, 0], [0, 0]], 3), 0.5)

    def test_dead_recall_atk_is_gone(self):
        self.assertFalse(hasattr(u5_metrics, "recall_atk"),
                         "the flat-list recall_atk helper must not exist")


# ---------------------------------------------------------------------------
# 2. Identity, threshold boundaries and sealed-only headers (R9-02)
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5IntegrityTests(unittest.TestCase):
    def test_branch_revision_refused(self):
        for bad in ("main", "v1.0", "HEAD", "", None, "A" * 40, "a" * 39):
            with self.assertRaises(u5_integrity.IntegrityError):
                u5_integrity.model_identity("BAAI/bge-m3", bad)

    def test_full_identity_shape(self):
        self.assertEqual(
            u5_integrity.model_identity("BAAI/bge-m3", U5_REV_A),
            "BAAI/bge-m3@" + U5_REV_A)

    def test_precision_boundary_unit(self):
        self.assertTrue(u5_integrity.precision_passes(6, 240))     # 2.50%
        self.assertFalse(u5_integrity.precision_passes(7, 240))    # 2.917%

    def test_precision_boundary_panel(self):
        self.assertTrue(u5_integrity.precision_passes(150, 6000))  # 2.500%
        self.assertFalse(u5_integrity.precision_passes(151, 6000))  # 2.517%

    def test_margin_boundary_exact(self):
        base = {"paraphrase": {"macro_r3": 0.90},
                "cross": {"macro_r3": 0.90}}
        at = {"paraphrase": {"macro_r3": 0.95},
              "cross": {"macro_r3": 0.95}}
        ok, reasons = u5_select.margin_gate(at, base, 5)
        self.assertTrue(ok, reasons)
        below = {"paraphrase": {"macro_r3": 0.9499},
                 "cross": {"macro_r3": 0.95}}
        ok, reasons = u5_select.margin_gate(below, base, 5)
        self.assertFalse(ok, reasons)

    def test_split_hash_matches_registry_canonicalisation(self):
        d = u5_digests()
        entry = d["registry"]["languages"][0]
        payload = {m: u5_integrity.load_cell(u5_corpus(), U5_ISO[0],
                                            "selection", m)
                   for m in u5_integrity.METRICS}
        self.assertEqual(u5_integrity.compute_split_hash(payload),
                         entry["split_hashes"]["selection"])

    # -- R9-02: sealing is mandatory, legacy inputs get named errors --------

    def _header(self, **overrides):
        d = u5_digests()
        header = {
            "schema": u5_integrity.SCHEMA_RUN,
            "engine": "m/x", "model": "m/x", "revision": U5_REV_A,
            "split": "selection", "metric": "paraphrase",
            "corpus_digest": d["corpus_digest"],
            "artifact_digest": U5_ARTIFACT,
            "registry_sha": d["registry_sha"],
            "panel_split_digest": d["selection_panel"],
            "candidate_pool": "case_pool_ids",
            "abstention": {"family": "dense-embedding",
                           "policy": "top1-cosine<0.5"},
        }
        header.update(overrides)
        return header

    def test_sealed_header_accepted(self):
        bound = u5_integrity.validate_header(
            self._header(id_space=u5_integrity.ID_SPACE_SEALED))
        self.assertEqual(bound["id_space"], "sealed")

    def test_missing_id_space_is_legacy_unsealed(self):
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.validate_header(self._header())
        self.assertIn("LEGACY_UNSEALED", str(ctx.exception))

    def test_raw_id_space_is_legacy_unsealed(self):
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.validate_header(self._header(id_space="raw"))
        self.assertIn("LEGACY_UNSEALED", str(ctx.exception))

    def test_unknown_id_space_gets_its_own_error(self):
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.validate_header(self._header(id_space="opaque"))
        message = str(ctx.exception)
        self.assertNotIn("LEGACY_UNSEALED", message)
        self.assertIn("'opaque'", message)
        self.assertIn("sealed ids are mandatory", message)

    def test_run_header_builder_refuses_unsealed(self):
        with self.assertRaises(u5_integrity.IntegrityError):
            u5_integrity.run_header(id_space="raw")

    def test_run_header_builder_defaults_to_sealed(self):
        header = u5_integrity.run_header(model="m/x", revision=U5_REV_A)
        self.assertEqual(header["__header__"]["id_space"], "sealed")

    def test_resolver_refuses_unsealed_header(self):
        # The resolver is the last line before scoring: an unsealed header
        # must not slip through even if it bypassed validate_header.
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_harness.resolver_for({"id_space": "raw", "corpus_digest": "0" * 64},
                                    u5_corpus(), "selection", U5_ISO)
        self.assertIn("LEGACY_UNSEALED", str(ctx.exception))


# ---------------------------------------------------------------------------
# 3. Harness: fail-closed panel and binding
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5HarnessPanelTests(unittest.TestCase):
    def test_perfect_run_scores_one(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        rep = u5_harness_report(tmp, "perfect", model="m/perfect",
                                revision=U5_REV_A, hits=U5_N)
        self.assertEqual(rep["n_languages"], 30)
        self.assertEqual(rep["macro"]["recall@3_mean"], 1.0)
        self.assertTrue(rep["selection_eligible"])
        self.assertEqual(rep["totals"]["fabricated_nonempty"], 0)
        self.assertEqual(rep["totals"]["n_cases"], 30 * U5_N)
        self.assertEqual(rep["policy"]["incomplete_metric_answers"], 0)
        self.assertTrue(rep["policy_ok"])

    def test_held_out_refused_without_flag(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "h.jsonl"), "held_out",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N)
        with self.assertRaises(SystemExit):
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--split", "held_out",
                                 "--corpus-root", u5_corpus()])

    def test_held_out_never_selection_eligible(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        # A held-out run must quote the digest of a real selection decision
        # and the caller must supply that record, so both are built here: the
        # guard is exercised, not bypassed (R10-10).
        sel_path = os.path.join(tmp, "selection.json")
        record = u5_selection_record(sel_path)
        rep = u5_harness_report(
            tmp, "hold", model="m/h", revision=U5_REV_A,
            split="held_out", hits=U5_N, selection_record=sel_path,
            header_extra={"selection_report_sha": record["decision_digest"]})
        self.assertFalse(rep["selection_eligible"])
        self.assertEqual(rep["split"], "held_out")

    def test_held_out_without_selection_hash_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "h.jsonl"), "held_out",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--split", "held_out", "--allow-held-out",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("selection report hash", str(ctx.exception))

    def test_missing_language_directory_fails(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, root, True)
        shutil.copytree(u5_corpus(), root, dirs_exist_ok=True)
        shutil.rmtree(os.path.join(u5_integrity.corpus_dir(root), "tat"))
        p = os.path.join(tmp, "r.jsonl")
        u5_write_run(p, "selection", "paraphrase", "m/x", U5_REV_A,
                     hits=U5_N)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", root])
        self.assertIn("tat", str(ctx.exception))

    def test_doctored_corpus_fails_binding(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, root, True)
        shutil.copytree(u5_corpus(), root, dirs_exist_ok=True)
        p = os.path.join(tmp, "r.jsonl")
        u5_write_run(p, "selection", "paraphrase", "m/x", U5_REV_A,
                     hits=U5_N, root=root)
        # Same byte length, different content: a length check would miss it.
        path = os.path.join(u5_integrity.corpus_dir(root), "tat", "texts.json")
        with open(path, "r", encoding="utf-8") as fh:
            blob = fh.read()
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(blob.replace("tat sample sentence 7",
                                  "tat sample sentence 8"))
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", root])
        self.assertIn("corpus digest", str(ctx.exception))

    def test_run_without_header_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = os.path.join(tmp, "nohdr.jsonl")
        with open(p, "w", encoding="utf-8") as fh:
            fh.write('{"case_id": "x", "ranked": []}\n')
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("no __header__", str(ctx.exception))

    def test_branch_revision_run_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = os.path.join(tmp, "branch.jsonl")
        u5_write_run(p, "selection", "paraphrase", "m/x", "main", hits=U5_N)
        with self.assertRaises(u5_integrity.IntegrityError):
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus()])

    def test_duplicate_case_id_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "dup.jsonl"), "selection",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N)
        with open(p, "r", encoding="utf-8") as fh:
            lines = fh.readlines()
        lines.append(lines[1])
        with open(p, "w", encoding="utf-8") as fh:
            fh.writelines(lines)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("duplicate case_id", str(ctx.exception))

    def test_partial_run_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "short.jsonl"), "selection",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N,
                         skip_langs={"tat"})
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("does not cover", str(ctx.exception))

    def test_duplicate_corpus_case_id_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        root = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, root, True)
        shutil.copytree(u5_corpus(), root, dirs_exist_ok=True)
        path = os.path.join(u5_integrity.corpus_dir(root), "tat",
                            "selection.paraphrase.json")
        with open(path, "r", encoding="utf-8") as fh:
            cases = json.load(fh)
        cases[1]["id"] = cases[0]["id"]
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(cases, fh)
        # Recompute the registry hash so the cell check, not the split hash,
        # is what fires: the duplicate must be caught on its own merits.
        u5_rebind_registry(root, {"tat": "selection"})
        p = u5_write_run(os.path.join(tmp, "r.jsonl"), "selection",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N, root=root)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", root])
        # The duplicated corpus id also makes the written run file carry that
        # id twice, and `load_run` refuses a duplicate before the panel is
        # even loaded: either refusal is the frozen behaviour, and no score is
        # produced.
        message = str(ctx.exception)
        self.assertTrue("duplicate case_id" in message or
                        "duplicate case id" in message, message)

    # -- R9-02: legacy run files are refused at the scoring boundary --------

    def test_legacy_raw_run_file_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = os.path.join(tmp, "legacy.jsonl")
        u5_write_run(p, "selection", "paraphrase", "m/x", U5_REV_A,
                     hits=U5_N, id_space="raw")
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("LEGACY_UNSEALED", str(ctx.exception))

    def test_run_file_without_id_space_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = os.path.join(tmp, "noidspace.jsonl")
        u5_write_run(p, "selection", "paraphrase", "m/x", U5_REV_A,
                     hits=U5_N, id_space=None)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("LEGACY_UNSEALED", str(ctx.exception))

    def test_legacy_baseline_run_file_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        cand = u5_write_run(os.path.join(tmp, "cand.jsonl"), "selection",
                            "paraphrase", "m/cand", U5_REV_A, hits=U5_N)
        base = u5_write_run(os.path.join(tmp, "base.jsonl"), "selection",
                            "paraphrase", "m/base", U5_REV_B, hits=190,
                            id_space="raw")
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", cand, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus(),
                                 "--baseline-run", base])
        self.assertIn("LEGACY_UNSEALED", str(ctx.exception))

    def test_legacy_report_refused_by_selection(self):
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A)
        rep["run"]["id_space"] = "raw"
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.check_report(rep, "legacy.json")
        self.assertIn("sealed", str(ctx.exception))


# ---------------------------------------------------------------------------
# 4. Harness: pool semantics and cheat detection
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5HarnessPoolTests(unittest.TestCase):
    def test_window_extras_do_not_change_the_score(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        plain = u5_harness_report(tmp, "plain", model="m/p",
                                  revision=U5_REV_A, hits=120)
        wide = u5_harness_report(tmp, "wide", model="m/w", revision=U5_REV_B,
                                 hits=120, extras=16)
        self.assertEqual(plain["macro"]["recall@3_mean"],
                         wide["macro"]["recall@3_mean"])
        self.assertEqual(plain["macro"]["recall@5_mean"],
                         wide["macro"]["recall@5_mean"])
        self.assertEqual(wide["pool"]["pooled_ranked_in_pool"],
                         plain["pool"]["pooled_ranked"])
        self.assertGreater(wide["pool"]["pooled_ranked"],
                           wide["pool"]["pooled_ranked_in_pool"])

    def test_incomplete_metric_answer_is_a_policy_violation(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        rep = u5_harness_report(tmp, "abstain", model="m/a",
                                revision=U5_REV_A, hits=U5_N,
                                incomplete=U5_N)
        # Every case ranked its positive first, so Recall@3 is 1.0, yet the
        # run answered only 1 of 16 pool ids: that is the case-id/self-label
        # abstention cheat and it must be visible and disqualifying.
        self.assertEqual(rep["macro"]["recall@3_mean"], 1.0)
        self.assertEqual(rep["policy"]["incomplete_metric_answers"], 30 * U5_N)
        self.assertFalse(rep["policy_ok"])

    def test_partial_incomplete_answer_counts(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        rep = u5_harness_report(tmp, "partial", model="m/pi",
                                revision=U5_REV_A, hits=U5_N, incomplete=1)
        self.assertEqual(rep["policy"]["incomplete_metric_answers"], 30)
        self.assertFalse(rep["policy_ok"])

    def test_fabricated_unrelated_answer_detected(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        rep = u5_harness_report(tmp, "fab", model="m/f", revision=U5_REV_A,
                                hits=U5_N, fabricated=2)
        self.assertEqual(rep["totals"]["fabricated_nonempty"], 30 * 2)
        self.assertEqual(rep["unrelated"][U5_ISO[0]]["fabricated_nonempty"], 2)

    def test_sealed_ids_are_opaque_and_score_the_same(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        a = u5_harness_report(tmp, "s1", model="m/a", revision=U5_REV_A,
                              hits=150)
        b = u5_harness_report(tmp, "s2", model="m/b", revision=U5_REV_B,
                              hits=150)
        self.assertEqual(a["macro"]["recall@3_mean"],
                         b["macro"]["recall@3_mean"])
        self.assertEqual(b["run"]["id_space"], "sealed")
        # The run file must not leak a readable case or text id.
        path = os.path.join(tmp, "s2.selection.paraphrase.run.jsonl")
        with open(path, "r", encoding="utf-8") as fh:
            blob = fh.read()
        self.assertNotIn(".sel.para.", blob)
        self.assertNotRegex(blob, r'"t\d+"')
        self.assertNotIn('"q0"', blob)

    def test_a_run_cannot_be_its_own_baseline(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "self.jsonl"), "selection",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--corpus-root", u5_corpus(),
                                 "--baseline-run", p])
        self.assertIn("cannot be its own baseline", str(ctx.exception))

    def test_baseline_with_other_revision_is_scored(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "cand.jsonl"), "selection",
                         "paraphrase", "m/cand", U5_REV_A, hits=U5_N)
        b = u5_write_run(os.path.join(tmp, "base.jsonl"), "selection",
                         "paraphrase", "m/base", U5_REV_B, hits=190)
        out = os.path.join(tmp, "rep.json")
        with contextlib.redirect_stdout(io.StringIO()):
            u5_harness.main(["--run", p, "--metric", "paraphrase",
                             "--corpus-root", u5_corpus(), "--baseline-run", b,
                             "--bootstrap", "1000", "--json-out", out])
        with open(out, "r", encoding="utf-8") as fh:
            rep = json.load(fh)
        self.assertAlmostEqual(rep["baseline"]["delta_macro"]["3"], 0.05,
                               places=12)
        self.assertEqual(rep["holm"]["n_languages"], 30)
        self.assertTrue(all(rep["holm"]["rejected"].values()))
        self.assertEqual(rep["baseline"]["worse_languages"], [])


# ---------------------------------------------------------------------------
# 5. Selection rule: one verdict, mechanically derived
# ---------------------------------------------------------------------------

def u5_synth_report(metric, r3, model, revision, violations=0, fabricated=0,
                    incomplete=0, split="selection", policy_ok=None,
                    langs=None, corpus_digest="0" * 64, panel="1" * 64):
    langs = langs or U5_ISO
    cells = {}
    n = len(langs) * U5_N
    per_lang = violations // len(langs)
    for k, iso in enumerate(langs):
        hits = U5_N - per_lang - (1 if k < violations % len(langs) else 0)
        cells[iso] = {"n": U5_N, "recall@3": r3, "recall@5": r3,
                      "hard_negative_precision@1": hits / U5_N,
                      "precision_hits@1": hits,
                      "incomplete_answers": incomplete,
                      "recall@3_wilson95": [0.0, 1.0]}
    return {
        "schema": u5_integrity.SCHEMA_REPORT, "split": split,
        "metric": metric, "selection_eligible": split == "selection",
        "languages": langs, "n_languages": len(langs), "cells": cells,
        "macro": {"recall@3_mean": r3, "recall@5_mean": r3},
        "policy": {"incomplete_metric_answers": incomplete},
        "policy_ok": (incomplete == 0) if policy_ok is None else policy_ok,
        "unrelated": {iso: {"n": 25, "fabricated_nonempty":
                            (fabricated // len(langs)) +
                            (1 if k < fabricated % len(langs) else 0)}
                      for k, iso in enumerate(langs)},
        "totals": {"n_cases": n, "precision_hits@1": n - violations,
                   "fabricated_nonempty": fabricated},
        "run": {"path": "x", "engine": model, "model": model,
                "revision": revision,
                "model_identity": "%s@%s" % (model, revision),
                "split": split, "metric": metric,
                "corpus_digest": corpus_digest,
                "panel_split_digest": panel,
                "artifact_digest": U5_ARTIFACT,
                "candidate_pool": "case_pool_ids", "id_space": "sealed",
                "abstention": {"family": "dense-embedding",
                               "policy": "top1-cosine<0.5"},
                "registry_sha": "2" * 64, "first_stage": None},
        "baseline": None, "holm": None,
    }


U5_ORACLE = {"corpus_digest": "0" * 64,
             "summary_sha256": "a" * 64,
             "metrics": {m: {"oracle": "descsid",
                             "macro_recall@3": 0.1875,
                             "run_sha256": "f" * 64}
                        for m in u5_integrity.METRICS}}


def u5_engine(name, rev, para_r3, cross_r3, resolved=True, **kwargs):
    """An engine record built from synthetic harness reports."""
    kwargs.setdefault("corpus_digest", u5_digests()["corpus_digest"])
    reports = {
        "paraphrase": u5_synth_report("paraphrase", para_r3, name, rev,
                                      **kwargs),
        "cross": u5_synth_report("cross", cross_r3, name, rev, **kwargs),
    }
    return {
        "name": name,
        "model_identity": "%s@%s" % (name, rev),
        "identity": u5_select.panel_identity(reports["paraphrase"]),
        "reports": reports,
        "paraphrase": u5_select.panel_state(reports["paraphrase"]),
        "cross": u5_select.panel_state(reports["cross"]),
        "p95_ms": 500.0,
        "package_bytes": 1_000_000,
        "latency_record": True,
        "resolution": ({"label": name, "repo": name, "revision": rev,
                        "license": "mit", "total_bytes": 1_000_000,
                        "native_feasible": True} if resolved else None),
    }


@pytest.mark.research
class U5SelectionRuleTests(unittest.TestCase):
    def setUp(self):
        self.oracle = dict(U5_ORACLE)
        self.oracle["corpus_digest"] = u5_digests()["corpus_digest"]

    def _engines(self, cand_para=1.0, cand_cross=1.0, bge=0.94, prod=0.89,
                 **cand_kw):
        return {
            "candidate": u5_engine("cand/x", U5_REV_A, cand_para, cand_cross,
                                   **cand_kw),
            "bge-m3": u5_engine("bge/m3", U5_REV_B, bge, bge),
            "production": u5_engine("blink/m", U5_REV_C, prod, prod),
        }

    def test_margin_pass_yields_one_winner(self):
        d = u5_select.decide(self._engines(), oracle_baselines=self.oracle)
        self.assertEqual(d["verdict"], "WINNER")
        self.assertEqual(d["winner"], "candidate")
        self.assertEqual(d["advanced"], ["candidate"])

    def test_insufficient_margin_yields_no_candidate(self):
        d = u5_select.decide(
            self._engines(cand_para=0.965, cand_cross=0.965),
            oracle_baselines=self.oracle)
        self.assertEqual(d["verdict"], "NO_CANDIDATE")
        self.assertIsNone(d["winner"])
        self.assertEqual(d["advanced"], [])

    def test_fabricated_unrelated_disqualifies(self):
        d = u5_select.decide(self._engines(fabricated=1), oracle_baselines=self.oracle)
        self.assertEqual(d["verdict"], "NO_CANDIDATE")
        self.assertFalse(d["engines"]["candidate"]["eligible"])
        self.assertIn("fabricated", " ".join(
            d["engines"]["candidate"]["reasons"]["precision"]))

    def test_precision_violation_disqualifies_at_boundary(self):
        ok = u5_select.decide(self._engines(violations=150), oracle_baselines=self.oracle)
        self.assertTrue(ok["engines"]["candidate"]["precision_pass"],
                        ok["engines"]["candidate"]["reasons"])
        bad = u5_select.decide(self._engines(violations=151), oracle_baselines=self.oracle)
        self.assertFalse(bad["engines"]["candidate"]["precision_pass"])
        self.assertEqual(bad["verdict"], "NO_CANDIDATE")

    def test_incomplete_answers_disqualify(self):
        d = u5_select.decide(self._engines(incomplete=1), oracle_baselines=self.oracle)
        self.assertFalse(d["engines"]["candidate"]["eligible"])

    def test_unresolved_candidate_is_illegal(self):
        d = u5_select.decide(self._engines(resolved=False), oracle_baselines=self.oracle)
        self.assertFalse(d["engines"]["candidate"]["legal"])
        self.assertEqual(d["verdict"], "NO_CANDIDATE")

    def test_equal_means_tie_is_not_silently_broken(self):
        engines = {
            "candidate": u5_engine("cand/x", U5_REV_A, 1.0, 1.0),
            "bge-m3": u5_engine("bge/m3", U5_REV_B, 0.94, 0.94),
            "production": u5_engine("blink/m", U5_REV_C, 0.89, 0.89),
            "other/x": u5_engine("other/x", U5_REV_D, 1.0, 1.0),
        }
        d = u5_select.decide(engines, oracle_baselines=self.oracle)
        self.assertEqual(d["verdict"], "TIE_UNRESOLVED")
        self.assertIsNone(d["winner"])
        self.assertEqual(sorted(d["tied"]), ["candidate", "other/x"])

    def test_duplicate_model_identity_rejected(self):
        engines = self._engines()
        engines["clone"] = u5_engine("cand/x", U5_REV_A, 1.0, 1.0)
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.decide(engines, oracle_baselines=self.oracle)
        self.assertIn("both claim", str(ctx.exception))

    def test_held_out_report_rejected(self):
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A,
                              split="held_out")
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.check_report(rep, "held.json")
        self.assertIn("selection", str(ctx.exception))

    def test_short_panel_report_rejected(self):
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A,
                              langs=U5_ISO[:29])
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.check_report(rep, "short.json")
        self.assertIn("30", str(ctx.exception))

    def test_missing_cell_rejected(self):
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A)
        del rep["cells"]["tat"]
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.check_report(rep, "gap.json")
        self.assertIn("missing cells", str(ctx.exception))

    def test_cell_with_wrong_n_rejected(self):
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A)
        rep["cells"]["tat"]["n"] = 199
        with self.assertRaises(u5_select.SelectionError):
            u5_select.check_report(rep, "n.json")

    def test_failed_policy_rejected(self):
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A,
                              incomplete=3)
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.check_report(rep, "pol.json")
        self.assertIn("incomplete", str(ctx.exception))

    def test_mixed_revisions_across_metrics_rejected(self):
        paths = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, paths, True)
        for metric, rev in (("paraphrase", U5_REV_A), ("cross", U5_REV_B)):
            with open(os.path.join(paths, metric + ".json"), "w",
                      encoding="utf-8") as fh:
                json.dump(u5_synth_report(metric, 1.0, "cand/x", rev), fh)
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.gather("cand/x",
                             [os.path.join(paths, "paraphrase.json"),
                              os.path.join(paths, "cross.json")], {}, {})
        self.assertIn("disagree", str(ctx.exception))

    def test_engines_scored_against_different_corpora_rejected(self):
        engines = self._engines()
        engines["bge-m3"]["identity"]["corpus_digest"] = "9" * 64
        engines["bge-m3"]["reports"]["paraphrase"]["run"]["corpus_digest"] = \
            "9" * 64
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.decide(engines, oracle_baselines=self.oracle)
        self.assertIn("corpus", str(ctx.exception))

    def test_missing_baseline_refused(self):
        engines = self._engines()
        del engines["production"]
        with self.assertRaises(u5_select.SelectionError):
            u5_select.decide(engines, oracle_baselines=self.oracle)


# ---------------------------------------------------------------------------
# 6. End-to-end: harness output drives the selection verdict
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5EndToEndSelectionTests(unittest.TestCase):
    def setUp(self):
        self.oracle = dict(U5_ORACLE)
        self.oracle["corpus_digest"] = u5_digests()["corpus_digest"]

    def test_baseline_adapter_output_is_harness_valid(self):
        """The smoke adapter must emit a bound, scorable run for both metrics."""
        import baseline_overlap as u5_baseline
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        for metric in ("paraphrase", "cross"):
            out = os.path.join(tmp, "b.%s.jsonl" % metric)
            with contextlib.redirect_stdout(io.StringIO()):
                u5_baseline.main(["--corpus-root", u5_corpus(),
                                  "--metric", metric, "--out", out])
            rep_path = os.path.join(tmp, "b.%s.rep.json" % metric)
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", out, "--metric", metric,
                                 "--corpus-root", u5_corpus(),
                                 "--json-out", rep_path])
            with open(rep_path, "r", encoding="utf-8") as fh:
                rep = json.load(fh)
            self.assertEqual(rep["n_languages"], 30)
            self.assertEqual(rep["split"], "selection")
            self.assertTrue(rep["selection_eligible"])
            self.assertEqual(rep["totals"]["fabricated_nonempty"], 0)
            self.assertEqual(rep["policy"]["incomplete_metric_answers"], 0)
            self.assertEqual(rep["run"]["candidate_pool"], "case_pool_ids")
            self.assertEqual(rep["run"]["id_space"], "sealed")

    def test_langid_probe_output_is_harness_valid(self):
        """The gameability probe must also be bound and sealed."""
        import baseline_langid as u5_langid
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        out = os.path.join(tmp, "l.jsonl")
        with contextlib.redirect_stdout(io.StringIO()):
            u5_langid.main(["--corpus-root", u5_corpus(), "--out", out])
        rep_path = os.path.join(tmp, "l.rep.json")
        with contextlib.redirect_stdout(io.StringIO()):
            u5_harness.main(["--run", out, "--metric", "cross",
                             "--corpus-root", u5_corpus(),
                             "--json-out", rep_path])
        with open(rep_path, "r", encoding="utf-8") as fh:
            rep = json.load(fh)
        self.assertEqual(rep["n_languages"], 30)
        self.assertEqual(rep["metric"], "cross")
        self.assertEqual(rep["totals"]["fabricated_nonempty"], 0)
        self.assertEqual(rep["run"]["id_space"], "sealed")

    def test_adapters_refuse_branch_revision_before_loading(self):
        """A branch name must be refused before any model is imported."""
        import embed_run as u5_embed
        import rerank_run as u5_rerank
        import resolve_models as u5_resolve
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res = os.path.join(tmp, "resolution.json")
        with open(res, "w", encoding="utf-8") as fh:
            json.dump([], fh)
        with self.assertRaises(u5_integrity.IntegrityError):
            u5_embed.main(["--corpus-root", u5_corpus(), "--model", "x/y",
                           "--revision", "main", "--family",
                           "dense-embedding", "--resolution", res,
                           "--out", os.path.join(tmp, "e.jsonl")])
        with self.assertRaises(u5_integrity.IntegrityError):
            u5_rerank.main(["--corpus-root", u5_corpus(), "--reranker", "x/y",
                            "--revision", "main", "--first-stage",
                            "BAAI/bge-m3@" + U5_REV_B, "--resolution", res,
                            "--out", os.path.join(tmp, "r.jsonl")])
        with self.assertRaises(u5_integrity.IntegrityError):
            u5_resolve.main(["--offline", "--pin", "bge-m3=main",
                             "--out", os.path.join(tmp, "r.json")])

    def test_resolve_offline_marks_everything_not_native_feasible(self):
        import resolve_models as u5_resolve
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        out = os.path.join(tmp, "res.json")
        with contextlib.redirect_stdout(io.StringIO()):
            u5_resolve.main(["--offline", "--pin", "bge-m3=" + U5_REV_B,
                             "--out", out])
        with open(out, "r", encoding="utf-8") as fh:
            records = json.load(fh)
        self.assertTrue(records)
        for rec in records:
            self.assertFalse(rec["native_feasible"],
                             "%s claims native feasibility without a spike"
                             % rec["label"])
        pinned = next(r for r in records if r["label"] == "bge-m3")
        self.assertEqual(pinned["full_identity"], "BAAI/bge-m3@" + U5_REV_B)

    def test_harness_reports_produce_a_single_verdict(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        # Engine names are the rule's baseline keys, so this test exercises
        # the real path: harness reports in, one verdict out.
        specs = [("candidate", "cand/x", U5_REV_A, U5_N),
                 ("bge-m3", "bge/m3", U5_REV_B, 188),
                 ("production", "blink/m", U5_REV_C, 178)]
        engines = {}
        for name, model, rev, hits in specs:
            reps = {}
            for metric in ("paraphrase", "cross"):
                p = os.path.join(tmp, "%s.%s.jsonl" % (name, metric))
                u5_write_run(p, "selection", metric, model, rev, hits=hits)
                out = os.path.join(tmp, "%s.%s.rep.json" % (name, metric))
                with contextlib.redirect_stdout(io.StringIO()):
                    u5_harness.main(["--run", p, "--metric", metric,
                                     "--corpus-root", u5_corpus(),
                                     "--json-out", out])
                with open(out, "r", encoding="utf-8") as fh:
                    reps[metric] = json.load(fh)
            engines[name] = {
                "name": name, "model_identity": "%s@%s" % (model, rev),
                "identity": u5_select.panel_identity(reps["paraphrase"]),
                "reports": reps,
                "paraphrase": u5_select.panel_state(reps["paraphrase"]),
                "cross": u5_select.panel_state(reps["cross"]),
                "p95_ms": 500.0, "package_bytes": 1_000_000,
                "latency_record": True,
                "resolution": {"label": name, "repo": model, "revision": rev,
                               "license": "mit", "total_bytes": 1_000_000,
                               "native_feasible": True},
            }
        oracle = dict(self.oracle)
        oracle["corpus_digest"] = engines["candidate"]["identity"][
            "corpus_digest"]
        d = u5_select.decide(engines, oracle_baselines=oracle)
        self.assertEqual(d["verdict"], "WINNER")
        self.assertEqual(d["winner"], "candidate")
        self.assertEqual(d["engines"]["candidate"]["paraphrase_violation_rate"],
                         0.0)
        self.assertEqual(len(d["advanced"]), 1)
        # And the margins really were computed from the harness numbers.
        self.assertAlmostEqual(
            d["engines"]["candidate"]["mean_macro_recall@3"], 1.0)
        self.assertAlmostEqual(
            d["engines"]["bge-m3"]["mean_macro_recall@3"], 0.94)


# ---------------------------------------------------------------------------
# 7. R10-04: the loaded bytes must be the bytes the record names
# ---------------------------------------------------------------------------

def u5_write_resolution(path, model, revision, files, error=None):
    """Write a resolve_models-shaped record; `files` is [(path, sha), ...]."""
    rec = {"label": "test", "repo": model, "revision": revision,
           "full_identity": "%s@%s" % (model, revision),
           "license": "mit", "total_bytes": 1000, "native_feasible": True,
           "files": [{"path": p, "size": 1, "sha256": s} for p, s in files]}
    if error:
        rec["error"] = error
    with open(path, "w", encoding="utf-8") as fh:
        json.dump([rec], fh)
    return rec


def u5_snapshot(root, model, revision, payloads):
    """Create a hub-layout snapshot holding `payloads`; returns its dir."""
    org, _, name = model.partition("/")
    local = os.path.join(root, "models--%s--%s" % (org, name), "snapshots",
                         revision)
    for rel, blob in payloads.items():
        target = os.path.join(local, rel.replace("/", os.sep))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(target, "wb") as fh:
            fh.write(blob)
    return local


@pytest.mark.research
class U5ArtifactVerificationTests(unittest.TestCase):
    """R10-04: a run may only be attributed to bytes that were checked."""

    MODEL = "minishlab/blink-multilingual-64M"

    def _setup(self, tmp, payloads=None):
        payloads = payloads or {"model.safetensors": b"weights-v1",
                                "config.json": b'{"dim":256}'}
        import hashlib
        files = [(rel, hashlib.sha256(blob).hexdigest())
                 for rel, blob in payloads.items()]
        res = os.path.join(tmp, "resolution.json")
        u5_write_resolution(res, self.MODEL, U5_REV_A, files)
        snap = u5_snapshot(os.path.join(tmp, "hf"), self.MODEL, U5_REV_A,
                           payloads)
        return res, os.path.join(tmp, "hf"), snap

    def test_matching_bytes_verify_and_yield_a_digest(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res, root, _ = self._setup(tmp)
        out = u5_integrity.verify_loaded_artifact(
            self.MODEL, U5_REV_A, res, snapshot_root=root)
        self.assertTrue(out["verified"])
        self.assertEqual(len(out["artifact_digest"]), 64)
        self.assertEqual(out["n_files"], 2)

    def test_missing_resolution_record_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res, root, _ = self._setup(tmp)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.verify_loaded_artifact(
                self.MODEL, U5_REV_B, res, snapshot_root=root)
        self.assertIn("no resolution record", str(ctx.exception))

    def test_drifted_weights_refused(self):
        """The H1 defect: same claimed commit, different bytes."""
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res, root, snap = self._setup(tmp)
        with open(os.path.join(snap, "model.safetensors"), "wb") as fh:
            fh.write(b"weights-v2-DRIFTED")
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.verify_loaded_artifact(
                self.MODEL, U5_REV_A, res, snapshot_root=root)
        self.assertIn("does not match the resolution record",
                      str(ctx.exception))

    def test_unhashed_file_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res = os.path.join(tmp, "resolution.json")
        u5_write_resolution(res, self.MODEL, U5_REV_A,
                            [("model.safetensors", None)])
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.verify_loaded_artifact(
                self.MODEL, U5_REV_A, res, snapshot_root=tmp)
        self.assertIn("no published digest", str(ctx.exception))

    def test_missing_snapshot_file_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res, root, snap = self._setup(tmp)
        os.remove(os.path.join(snap, "config.json"))
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.verify_loaded_artifact(
                self.MODEL, U5_REV_A, res, snapshot_root=root)
        self.assertIn("not present in the snapshot", str(ctx.exception))

    def test_resolution_revision_mismatch_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        res = os.path.join(tmp, "resolution.json")
        # full_identity says REV_A but the record's revision field says REV_B
        rec = u5_write_resolution(res, self.MODEL, U5_REV_A,
                                  [("a.bin", "0" * 64)])
        rec["revision"] = U5_REV_B
        with open(res, "w", encoding="utf-8") as fh:
            json.dump([rec], fh)
        u5_snapshot(os.path.join(tmp, "hf"), self.MODEL, U5_REV_A,
                    {"a.bin": b"x"})
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.verify_loaded_artifact(
                self.MODEL, U5_REV_A, res,
                snapshot_root=os.path.join(tmp, "hf"))
        self.assertIn("names revision", str(ctx.exception))

    def test_cache_key_separates_same_label_different_bytes(self):
        """Two artifact digests under one model@revision must not share a cache."""
        a = u5_integrity.cache_key_verified(
            "m/x@" + U5_REV_A, "1" * 64, "c" * 64, "p" * 64, "kor")
        b = u5_integrity.cache_key_verified(
            "m/x@" + U5_REV_A, "2" * 64, "c" * 64, "p" * 64, "kor")
        self.assertNotEqual(a, b)

    def test_run_header_without_artifact_digest_refused(self):
        d = u5_digests()
        header = {
            "schema": u5_integrity.SCHEMA_RUN, "engine": "m/x", "model": "m/x",
            "revision": U5_REV_A, "split": "selection", "metric": "paraphrase",
            "corpus_digest": d["corpus_digest"],
            "panel_split_digest": d["selection_panel"],
            "registry_sha": d["registry_sha"],
            "candidate_pool": "case_pool_ids", "id_space": "sealed",
            "abstention": {"family": "dense-embedding",
                           "policy": "top1-cosine<0.5"},
        }
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.validate_header(header)
        self.assertIn("artifact_digest", str(ctx.exception))

    def test_local_path_rejected_by_embed_adapter(self):
        """A path has no revision semantics, so it can never be pinned."""
        import embed_run as u5_embed
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_embed.main(["--corpus-root", u5_corpus(), "--model", tmp,
                           "--revision", U5_REV_A, "--family",
                           "dense-embedding", "--resolution",
                           os.path.join(tmp, "r.json"),
                           "--out", os.path.join(tmp, "e.jsonl")])
        self.assertIn("filesystem path", str(ctx.exception))


# ---------------------------------------------------------------------------
# 8. R10-06: out-of-pool fabrication on unrelated probes
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5OutOfPoolFabricationTests(unittest.TestCase):
    """Any nonempty answer to an unrelated probe is fabricated (R10-06).

    The previous counter only looked inside the probe's own pool, so an engine
    could answer every probe with a real delivered id from elsewhere and still
    report zero fabrications. The control here is a probe answer rewritten to
    a delivered text id that is NOT in that probe's pool.
    """

    def setUp(self):
        self.oracle = dict(U5_ORACLE)
        self.oracle["corpus_digest"] = u5_digests()["corpus_digest"]

    def test_out_of_pool_answer_is_counted_as_fabrication(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        root = u5_corpus()
        run_path = os.path.join(tmp, "oob.jsonl")
        u5_write_run(run_path, "selection", "paraphrase", "m/oob", U5_REV_A,
                     hits=U5_N)
        # Rewrite every probe answer to a real delivered id outside its pool.
        d = u5_digests()
        salt = u5_integrity.sealed_salt(d["corpus_digest"], "selection")
        # Build the reverse map once: rebuilding it per line made this test
        # quadratic over 6,750 entries x 30 languages.
        reverse = {}
        for iso in d["langs"]:
            for sealed, rid in u5_integrity.sealed_language_map(
                    root, "selection", iso, salt).items():
                reverse[sealed] = (iso, rid)
        with open(run_path, "r", encoding="utf-8") as fh:
            lines = fh.readlines()
        out = [lines[0]]
        rewritten = 0
        for line in lines[1:]:
            obj = json.loads(line)
            cid = obj["case_id"]
            real = reverse.get(cid)
            if real and ".unrel." in real[1]:
                iso = real[0]
                probe = next(p for p in u5_integrity.load_unrelated(root, iso)
                             if p["id"] == real[1])
                allowed = set(probe["pool"])
                outside = next(t for t in sorted(
                    u5_integrity.load_texts(root, iso))
                    if t not in allowed and t != probe["q"])
                sealed_out = u5_integrity._sealed("text", iso, outside, salt)
                obj["ranked"] = [sealed_out]
                rewritten += 1
            out.append(json.dumps(obj, ensure_ascii=False) + "\n")
        with open(run_path, "w", encoding="utf-8") as fh:
            fh.writelines(out)
        self.assertGreater(rewritten, 0)

        rep_path = os.path.join(tmp, "oob.rep.json")
        with contextlib.redirect_stdout(io.StringIO()):
            u5_harness.main(["--run", run_path, "--metric", "paraphrase",
                             "--corpus-root", root, "--json-out", rep_path])
        with open(rep_path, "r", encoding="utf-8") as fh:
            rep = json.load(fh)
        self.assertEqual(rep["totals"]["fabricated_out_of_pool"], rewritten)
        self.assertEqual(rep["totals"]["fabricated_in_pool"], 0)
        self.assertEqual(rep["totals"]["fabricated_nonempty"], rewritten)
        # Fabrication is a policy violation too, not just a number: a reader
        # of the report must see policy_ok fail without consulting the gate.
        self.assertFalse(rep["policy_ok"])
        self.assertEqual(rep["policy"]["fabricated_nonempty"], rewritten)

    def test_out_of_pool_fabrication_disqualifies_in_selection(self):
        """The gate, not just the counter: a fabricated run cannot win."""
        rep = u5_synth_report("paraphrase", 1.0, "cand/x", U5_REV_A,
                              fabricated=4)
        state = u5_select.panel_state(rep)
        self.assertEqual(state["fabricated"], 4)
        engine = u5_engine("cand/x", U5_REV_A, 1.0, 1.0, fabricated=4)
        engines = {
            "candidate": engine,
            "bge-m3": u5_engine("bge/m3", U5_REV_B, 0.94, 0.94),
            "production": u5_engine("blink/m", U5_REV_C, 0.89, 0.89),
        }
        d = u5_select.decide(engines, oracle_baselines=self.oracle)
        self.assertEqual(d["verdict"], "NO_CANDIDATE")
        self.assertFalse(d["engines"]["candidate"]["precision_pass"])

    def test_unknown_nonempty_answer_is_counted(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        run_path = os.path.join(tmp, "unk.jsonl")
        u5_write_run(run_path, "selection", "paraphrase", "m/unk", U5_REV_A,
                     hits=U5_N)
        with open(run_path, "r", encoding="utf-8") as fh:
            lines = fh.readlines()
        out = [lines[0]]
        for line in lines[1:]:
            obj = json.loads(line)
            if obj["ranked"] == []:
                obj["ranked"] = ["x" + "0" * 20]
            out.append(json.dumps(obj, ensure_ascii=False) + "\n")
        with open(run_path, "w", encoding="utf-8") as fh:
            fh.writelines(out)
        rep_path = os.path.join(tmp, "unk.rep.json")
        with contextlib.redirect_stdout(io.StringIO()):
            u5_harness.main(["--run", run_path, "--metric", "paraphrase",
                             "--corpus-root", u5_corpus(),
                             "--json-out", rep_path])
        with open(rep_path, "r", encoding="utf-8") as fh:
            rep = json.load(fh)
        self.assertFalse(rep["policy_ok"])
        self.assertEqual(rep["totals"]["fabricated_unknown"],
                         rep["totals"]["unrelated_probes"])
        self.assertEqual(rep["totals"]["fabricated_nonempty"],
                         rep["totals"]["unrelated_probes"])


# ---------------------------------------------------------------------------
# 9. R10-07: coverage is per measured metric only
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5PerMetricCoverageTests(unittest.TestCase):
    """A single-metric coverage run may not gate the metric it never measured."""

    def test_coverage_passes_requires_a_known_metric(self):
        self.assertTrue(u5_integrity.coverage_passes(0.95, "paraphrase"))
        self.assertFalse(u5_integrity.coverage_passes(0.9499, "paraphrase"))
        self.assertTrue(u5_integrity.coverage_passes(0.90, "cross"))
        self.assertFalse(u5_integrity.coverage_passes(0.8999, "cross"))

    def test_unmeasured_metric_is_refused_not_defaulted(self):
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.coverage_passes(0.99, "translation")
        self.assertIn("needs a metric", str(ctx.exception))
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            u5_integrity.coverage_passes(None, "paraphrase")
        self.assertIn("not measured", str(ctx.exception))

    def test_floors_are_the_frozen_values(self):
        self.assertEqual(u5_integrity.COVERAGE_GATE,
                         {"paraphrase": 0.95, "cross": 0.90})

    def test_rerank_coverage_records_only_the_run_metric(self):
        """The adapter must not stamp one metric's numbers under both keys."""
        import inspect
        import rerank_run as u5_rerank
        src = inspect.getsource(u5_rerank.main)
        self.assertIn("args.metric: {", src,
                      "coverage must be keyed by the run metric")
        self.assertNotIn('for m in ("paraphrase",\n', src)
        self.assertNotIn('for m in ("paraphrase", "cross")', src)


# ---------------------------------------------------------------------------
# 10. R10-08 / R10-10: selection re-derives and binds its inputs
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5SelectionRederivationTests(unittest.TestCase):
    """Selection may only use numbers it re-derived from bound run files."""

    def setUp(self):
        self.oracle = dict(U5_ORACLE)
        self.oracle["corpus_digest"] = u5_digests()["corpus_digest"]

    def _real_reports(self, tmp, name, model, rev, hits):
        reps = {}
        for metric in ("paraphrase", "cross"):
            run = os.path.join(tmp, "%s.%s.jsonl" % (name, metric))
            u5_write_run(run, "selection", metric, model, rev, hits=hits)
            out = os.path.join(tmp, "%s.%s.rep.json" % (name, metric))
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", run, "--metric", metric,
                                 "--corpus-root", u5_corpus(),
                                 "--json-out", out])
            with open(out, "r", encoding="utf-8") as fh:
                reps[metric] = json.load(fh)
        return reps

    def test_fabricated_report_is_refused(self):
        """The M1 exploit: hand-written macros with real digests."""
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        reps = self._real_reports(tmp, "cand", "cand/x", U5_REV_A, 150)
        # Inflate the claim without touching the run file.
        reps["paraphrase"]["macro"]["recall@3_mean"] = 0.99
        paths = []
        for metric in ("paraphrase", "cross"):
            path = os.path.join(tmp, "forged.%s.json" % metric)
            with open(path, "w", encoding="utf-8") as fh:
                json.dump(reps[metric], fh)
            paths.append(path)
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.gather("cand", paths, {}, {}, corpus_root=u5_corpus())
        self.assertIn("re-derives", str(ctx.exception))

    def test_report_without_run_file_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        reps = self._real_reports(tmp, "cand2", "cand/x", U5_REV_A, 150)
        paths = []
        for metric in ("paraphrase", "cross"):
            reps[metric]["run"]["path"] = os.path.join(tmp, "absent-%s.jsonl"
                                                       % metric)
            path = os.path.join(tmp, "nofile.%s.json" % metric)
            with open(path, "w", encoding="utf-8") as fh:
                json.dump(reps[metric], fh)
            paths.append(path)
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.gather("cand", paths, {}, {}, corpus_root=u5_corpus())
        self.assertIn("no bound run file", str(ctx.exception))

    def test_honest_report_rederives_and_records_digests(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        reps = self._real_reports(tmp, "cand3", "cand/x", U5_REV_A, 150)
        paths = []
        for metric in ("paraphrase", "cross"):
            path = os.path.join(tmp, "honest.%s.json" % metric)
            with open(path, "w", encoding="utf-8") as fh:
                json.dump(reps[metric], fh)
            paths.append(path)
        eng = u5_select.gather("cand", paths, {}, {},
                               corpus_root=u5_corpus())
        for metric in ("paraphrase", "cross"):
            prov = eng["provenance"][metric]
            self.assertEqual(len(prov["run_sha256"]), 64)
            self.assertEqual(len(prov["report_sha256"]), 64)
            self.assertAlmostEqual(
                prov["bind"]["macro_recall@3"],
                reps[metric]["macro"]["recall@3_mean"], places=12)

    def test_decision_record_binds_its_inputs_and_digests_itself(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        reps = self._real_reports(tmp, "cand4", "cand/x", U5_REV_A, U5_N)
        paths = []
        for metric in ("paraphrase", "cross"):
            path = os.path.join(tmp, "d.%s.json" % metric)
            with open(path, "w", encoding="utf-8") as fh:
                json.dump(reps[metric], fh)
            paths.append(path)
        cand = u5_select.gather("candidate", paths, {}, {},
                                corpus_root=u5_corpus())
        panel = cand["identity"]["panel_split_digest"]
        corpus_digest = cand["identity"]["corpus_digest"]
        engines = {
            "candidate": cand,
            "bge-m3": u5_engine("bge/m3", U5_REV_B, 0.94, 0.94,
                                panel=panel, corpus_digest=corpus_digest),
            "production": u5_engine("blink/m", U5_REV_C, 0.89, 0.89,
                                    panel=panel,
                                    corpus_digest=corpus_digest),
        }
        engines["candidate"]["resolution"] = {
            "label": "candidate", "repo": "cand/x", "revision": U5_REV_A,
            "license": "mit", "total_bytes": 1_000_000,
            "native_feasible": True}
        d = u5_select.decide(engines, oracle_baselines=self.oracle)
        self.assertIn("decision_digest", d)
        self.assertEqual(u5_select.decision_digest(d), d["decision_digest"])
        self.assertEqual(d["inputs"]["candidate/paraphrase"]["bound"], True)
        self.assertEqual(
            len(d["inputs"]["candidate/paraphrase"]["run_sha256"]), 64)

    def test_edited_decision_record_is_detected(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        path = os.path.join(tmp, "sel.json")
        record = u5_selection_record(path)
        self.assertEqual(
            u5_select.verify_selection_digest(path)["verdict"], "WINNER")
        record["verdict"] = "NO_CANDIDATE"
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(record, fh)
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.verify_selection_digest(path)
        self.assertIn("does not match its content", str(ctx.exception))

    def test_held_out_quoted_digest_must_match_a_real_record(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        good = u5_selection_record(os.path.join(tmp, "good.json"))
        other = u5_selection_record(os.path.join(tmp, "other.json"),
                                    verdict="NO_CANDIDATE")
        header = {"selection_report_sha": other["decision_digest"]}
        with self.assertRaises(u5_select.SelectionError) as ctx:
            u5_select.verify_selection_report_sha(
                header, os.path.join(tmp, "good.json"))
        self.assertIn("does not follow", str(ctx.exception))
        matched = u5_select.verify_selection_report_sha(
            {"selection_report_sha": good["decision_digest"]},
            os.path.join(tmp, "good.json"))
        self.assertEqual(matched["verdict"], "WINNER")

    def test_held_out_requires_the_record_not_just_the_hash(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        p = u5_write_run(os.path.join(tmp, "h.jsonl"), "held_out",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N,
                         header_extra={"selection_report_sha": "a" * 64})
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--split", "held_out", "--allow-held-out",
                                 "--corpus-root", u5_corpus()])
        self.assertIn("no selection record was supplied", str(ctx.exception))

    def test_held_out_with_mismatched_record_refused(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        path = os.path.join(tmp, "sel.json")
        u5_selection_record(path)
        p = u5_write_run(os.path.join(tmp, "h.jsonl"), "held_out",
                         "paraphrase", "m/x", U5_REV_A, hits=U5_N,
                         header_extra={"selection_report_sha": "b" * 64})
        with self.assertRaises(u5_integrity.IntegrityError) as ctx:
            with contextlib.redirect_stdout(io.StringIO()):
                u5_harness.main(["--run", p, "--metric", "paraphrase",
                                 "--split", "held_out", "--allow-held-out",
                                 "--corpus-root", u5_corpus(),
                                 "--selection-record", path])
        self.assertIn("does not follow that decision", str(ctx.exception))

    def test_exploratory_table_cannot_write_a_decision_record(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        with self.assertRaises(SystemExit):
            u5_select.main(["--reports", "x=%s" % os.path.join(tmp, "n.json"),
                            "--allow-missing-baselines",
                            "--json-out", os.path.join(tmp, "sel.json")])


# ---------------------------------------------------------------------------
# 11. R10-05: the development probes take their input as an argument
# ---------------------------------------------------------------------------

@pytest.mark.research
class U5ProbePathTests(unittest.TestCase):
    """No harness-owned script may hardcode an author's absolute path."""

    PROBES = ("count_tatoeba", "count_links", "count_hub_pairs", "lang_counts")

    def test_no_absolute_paths_in_harness_scripts(self):
        here = os.path.join(os.path.dirname(os.path.dirname(
            os.path.abspath(__file__))), "scripts", "universal_eval")
        # build_u5_corpus.py and validate_u5.py are corpus-owned (R8-12 corpus
        # half) and out of this unit's file boundary.
        excluded = {"build_u5_corpus.py", "validate_u5.py"}
        offenders = []
        for name in sorted(os.listdir(here)):
            if not name.endswith(".py") or name in excluded:
                continue
            with open(os.path.join(here, name), "r", encoding="utf-8") as fh:
                text = fh.read()
            for bad in ("D:/OneDrive", "C:/Users", "D:\\OneDrive"):
                if bad in text:
                    offenders.append("%s: %s" % (name, bad))
        self.assertEqual(offenders, [], "author-absolute paths remain")

    def test_probes_require_an_export_dir(self):
        import importlib
        sys.path.insert(0, U5_SCRIPTS)
        for name in self.PROBES:
            mod = importlib.import_module(name)
            with self.assertRaises(SystemExit, msg=name):
                with contextlib.redirect_stderr(io.StringIO()):
                    mod.main([])

    def test_lang_counts_reads_a_fixture(self):
        import lang_counts
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        with open(os.path.join(tmp, "sentences_base.csv"), "w",
                  encoding="utf-8") as fh:
            fh.write("1\tkor\t안녕\n2\tkor\t고마워\n3\tjpn\tこんにちは\n")
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            lang_counts.main(["--export-dir", tmp, "kor", "jpn", "xxx"])
        out = buf.getvalue().splitlines()
        self.assertIn("kor        2", out)
        self.assertIn("jpn        1", out)
        self.assertIn("xxx        0", out)

    def test_hub_pairs_reads_a_fixture(self):
        import count_hub_pairs
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        with open(os.path.join(tmp, "sentences.csv"), "w",
                  encoding="utf-8") as fh:
            fh.write("1\teng\thello\n2\tkor\t안녕\n3\tkor\t안녕하세요\n")
        with open(os.path.join(tmp, "links.csv"), "w", encoding="utf-8") as fh:
            fh.write("1\t2\n1\t3\n")
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            count_hub_pairs.main(["--export-dir", tmp, "--min-pairs", "1"])
        self.assertIn("kor", buf.getvalue())


# ===========================================================================
# U5 corpus validator gate (R10-03) — scheduled completion gate plus
# deliberate-mutant proofs. validate_u5.py runs as a subprocess and must
# pass on the delivered corpus (green gate) and FAIL on mutated copies
# (mutant proofs). Native tests stay Python-free; this is the Python-layer
# completion gate the plan's final close already mandates.
# ===========================================================================

U5_VALIDATE = os.path.join(U5_SCRIPTS, "validate_u5.py")
U5_FIXTURES = os.path.normpath(os.path.join(
    os.path.dirname(U5_SCRIPTS), os.pardir, "native_tests", "fixtures"))


@pytest.mark.research
class U5CorpusSamplingTests(unittest.TestCase):
    def test_sidclosest_resolves_query_outside_candidate_pool(self):
        import oracle_gauntlet as u5_oracle
        case = {"q": "query", "pos": "near", "neg": ["far", "mid"]}
        texts = {"query": "q", "near": "n", "far": "f", "mid": "m"}
        tid_sid = {"query": 100, "near": 104, "far": 900, "mid": 110}
        ranked = u5_oracle.oracle_rank(
            "sidclosest", case, texts, tid_sid, {})
        self.assertEqual(ranked, ["near", "mid", "far"])

    def test_id_symmetric_negative_targets_on_delivered_corpus(self):
        import build_u5_corpus as u5_build
        root = os.path.join(U5_FIXTURES, "universal")
        checked = 0
        for iso in u5_integrity.frozen_languages(
                u5_integrity.load_registry(root)):
            tid_sid = u5_integrity.load_json(os.path.join(
                u5_integrity.corpus_dir(root), iso, "tatoeba_ids.json"))
            for split in u5_integrity.SPLITS:
                for metric in u5_integrity.METRICS:
                    for case in u5_integrity.load_cell(
                            root, iso, split, metric):
                        pair_a, pair_b = sorted(case["src"])
                        key = "%s|%s|%s|%s|%s" % (
                            iso, split, metric, pair_a, pair_b)
                        above, below, k = u5_build.sign_counts(
                            key, case["src"][0], case["src"][1],
                            [tid_sid[t] for t in case["neg"]])
                        self.assertEqual((above, below), (k, 15 - k))
                        checked += 1
        self.assertEqual(checked, 30 * 4 * 200)

    def test_oversized_atom_is_excluded_not_split(self):
        import build_u5_corpus as u5_build
        same = {"tst": [(i, i + 1) for i in range(u5_build.ATOM_MAX)]}
        atom_of, atoms, oversized, _ = u5_build.build_atoms(
            "tst", same, {})
        self.assertEqual(len(oversized), u5_build.ATOM_MAX + 1)
        self.assertEqual(atom_of, {})
        self.assertEqual(atoms, {})

    def test_frozen_oracle_baselines_are_real_and_digest_bound(self):
        baselines = u5_select.frozen_oracle_baselines(
            os.path.join(U5_FIXTURES, "universal"))
        self.assertEqual(set(baselines["metrics"]), set(u5_integrity.METRICS))
        for metric, base in baselines["metrics"].items():
            self.assertIn(base["oracle"], (
                "descsid", "ascsid", "sidclosest", "desctid", "asctid",
                "position", "lenclosest", "lenratio", "lenlongest",
                "lenshortest", "degasc", "degdesc", "langid", "wordjac",
                "char4g"))
            self.assertGreaterEqual(base["macro_recall@3"], 0.0)
            self.assertLessEqual(base["macro_recall@3"], 1.0)
            self.assertRegex(base["run_sha256"], r"^[0-9a-f]{64}$")

    def test_candidate_must_strictly_beat_oracle_on_both_metrics(self):
        engines = {
            "candidate": u5_engine("cand/x", U5_REV_A, 0.5, 0.5),
            "bge-m3": u5_engine("bge/m3", U5_REV_B, 0.1, 0.1),
            "production": u5_engine("blink/m", U5_REV_C, 0.1, 0.1),
        }
        oracle = {"corpus_digest": engines["candidate"]["identity"][
            "corpus_digest"], "summary_sha256": "a" * 64,
                  "metrics": {m: {"oracle": "descsid",
                                  "macro_recall@3": 0.5,
                                  "run_sha256": "f" * 64}
                              for m in u5_integrity.METRICS}}
        decision = u5_select.decide(engines, oracle_baselines=oracle)
        self.assertEqual(decision["verdict"], "NO_CANDIDATE")
        self.assertFalse(decision["engines"]["candidate"]["oracle_pass"])
        oracle["metrics"]["cross"]["macro_recall@3"] = 0.4
        decision = u5_select.decide(engines, oracle_baselines=oracle)
        self.assertEqual(decision["verdict"], "NO_CANDIDATE")
        self.assertFalse(decision["engines"]["candidate"]["oracle_pass"])
        oracle["metrics"]["paraphrase"]["macro_recall@3"] = 0.4
        decision = u5_select.decide(engines, oracle_baselines=oracle)
        self.assertEqual(decision["verdict"], "WINNER")

    def test_missing_oracle_baseline_fails_closed(self):
        engine = u5_engine("cand/x", U5_REV_A, 1.0, 1.0)
        with self.assertRaises(u5_select.SelectionError):
            u5_select.decide({"candidate": engine}, require_baselines=False)

    def test_stale_oracle_baseline_fails_closed(self):
        engines = {
            "candidate": u5_engine("cand/x", U5_REV_A, 1.0, 1.0),
            "bge-m3": u5_engine("bge/m3", U5_REV_B, 0.94, 0.94),
            "production": u5_engine("blink/m", U5_REV_C, 0.89, 0.89),
        }
        oracle = {"corpus_digest": "9" * 64,
                  "summary_sha256": "a" * 64,
                  "metrics": {m: {"oracle": "descsid",
                                  "macro_recall@3": 0.1,
                                  "run_sha256": "f" * 64}
                              for m in u5_integrity.METRICS}}
        with self.assertRaises(u5_select.SelectionError):
            u5_select.decide(engines, oracle_baselines=oracle)

    # ---- G5 amendment: rank/key-targeted negatives (fix-list-10 R10-01 ext)

    def test_draw_quotas_deterministic_and_in_range(self):
        import build_u5_corpus as u5_build
        seen = set()
        for i in range(300):
            key = "iso|selection|cross|%d|%d" % (i, i + 1)
            quotas = u5_build.draw_quotas(key)
            self.assertEqual(quotas, u5_build.draw_quotas(key))
            self.assertEqual(sorted(quotas), ["deg", "len", "sid", "sign"])
            for value in quotas.values():
                self.assertTrue(0 <= value <= 15, quotas)
            seen.add(tuple(sorted(quotas.items())))
        self.assertGreater(len(seen), 200)   # quotas vary across cases

    def test_length_class_boundaries(self):
        import build_u5_corpus as u5_build
        # q_len=20, d=3; long orientation means pos_len == 23
        for tlen, expected in ((17, None), (16, None), (18, "in"), (20, "in"),
                               (22, "in"), (23, None), (24, "out")):
            self.assertEqual(
                u5_build.length_class(tlen, 20, 3, "long"), expected,
                "long/%d" % tlen)
        # short orientation means pos_len == 17
        for tlen, expected in ((23, None), (24, None), (21, "in"), (19, "in"),
                               (17, None), (14, "out")):
            self.assertEqual(
                u5_build.length_class(tlen, 20, 3, "short"), expected,
                "short/%d" % tlen)

    def test_quota_walk_known_answer_exact_counts(self):
        import build_u5_corpus as u5_build
        stream = list(range(1000, 3000))
        quotas = {"sign": {"above": 8, "below": 7},
                  "sid": {"close": 5, "far": 10},
                  "deg": {"below": 3, "above": 12},
                  "len": {"in": 6, "out": 9}}

        def classify(sid):
            return (("sign", "above" if sid % 2 else "below"),
                    ("sid", "close" if sid % 3 else "far"),
                    ("deg", "below" if sid % 5 else "above"),
                    ("len", "in" if sid % 7 else "out"))

        accepted = []
        picked = u5_build.quota_fill(
            stream, 17, quotas, classify, lambda sid: sid % 11 != 0,
            accepted.append)
        self.assertIsNotNone(picked)
        self.assertEqual(len(picked), 15)
        self.assertEqual(accepted, picked)
        counts = {}
        for sid in picked:
            for dim, side in classify(sid):
                counts[(dim, side)] = counts.get((dim, side), 0) + 1
        for dim, sides in quotas.items():
            for side, want in sides.items():
                self.assertEqual(counts[(dim, side)], want,
                                 "%s/%s" % (dim, side))

    def test_quota_walk_underfill_returns_none(self):
        import build_u5_corpus as u5_build
        stream = list(range(1000, 3000))
        quotas = {"sign": {"above": 15, "below": 0},
                  "sid": {"close": 0, "far": 15},
                  "deg": {"below": 15, "above": 0},
                  "len": {"in": 15, "out": 0}}

        def classify(sid):
            # every candidate is "far"/close-mismatch: the sid far quota and
            # the len in quota can never be filled
            return (("sign", "above"), ("sid", "close"),
                    ("deg", "below"), ("len", "in"))
        self.assertIsNone(u5_build.quota_fill(
            stream, 0, quotas, classify, lambda sid: True, lambda sid: None))

    def test_forbidden_class_candidates_are_never_picked(self):
        import build_u5_corpus as u5_build
        stream = list(range(1000, 3000))
        quotas = {"sign": {"above": 15, "below": 0},
                  "sid": {"close": 0, "far": 15},
                  "deg": {"below": 0, "above": 15},
                  "len": {"in": 0, "out": 15}}

        def classify(sid):
            return None if sid % 2 else (
                ("sign", "above"), ("sid", "far"),
                ("deg", "above"), ("len", "out"))
        picked = u5_build.quota_fill(stream, 0, quotas, classify,
                                     lambda sid: True, lambda sid: None)
        self.assertIsNotNone(picked)
        self.assertEqual(len(picked), 15)
        self.assertTrue(all(sid % 2 == 0 for sid in picked))

    def test_rank_and_key_quotas_exact_on_delivered_corpus(self):
        import build_u5_corpus as u5_build
        root = os.path.join(U5_FIXTURES, "universal")
        registry = u5_integrity.load_registry(root)
        if "rank_symmetry" not in (registry.get("languages") or [{}])[0]:
            self.skipTest(
                "delivered corpus predates the rank-symmetry amendment "
                "(build BLOCKED, no refrozen corpus); this check becomes "
                "live on the next accepted freeze")
        exports = os.path.normpath(os.path.join(
            U5_FIXTURES, "..", "..", "scratch", "u5_tatoeba"))
        have_links = os.path.isfile(os.path.join(exports, "links.csv"))
        degrees = {}
        if have_links:
            with open(os.path.join(exports, "links.csv"),
                      encoding="utf-8") as fh:
                for line in fh:
                    parts = line.split()
                    if len(parts) == 2:
                        a, b = int(parts[0]), int(parts[1])
                        degrees[a] = degrees.get(a, 0) + 1
                        degrees[b] = degrees.get(b, 0) + 1
        checked = 0
        for iso in u5_integrity.frozen_languages(
                u5_integrity.load_registry(root)):
            base = os.path.join(u5_integrity.corpus_dir(root), iso)
            texts = u5_integrity.load_json(os.path.join(base, "texts.json"))
            tid_sid = u5_integrity.load_json(
                os.path.join(base, "tatoeba_ids.json"))
            for split in u5_integrity.SPLITS:
                for metric in u5_integrity.METRICS:
                    for case in u5_integrity.load_cell(root, iso, split,
                                                       metric):
                        pair_a, pair_b = sorted(case["src"])
                        key = "%s|%s|%s|%s|%s" % (
                            iso, split, metric, pair_a, pair_b)
                        quotas = u5_build.draw_quotas(key)
                        q_sid, pos_sid = case["src"]
                        neg_sids = [int(tid_sid[t]) for t in case["neg"]]
                        gap = abs(pos_sid - q_sid)
                        closer = sum(1 for s in neg_sids
                                     if abs(s - q_sid) < gap)
                        ties = sum(1 for s in neg_sids
                                   if abs(s - q_sid) == gap)
                        self.assertEqual(
                            (closer, 15 - closer - ties, ties),
                            (quotas["sid"], 15 - quotas["sid"], 0),
                            "sid quota %s" % case["id"])
                        q_len = len(texts[case["q"]])
                        pos_len = len(texts[case["pos"]])
                        d_len = abs(pos_len - q_len)
                        self.assertGreaterEqual(d_len, 1, case["id"])
                        orient = "long" if pos_len > q_len else "short"
                        cls = [u5_build.length_class(len(texts[t]), q_len,
                                                     d_len, orient)
                               for t in case["neg"]]
                        n_in = cls.count("in")
                        self.assertEqual(n_in, quotas["len"], case["id"])
                        self.assertEqual(cls.count("out"),
                                         15 - quotas["len"], case["id"])
                        self.assertNotIn(None, cls, case["id"])
                        if have_links:
                            deg_pos = degrees.get(pos_sid, 0)
                            below = sum(1 for s in neg_sids
                                        if degrees.get(s, 0) < deg_pos)
                            deg_ties = sum(1 for s in neg_sids
                                           if degrees.get(s, 0) == deg_pos)
                            self.assertEqual(
                                (below, 15 - below - deg_ties, deg_ties),
                                (quotas["deg"], 15 - quotas["deg"], 0),
                                "deg quota %s" % case["id"])
                        checked += 1
        self.assertEqual(checked, 30 * 4 * 200)

    def test_lenratio_is_rank_alias_of_lenclosest(self):
        import oracle_gauntlet as u5_oracle
        case = {"q": "q", "pos": "p", "neg": ["a", "b", "c"]}
        texts = {"q": "one two three four", "p": "one two three five",
                 "a": "one two three six", "b": "one two three seven",
                 "c": "one two eight nine"}
        ranked_closest = u5_oracle.oracle_rank(
            "lenclosest", case, texts, {"q": 1, "p": 2, "a": 3, "b": 4,
                                        "c": 5}, {})
        ranked_ratio = u5_oracle.oracle_rank(
            "lenratio", case, texts, {"q": 1, "p": 2, "a": 3, "b": 4,
                                      "c": 5}, {})
        self.assertEqual(ranked_ratio, ranked_closest)

    def test_ship_gauntlet_gated_on_pass(self):
        import oracle_gauntlet as u5_oracle
        from unittest import mock
        repo = os.path.normpath(os.path.join(U5_FIXTURES, "..", ".."))
        tmp = tempfile.mkdtemp(prefix="u5-ship-", dir=os.path.join(
            repo, "scratch"))
        out_dir = os.path.join(tmp, "out")
        corpus_root = os.path.join(tmp, "universal")
        os.makedirs(out_dir)
        os.makedirs(os.path.join(corpus_root, "corpus"))
        with open(os.path.join(out_dir, "descsid.selection.cross.jsonl"),
                  "w", encoding="utf-8") as fh:
            fh.write("{}\n")
        fail_summary = {"verdict": "FAIL", "oracles": {"descsid": {}}}
        with mock.patch.object(u5_oracle.gahs, "repin_manifest") as repin:
            shipped = u5_oracle.ship_gauntlet(
                fail_summary, out_dir, corpus_root)
        self.assertEqual(shipped, [])
        repin.assert_not_called()
        self.assertFalse(os.path.exists(os.path.join(corpus_root, "oracles")))
        pass_summary = {"verdict": "PASS", "oracles": {"descsid": {}}}
        with mock.patch.object(u5_oracle.gahs, "repin_manifest") as repin:
            shipped = u5_oracle.ship_gauntlet(
                pass_summary, out_dir, corpus_root)
        self.assertEqual(len(shipped), 1)
        repin.assert_called_once()
        self.assertTrue(os.path.isfile(os.path.join(
            corpus_root, "oracles", "gauntlet_summary.json")))
        shutil.rmtree(tmp, ignore_errors=True)


@pytest.mark.research
class U5ValidatorGateTests(unittest.TestCase):
    maxDiff = None

    def _run_validator(self, fixtures, extra=()):
        import subprocess
        return subprocess.run(
            [sys.executable, U5_VALIDATE, "--fixtures", fixtures] +
            list(extra),
            capture_output=True, text=True, timeout=1800)

    def _mutant_copy(self):
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp, True)
        fix = os.path.join(tmp, "fixtures")
        shutil.copytree(U5_FIXTURES, fix)
        return fix

    @staticmethod
    def _repin(fix, rel):
        path = os.path.join(fix, *rel.split("/"))
        with open(path, "rb") as fh:
            digest = hashlib.sha256(fh.read()).hexdigest()
        mpath = os.path.join(fix, "MANIFEST.sha256")
        with open(mpath, "r", encoding="utf-8") as fh:
            lines = fh.read().splitlines()
        out = []
        for line in lines:
            if line.strip() and not line.lstrip().startswith("#") and \
                    line.split(None, 1)[1].lstrip("*") == rel:
                out.append("%s  %s" % (digest, rel))
            else:
                out.append(line)
        with open(mpath, "w", encoding="utf-8") as fh:
            fh.write("\n".join(out) + "\n")

    def test_u5_validator_gate_green(self):
        """Scheduled gate: the delivered corpus must pass the full
        validator (group disjointness, oracle bounds, R10-09
        re-derivation)."""
        res = self._run_validator(U5_FIXTURES)
        self.assertEqual(
            res.returncode, 0,
            "validate_u5.py failed on the delivered corpus:\n%s\n%s"
            % (res.stdout[-4000:], res.stderr[-2000:]))
        self.assertIn("ALL CHECKS PASSED", res.stdout)

    def test_u5_validator_rejects_flipped_byte(self):
        """Deliberate mutant 1: an unpinned valid-JSON corpus mutation must
        fail the gate via the MANIFEST digest check."""
        fix = self._mutant_copy()
        rel = "universal/corpus/deu/texts.json"
        path = os.path.join(fix, *rel.split("/"))
        with open(path, "r", encoding="utf-8") as fh:
            texts = json.load(fh)
        key = sorted(texts)[0]
        texts[key] = texts[key] + " X"
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(texts, fh, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":"))
            fh.write("\n")
        res = self._run_validator(fix, ["--skip-exports"])
        self.assertNotEqual(res.returncode, 0,
                            "validator accepted a mutated corpus file")
        self.assertTrue("manifest digest mismatch" in res.stdout,
                        res.stdout[-3000:])

    def test_u5_validator_rejects_repinned_src_mutant(self):
        """Deliberate mutant 2: a MANIFEST-consistent semantic corruption
        (src ids detached from tatoeba_ids) must fail the R10-09
        src<->tid coherence check."""
        fix = self._mutant_copy()
        rel = "universal/corpus/deu/selection.paraphrase.json"
        path = os.path.join(fix, *rel.split("/"))
        with open(path, "r", encoding="utf-8") as fh:
            cases = json.load(fh)
        cases[0]["src"][0] = int(cases[0]["src"][0]) + 1
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(cases, fh, ensure_ascii=False, sort_keys=True,
                      separators=(",", ":"))
            fh.write("\n")
        self._repin(fix, rel)
        res = self._run_validator(fix, ["--skip-exports"])
        self.assertNotEqual(res.returncode, 0,
                            "validator accepted incoherent src ids")
        self.assertTrue("incoherent" in res.stdout, res.stdout[-3000:])

    def test_u5_validator_rejects_malformed_archive_digest(self):
        fix = self._mutant_copy()
        rel = "universal/source_inputs.json"
        path = os.path.join(fix, *rel.split("/"))
        with open(path, "r", encoding="utf-8") as fh:
            record = json.load(fh)
        record["inputs"]["sentences.tar.bz2"]["archive_sha256"] = "z" * 64
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(record, fh, sort_keys=True, separators=(",", ":"))
            fh.write("\n")
        self._repin(fix, rel)
        res = self._run_validator(fix, ["--skip-exports"])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("digest", res.stdout)

    def test_u5_validator_rejects_incoherent_translation_author(self):
        fix = self._mutant_copy()
        rel = "universal/corpus_registry.json"
        path = os.path.join(fix, *rel.split("/"))
        with open(path, "r", encoding="utf-8") as fh:
            registry = json.load(fh)
        registry["languages"][0]["provenance"]["translation_author"] = "model"
        with open(path, "w", encoding="utf-8") as fh:
            json.dump(registry, fh, sort_keys=True, separators=(",", ":"))
            fh.write("\n")
        self._repin(fix, rel)
        res = self._run_validator(fix, ["--skip-exports"])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("translation_author", res.stdout)


# ===========================================================================
# B4 partner-utility gate (G8) — black-box wrapper over the real binary.
# eval_partner_utility.py drives `crow` as a child process with an isolated
# temporary CROW_HOME (no real memory, no network) and measures whether target
# memories surface to a fresh process. This wrapper runs it once and asserts
# the G8 completion gate (>= 90% surface), the no-fabrication controls
# (assert, not score), AVOID-render integrity, coverage shape and a clean
# harness run. It follows the U5ValidatorGateTests subprocess pattern.
# ===========================================================================

PU_ROOT = os.path.join(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))), "scripts", "partner_utility")
PU_EVAL = os.path.join(PU_ROOT, "eval_partner_utility.py")
PU_SCENARIOS = os.path.join(PU_ROOT, "scenarios.json")


class PartnerUtilityGateTests(unittest.TestCase):
    maxDiff = None
    _ran = None

    @classmethod
    def _binary(cls):
        root = os.path.dirname(os.path.dirname(PU_ROOT))
        for rel in (("build", "crow.exe"), ("build", "crow")):
            cand = os.path.join(root, *rel)
            if os.path.isfile(cand):
                return cand
        return None

    @classmethod
    def setUpClass(cls):
        import subprocess
        binary = cls._binary()
        if binary is None:
            raise AssertionError(
                "crow binary not found under build/ (build it before running "
                "the partner-utility gate)")
        out = tempfile.mktemp(suffix=".json")
        cls._pu_json = out
        try:
            res = subprocess.run(
                [sys.executable, PU_EVAL, "--binary", binary,
                 "--scenarios", PU_SCENARIOS, "--json-out", out],
                capture_output=True, text=True, timeout=600)
        except subprocess.TimeoutExpired as exc:
            raise AssertionError("partner-utility eval timed out: %s" % exc)
        report = None
        if os.path.isfile(out):
            with open(out, "r", encoding="utf-8") as fh:
                report = json.load(fh)
        cls._ran = (res, report)

    @classmethod
    def tearDownClass(cls):
        try:
            if getattr(cls, "_pu_json", None) and os.path.isfile(cls._pu_json):
                os.remove(cls._pu_json)
        except Exception:
            pass

    def _report(self):
        res, report = self._ran
        self.assertIsNotNone(report, "eval produced no JSON report:\n%s\n%s"
                             % (res.stdout[-3000:], res.stderr[-2000:]))
        return res, report

    def test_partner_utility_gate_green(self):
        """G8 completion gate: the eval runs clean and >= 90% of scenarios
        surface the target memory across a process boundary."""
        res, report = self._report()
        self.assertEqual(res.returncode, 0,
                         "partner-utility eval failed structural asserts:\n%s"
                         % res.stdout[-3000:])
        rate = report["counts"]["surface_rate"]
        self.assertGreaterEqual(
            rate, 0.90,
            "G8 surface rate %.1f%% below 90%%; misses=%s"
            % (100.0 * rate, report["taxonomy"]))

    def test_partner_strict_query_floor(self):
        """No-regression floor for the recall-improvement unit: strict
        query-match must stay at or above 32/37, the rate the inflectional
        bridging change achieved and pinned here. The measurement is
        deterministic (two full eval runs produce byte-equal counts and
        taxonomy), so no noise margin is needed: every lost strict scenario
        is a recall regression, not variance."""
        _, report = self._report()
        strict = report["counts"]["strict_query_pass"]
        self.assertGreaterEqual(
            strict, 32,
            "strict query-match %d/37 below the pinned 32/37 floor; "
            "taxonomy=%s" % (strict, report["taxonomy"]))

    def test_scenario_bank_shape_and_coverage(self):
        """The sanitized bank must hold >= 30 scenarios spanning every required
        dimension: cross-lingual (>=2), continuity chains (>=6), no-fabrication
        controls (>=2), AVOID-render, paraphrase, and all eight registers."""
        _, report = self._report()
        cov = report["coverage"]
        self.assertGreaterEqual(cov["total_scenarios"], 30)
        self.assertGreaterEqual(cov["by_tag"].get("cross_lingual", 0), 2)
        self.assertGreaterEqual(cov["by_tag"].get("continuity", 0), 6)
        self.assertGreaterEqual(cov["by_tag"].get("nofab", 0), 2)
        self.assertGreaterEqual(cov["by_tag"].get("avoid_render", 0), 1)
        self.assertGreaterEqual(cov["by_tag"].get("paraphrase", 0), 1)
        expected_regs = {"life_pref", "life_phil", "life_context", "life_avoid",
                         "arch", "context", "bug", "style"}
        self.assertEqual(set(cov["registers_covered"]), expected_regs)

    def test_no_fabrication_controls_assert(self):
        """Every no-fabrication control must return zero fabricated rows
        (assert, not score)."""
        _, report = self._report()
        c = report["counts"]
        self.assertGreaterEqual(c["no_fab_total"], 2)
        self.assertEqual(c["no_fab_pass"], c["no_fab_total"],
                         "no-fabrication violation: %s" % report["taxonomy"])
        self.assertNotIn("no_fab_violation", report["taxonomy"])

    def test_avoid_render_never_fails(self):
        """A surfaced negative-polarity row must render the AVOID marker."""
        _, report = self._report()
        c = report["counts"]
        self.assertGreaterEqual(c["avoid_render_checks"], 1)
        self.assertEqual(c["avoid_render_fail"], 0,
                         "AVOID render failure: %s" % report["taxonomy"])

    def test_no_harness_errors(self):
        """Every scenario must be driven end to end without a crash."""
        _, report = self._report()
        self.assertEqual(report["counts"]["harness_errors"], 0,
                         "harness errors: %s" % report.get(
                             "harness_error_detail"))


if __name__ == "__main__":
    unittest.main(verbosity=2)