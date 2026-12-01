// unicode_data_header_check.cpp - U4a-data validation translation unit for
// the generated Unicode property header (src/text/crow_unicode_data.hpp).
//
// The generated header carries its own static assertions (sorted/disjoint
// ranges, total code-space coverage, the ASCII word-class policy, the Sunuwar
// letters of R4-10, the format-linked Cf policy and the Turkish/Arabic
// overlay anchors).  This TU exists so the same invariants are also checked
// at runtime, outside the compiler's constexpr evaluator, and so the header
// is compiled under MSVC C++20 /W4 as its own deliverable:
//
//   cl /std:c++20 /W4 /WX /EHsc /Fe:unicode_data_header_check.exe ^
//      /Isrc\text native_tests\fixtures\universal\unicode_data_header_check.cpp
//   unicode_data_header_check.exe   (exit 0 = all invariants hold)
//
// No production code includes this file; it is an isolated fixture.

#include "crow_unicode_data.hpp"

#include <cstdio>

namespace {

using crow::text::unicode_data::CanonicalDecomposition;
using crow::text::unicode_data::CombiningClass;
using crow::text::unicode_data::PairRange;
using crow::text::unicode_data::PrimaryComposite;
using crow::text::unicode_data::WordClass;
using crow::text::unicode_data::combining_class;
using crow::text::unicode_data::find_canonical_decomposition;
using crow::text::unicode_data::find_primary_composite;
using crow::text::unicode_data::is_combining_mark;
using crow::text::unicode_data::is_composition_excluded;
using crow::text::unicode_data::is_format_linked;
using crow::text::unicode_data::is_word_forming;
using crow::text::unicode_data::is_whitespace;
using crow::text::unicode_data::detail::kAsciiExpectedWordClass;
using crow::text::unicode_data::kCanonicalDecompositions;
using crow::text::unicode_data::kCanonicalDecompositions_count;
using crow::text::unicode_data::kCombiningMarkRanges;
using crow::text::unicode_data::kCombiningMarkRanges_count;
using crow::text::unicode_data::kCompositionExclusions;
using crow::text::unicode_data::kCompositionExclusions_count;
using crow::text::unicode_data::kNonZeroCombiningClasses;
using crow::text::unicode_data::kNonZeroCombiningClasses_count;
using crow::text::unicode_data::kPrimaryComposites;
using crow::text::unicode_data::kPrimaryComposites_count;
using crow::text::unicode_data::kWhitespaceRanges;
using crow::text::unicode_data::kWhitespaceRanges_count;
using crow::text::unicode_data::kWordClassRanges;
using crow::text::unicode_data::kWordClassRanges_count;
using crow::text::unicode_data::splits_word;
using crow::text::unicode_data::word_class;

int failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

void check_pair_ranges(const PairRange* ranges, std::size_t count,
                       const char* name) {
    for (std::size_t i = 0; i < count; ++i) {
        if (ranges[i].first > ranges[i].last) {
            std::printf("FAIL: %s[%zu] empty range\n", name, i);
            ++failures;
            return;
        }
        if (i > 0 && ranges[i - 1].last >= ranges[i].first) {
            std::printf("FAIL: %s[%zu] not sorted/disjoint\n", name, i);
            ++failures;
            return;
        }
    }
}

}  // namespace

int main() {
    // Total coverage, monotonic, nonoverlapping, maximal per class.
    expect(kWordClassRanges_count > 0, "kWordClassRanges is non-empty");
    expect(kWordClassRanges[0].first == 0, "coverage starts at U+0000");
    expect(kWordClassRanges[kWordClassRanges_count - 1].last == 0x10FFFFu,
           "coverage ends at U+10FFFF");
    for (std::size_t i = 0; i < kWordClassRanges_count; ++i) {
        if (kWordClassRanges[i].first > kWordClassRanges[i].last) {
            std::printf("FAIL: kWordClassRanges[%zu] empty range\n", i);
            ++failures;
            break;
        }
        if (i > 0 && kWordClassRanges[i - 1].last + 1 !=
                     kWordClassRanges[i].first) {
            std::printf("FAIL: kWordClassRanges[%zu] gap or overlap\n", i);
            ++failures;
            break;
        }
        if (i > 0 && kWordClassRanges[i - 1].word_class ==
                     kWordClassRanges[i].word_class) {
            std::printf("FAIL: kWordClassRanges[%zu] unmerged runs\n", i);
            ++failures;
            break;
        }
    }

    check_pair_ranges(kCombiningMarkRanges, kCombiningMarkRanges_count,
                      "kCombiningMarkRanges");
    check_pair_ranges(kWhitespaceRanges, kWhitespaceRanges_count,
                      "kWhitespaceRanges");

    // Boundary lookups: every table row edge resolves to the row itself and
    // the neighbours outside it do not.
    for (std::size_t i = 0; i < kWordClassRanges_count; ++i) {
        const WordClass expect_class = kWordClassRanges[i].word_class;
        if (word_class(kWordClassRanges[i].first) != expect_class ||
            word_class(kWordClassRanges[i].last) != expect_class) {
            std::printf("FAIL: lookup mismatch at kWordClassRanges[%zu]\n", i);
            ++failures;
            break;
        }
    }
    expect(word_class(0x110000u) == WordClass::Unassigned,
           "out-of-range code points are Unassigned");

    // ASCII policy, exhaustively.
    for (std::uint32_t cp = 0; cp < 128; ++cp) {
        if (word_class(cp) != kAsciiExpectedWordClass[cp]) {
            std::printf("FAIL: ASCII U+%04X class mismatch\n", cp);
            ++failures;
        }
    }
    expect(!is_word_forming('!') && is_word_forming('A') &&
               is_word_forming('0'),
           "ASCII word-forming policy");
    expect(is_whitespace(0x0009u) && is_whitespace(0x0020u) &&
               is_whitespace(0x001Cu),
           "ASCII whitespace policy");

    // R4-10 Sunuwar letters and the format-linked Cf policy.
    for (std::uint32_t cp = 0x11BC0u; cp <= 0x11BE0u; ++cp) {
        if (word_class(cp) != WordClass::Letter) {
            std::printf("FAIL: Sunuwar U+%04X is not a letter\n", cp);
            ++failures;
        }
    }
    expect(is_format_linked(0x200Cu) && is_format_linked(0x200Du),
           "ZWNJ/ZWJ are format-linked");
    expect(!is_format_linked(0x180Eu) && splits_word(0x180Eu),
           "U+180E stays a separator (R4-C6)");

    // Combining marks extend a run; mark rows agree with the ccc table.
    for (std::size_t i = 0; i < kCombiningMarkRanges_count; ++i) {
        if (!is_combining_mark(kCombiningMarkRanges[i].first) ||
            !is_combining_mark(kCombiningMarkRanges[i].last)) {
            std::printf("FAIL: mark lookup mismatch at %zu\n", i);
            ++failures;
            break;
        }
    }
    for (std::size_t i = 0; i < kNonZeroCombiningClasses_count; ++i) {
        const CombiningClass& row = kNonZeroCombiningClasses[i];
        if (row.ccc == 0 || combining_class(row.cp) != row.ccc) {
            std::printf("FAIL: ccc mismatch at U+%04X\n", row.cp);
            ++failures;
            break;
        }
    }

    // NFC metadata: sorted rows, decompositions self-consistent, composite
    // anchors and exclusion membership.
    for (std::size_t i = 0; i < kCanonicalDecompositions_count; ++i) {
        const CanonicalDecomposition& row = kCanonicalDecompositions[i];
        if (row.count == 0 || row.count > row.out.size()) {
            std::printf("FAIL: decomposition count at U+%04X\n", row.cp);
            ++failures;
            break;
        }
        if (find_canonical_decomposition(row.cp) != &row) {
            std::printf("FAIL: decomposition lookup at U+%04X\n", row.cp);
            ++failures;
            break;
        }
    }
    for (std::size_t i = 1; i < kPrimaryComposites_count; ++i) {
        const PrimaryComposite& prev = kPrimaryComposites[i - 1];
        const PrimaryComposite& row = kPrimaryComposites[i];
        if (prev.first > row.first ||
            (prev.first == row.first && prev.second >= row.second)) {
            std::printf("FAIL: composites not sorted at %zu\n", i);
            ++failures;
            break;
        }
    }
    const PrimaryComposite* acute_a = find_primary_composite(0x0041u, 0x0301u);
    expect(acute_a != nullptr && acute_a->composite == 0x00C1u,
           "A + acute composes to U+00C1");
    expect(is_composition_excluded(kCompositionExclusions[0]) &&
               !is_composition_excluded(0x00C0u),
           "composition exclusion membership");

    if (failures == 0) {
        std::printf("unicode_data_header_check: PASS (%zu word-class runs, "
                    "%zu decompositions, %zu primary composites)\n",
                    kWordClassRanges_count, kCanonicalDecompositions_count,
                    kPrimaryComposites_count);
        return 0;
    }
    std::printf("unicode_data_header_check: %d failures\n", failures);
    return 1;
}
