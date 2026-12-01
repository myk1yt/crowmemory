// Tier 3 multilingual semantic contract (T8 floors).
//
// Pre-registered quality gates, frozen in T0: same-language zero-word-overlap
// paraphrase hits top-3 >= 4/5 per language and >= 90% aggregate; cross-
// language semantic recall hits top-3 >= 3/5 per language and >= 80%
// aggregate; unrelated/hard-negative precision >= 95% with no fabricated
// fallback. The corpus guarantees zero lexical overlap for paraphrase and
// cross pairs, so these floors measure semantic association, not keywords.
//
// These tests need the hash-pinned blink artifacts (see
// fixtures/multilingual/golden_metadata.json), installed into the private
// home by the shared copy-once helper (256 MB tensor hardlinked, small files
// copied).
#include <map>
#include <string>
#include <vector>

#include "harness.hpp"
#include "multilingual_corpus.hpp"

namespace {

using ct::json::Value;
using ct::MlCorpus;

const char* kLangs[15] = {"en", "ko", "ja", "zh", "tr", "hi", "es", "de",
                          "fr", "ar", "vi", "mn", "ru", "th", "pt"};

struct SemanticMeasurement {
  int hits_per_lang[15] = {0};
  int total_hits = 0;
};

SemanticMeasurement measure_semantic(ct::Context& ctx, bool paraphrase) {
  const MlCorpus c = ct::load_ml_corpus();
  const ct::fs::path home = ctx.make_home(paraphrase ? "para_baseline"
                                                    : "cross_baseline");
  ct::ml_install_blink_model(ctx, home);
  const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
  ct::ml_seed_all(ctx, c, env);
  SemanticMeasurement measurement;
  const std::string label = paraphrase ? "ml.para baseline" : "ml.cross baseline";
  for (const auto& m : c.memories) {
    Value hits = ct::ml_recall(ctx, paraphrase ? m.paraphrase : m.cross_query,
                               3, env);
    const int rank = ct::ml_rank_of(hits, m.key);
    int li = 0;
    for (const char* L : kLangs) {
      if (m.lang == L) break;
      ++li;
    }
    if (rank >= 0 && rank <= 2) {
      ++measurement.hits_per_lang[li];
      ++measurement.total_hits;
    } else {
      ctx.report(label + " miss " + m.id + " rank=" +
                 std::to_string(rank));
    }
  }
  for (int li = 0; li < 15; ++li) {
    ctx.report(label + " " + std::string(kLangs[li]) + " " +
               std::to_string(measurement.hits_per_lang[li]) + "/5");
  }
  return measurement;
}

}  // namespace

CT_TEST("tier3.ml.paraphrase_semantic_baseline_no_regression", "tier3", "B3",
        "UNMET semantic aspiration baseline: zero-overlap paraphrase recall must"
        " not fall below the measured 8/75; passing is not 68/75 quality",
        {
          const SemanticMeasurement m = measure_semantic(ctx, true);
          ctx.report("UNMET semantic aspiration paraphrase: " +
                     std::to_string(m.total_hits) +
                     "/75 measured; product no-regression floor 8/75; research"
                     " quality floor 68/75 remains UNMET");
          CT_GE(m.total_hits, 8);
        })

CT_TEST("tier3.ml.cross_language_semantic_baseline_no_regression", "tier3",
        "B3",
        "UNMET semantic aspiration baseline: cross-language recall must not fall"
        " below the measured 28/75; passing is not 60/75 quality",
        {
          const SemanticMeasurement m = measure_semantic(ctx, false);
          ctx.report("UNMET semantic aspiration cross-language: " +
                     std::to_string(m.total_hits) +
                     "/75 measured; product no-regression floor 28/75; research"
                     " quality floor 60/75 remains UNMET");
          CT_GE(m.total_hits, 28);
        })

CT_RESEARCH_TEST("tier3.ml.paraphrase_top3_floor_all_languages", "tier3", "T8",
        "zero-overlap same-language paraphrase hits top-3 in >=4/5 memories"
        " per language and >=90% aggregate",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("para_floor");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          ct::ml_seed_all(ctx, c, env);

          int hits_per_lang[15] = {0};
          int total_hits = 0;
          for (const auto& m : c.memories) {
            Value hits = ct::ml_recall(ctx, m.paraphrase, 3, env);
            const int rank = ct::ml_rank_of(hits, m.key);
            int li = 0;
            for (const char* L : kLangs) {
              if (m.lang == L) break;
              ++li;
            }
            if (rank >= 0 && rank <= 2) {
              ++hits_per_lang[li];
              ++total_hits;
            } else {
              ctx.report("ml.para miss " + m.id + " rank=" +
                         std::to_string(rank));
            }
          }
          int li = 0;
          for (const char* L : kLangs) {
            if (hits_per_lang[li] < 4) {
              CT_FAIL(std::string("paraphrase floor broken for ") + L + ": " +
                      std::to_string(hits_per_lang[li]) + "/5");
            }
            ctx.report(std::string("ml.para ") + L + " " +
                       std::to_string(hits_per_lang[li]) + "/5");
            ++li;
          }
          if (total_hits * 100 < 75 * 90) {
            CT_FAIL("paraphrase aggregate floor broken: " +
                    std::to_string(total_hits) + "/75");
          }
        })

CT_RESEARCH_TEST("tier3.ml.cross_language_top3_floor_all_languages", "tier3", "T8",
        "zero-overlap cross-language queries hit top-3 in >=3/5 memories per"
        " language and >=80% aggregate",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("cross_floor");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          ct::ml_seed_all(ctx, c, env);

          int hits_per_lang[15] = {0};
          int total_hits = 0;
          for (const auto& m : c.memories) {
            Value hits = ct::ml_recall(ctx, m.cross_query, 3, env);
            const int rank = ct::ml_rank_of(hits, m.key);
            int li = 0;
            for (const char* L : kLangs) {
              if (m.lang == L) break;
              ++li;
            }
            if (rank >= 0 && rank <= 2) {
              ++hits_per_lang[li];
              ++total_hits;
            } else {
              ctx.report("ml.cross miss " + m.id + " (" + m.cross_lang +
                         " -> " + m.lang + ") rank=" + std::to_string(rank));
            }
          }
          int li = 0;
          for (const char* L : kLangs) {
            if (hits_per_lang[li] < 3) {
              CT_FAIL(std::string("cross-language floor broken for ") + L +
                      ": " + std::to_string(hits_per_lang[li]) + "/5");
            }
            ctx.report(std::string("ml.cross ") + L + " " +
                       std::to_string(hits_per_lang[li]) + "/5");
            ++li;
          }
          if (total_hits * 100 < 75 * 80) {
            CT_FAIL("cross-language aggregate floor broken: " +
                    std::to_string(total_hits) + "/75");
          }
        })

CT_TEST("tier3.ml.neural_admission_and_hard_negative_precision", "tier3",
        "T8", "brain-on hard negatives and unrelated queries keep >=95%"
        " precision with no fabricated nonempty fallback",
        {
          const MlCorpus c = ct::load_ml_corpus();
          const ct::fs::path home = ctx.make_home("hard_negatives");
          ct::ml_install_blink_model(ctx, home);
          const ct::EnvList env = {{"CROW_HOME", ct::p2s(home)}};
          ct::ml_seed_all(ctx, c, env);
          for (const auto& e : c.edges) {
            ctx.ingest(e.register_name, e.key, e.value,
                       {"--polarity", std::to_string(e.polarity)}, env);
          }

          int checks = 0;
          int violations = 0;
          for (const auto& e : c.edges) {
            for (const std::string& q : e.forbid) {
              Value hits = ct::ml_recall(ctx, q, 3, env);
              ++checks;
              if (ct::ml_rank_of(hits, e.key) == 0) {
                ++violations;
                ctx.report("ml.hard-negative top-1 violation: " + e.name);
              }
            }
          }
          for (const auto& u : c.unrelated) {
            Value hits = ct::ml_recall(ctx, u.query, 3, env);
            ++checks;
            if (hits.size() != 0) {
              ++violations;
              ctx.report("ml.unrelated nonempty (brain-on): " + u.query);
            }
          }
          ctx.report("ml.hard-negative precision " +
                     std::to_string(checks - violations) + "/" +
                     std::to_string(checks));
          if (violations * 100 > checks * 5) {
            CT_FAIL("hard-negative/unrelated precision floor broken: " +
                    std::to_string(violations) + " violations of " +
                    std::to_string(checks));
          }
        })
