// text_malformed.cpp - U4a white-box twins for the maximal-subpart UTF-8
// decode (fix-list-7 R7-06).
//
// crow::text::to_code_points is file-internal; this unit observes it through
// the public surface that decodes through it:
//   * crow::text::code_point_count (the replacement-inclusive count of the
//     lenient decode, matching len(bytes.decode("utf-8","replace"))),
//   * crow::text::lexical_normalize (keeps U+FFFD and every preserved valid
//     byte, so it exposes WHERE the decoder consumed input), and
//   * crow::text::tokenize / tokens_blob (the stored-blob surface the
//     reviewer's collapse argument used).
// Every expected vector below was captured from CPython 3.11.9
// b.decode("utf-8","replace") on this repository's pinned oracle (the same
// oracle the U4a-data differential uses), and the same table is recorded in
// coder-report-u4a-qwen38flash.md section 5.5 so the committed
// native<->Python differential (owned by the U4a-data seat) pins one shared
// list rather than two drifting ones.
//
// The defects these twins kill (old decoder, proven red before the fix):
//   E0 A0 41      -> [FFFD, FFFD, A]     (oracle [FFFD, A])
//   F1 80 41 42   -> [FFFD, FFFD, A, B]  (oracle [FFFD, A, B])
//   x F0 90 A     -> [x, FFFD] and break (oracle [x, FFFD, A]; the trailing
//                    valid A was dropped, so this key and the plain key "x"
//                    collapsed onto the same "x" token blob)
// The fixed decoder consumes exactly the maximal subpart (the lead plus all
// its in-range continuations) as ONE U+FFFD and re-examines every following
// byte, so following valid bytes survive identically to Python and distinct
// stored keys keep distinct blobs.
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "test_framework.hpp"

namespace ct {
// White-box unit: no black-box harness needed (same stub pattern as
// platform_locales.cpp / read_cache.cpp).
class Context {};
}  // namespace ct

#include "text/crow_text.hpp"

namespace {

// Test-local UTF-8 encoder (crow::text's encoder is file-internal).
std::string enc(std::uint32_t cp) {
  std::string out;
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  return out;
}

std::string show(const std::string& s) {
  static const char* kHex = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : s) {
    out.push_back(kHex[c >> 4]);
    out.push_back(kHex[c & 0xF]);
  }
  return out;
}

struct Twin {
  const char* name;
  std::string input;                   // raw stored bytes
  std::vector<std::uint32_t> decoded;  // CPython replace-decode code points
};

std::vector<Twin> twins() {
  return {
      {"x_F0_90_A", "x\xF0\x90\x41", {0x78, 0xFFFD, 0x41}},
      {"E0_A0_41", "\xE0\xA0\x41", {0xFFFD, 0x41}},
      {"E0_A0_trunc", "\xE0\xA0", {0xFFFD}},
      {"E1_80_41", "\xE1\x80\x41", {0xFFFD, 0x41}},
      {"F1_80_41_42", "\xF1\x80\x41\x42", {0xFFFD, 0x41, 0x42}},
      {"F1_80_80_41", "\xF1\x80\x80\x41", {0xFFFD, 0x41}},
      {"E2_82_41", "\xE2\x82\x41", {0xFFFD, 0x41}},
      {"ED_A0_80_surrogate", "\xED\xA0\x80", {0xFFFD, 0xFFFD, 0xFFFD}},
      {"C0_AF_overlong", "\xC0\xAF", {0xFFFD, 0xFFFD}},
      {"F4_90_80_80_above", "\xF4\x90\x80\x80",
       {0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD}},
      {"ok_F0_9F_92_trunc", "ok\xF0\x9F\x92", {0x6F, 0x6B, 0xFFFD}},
      {"a_C2_eof", "a\xC2", {0x61, 0xFFFD}},
      {"FF_FE_leads", "\xFF\xFE", {0xFFFD, 0xFFFD}},
      {"euro_then_trunc_E2_82", "\xE2\x82\xAC\xE2\x82", {0x20AC, 0xFFFD}},
      // well-formed control inside the same table
      {"E0_A0_80_valid_0800", "\xE0\xA0\x80", {0x0800}},
  };
}

}  // namespace

// ======================================================== decode twin table

CT_TEST("u4a.text.maximal_subpart_decode_twins", "u4a", "U4a",
        "every malformed family decodes to exactly the pinned CPython "
        "replace-decode: one U+FFFD per maximal subpart, following valid "
        "bytes preserved, nothing swallowed by a break",
        {
          for (const Twin& twin : twins()) {
            // 1. length of the replacement-inclusive decode
            if (crow::text::code_point_count(twin.input) !=
                twin.decoded.size()) {
              CT_FAIL(std::string(twin.name) +
                      ": code_point_count vs oracle length");
            }
            // 2. byte stream through lexical_normalize. No code point in
            //    this table is cased, a policy mark or NFC-recomposable, so
            //    the normalized string must equal the decoded stream
            //    re-encoded exactly (U+FFFD and the euro sign survive the
            //    normalization itself; only the token stream drops them).
            std::string expected_norm;
            for (std::uint32_t cp : twin.decoded) {
              if (cp >= 'A' && cp <= 'Z') cp += 32;  // lexical lowercasing
              expected_norm += enc(cp);
            }
            if (crow::text::lexical_normalize(twin.input) != expected_norm) {
              CT_FAIL(std::string(twin.name) + ": lexical_normalize bytes [" +
                      show(crow::text::lexical_normalize(twin.input)) +
                      "] vs [" + show(expected_norm) + "]");
            }
          }
        })

CT_TEST("u4a.text.malformed_keys_do_not_collapse_blobs", "u4a", "U4a",
        "the reviewer's collapse case is dead: x+F0 90+A tokenizes like "
        "'x a' (following valid byte preserved), not like the plain key 'x'",
        {
          const std::string malformed = "x\xF0\x90\x41";
          const std::string preserved = "x a";
          const std::string plain = "x";
          const auto malformed_tokens = crow::text::tokenize(malformed);
          const auto preserved_tokens = crow::text::tokenize(preserved);
          const auto plain_tokens = crow::text::tokenize(plain);
          CT_EQ(malformed_tokens.size(), std::size_t(2));
          if (malformed_tokens.size() == 2) {
            CT_EQ(malformed_tokens[0], std::string("x"));
            CT_EQ(malformed_tokens[1], std::string("a"));
          }
          CT_TRUE(malformed_tokens == preserved_tokens);
          // the plain key still differs (it has nothing after the x)
          CT_EQ(plain_tokens.size(), std::size_t(1));
          // distinct stored keys keep distinct blobs (the collapse claim)
          CT_NE(crow::text::tokens_blob("k", malformed),
                crow::text::tokens_blob("k", plain));
        })

CT_TEST("u4a.text.wellformed_decode_invariant_unchanged", "u4a", "U4a",
        "well-formed UTF-8 (ASCII, Latin, Hangul, CJK, Thai cluster, astral, "
        "a legitimately stored U+FFFD, a ZWJ link) decodes with zero fake "
        "replacements and lead-count equality",
        {
          const std::vector<std::string> clean = {
              "plain ascii",
              "\xC3\xA9t\xC3\xA9",
              "\xED\x95\x9C\xEA\xB8\x80",
              "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
              "\xE0\xB8\x81\xE0\xB9\x88\xE0\xB8\xB2",
              "\xF0\x9F\x92\xA9",
              "\xEF\xBF\xBD",
              "zwnj\xE2\x80\x8Clink",
          };
          for (const std::string& s : clean) {
            CT_TRUE(crow::text::is_valid_utf8(s));
            std::size_t leads = 0;
            for (const char c : s) {
              if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++leads;
            }
            CT_EQ(crow::text::code_point_count(s), leads);
            const std::size_t before = crow::text::code_point_count(s);
            const std::string norm = crow::text::lexical_normalize(s);
            // lexical normalization only removes policy marks
            CT_LE(crow::text::code_point_count(norm), before);
          }
        })

CT_TEST("u4a.text.twin_table_selfcheck", "u4a", "U4a",
        "the twin table is internally consistent: every malformed input is "
        "rejected by is_valid_utf8 (the well-formed control accepted), and "
        "every expected decode re-encodes deterministically",
        {
          bool saw_control = false;
          for (const Twin& twin : twins()) {
            std::string rebuilt;
            for (const std::uint32_t cp : twin.decoded) {
              rebuilt += enc(cp);
            }
            CT_FALSE(rebuilt.empty());
            const bool well_formed =
                twin.name == std::string("E0_A0_80_valid_0800");
            if (well_formed) {
              saw_control = true;
              CT_TRUE(crow::text::is_valid_utf8(twin.input));
            } else {
              CT_FALSE(crow::text::is_valid_utf8(twin.input));
            }
          }
          CT_TRUE(saw_control);
        })

int main() {
  int passed = 0, failed = 0;
  for (const auto& test : ct::registry()) {
    try {
      ct::Context ctx;
      std::cout << "RUN " << test.id << std::endl;
      test.fn(ctx);
      std::cout << "PASS " << test.id << '\n';
      ++passed;
    } catch (const std::exception& e) {
      std::cout << "FAIL " << test.id << ": " << e.what() << '\n';
      ++failed;
    }
  }
  std::cout << "text_malformed: " << passed << " passed, " << failed
            << " failed\n";
  return failed == 0 ? 0 : 1;
}
