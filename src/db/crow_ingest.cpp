// crow_ingest.cpp - Database::ingest, the write path of Crow Brain v2 (S3).
//
// Native twin of CrowDB.ingest / _merge / _insert / _evict_if_needed in
// core/crow_db.py (L622-L767). The oracle order is preserved end to end:
//
//   register gate -> polarity resolution -> finite check -> [-2.0, 2.0] clamp
//   -> per-register negative damping (bug / life_avoid exempt) -> scrub ->
//   empty reject -> 500-code-point key reject -> 2000-code-point value
//   smart-truncation -> project slug
//   -> exact (register, key_text) merge with a SIGNED polarity sum, longer
//      value wins, importance ratchet, external-content FTS delete + reinsert
//      (R7-03: on a Foreign token ledger this arm refuses the write instead
//      - the UNIQUE(register, key_text) schema bars the fresh row, so the
//      incumbent row's bytes are never rewritten and nothing is stored)
//   -> same-sign semantic upsert at token cosine >= 0.90
//   -> insertion with sha256(register|key|ns)[:12] uid, |pol| importance and
//      'superseded' status for pol <= -1.0, except for the registers whose
//      negative lessons must stay usable (see below)
//   -> retention: MAX_BANK=500 behind the 3600 s grace shield and the
//      MIN_PER_REGISTER=15 quota shield; a fully shielded bank overflows
//      instead of evicting (the oracle returns, it never force-evicts).
//
// Negative-lesson exemption (plan L24, mirrored in core/crow_db.py):
// 'superseded' is not cosmetic. Recall admits it (`status != 'archived'`), so
// the stance still shows, but the semantic-upsert scan only reads
// `status = 'active'` and `admin purge` defaults to `only_status=superseded`.
// A superseded bug lesson therefore never absorbs a repeat of the same failure
// and is the first thing the default purge deletes: the lesson is stored and
// useless. `bug` and `life_avoid` are the two registers whose whole point is
// carrying a negative lesson, so an exempt register stores and keeps a
// negative row as 'active'. Every other register keeps the v1.5 behavior byte
// for byte. 'archived' is never reactivated by any register: an explicit
// archive outranks the exemption, and purge/delete still remove exempt rows on
// request.
//
// Three deliberate extensions over the oracle, all mandated by the plan and
// all inert unless the caller supplies the neural fields:
//   * IngestOptions.key_vec / val_vec / surprise land in the additive neural
//     columns (NULL / 1.0 when absent, matching the DDL defaults). Polarity
//     changes stance only: vectors are stored as given and never sign-flipped.
//   * A successful insert also folds those vectors into the register's
//     `register_state` EMA through brain::observe_ingest, so the persisted
//     online-centering centroid is maintained on the write path (brain F-1).
//     Merges, rejections and failed inserts never observe: a merge stores no
//     vector and the EMA must track what the bank actually holds.
//   * brain_meta.episodes_since_sleep increments on insertion only (plan
//     addendum R2-CLS: "an episode is a newly inserted memories row, not a
//     merge").
//
// Write policy: one short BEGIN IMMEDIATE transaction per accepted ingest
// covers lookup + write + FTS sync + retention, so a hook process never holds
// the write lock across two transactions. Rejections write nothing at all and
// never take the write lock.

#include "brain/crow_brain.hpp"
#include "db/crow_db.hpp"
#include "db/crow_migrate.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "platform/crow_platform.hpp"
#include "text/crow_sanitize.hpp"
#include "text/crow_text.hpp"

namespace crow::db {

// ---------------------------------------------------------------------------
// Active-space guard (narrow seam for T6/T7)
// ---------------------------------------------------------------------------
//
// Every neural column in this home belongs to exactly one encoder space. A
// writer may only touch key_vec / val_vec when the process encoder produces
// vectors in that same space, otherwise a model-less run (hash projection) or a
// swapped artifact would mix two spaces in one bank and every later cosine
// would compare unrelated directions. T6 persists that identity in `brain_meta`
// and T7 routes every reader/writer through it.
//
// This function is the single decision point those units extend, and it is
// deliberately narrow: it answers only what is knowable today (the brain is
// enabled for this process and the home is open), and it does NOT claim the
// identity check has landed. Callers must keep the consequence of an unproven
// identity in mind: a merge refresh under a degraded encoder writes the same
// vectors an insert would write today, so T6/T7 close both holes at once, not
// just this one.
//
// Defined here because crow_ingest.cpp owns the merge path and T3 may not add a
// header; crow_sleep.cpp declares the same signature for its promotion write.
// T6 moved the identity-aware implementation next to the persisted identity
// reader (crow::brain::vector_space_writable, crow_brain.cpp) per this
// contract; the signature is unchanged and crow_sleep.cpp needs no edit.
[[nodiscard]] bool vector_space_writable(const Database& db) noexcept {
    return crow::brain::vector_space_writable(db);
}

namespace {

// ---------------------------------------------------------------------------
// Oracle constants (core/crow_db.py L42-L56)
// ---------------------------------------------------------------------------

// HALF_LIFE_DAYS and NEG_DAMPEN_BY_REGISTER are oracle constants that
// crow_db.hpp does not hoist yet (it freezes the shared cutoffs only), so the
// ingest unit carries its own copy with the oracle's exact values. Eviction
// ranking needs the half-life; polarity damping needs the exempt list.
struct RegisterDays {
    std::string_view reg;
    double days;
};

constexpr RegisterDays kHalfLifeDays[] = {
    {"context", 7.0},      {"life_context", 7.0}, {"bug", 60.0},
    {"arch", 60.0},        {"life_avoid", 60.0},  {"style", 180.0},
    {"life_pref", 180.0},  {"life_phil", 180.0},
};
constexpr double kHalfLifeFallbackDays = 60.0;
constexpr std::string_view kNegDampenExempt[] = {"bug", "life_avoid"};
constexpr double kNegDampenDefault = 0.6;

// Registers whose negative lessons must stay active (plan L24). The same two
// registers skip negative damping, for a related reason: a bug lesson is
// supposed to dominate its register, so neither the strength nor the stance of
// a failure should be quietly softened away. Kept as its own list, not derived
// from kNegDampenExempt, because the two rules must be able to diverge.
// crow_sleep.cpp carries the matching copy for the promotion write; T6/T7/T9
// should hoist both into a header when the shared neural-write helper lands.
constexpr std::string_view kNegativeLessonRegisters[] = {"bug", "life_avoid"};
constexpr double kSupersededPolarity = -1.0;

// Titans salience band (plan L94: "surprise only modulates importance"; the
// architect report's write gate defines the two edges). The row is always
// stored: salience only moves the importance contribution.
constexpr double kSurpriseLow = 0.15;
constexpr double kSurpriseHigh = 3.0;
constexpr double kSurpriseLowFactor = 0.5;
constexpr double kSurpriseHighBonus = 0.5;
constexpr double kDefaultSurprise = 1.0;

// Column lists. Vectors are never selected: a candidate scan over a full bank
// would otherwise drag ~1 MiB of blobs through every ingest. The candidate
// list still carries every column a merge writes, because a semantic upsert
// merges into the candidate row it matched.
constexpr std::string_view kMergeColumns =
    "id, entry_uid, register, key_text, value_text, project, polarity_net,"
    " importance, ingest_count, status, created_at, updated_at,"
    " last_recalled_at";
constexpr std::string_view kCandidateColumns =
    "id, entry_uid, register, key_text, value_text, polarity_net, importance,"
    " ingest_count, status, tokens";
constexpr std::string_view kEvictionColumns =
    "id, register, key_text, value_text, importance, created_at, updated_at,"
    " last_recalled_at";

// ---------------------------------------------------------------------------
// Scalar helpers
// ---------------------------------------------------------------------------

[[nodiscard]] bool is_known_register(std::string_view reg) {
    for (const std::string_view known : kRegisters) {
        if (known == reg) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] double half_life_days(std::string_view reg) {
    for (const RegisterDays& entry : kHalfLifeDays) {
        if (entry.reg == reg) {
            return entry.days;
        }
    }
    return kHalfLifeFallbackDays;
}

// NEG_DAMPEN_BY_REGISTER: only bug and life_avoid keep a negative lesson at
// full strength, every other register damps it to 60%.
[[nodiscard]] double neg_dampen(std::string_view reg) {
    for (const std::string_view exempt : kNegDampenExempt) {
        if (exempt == reg) {
            return 1.0;
        }
    }
    return kNegDampenDefault;
}

[[nodiscard]] double clamp_importance(double value) {
    return std::min(std::max(value, 0.05), kImportanceCap);
}

[[nodiscard]] bool keeps_negative_lesson_active(std::string_view reg) {
    for (const std::string_view exempt : kNegativeLessonRegisters) {
        if (exempt == reg) {
            return true;
        }
    }
    return false;
}

// Status of a freshly inserted row: the v1.5 auto-supersession for a lesson
// that already weighs negative, except in the registers where that would throw
// the lesson away (see the file comment). Full-strength or damped, the landed
// polarity is what decides: -0.6 in `style` is not a supersession.
[[nodiscard]] std::string insert_status(std::string_view reg, double pol) {
    if (pol <= kSupersededPolarity && !keeps_negative_lesson_active(reg)) {
        return "superseded";
    }
    return "active";
}

// Status of a row after a merge. `current` is the stored status, so the three
// rules are exhaustive and ordered:
//   1. an archived row stays archived for every register - the exemption
//      applies only to non-archived rows, so a merge can never un-delete
//      something the user removed from recall;
//   2. an exempt register never ends a merge superseded - superseded is the
//      state that made the lesson useless, and reactivating a legacy
//      superseded lesson is the point of the fix;
//   3. every other register keeps the v1.5 rule exactly.
[[nodiscard]] std::string merged_status(std::string_view reg,
                                        const std::string& current,
                                        double polarity_net) {
    if (current == "archived") {
        return current;
    }
    if (keeps_negative_lesson_active(reg)) {
        return "active";
    }
    return polarity_net <= kSupersededPolarity ? std::string("superseded")
                                               : current;
}

// Half-life decayed effective importance: scoring and eviction both rank on
// this, so the retention victim is the lowest-decayed row.
[[nodiscard]] double eff_importance(double importance, std::string_view reg,
                                    double ref_ts, double now) {
    const double age_days = std::max(0.0, (now - ref_ts) / 86400.0);
    const double decay = std::pow(2.0, -age_days / half_life_days(reg));
    return std::min(importance, kImportanceCap) * decay;
}

// _resolve_polarity: an explicit polarity always wins, otherwise the build
// outcome maps to the v1.5 ladder, otherwise a successful lesson.
[[nodiscard]] double resolve_polarity(const IngestOptions& options) {
    if (options.polarity.has_value()) {
        return *options.polarity;
    }
    if (options.exit_code.has_value()) {
        if (*options.exit_code == 0) {
            return options.user_edited ? 0.5 : 1.5;
        }
        return options.user_edited ? -0.5 : -1.0;
    }
    return 1.0;
}

// Python round(x, 4) over a positive similarity: the JSON payloads carry 4
// decimals and nlohmann prints the shortest round-trip form of what it gets.
[[nodiscard]] double round4(double value) {
    return std::nearbyint(value * 10000.0) / 10000.0;
}

[[nodiscard]] std::string new_entry_uid(std::string_view reg,
                                        std::string_view key_text) {
    const std::string material = std::string(reg) + "|" + std::string(key_text) +
                                 "|" + std::to_string(platform::now_time_ns());
    return platform::sha256_hex(material).substr(0, 12);
}

// An absent encoder vector fills the column with NULL; a malformed float32
// blob is a caller bug and fails loudly instead of storing garbage.
[[nodiscard]] std::optional<Blob> checked_vector(const std::optional<Blob>& source,
                                                const char* name) {
    if (!source.has_value() || source->empty()) {
        return std::nullopt;
    }
    if (source->size() % sizeof(float) != 0) {
        raise_value_error(std::string(name) +
                          " must be a little-endian float32 blob");
    }
    return source;
}

// The insert's stored blob decoded back into floats for the online-centering
// observation. brain::deserialize_vector accepts the CVEC form and the bare
// float32 payload and reads anything else (wrong dim, bad CRC, non-finite) as
// "no vector", so a blob that passed checked_vector but is not a usable 256-d
// embedding produces no observation instead of a wrong one.
[[nodiscard]] std::vector<float> observed_vector(
    const std::optional<Blob>& source) {
    if (!source.has_value() || source->empty()) {
        return {};
    }
    return brain::deserialize_vector(*source);
}

// Salience gate: a predictable repeat halves the importance contribution, a
// highly surprising event adds half a point. Status and vectors are untouched.
[[nodiscard]] double apply_salience(double importance, double surprise) {
    if (surprise < kSurpriseLow) {
        return clamp_importance(importance * kSurpriseLowFactor);
    }
    if (surprise >= kSurpriseHigh) {
        return clamp_importance(importance + kSurpriseHighBonus);
    }
    return importance;
}

// Titans salience rides the same write transaction: the surprising row's
// incoming synapses (temporal and STDP causal edges, wired inside
// observe_ingest just above) receive the gate's eligibility delta. The stored
// trace stays inside the frozen [0, kEligibilityMax] bound no matter what a
// caller passes; only rows already pointing at the new row are touched.
void apply_eligibility_to_incoming(Database& db, const std::string& entry_uid,
                                   double delta) {
    (void)db.execute(
        "UPDATE synapses SET eligibility = MAX(0.0, MIN(?, eligibility + ?))"
        " WHERE dst_uid = ?",
        {SqlValue(brain::kEligibilityMax), SqlValue(delta), SqlValue(entry_uid)});
    db.note_synapses_written();  // R4-C3: a synapse row changed
}

// ---------------------------------------------------------------------------
// Row snapshots
// ---------------------------------------------------------------------------

struct MemoryRow {
    std::int64_t id = 0;
    std::string entry_uid;
    std::string reg;
    std::string key_text;
    std::string value_text;
    std::optional<std::string> project;
    double polarity_net = 0.0;
    double importance = 1.0;
    std::int64_t ingest_count = 1;
    std::string status = "active";
    double created_at = 0.0;
    double updated_at = 0.0;
    double last_recalled_at = 0.0;
    std::optional<std::string> tokens;
};

// Reads whichever of the three column lists produced the row; absent columns
// keep their oracle defaults, NULL project/tokens stay nullopt so a NULL is
// never confused with an empty string.
[[nodiscard]] MemoryRow read_memory_row(const SqlRow& row) {
    MemoryRow out;
    if (row.has("id")) {
        out.id = row.get_int("id");
    }
    if (row.has("entry_uid")) {
        out.entry_uid = row.get_text("entry_uid");
    }
    if (row.has("register")) {
        out.reg = row.get_text("register");
    }
    if (row.has("key_text")) {
        out.key_text = row.get_text("key_text");
    }
    if (row.has("value_text")) {
        out.value_text = row.get_text("value_text");
    }
    if (row.has("project") && !row.is_null("project")) {
        out.project = row.get_text("project");
    }
    if (row.has("polarity_net")) {
        out.polarity_net = row.get_real("polarity_net");
    }
    if (row.has("importance")) {
        out.importance = row.get_real("importance");
    }
    if (row.has("ingest_count")) {
        out.ingest_count = row.get_int("ingest_count");
    }
    if (row.has("status")) {
        out.status = row.get_text("status");
    }
    if (row.has("created_at")) {
        out.created_at = row.get_real("created_at");
    }
    if (row.has("updated_at")) {
        out.updated_at = row.get_real("updated_at");
    }
    if (row.has("last_recalled_at")) {
        out.last_recalled_at = row.get_real("last_recalled_at");
    }
    if (row.has("tokens") && !row.is_null("tokens")) {
        out.tokens = row.get_text("tokens");
    }
    return out;
}

// _row_stats equivalence with the token-version ledger (R6-02): the stored
// blob is only trusted when the home's persisted tokenizer generation is this
// build's (Canonical). An Absent ledger (legacy/pre-T6 home, or a bounded
// migration still pending under a contended write lock) and a Migratable "2"
// ledger both mean the stored blob belongs to an older generation, so the
// vector is re-derived from key_text + value_text through crow::text - the
// same re-derive-or-dark authority recall uses - and a v3 query can never be
// scored against a v2 blob. This path never writes; the migration backfills
// the blobs when it next runs unimpeded.
[[nodiscard]] text::TokenVector row_vector(const MemoryRow& row,
                                           TokenLedger ledger) {
    if (stored_tokens_untrusted(ledger)) {
        return text::token_vector_from_text(row.key_text, row.value_text);
    }
    if (row.tokens.has_value()) {
        return text::token_vector_from_blob(*row.tokens);
    }
    return text::token_vector_from_text(row.key_text, row.value_text);
}

// ---------------------------------------------------------------------------
// FTS5 external-content sync
// ---------------------------------------------------------------------------
//
// Plain UPDATE/DELETE against an external-content FTS5 table corrupts or
// orphans index entries on some builds; the documented-safe pattern is the
// special 'delete' command carrying the OLD column values plus a fresh INSERT.

void fts_delete(Database& db, const MemoryRow& row) {
    (void)db.execute(
        "INSERT INTO memories_fts(memories_fts, rowid, key_text, value_text)"
        " VALUES('delete', ?, ?, ?)",
        {SqlValue(row.id), SqlValue(row.key_text), SqlValue(row.value_text)});
    db.note_rows_written();  // R4-C3: the FTS index changed
}

void fts_insert(Database& db, std::int64_t rowid, std::string_view key_text,
                std::string_view value_text) {
    (void)db.execute(
        "INSERT INTO memories_fts(rowid, key_text, value_text) VALUES (?,?,?)",
        {SqlValue(rowid), SqlValue(std::string(key_text)),
         SqlValue(std::string(value_text))});
    db.note_rows_written();  // R4-C3: the FTS index changed
}

// ---------------------------------------------------------------------------
// Merge
// ---------------------------------------------------------------------------

// The blob the insert path would store for this text, or NULL when the encoder
// has no signal for it (an all-unknown piece stream, a degenerate norm). An
// empty result is not a reason to keep the previous text's vector.
[[nodiscard]] SqlValue vector_or_null(const std::string& text) {
    const Blob blob = brain::encode_text_blob(text);
    return blob.empty() ? SqlValue(nullptr) : SqlValue(blob);
}

// _merge: signed polarity sum (the v1.5 |pol| bug stays fixed), importance
// ratchet, longer value wins, tokens recomputed, FTS resynced, and the vector
// of every text this merge rewrites refreshed in the active space.
//
// `key_text` is the key the row holds after the merge. Neither caller rewrites
// it today (the exact-key merge matched on it, the semantic upsert deliberately
// keeps the incumbent key), so both pass row.key_text; the parameter is here so
// the key is an input of the merge decision rather than a constant, and a future
// key rewrite gets the key_vec refresh instead of silently keeping an embedding
// of the old key.
//
// Vector discipline: a changed text must never keep the previous text's vector,
// which is exactly what this path did before. The refreshed blob is the one the
// insert path would store for that text (same encoder, same CVEC form), so a
// merged row stays comparable with a freshly inserted one. Polarity still never
// flips a vector sign: the refresh reads text only.
[[nodiscard]] json merge_row(Database& db, const MemoryRow& row,
                             const std::string& key_text,
                             const std::string& value_s, double pol, double now,
                             std::optional<double> cosine) {
    const double polarity_net = row.polarity_net + pol;
    const double importance = clamp_importance(row.importance + pol);
    const std::string value_text =
        text::code_point_count(value_s) > text::code_point_count(row.value_text)
            ? value_s
            : row.value_text;
    const std::string status = merged_status(row.reg, row.status, polarity_net);
    const std::string tokens = text::tokens_blob(key_text, value_text);

    // The text columns are always rewritten (writing the unchanged value back is
    // a no-op that keeps one statement shape). A vector is rewritten only when
    // its own text changed and this process may write the active space, so a
    // brain-off merge touches no neural column at all.
    const bool key_changed = key_text != row.key_text;
    const bool value_changed = value_text != row.value_text;
    const bool writable = vector_space_writable(db);

    std::string sql =
        "UPDATE memories SET polarity_net = ?, importance = ?,"
        " ingest_count = ingest_count + 1, value_text = ?, updated_at = ?,"
        " status = ?, tokens = ?";
    std::vector<SqlValue> params;
    params.reserve(9);
    params.emplace_back(polarity_net);
    params.emplace_back(importance);
    params.emplace_back(value_text);
    params.emplace_back(now);
    params.emplace_back(status);
    params.emplace_back(tokens);
    if (key_changed) {
        sql += ", key_text = ?";
        params.emplace_back(key_text);
    }
    if (key_changed && writable) {
        sql += ", key_vec = ?";
        params.emplace_back(vector_or_null(key_text));
    }
    if (value_changed && writable) {
        sql += ", val_vec = ?";
        params.emplace_back(vector_or_null(value_text));
    }
    sql += " WHERE id = ?";
    params.emplace_back(row.id);
    (void)db.execute(sql, params);

    fts_delete(db, row);
    fts_insert(db, row.id, key_text, value_text);

    json out;
    out["status"] = "merged";
    out["entry_uid"] = row.entry_uid;
    out["register"] = row.reg;
    out["polarity_net"] = polarity_net;
    out["importance"] = importance;
    out["ingest_count"] = row.ingest_count + 1;
    if (cosine.has_value()) {
        out["semantic_upsert"] = true;
        out["cosine"] = round4(*cosine);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Insert
// ---------------------------------------------------------------------------

// Episode ledger for the CLS sleep cycle (plan addendum R2-CLS). Insertion is
// the only event that counts, so merges and evictions never touch the counter.
void bump_episode_counter(Database& db) {
    (void)db.execute(
        "INSERT INTO brain_meta(key, value)"
        " VALUES('episodes_since_sleep', '1')"
        " ON CONFLICT(key) DO UPDATE SET"
        " value = CAST(CAST(value AS INTEGER) + 1 AS TEXT)");
}

// _insert: unique uid, |pol| importance (floored at 0.05), insert_status (the
// v1.5 supersession, minus the registers that must keep their negative
// lessons), then FTS + episode.
//
// R7-03: `neural_dark` is the foreign-token-ledger arm. The fresh row is
// stored with its text half intact but no vector payload at all, exactly
// matching the recall foreign policy: stored vectors of an uninterpretable
// generation are never read, and this build never adds its own.
[[nodiscard]] json insert_row(Database& db, const IngestOptions& options,
                              const std::string& key_s, const std::string& value_s,
                              double pol,
                              const std::optional<std::string>& project_n,
                              const std::string& tokens, double now,
                              bool neural_dark) {
    const std::string uid = new_entry_uid(options.reg, key_s);
    const double base_importance =
        pol != 0.0 ? clamp_importance(std::fabs(pol)) : 0.05;
    // T6: vectors are stored only when this process provably writes the
    // home's active encoder space (brain::vector_space_writable). A caller
    // that encoded with the hash projection (missing/corrupt model) against
    // a model-space home reaches ingest with hash blobs attached; storing
    // them would mix two vector spaces in one bank, so they drop to NULL
    // while the text half of the row is stored unchanged.
    const bool space_writable = !neural_dark && vector_space_writable(db);
    const std::optional<Blob> key_vec =
        space_writable ? checked_vector(options.key_vec, "key_vec")
                       : std::nullopt;
    const std::optional<Blob> val_vec =
        space_writable ? checked_vector(options.val_vec, "val_vec")
                       : std::nullopt;

    double importance = base_importance;
    double surprise = kDefaultSurprise;
    if (options.surprise.has_value()) {
        if (!std::isfinite(*options.surprise)) {
            raise_value_error("surprise must be finite");
        }
        surprise = *options.surprise;
        importance = apply_salience(base_importance, surprise);
    }
    const std::string status = insert_status(options.reg, pol);

    std::vector<SqlValue> params;
    params.reserve(15);
    params.emplace_back(uid);
    params.emplace_back(options.reg);
    params.emplace_back(key_s);
    params.emplace_back(value_s);
    params.emplace_back(project_n.has_value() ? SqlValue(*project_n)
                                              : SqlValue(nullptr));
    params.emplace_back(pol);
    params.emplace_back(importance);
    params.emplace_back(std::int64_t{1});
    params.emplace_back(status);
    params.emplace_back(now);
    params.emplace_back(now);
    params.emplace_back(tokens);
    params.emplace_back(key_vec.has_value() ? SqlValue(*key_vec)
                                            : SqlValue(nullptr));
    params.emplace_back(val_vec.has_value() ? SqlValue(*val_vec)
                                            : SqlValue(nullptr));
    params.emplace_back(surprise);

    (void)db.execute(
        "INSERT INTO memories (entry_uid, register, key_text, value_text,"
        " project, polarity_net, importance, ingest_count, status, created_at,"
        " updated_at, tokens, key_vec, val_vec, surprise)"
        " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        params);

    const std::int64_t rowid = sqlite3_last_insert_rowid(db.handle());
    fts_insert(db, rowid, key_s, value_s);
    bump_episode_counter(db);

    json out;
    out["status"] = "ingested";
    out["entry_uid"] = uid;
    out["register"] = options.reg;
    out["polarity_net"] = pol;
    out["importance"] = importance;
    out["ingest_count"] = 1;
    return out;
}

// ---------------------------------------------------------------------------
// Retention
// ---------------------------------------------------------------------------

// _evict_if_needed: rank every non-archived row by half-life decayed
// importance, delete the first one that is outside the grace window and above
// its register quota, and stop as soon as every candidate is shielded.
void evict_if_needed(Database& db, double now) {
    for (;;) {
        const std::int64_t total = db.query_int(
            "SELECT COUNT(*) FROM memories WHERE status != 'archived'");
        if (total <= kMaxBank) {
            return;
        }
        const std::vector<SqlRow> rows = db.query(
            "SELECT " + std::string(kEvictionColumns) +
            " FROM memories WHERE status != 'archived' ORDER BY id");

        std::vector<MemoryRow> snapshots;
        snapshots.reserve(rows.size());
        std::unordered_map<std::string, int> counts;
        counts.reserve(std::size(kRegisters) * 2);
        for (const SqlRow& row : rows) {
            MemoryRow snapshot = read_memory_row(row);
            ++counts[snapshot.reg];
            snapshots.push_back(std::move(snapshot));
        }

        struct Ranked {
            double eff;
            std::size_t index;
        };
        std::vector<Ranked> ranked;
        ranked.reserve(snapshots.size());
        for (std::size_t i = 0; i < snapshots.size(); ++i) {
            const MemoryRow& row = snapshots[i];
            const double ref_ts = std::max(row.last_recalled_at, row.updated_at);
            ranked.push_back(
                Ranked{eff_importance(row.importance, row.reg, ref_ts, now), i});
        }
        std::stable_sort(ranked.begin(), ranked.end(),
                         [](const Ranked& a, const Ranked& b) {
                             return a.eff < b.eff;
                         });

        std::optional<MemoryRow> victim;
        for (const Ranked& candidate : ranked) {
            const MemoryRow& row = snapshots[candidate.index];
            if (now - row.created_at < kGraceSeconds) {
                continue;  // grace shield: a fresh row is eviction-proof
            }
            if (counts[row.reg] <= kMinPerRegister) {
                continue;  // register quota shield
            }
            victim = row;
            break;
        }
        if (!victim.has_value()) {
            return;  // everything shielded: overflow instead of starvation
        }
        fts_delete(db, *victim);
        (void)db.execute("DELETE FROM memories WHERE id = ?",
                         {SqlValue(victim->id)});
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Database::ingest
// ---------------------------------------------------------------------------

json Database::ingest(const IngestOptions& options) {
    if (!is_known_register(options.reg)) {
        raise_value_error("Unknown register: " + options.reg);
    }
    double pol = resolve_polarity(options);
    if (!std::isfinite(pol)) {
        raise_value_error("polarity must be finite");
    }
    if (options.eligibility_delta.has_value() &&
        !std::isfinite(*options.eligibility_delta)) {
        raise_value_error("eligibility_delta must be finite");
    }
    pol = std::max(-2.0, std::min(2.0, pol));
    if (pol < 0.0) {
        pol *= neg_dampen(options.reg);
    }

    std::string key_s = text::scrub_text(options.key);
    std::string value_s = text::scrub_text(options.value);
    if (key_s.empty() || value_s.empty()) {
        json out;
        out["status"] = "rejected";
        out["reason"] = "empty_after_sanitize";
        return out;
    }
    if (text::code_point_count(key_s) > kKeyMaxChars) {
        json out;
        out["status"] = "rejected";
        out["reason"] = "key_too_long";
        return out;
    }
    if (text::code_point_count(value_s) > kValueMaxChars) {
        value_s = text::smart_truncate(value_s, kValueMaxChars);
    }
    const std::string_view project_raw =
        options.project.has_value() ? std::string_view(*options.project)
                                    : std::string_view{};
    const std::optional<std::string> project_n = text::project_slug(project_raw);
    const double now = platform::now_seconds();

    // One short write transaction for the whole accepted ingest.
    Transaction txn(*this);

    // R6-02/R7-03: the shared token ledger decides what the stored bytes
    // mean for every path below, so it is classified once up front, from the
    // single authority in crow_migrate.hpp (the same verdict the migration
    // and recall reach). On a Foreign home the ingest is dark end to end:
    // an exact-key hit is refused without touching the incumbent row
    // (R7-03 - the UNIQUE(register, key_text) schema makes the literal
    // fall-through insert impossible, so the dark arm writes nothing), and
    // the semantic scan below is skipped (R6-02), so this build never
    // merges into foreign bytes. A fresh insert for a key the foreign bank
    // does not hold stays available, with no neural payload.
    const TokenLedger token_ledger = read_token_ledger(*this);

    const std::optional<SqlRow> existing = query_one(
        "SELECT " + std::string(kMergeColumns) +
            " FROM memories WHERE register = ? AND key_text = ? LIMIT 1",
        {SqlValue(options.reg), SqlValue(key_s)});
    if (existing.has_value() && token_ledger == TokenLedger::Foreign) {
        // R7-03: on a Foreign ledger the exact-key arm must not rewrite the
        // incumbent row. A literal fall-through insert is impossible - the
        // v2.1 schema's UNIQUE(register, key_text) (crow_db.cpp) rejects the
        // second row, surfacing an IntegrityError to the caller - so the
        // dark arm is the remediation's "skip the rewrite" branch: nothing
        // is written at all, the incumbent keeps every byte (tokens, value,
        // polarity_net, importance, ingest_count, timestamps, vectors), and
        // the rejection is a normal exit-0 outcome, never a user-facing
        // error. The fresh-row dark insert still exists for keys the foreign
        // bank does not hold (the semantic arm above stays skipped).
        json out;
        out["status"] = "rejected";
        out["reason"] = "foreign_token_ledger";
        return out;  // read-only transaction: destructor rolls back
    }
    if (existing.has_value()) {
        const MemoryRow row = read_memory_row(*existing);
        json out = merge_row(*this, row, row.key_text, value_s, pol, now,
                             std::nullopt);
        txn.commit();
        return out;
    }

    // Semantic upsert: same register, same polarity sign, token cosine >= 0.90.
    // Only 'active' rows are candidates, which is why the negative-lesson
    // exemption matters: a repeat of the same failure now finds the earlier
    // Lesson and merges into it instead of piling up duplicate rows. An archived
    // row is never a candidate here at all (an exact-key merge still reaches it,
    // but merge_row refuses to change its status).
    //
    // R6-02: candidate scoring routes through the shared token ledger. Absent
    // (including a contended migration pending window) and Migratable ("2")
    // re-derive every candidate's vector from its text; Canonical serves the
    // stored bytes. On a Foreign home this scan is skipped entirely (the
    // exact-key arm above is refused without a write, R7-03), because
    // merging on a cosine between this build's query tokens and a blob of an
    // uninterpretable generation is exactly the mixed-version read the
    // matrix forbids. An ingest whose key the foreign bank does not hold
    // then stores a fresh row with no neural payload, and every incumbent
    // byte stays untouched.
    const std::string new_tokens = text::tokens_blob(key_s, value_s);
    const text::TokenVector new_vector = text::token_vector_from_blob(new_tokens);
    const bool new_negative = pol < 0.0;
    std::optional<MemoryRow> best_row;
    double best_sim = 0.0;
    if (token_ledger != TokenLedger::Foreign) {
        const std::vector<SqlRow> candidates = query(
            "SELECT " + std::string(kCandidateColumns) +
            " FROM memories WHERE register = ? AND status = 'active' ORDER BY id",
            {SqlValue(options.reg)});
        for (const SqlRow& raw : candidates) {
            const MemoryRow candidate = read_memory_row(raw);
            if ((candidate.polarity_net < 0.0) != new_negative) {
                continue;
            }
            const double sim = text::cosine(new_vector, row_vector(candidate, token_ledger));
            if (sim > best_sim) {
                best_sim = sim;
                best_row = candidate;
            }
        }
    }
    if (best_row.has_value() && best_sim >= kUpsertCosine) {
        json out = merge_row(*this, *best_row, best_row->key_text, value_s, pol,
                             now, best_sim);
        txn.commit();
        return out;
    }

    const bool neural_dark = token_ledger == TokenLedger::Foreign;
    json out = insert_row(*this, options, key_s, value_s, pol, project_n,
                          new_tokens, now, neural_dark);
    // Fold this insert's vectors into the register's persisted EMA so online
    // centering is live on the write path (brain F-1). It runs inside the
    // same BEGIN IMMEDIATE as the row: a failed commit rolls the observation
    // back with it, and rejected / merged / raised ingests never reach this
    // line. observe_ingest is a no-op when the insert carried no usable
    // vector, so a NULL-vector row leaves register_state untouched.
    //
    // R7-03: a foreign-token-ledger home keeps its neural channel dark on the
    // write path too - no EMA observation and no Titans eligibility delta,
    // symmetric with the fresh row carrying no vector payload.
    if (!neural_dark) {
        brain::observe_ingest(*this, options.reg,
                              observed_vector(options.key_vec),
                              observed_vector(options.val_vec));
        // The salient row's incoming synapses were wired by observe_ingest
        // above, so the Titans eligibility delta lands in the same
        // transaction. Insert path only: a merge creates no new row and
        // rewrites no neural columns.
        if (options.eligibility_delta.has_value() && brain::brain_enabled()) {
            apply_eligibility_to_incoming(
                *this, out.at("entry_uid").get<std::string>(),
                *options.eligibility_delta);
        }
    }
    evict_if_needed(*this, now);
    txn.commit();
    return out;
}

}  // namespace crow::db
