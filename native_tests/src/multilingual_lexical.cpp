// Tier 1/2 multilingual lexical contract - spec-blind black-box tests.
//
// Every expectation is fixed by the frozen corpus (fixtures/multilingual/)
// and the binding normalization decisions of the implementation plan:
// NFC + simple lowercase (not casefold), Turkish i/İ/ı folding, exact Arabic
// mark policy, Indic matras and other accents stay, spaceless unigram+bigram
// runs, mixed-query per-row maximum, unrelated queries never fabricate rows.
// The named hard negatives run in the CROW_BRAIN=0 lexical-oracle mode: they
// pin the lexical layer's distinctness where the neural channel may legitimately
// conflate semantically identical forms (Straße/Strasse). The R5 regression
// units pin the ASCII-channel FTS exemption (membership-based, R5-C1) and the
// cosine_stats slot-space fix (oracle similarity 0.7279 and the ranking
// control, R5-C2/R5-C3) in the same mode.
#include <string>
#include <vector>

#include "harness.hpp"
#include "multilingual_corpus.hpp"

namespace {

using ct::json::Value;
using ct::MlCorpus;
using ct::MlEdge;

// One edge memory in a private home: match queries must retrieve it top-1,
// forbid queries must never retrieve it.
void run_edge_case(ct::Context& ctx, const MlEdge& e, bool report = true) {
  ct::fs::path home = ctx.make_home("edge_" + e.name);
  // CROW_BRAIN=0 is the documented lexical-oracle mode: it pins the
  // normalization policy where the neural channel may legitimately conflate
  // semantically identical forms (Straße/Strasse). Brain-on precision is
  // pinned separately in the semantic hard-negative unit.
  const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                           {"CROW_BRAIN", "0"}};
  ctx.ingest(e.register_name, e.key, e.value,
             {"--polarity", std::to_string(e.polarity)}, env);
  for (const std::string& q : e.match) {
    Value hits = ct::ml_recall(ctx, q, 3, env);
    const int rank = ct::ml_rank_of(hits, e.key);
    if (rank != 0) {
      CT_FAIL("edge " + e.name + ": match query did not rank the memory top-1" +
              " (rank=" + std::to_string(rank) + ", query bytes=" +
              std::to_string(q.size()) + ")");
    }
  }
  for (const std::string& q : e.forbid) {
    Value hits = ct::ml_recall(ctx, q, 5, env);
    const int rank = ct::ml_rank_of(hits, e.key);
    if (rank != -1) {
      CT_FAIL("edge " + e.name + ": forbidden query retrieved the memory" +
              " (rank=" + std::to_string(rank) + ")");
    }
  }
  if (report) ctx.report("ml.edge " + e.name + " ok");
}

const MlEdge* find_edge(const MlCorpus& c, const char* name) {
  for (const auto& e : c.edges) {
    if (e.name == name) return &e;
  }
  CT_FAIL(std::string("edge case missing from corpus: ") + name);
  return nullptr;
}

}  // namespace

// --------------------------------------------------------------- exact recall

CT_TEST("tier1.ml.exact_recall_top1_all_15_languages", "tier1", "T2",
        "every exact same-word query ranks its own memory top-1 (5/5 per"
        " language) with byte-identical key/value and strict UTF-8 output",
        {
          const MlCorpus c = ct::load_ml_corpus();
          ct::ml_seed_all(ctx, c);
          int per_lang[15] = {0};
          for (const auto& m : c.memories) {
            ct::ProcResult r = ctx.crow({"recall", "--query", m.exact,
                                         "--top-k", "3", "--no-stats"});
            ctx.expect_ok(r);
            if (!ct::ml_strict_utf8(r.out)) {
              CT_FAIL("recall stdout is not strict UTF-8 for " + m.id);
            }
            Value hits = ctx.parse_stdout(r, m.id.c_str());
            const int rank = ct::ml_rank_of(hits, m.key);
            if (rank != 0) {
              CT_FAIL("exact recall " + m.id + " (" + m.lang +
                      "): expected top-1, rank=" + std::to_string(rank));
            }
            // Byte-identical round trip of the stored text.
            if (hits[0].at("value").as_string() != m.value) {
              CT_FAIL("exact recall " + m.id + ": value not byte-identical");
            }
            int li = 0;
            for (const char* L : {"en", "ko", "ja", "zh", "tr", "hi", "es",
                                  "de", "fr", "ar", "vi", "mn", "ru", "th",
                                  "pt"}) {
              if (m.lang == L) ++per_lang[li];
              ++li;
            }
          }
          int li = 0;
          for (const char* L : {"en", "ko", "ja", "zh", "tr", "hi", "es", "de",
                                "fr", "ar", "vi", "mn", "ru", "th", "pt"}) {
            if (per_lang[li] != 5) {
              CT_FAIL(std::string("exact floor broken for ") + L + ": " +
                      std::to_string(per_lang[li]) + "/5");
            }
            ctx.report(std::string("ml.exact ") + L + " 5/5");
            ++li;
          }
        })

// ------------------------------------------------------- normalization policy

CT_TEST("tier1.ml.case_policy_simple_lowercase", "tier1", "T1",
        "simple lowercase, not casefold: ß stays ß, ẞ folds to ß, ss distinct",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "de_sharp_s"));
          run_edge_case(ctx, *find_edge(c, "de_capital_sharp_s"));
        })

CT_TEST("tier1.ml.nfc_composition_equivalence", "tier1", "T1",
        "NFD input composes to NFC before matching (Latin accents and Hangul)",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "nfc_latin_composition"));
          run_edge_case(ctx, *find_edge(c, "nfc_hangul_composition"));
        })

CT_TEST("tier1.ml.arabic_mark_policy", "tier1", "T1",
        "tatweel and vowel marks are removed; shadda and hamza stay exact",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "ar_tatweel_and_vowel_marks"));
          run_edge_case(ctx, *find_edge(c, "ar_shadda_preserved"));
          run_edge_case(ctx, *find_edge(c, "ar_hamza_preserved"));
        })

CT_TEST("tier2.ml.turkish_dotted_dotless", "tier2", "T1",
        "İ folds to i; dotless ı never equals i and ASCII I never equals ı",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "tr_dotted_i"));
          run_edge_case(ctx, *find_edge(c, "tr_dotless_i"));
        })

CT_TEST("tier2.ml.indic_matra_preserved", "tier2", "T1",
        "Indic matras stay: missing or different matras never match",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "hi_matra_preserved"));
        })

CT_TEST("tier2.ml.diacritics_stay_non_ascii", "tier2", "T1",
        "non-ASCII café != cafe and Vietnamese horns stay (in-process path)",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "vi_diacritics_stay"));
          run_edge_case(ctx, *find_edge(c, "non_ascii_accent_distinct"));
        })

// ------------------------------------------- legacy all-ASCII FTS population
// (R4-C1: an FTS-matched row keeps the pre-channel population)

CT_TEST("tier1.ml.legacy_ascii_fts_accent_fold", "tier1", "T2",
        "an ASCII query recalls a row only the FTS5 accent folding matches"
        " (cafe -> café), and a function-word-only FTS match keeps the legacy"
        " population",
        {
          ct::fs::path home = ctx.make_home("legacy_ascii_fts");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("context", "café memory", "accented row about espresso",
                     {"--polarity", "1.0"}, env);
          ctx.ingest("context", "loop lesson", "the for loop iterates",
                     {"--polarity", "1.0"}, env);
          // FTS5 unicode61 folds the accent; the stored crow tokens never
          // contain "cafe", so only the legacy FTS exemption recalls this.
          Value hits = ct::ml_recall(ctx, "cafe", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "café memory"), 0);
          // Positive control on the row's own ASCII content.
          hits = ct::ml_recall(ctx, "espresso", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "café memory"), 0);
          // Function-word-only overlap retains the legacy FTS population.
          hits = ct::ml_recall(ctx, "the for", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "loop lesson"), 0);
        })

CT_TEST("tier1.ml.legacy_ascii_snake_case_identifier", "tier1", "T2",
        "a single-identifier snake_case query recalls its row, and an"
        " unrelated underscore identifier stays empty",
        {
          ct::fs::path home = ctx.make_home("legacy_ascii_snake");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("style", "naming rule", "use snake_case for python names",
                     {"--polarity", "1.0"}, env);
          Value hits = ct::ml_recall(ctx, "snake_case", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "naming rule"), 0);
          Value none = ct::ml_recall(ctx, "zz_unknown_id", 3, env);
          CT_EQ(none.size(), std::size_t(0));
        })

// (R5-C1: the exemption tests MATCH membership, never the normalized bm25
// value - the min-max rescale maps the worst matched row to exactly 0.0)

CT_TEST("tier1.ml.legacy_ascii_fts_multi_match_accent_fold", "tier1", "T2",
        "an accent-folded café row keeps the legacy population when a better"
        " literal match exists: the literal row ranks top-1 at its legacy"
        " 0.75 and the café row keeps its legacy 0.5*bm25 score even though"
        " the content-only MATCH normalizes it to exactly 0.0 (R5-C1)",
        {
          ct::fs::path home = ctx.make_home("ascii_fts_multi_match");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("context", "café cup", "café cup with milk",
                     {"--polarity", "1.0"}, env);
          ctx.ingest("context", "cafe cup", "cafe cup",
                     {"--polarity", "1.0"}, env);
          for (int i = 1; i <= 4; ++i) {
            ctx.ingest("context", "note " + std::to_string(i),
                       "the daily note " + std::to_string(i),
                       {"--polarity", "1.0"}, env);
          }
          // The query carries one content term (cafe) and one function word
          // (the). Four function-word notes saturate df("the") to the point
          // of a non-positive idf, so in the FULL MATCH map the two cafe
          // rows keep the good scores and every note is the worst match;
          // in the CONTENT-ONLY map ("cafe") only the two cafe rows match
          // and the café row is the weakest, normalizing to exactly 0.0.
          // That is the shape that used to drop the café row: the exemption
          // tested the normalized value instead of MATCH membership.
          Value hits = ct::ml_recall(ctx, "cafe the", 5, env);
          CT_EQ(ct::ml_rank_of(hits, "cafe cup"), 0);
          CT_NEAR(hits[0].at("similarity").as_number(), 0.75, 1e-4);
          const int cafe_rank = ct::ml_rank_of(hits, "café cup");
          if (cafe_rank < 0) {
            CT_FAIL("multi-match accent fold dropped the café row (R5-C1)");
          }
          // Legacy score of the folded row: cosine 0 (no stored "cafe"),
          // bm25 0.7951/0.8811 -> 0.5 * 0.9024 = 0.4512.
          CT_NEAR(hits[cafe_rank].at("similarity").as_number(), 0.4512, 1e-3);
          if (cafe_rank == 0) {
            CT_FAIL("the folded café row outranked the better literal match");
          }
          // No function-word-only note fabricated a candidate.
          CT_EQ(ct::ml_rank_of(hits, "note 1"), -1);
          // Oracle parity for the bare content query: the café row is the
          // weaker raw match, so its legacy blended score is exactly 0.0
          // and the 0.35 cutoff keeps it out - the exemption admits, the
          // legacy score decides.
          hits = ct::ml_recall(ctx, "cafe", 5, env);
          CT_EQ(ct::ml_rank_of(hits, "cafe cup"), 0);
          CT_EQ(ct::ml_rank_of(hits, "café cup"), -1);
        })

// (R5-C2/R5-C3: cosine_stats indexed branch read query.counts through a row
// slot, inflating every cosine whose query had more distinct terms than the
// row; these two units pin the oracle similarity and the ranking)

CT_TEST("tier1.ml.cosine_stats_query_slot_space_similarity_parity", "tier1",
        "T2",
        "a multi-term all-ASCII query over a shorter row reports the oracle"
        " similarity exactly (DeepSeek alpha/beta case: 0.7279 with the"
        " 0.6508 control), not the slot-space-inflated 0.8419 (R5-C2/R5-C3)",
        {
          ct::fs::path home = ctx.make_home("cosine_slot_parity");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("life_phil", "k", "alpha beta beta beta",
                     {"--polarity", "1.0"}, env);
          Value hits = ct::ml_recall(ctx, "zzz zzz alpha beta qqq", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "k"), 0);
          // Oracle: row [k, alpha, beta x 3] (nr = sqrt(11)), query
          // [zzz x 2, alpha, beta, qqq] (nq = sqrt(7)); correct dot = 4 ->
          // cosine 0.455842, blended with the single-match bm25 1.0 ->
          // 0.7279. The inverted slot-space read reported 0.8419.
          CT_NEAR(hits[0].at("similarity").as_number(), 0.7279, 1e-4);
          CT_NEAR(hits[0].at("confidence").as_number(), 0.5914, 1e-4);
          // One-term control (query smaller than the row -> the untouched
          // linear path already matched the oracle here).
          hits = ct::ml_recall(ctx, "alpha", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "k"), 0);
          CT_NEAR(hits[0].at("similarity").as_number(), 0.6508, 1e-4);
          // Zero-overlap control: no shared stored term and no FTS match ->
          // nothing fabricated, and the cosine is exactly 0 (a nonzero
          // cosine here was the slot-space signature).
          Value none = ct::ml_recall(ctx, "unrelated words only here", 3, env);
          CT_EQ(none.size(), std::size_t(0));
        })

CT_TEST("tier1.ml.cosine_stats_query_slot_space_ranking_control", "tier1",
        "T2",
        "the fixed branch must not surface a row whose legacy similarity is"
        " below the cutoff: k1 (legacy 0.109) stays out while beta keeps"
        " its exact 0.7673 rank-0 score (R5-C2 ranking control)",
        {
          ct::fs::path home = ctx.make_home("cosine_slot_ranking");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("context", "beta", "alpha", {"--polarity", "1.0"}, env);
          ctx.ingest("context", "k1", "alpha quark", {"--polarity", "1.0"},
                     env);
          Value hits = ct::ml_recall(ctx, "zzz zzz alpha beta qqq", 5, env);
          CT_EQ(ct::ml_rank_of(hits, "beta"), 0);
          CT_NEAR(hits[0].at("similarity").as_number(), 0.7673, 1e-4);
          // k1's legacy blend is 0.5 * 0.2182 + 0.5 * 0.0 = 0.1091 <
          // 0.35: it must stay out. The inverted slot-space read inflated
          // its cosine to 0.8729 (similarity 0.4364) and surfaced it.
          CT_EQ(ct::ml_rank_of(hits, "k1"), -1);
        })

// -------------------------------------------------- spaceless per-run admission
// (R4-C3: whole-run admission applies per whitespace-delimited run)

CT_TEST("tier2.ml.spaceless_multi_run_one_run_match", "tier2", "T2",
        "a multi-run CJK query keeps rows that fully match one run, and a row"
        " matching only a partial run (near-superset forbid) stays out",
        {
          ct::fs::path home = ctx.make_home("spaceless_multi_run");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("context", "数据库", "备份窗口与恢复流程",
                     {"--polarity", "1.0"}, env);
          ctx.ingest("context", "备份策略", "每日增量备份",
                     {"--polarity", "1.0"}, env);
          // Shares only a strict subset of the first run's bigrams (数据,
          // not 据库): reacted, but no run matches in full.
          ctx.ingest("context", "数据甲库", "unrelated filler text",
                     {"--polarity", "1.0"}, env);
          // Single-run control.
          Value hits = ct::ml_recall(ctx, "数据库", 3, env);
          CT_EQ(ct::ml_rank_of(hits, "数据库"), 0);
          // Multi-run: both full one-run matches stay, the partial run drops.
          hits = ct::ml_recall(ctx, "数据库 备份", 5, env);
          CT_EQ(ct::ml_rank_of(hits, "数据库"), 0);
          if (ct::ml_rank_of(hits, "备份策略") < 0) {
            CT_FAIL("multi-run CJK query dropped the full one-run match");
          }
          if (ct::ml_rank_of(hits, "数据甲库") >= 0) {
            CT_FAIL("multi-run CJK query admitted the partial-run forbid");
          }
        })

// ------------------------------------------------------- oversized query bound
// (R4-S2: the core entry clips the query to a generic code-point budget)

CT_TEST("tier2.ml.oversized_query_codepoint_budget", "tier2", "T2",
        "an oversized query is clipped to the code-point budget: the in-budget"
        " prefix still recalls its row and the call returns instead of"
        " scaling with the raw query size",
        {
          ct::fs::path home = ctx.make_home("oversized_query");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("context", "sourdough starter", "feed the starter daily",
                     {"--polarity", "1.0"}, env);
          // ~6000 code points: the 4000-code-point budget keeps the prefix.
          std::string big = "sourdough ";
          while (big.size() < 18000) {
            big += "데이터";
          }
          Value hits = ct::ml_recall(ctx, big, 3, env);
          CT_EQ(ct::ml_rank_of(hits, "sourdough starter"), 0);
          // A purely oversized CJK query also terminates (no row to find,
          // but the clipped call must return an empty result, not wedge).
          std::string huge;
          while (huge.size() < 24000) {
            huge += "백업";
          }
          Value none = ct::ml_recall(ctx, huge, 3, env);
          if (none.size() != 0) {
            CT_FAIL("oversized CJK query fabricated rows");
          }
        })

CT_TEST("tier2.ml.spaceless_scripts_lexical", "tier2", "T2",
        "Lao long runs and traditional Mongolian keep unigram+bigram matching",
        {
          const MlCorpus c = ct::load_ml_corpus();
          run_edge_case(ctx, *find_edge(c, "lao_long_run"));
          run_edge_case(ctx, *find_edge(c, "mn_traditional_lexical"));
        })

// (R4-C6: U+180E MONGOLIAN VOWEL SEPARATOR is a Cf format character, not a
// mark, so it splits spaceless runs exactly like kMarkRanges implies)

CT_TEST("tier2.ml.mongolian_mvs_is_separator", "tier2", "T2",
        "U+180E Mongolian vowel separator splits spaceless runs: each half"
        " word still recalls, and a pure-MVS query matches nothing",
        {
          ct::fs::path home = ctx.make_home("mongolian_mvs");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          // Two traditional Mongolian words joined by a bare U+180E (bytes
          // E1 A0 8E), with no whitespace: the value is one visual run.
          const std::string w1 = "\xE1\xA0\xAA\xE1\xA0\xA2\xE1\xA0\xB4\xE1\xA0\xA2\xE1\xA0\xAD";
          const std::string w2 = "\xE1\xA0\xB3\xE1\xA0\xA4\xE1\xA0\xAE\xE1\xA0\xB3\xE1\xA0\xA0";
          const std::string mvs = "\xE1\xA0\x8E";
          ctx.ingest("context", "mn mvs row", w1 + mvs + w2,
                     {"--polarity", "1.0"}, env);
          // Each half word is its own spaceless run and still recalls.
          Value hits = ct::ml_recall(ctx, w2, 3, env);
          CT_EQ(ct::ml_rank_of(hits, "mn mvs row"), 0);
          hits = ct::ml_recall(ctx, w1, 3, env);
          CT_EQ(ct::ml_rank_of(hits, "mn mvs row"), 0);
          // A pure MVS query carries no token at all: before the fix the
          // separator leaked into the run as a unigram and this fabricated a
          // full-cosine match; it must stay empty now.
          Value none = ct::ml_recall(ctx, mvs, 3, env);
          if (none.size() != 0) {
            CT_FAIL("pure U+180E query fabricated rows");
          }
        })

// -------------------------------------------------------- query-shape cases

CT_TEST("tier2.ml.mixed_query_expected_winner", "tier2", "T2",
        "a mixed script query merges channels by per-row maximum with a fixed"
        " expected winner",
        {
          const MlCorpus c = ct::load_ml_corpus();
          ct::fs::path home = ctx.make_home("mixed_winner");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          for (const auto& m : c.mixed.memories) {
            ctx.ingest(m.register_name, m.key, m.value,
                       {"--polarity", std::to_string(m.polarity)}, env);
          }
          Value hits = ct::ml_recall(ctx, c.mixed.query, 3, env);
          const int rank = ct::ml_rank_of(hits, c.mixed.expect_key);
          if (rank != 0) {
            CT_FAIL("mixed winner fixture broken: expected \"" +
                    c.mixed.expect_key + "\" top-1, rank=" +
                    std::to_string(rank));
          }
          Value control = ct::ml_recall(ctx, c.mixed.control_query, 3, env);
          CT_EQ(ct::ml_rank_of(control, c.mixed.control_expect_key), 0);
        })

CT_TEST("tier2.ml.unrelated_precision_no_fallback", "tier2", "T2",
        ">=95% of unrelated queries return zero rows over the 75-row bank;"
        " nothing is ever returned below the 0.35 cutoff",
        {
          const MlCorpus c = ct::load_ml_corpus();
          ct::ml_seed_all(ctx, c);
          int empty = 0;
          int violations = 0;
          for (const auto& u : c.unrelated) {
            Value hits = ct::ml_recall(ctx, u.query, 3);
            if (hits.size() == 0) {
              ++empty;
              continue;
            }
            for (std::size_t i = 0; i < hits.size(); ++i) {
              const double sim = hits[i].at("similarity").as_number();
              if (sim < 0.35) ++violations;
            }
            ctx.report("ml.unrelated nonempty: " + u.query + " -> " +
                       std::to_string(hits.size()) + " rows");
          }
          ctx.report("ml.unrelated empty " + std::to_string(empty) + "/" +
                     std::to_string(c.unrelated.size()));
          CT_EQ(violations, 0);
          if (empty * 100 < static_cast<int>(c.unrelated.size()) * 95) {
            CT_FAIL("unrelated precision floor broken: " +
                    std::to_string(empty) + "/" +
                    std::to_string(c.unrelated.size()) + " empty");
          }
        })

CT_TEST("tier2.ml.long_multilingual_value_codepoint_safe_cap", "tier2", "T1",
        "a 2500-char mixed-script value round-trips and the 500-char hint cap"
        " never splits a code point",
        {
          std::string long_value;
          const std::string unit =
              "한국어 텍스트 テキ스트 文本 نص текст ข้อความ văn bản τμήμα ";
          auto code_points = [](const std::string& s) {
            std::size_t n = 0;
            for (unsigned char b : s) {
              if ((b & 0xC0) != 0x80) ++n;
            }
            return n;
          };
          while (code_points(long_value) < 2500) long_value += unit;
          ctx.ingest("context", "long multilingual value", long_value,
                     {"--polarity", "1.0"});
          Value hits = ct::ml_recall(ctx, "한국어 텍스트 テキ스트", 1);
          CT_EQ(hits.size(), std::size_t(1));
          const std::string& hint = hits[0].at("value").as_string();
          if (!ct::ml_strict_utf8(hint)) {
            CT_FAIL("hint cap split a code point or emitted invalid UTF-8");
          }
          // The cap is 500 code points with an ellipsis marker; the clipped
          // remainder stays a code-point-aligned prefix of the stored value,
          // so a truncation can never land inside a code point.
          std::size_t n_cp = 0;
          for (unsigned char b : hint) {
            if ((b & 0xC0) != 0x80) ++n_cp;
          }
          CT_LE(n_cp, std::size_t(500));
          std::string head = hint;
          if (ct::ends_with(head, "...")) head.resize(head.size() - 3);
          CT_EQ(long_value.compare(0, head.size(), head), 0);
          CT_LT(head.size(), long_value.size());  // the cap really applied
        })

// ------------------------------------------------------------- hook and MCP

CT_TEST("tier1.ml.hook_surfaces_multilingual", "tier1", "T1",
        "hooks fail open on non-ASCII prompts and inject the matched memory",
        {
          const MlCorpus c = ct::load_ml_corpus();
          ct::ml_seed_all(ctx, c);
          const auto& m = c.memories[1];  // ml.en.2 (bug register)
          const std::string prompt = m.exact;

          ct::ProcResult pre = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", ct::json::Value::string(prompt)},
                       {"conversationId", ct::json::Value::string("ml-1")}})
                  .dump());
          ctx.expect_ok(pre);
          if (!ct::ml_strict_utf8(pre.out)) {
            CT_FAIL("pre-invocation output is not strict UTF-8");
          }
          CT_CONTAINS(pre.out, m.value);

          // A Hangul prompt exercises the same path in another script.
          const std::string ko_prompt = c.memories[5].exact;
          ct::ProcResult ko = ctx.hook(
              "pre-invocation", "text",
              ct::obj({{"lastUserInput", ct::json::Value::string(ko_prompt)},
                       {"conversationId", ct::json::Value::string("ml-2")}})
                  .dump());
          ctx.expect_ok(ko);
          CT_CONTAINS(ko.out, c.memories[5].value);

          // session-start stays fail-open and strict UTF-8 with a multilingual
          // bank present.
          ct::ProcResult start = ctx.hook("session-start", "text", "");
          ctx.expect_ok(start);
          if (!ct::ml_strict_utf8(start.out)) {
            CT_FAIL("session-start output is not strict UTF-8");
          }
        })

CT_TEST("tier1.ml.mcp_recall_multilingual", "tier1", "T2",
        "crow_ingest + crow_recall over one MCP session retrieve non-ASCII"
        " memories byte-identically",
        {
          const MlCorpus c = ct::load_ml_corpus();
          std::vector<ct::json::Value> reqs;
          int id = 1;
          for (int i : {5, 10, 35}) {  // ko, ja, vi rows
            const auto& m = c.memories[i];
            Value args = ct::json::Value::object();
            args.set("key", Value::string(m.key));
            args.set("value", Value::string(m.value));
            args.set("register", Value::string(m.register_name));
            args.set("polarity", Value::number(m.polarity));
            Value params = ct::json::Value::object();
            params.set("name", Value::string("crow_ingest"));
            params.set("arguments", std::move(args));
            reqs.push_back(
                ct::mcp_request(id++, "tools/call", std::move(params)));
          }
          for (int i : {5, 10, 35}) {
            const auto& m = c.memories[i];
            Value args = ct::json::Value::object();
            args.set("query", Value::string(m.exact));
            args.set("top_k", Value::integer(3));
            Value params = ct::json::Value::object();
            params.set("name", Value::string("crow_recall"));
            params.set("arguments", std::move(args));
            reqs.push_back(
                ct::mcp_request(id++, "tools/call", std::move(params)));
          }
          ct::McpResult r = ct::mcp_roundtrip(ctx, reqs);
          CT_EQ(r.exit_code, 0);
          int qi = 0;
          for (int i : {5, 10, 35}) {
            const auto& m = c.memories[i];
            const Value& tool =
                ct::mcp_by_id(r, 4 + qi).at("result");  // recall ids 4..6
            CT_FALSE(tool.at("isError").as_bool());
            Value hints = ct::json::parse(
                tool.at("content")[0].at("text").as_string());
            const int rank = ct::ml_rank_of(hints, m.key);
            if (rank != 0) {
              CT_FAIL("MCP exact recall " + m.id + " rank=" +
                      std::to_string(rank));
            }
            if (hints[0].at("value").as_string() != m.value) {
              CT_FAIL("MCP recall " + m.id + ": value not byte-identical");
            }
            ++qi;
          }
        })


// ---------------------------------------------------- inflectional bridging

CT_TEST("tier2.ml.morph_inflection_table", "tier2", "T2",
        "the bounded suffix fold bridges every table pair: an inflected"
        " single-word query (retries, files, formatted, deploying, secrets,"
        " customers, charges, entries, shipping, bodies) recalls the row"
        " stored under its lemma top-1 and exactly one row",
        {
          ct::fs::path home = ctx.make_home("morph_table");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          const std::vector<std::pair<std::string, std::string>> pairs = {
              {"retries", "retry"},     {"files", "file"},
              {"formatted", "format"},  {"deploying", "deploy"},
              {"secrets", "secret"},    {"customers", "customer"},
              {"charges", "charge"},    {"entries", "entry"},
              {"shipping", "ship"},     {"bodies", "body"},
          };
          for (const auto& p : pairs) {
            ctx.ingest("context", p.second, p.second,
                       {"--polarity", "1.0"}, env);
          }
          for (const auto& p : pairs) {
            Value hits = ct::ml_recall(ctx, p.first, 3, env);
            const int rank = ct::ml_rank_of(hits, p.second);
            if (rank != 0) {
              CT_FAIL("morph table: query \"" + p.first +
                      "\" did not rank lemma row \"" + p.second +
                      "\" top-1 (rank=" + std::to_string(rank) + ")");
            }
            if (hits.size() != 1) {
              CT_FAIL("morph table: query \"" + p.first + "\" returned " +
                      std::to_string(hits.size()) +
                      " rows, exactly one expected");
            }
            const double sim = hits[0].at("similarity").as_number();
            if (sim < 0.35) {
              CT_FAIL("morph table: bridged row below cutoff, sim=" +
                      std::to_string(sim));
            }
          }
        })

CT_TEST("tier2.ml.morph_heldout_stopword_pair", "tier2", "T2",
        "F-01: sharing only a function word does not disable bridging - a"
        " query whose only exact overlap with the row is a function word"
        " still bridges on the folded content stem (FTS path and word"
        " path), and a stopword-only overlap without a shared stem stays"
        " empty",
        {
          ct::fs::path home = ctx.make_home("morph_stopword");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          ctx.ingest("bug", "retry double charge",
                     "Retry logic double-charged customers during timeouts"
                     " for weeks",
                     {"--polarity", "-1.0"}, env);

          // FTS path (all-ASCII query): the only exact shared token is the
          // function word "for"; the content bridge is retries~retry and
          // customers~customer.
          Value hits = ct::ml_recall(
              ctx, "did retries break things for customers", 3, env);
          if (ct::ml_rank_of(hits, "retry double charge") != 0) {
            CT_FAIL("F-01 FTS path: function-word overlap disabled the"
                    " retries~retry bridge");
          }
          if (hits.size() != 1) {
            CT_FAIL("F-01 FTS path: expected exactly one row, got " +
                    std::to_string(hits.size()));
          }

          // Word channel (mixed-script query): the only exact shared word
          // term is the function word "for"; the bridge is retries~retry.
          hits = ct::ml_recall(ctx, "retries for the 고객", 3, env);
          if (ct::ml_rank_of(hits, "retry double charge") != 0) {
            CT_FAIL("F-01 word path: function-word overlap disabled the"
                    " retries~retry bridge");
          }

          // Stopword-only negative: "for" is the only exact overlap and no
          // folded content stem is shared - nothing may surface.
          hits = ct::ml_recall(ctx, "did the migration for us", 3, env);
          if (hits.size() != 0) {
            CT_FAIL("F-01 negative: stopword-only overlap fabricated " +
                    std::to_string(hits.size()) + " rows");
          }
        })

CT_TEST("tier2.ml.morph_unrelated_negative", "tier2", "T2",
        "inflectional bridging never fabricates: near-misses that share a"
        " prefix but not a folded stem (filing~file) and plainly unrelated"
        " queries stay empty over the lemma bank",
        {
          ct::fs::path home = ctx.make_home("morph_negative");
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)},
                                   {"CROW_BRAIN", "0"}};
          for (const char* lemma : {"file", "format", "run", "retry",
                                    "charge"}) {
            ctx.ingest("context", lemma, lemma, {"--polarity", "1.0"}, env);
          }
          // Near-miss: "filing" folds to "fil", not "file" - a suffix fold
          // must not bridge shared prefixes.
          for (const char* q : {"filing cabinets upstairs",
                                "camera gear for travel",
                                "battery chargers",
                                "how do I bake sourdough bread"}) {
            Value hits = ct::ml_recall(ctx, q, 3, env);
            if (hits.size() != 0) {
              CT_FAIL("morph negative: unrelated query \"" +
                      std::string(q) + "\" fabricated " +
                      std::to_string(hits.size()) + " rows");
            }
          }
        })
