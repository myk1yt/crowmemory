#pragma once

// crow_encoder.hpp - the dual-speed sensory cortex of Crow Brain v2 (contract
// S2, plan Round-1 "Model artifact" addendum).
//
// One text goes in, one 256-dimensional float32 vector comes out. The vector is
// the neural half of a memory row; the text half (tokens, BM25, cosine) never
// depends on it. Two rules follow from that and shape everything below:
//
//  1. Encoding can never fail a call. A missing, unreadable or malformed model
//     degrades to the built-in hash projection, with the reason recorded in
//     `diagnostic()` and the outcome reported by `backend()`. Finiteness of
//     the tensor payload is proven per row on first use rather than for the
//     whole artifact at open: any row an encode actually reads and finds
//     non-finite taints the model, which from that moment reports the hash
//     tier exactly as an open()-time rejection would. Rows never read can
//     never reach an embedding, so deferring their check changes no output.
//  2. Encoding must be reproducible. The same bytes give the same floats in
//     every process, on every compiler, with or without a model, so recall
//     ordering and stored vectors stay stable across runs.
//
// Primary backend: a real Model2Vec static-embedding artifact (the vendored
// minishlab/potion-base-8M release) read straight out of a shared read-only
// mapping of model.safetensors. The published pipeline is implemented step by
// step, not approximated: safetensors header validation, `vocab.txt` WordPiece
// vocabulary, BERT normalisation (clean text, CJK spacing, NFD + Mn removal,
// lowercase), BERT pre-tokenisation (punctuation isolated), greedy longest-match
// WordPiece with "##" continuations and a 100-character word cap, no special
// tokens, [UNK] pieces dropped, 512-piece cap, mean pooling, L2 with +1e-32.
//
// Fallback backend: the documented FNV-1a/splitmix64 hash projection, which
// needs no files at all and keeps every neural code path alive and testable on
// a machine without the model. It is recomputable from its description (see
// `hash_encode`), which is what makes it testable.
//
// Optional SDK backends (llama.cpp and ONNX Runtime) are compiled only when
// CROW_WITH_LLAMA/CROW_WITH_ONNX are ON and the SDK root was supplied at
// configure time. They are adapters over real public APIs, they refuse an
// embedding width other than 256 instead of fabricating a projection, and they
// are only asked for embeddings by the resident MCP server; the short-lived CLI
// and hook processes stay on the mmap/hash path.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace crow {

namespace brain {

// Embedding width of every stored vector. The safetensors loader rejects a
// tensor whose second dimension is not this, because a mismatched width would
// silently compare in the wrong space.
inline constexpr std::size_t kEmbeddingDim = 256;

// Piece cap and WordPiece word cap of the published tokenizer recipe.
inline constexpr std::size_t kMaxEncoderPieces = 512;
inline constexpr std::size_t kMaxWordPieceChars = 100;

// Mean pooling divides by the piece count; the guard keeps a zero vector a zero
// vector instead of turning it into NaN.
inline constexpr float kEmbeddingL2Eps = 1e-32f;

// Installed model location relative to CROW_HOME.
inline constexpr char kEncoderModelDir[] = "models/potion-base-8M";

// The multilingual artifact, preferred over the English model when it is
// installed: the same Model2Vec shape over the pinned blink tokenizer, i.e.
// 220000 WordPiece rows plus a 30002-line added-token block (the two specials
// and the contiguous 220000..249999 run) that spells the tensor's 250000 rows.
inline constexpr char kBlinkEncoderModelDir[] = "models/blink-multilingual-64M";

// The declared piece cap of the blink tier. The reference pipeline runs
// uncapped; Crow drops the tail beyond 1024 pieces before it drops unknown
// pieces, so a long value never changes what is pooled by more than the cap.
inline constexpr std::size_t kBlinkEncoderPieces = 1024;

// FixedLength(100): every pre-tokenised word is cut into 100-character chunks
// before WordPiece runs, so no chunk ever reaches the 100-character [UNK]
// branch of the model. Cutting (not truncating) is what the reference does.
inline constexpr std::size_t kBlinkWordChunkChars = 100;

// Which implementation produced the vector. `Hash` is always available.
enum class EncoderBackend : std::uint8_t { Hash, Blink, Model2Vec, Llama, Onnx };

// "hash", "blink", "model2vec", "llama", "onnx": the value recorded in
// brain_meta and printed by `admin diagnostics`.
[[nodiscard]] const char* encoder_backend_name(EncoderBackend backend) noexcept;

// ---------------------------------------------------------------------------
// Model2Vec artifact
// ---------------------------------------------------------------------------

// A validated, memory-mapped Model2Vec artifact: `model.safetensors` holding a
// row-major F32 [rows, 256] embeddings tensor plus the matching `vocab.txt`.
//
// Validation happens before a single row is exposed: header length cap, file
// bounds, JSON nesting depth, tensor dtype/shape/offset arithmetic (with
// overflow checks), exact row count against the vocabulary, finite floats, and
// a vocabulary with no empty entries. A failure returns nullptr with a message;
// nothing is partially mapped and nothing is written.
//
// The mapping is shared: opening the same resolved directory twice in one
// process returns the same object, so the MCP server and a CLI path never hold
// two copies of the 30 MB table.
class Model2VecModel {
public:
    [[nodiscard]] static std::shared_ptr<const Model2VecModel> open(
        const std::filesystem::path& directory, std::string* error);

    ~Model2VecModel();
    Model2VecModel(const Model2VecModel&) = delete;
    Model2VecModel& operator=(const Model2VecModel&) = delete;

    [[nodiscard]] std::size_t rows() const noexcept;
    [[nodiscard]] std::size_t dim() const noexcept;
    // Size of the read-only file mapping, i.e. the whole artifact, not just the
    // tensor: 8 + header + payload bytes.
    [[nodiscard]] std::size_t bytes_mapped() const noexcept;

    // True when the directory carried the blink added-token block, i.e. it is
    // the 250000-row multilingual artifact rather than the English model. The
    // block is the only thing the raw match runs over; without it every row
    // belongs to the WordPiece vocabulary.
    [[nodiscard]] bool has_added_tokens() const noexcept;
    // Rows that belong to the WordPiece vocabulary (= rows() when there is no
    // added-token block).
    [[nodiscard]] std::size_t vocabulary_rows() const noexcept;
    // Longest added token in code points, 0 without a block.
    [[nodiscard]] std::size_t max_added_code_points() const noexcept;
    // Row of the "[UNK]" vocabulary entry, i.e. the piece mean pooling drops,
    // or `npos` when the vocabulary carries none.
    [[nodiscard]] std::size_t unknown_row() const noexcept;

    // Leftmost-longest added-token match at `begin` in the RAW text, which is
    // the reference's aho-corasick trie scanned with MatchKind::LeftmostLongest
    // and no overlapping match. Every added token in the pinned artifact is
    // single-word with lstrip/rstrip off, so no boundary adjustment applies.
    // Returns the matched code-point count with the row in `row`, or 0.
    [[nodiscard]] std::size_t match_added(std::string_view text, std::size_t begin,
                                          std::size_t& row) const noexcept;
    // Token bytes of one row: the vocabulary entry or the added token.
    [[nodiscard]] std::string_view token_at(std::size_t row) const noexcept;

    // Row index for a vocabulary entry, or `npos`.
    [[nodiscard]] std::size_t find(std::string_view token) const;
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    // Start of `index` in the tensor: `dim()` floats. The pointer is always
    // float-aligned, because a payload that does not start on a float boundary
    // is copied into an aligned buffer at load time instead of being handed out
    // as a misaligned `const float*`. Callers may still use unaligned kernel
    // loads; nothing here requires an aligned one.
    //
    // Finiteness is validated per row on first use (a whole-tensor scan at open
    // would fault all 30 MB into every short-lived process). A row whose floats
    // are not all finite taints the whole model: this returns nullptr from then
    // on, so the caller's only failure mode is the documented fail-closed hash
    // projection. Rows never read are never validated, which changes nothing
    // observable: they can never reach an embedding.
    [[nodiscard]] const float* row(std::size_t index) const noexcept;

    // True once a row read has proven non-finite; permanent for this object.
    [[nodiscard]] bool tainted() const noexcept;

    [[nodiscard]] const std::filesystem::path& model_path() const noexcept;
    [[nodiscard]] const std::filesystem::path& vocab_path() const noexcept;

private:
    Model2VecModel();
    struct Impl;
    std::shared_ptr<const Impl> impl_;
};

// ---------------------------------------------------------------------------
// Text pipeline pieces (exposed so tests and diagnostics can inspect them)
// ---------------------------------------------------------------------------

// BERT normalisation with lowercase=true and strip_accents=true: clean text,
// CJK spacing, NFD, drop Mn, lowercase. Invalid UTF-8 contributes nothing.
// Whitespace collapses to U+0020; it is not trimmed here (pre-tokenisation
// drops empty words). This is the English (potion) model's normalisation.
[[nodiscard]] std::string bert_normalize(std::string_view text);

// Blink normalisation: the same clean text, CJK spacing and lowercase steps
// with strip_accents=false, so there is no NFD and no combining-mark removal,
// and no potion alignment override. Precomposed and decomposed spellings stay
// distinct exactly as the pinned reference keeps them.
[[nodiscard]] std::string blink_normalize(std::string_view text);

// The documented hash projection: tokenise with crow::text::tokenize, then per
// token draw 512 signed sparse entries (+-1/sqrt(512)) from an
// xorshift128+ stream seeded by splitmix64(fnv1a64(token) ^ 0xC0FFEE15),
// accumulate in token order, L2 normalise. Empty text gives a zero vector.
[[nodiscard]] std::vector<float> hash_encode(std::string_view text);

// Building blocks of the hash projection, exposed so an independent test can
// recompute a vector from the description above.
[[nodiscard]] std::uint64_t fnv1a64(std::string_view bytes) noexcept;
[[nodiscard]] std::uint64_t splitmix64_next(std::uint64_t& state) noexcept;
[[nodiscard]] std::uint64_t xorshift128plus_next(std::uint64_t& first, std::uint64_t& second) noexcept;

// ---------------------------------------------------------------------------
// Encoder
// ---------------------------------------------------------------------------

struct EncoderOptions {
    // Directory holding model.safetensors and vocab.txt. Empty means
    // <CROW_HOME>/models/potion-base-8M.
    std::filesystem::path model_dir;
    // Directory holding the multilingual artifact. Empty means
    // <CROW_HOME>/models/blink-multilingual-64M. It is preferred over
    // model_dir when it is installed, because it is the only tier that can
    // represent every script.
    std::filesystem::path blink_dir;
    // CROW_NO_MODEL forces the hash projection.
    bool force_hash = false;
    // False for short-lived processes: the SDK backends are never even probed.
    bool allow_sdk_backends = true;
    // CROW_DEBUG: degradation reasons go to stderr as well as `diagnostic()`.
    bool verbose = false;

    [[nodiscard]] static EncoderOptions from_environment();
};

// What one encode() did. `vector` is always kEmbeddingDim long and L2
// normalised unless it is all zeros; `pooled_pieces` of 0 means "no signal" and
// is the documented outcome for text the artifact cannot represent.
struct Encoding {
    std::vector<float> vector;
    std::size_t pooled_pieces = 0;
    std::size_t dropped_pieces = 0;
};

class Encoder {
public:
    // Hash-backed and ready to use.
    Encoder();

    // Resolves the backend ladder and never fails: sdk -> blink -> model ->
    // hash, with CROW_NO_MODEL and `force_hash` pinning the hash tier.
    [[nodiscard]] static Encoder open(const EncoderOptions& options);

    [[nodiscard]] EncoderBackend backend() const noexcept {
        // A Model2Vec artifact that proves non-finite on a row actually read
        // falls back to the hash projection exactly as if open() had rejected
        // it, so the reported backend reflects the taint.
        return ((backend_ == EncoderBackend::Model2Vec || backend_ == EncoderBackend::Blink) &&
                model_ && model_->tainted())
                   ? EncoderBackend::Hash
                   : backend_;
    }
    [[nodiscard]] const char* backend_name() const noexcept {
        return encoder_backend_name(backend());
    }
    [[nodiscard]] std::size_t dim() const noexcept { return kEmbeddingDim; }

    // Identity of the vector space the encoder produces: the artifact name for
    // a model tier, "hash" for the projection. Two homes share stored vectors
    // only when this string matches, so a migration can tell a vocabulary swap
    // from a re-open of the same artifact. Never contains a secret.
    [[nodiscard]] const char* identity() const noexcept {
        switch (backend()) {
            case EncoderBackend::Blink:
                return "blink-multilingual-64M";
            case EncoderBackend::Model2Vec:
                return "potion-base-8M";
            case EncoderBackend::Llama:
                return "llama";
            case EncoderBackend::Onnx:
                return "onnx";
            case EncoderBackend::Hash:
                break;
        }
        return "hash";
    }

    // Why the ladder landed where it did (empty when the primary backend was
    // used). Never contains a secret. Mutable because a per-row finiteness
    // taint can only be discovered while encoding; the encoder is used from
    // one thread at a time in every real flow (function-local static shared
    // encoder, serialized MCP requests).
    [[nodiscard]] const std::string& diagnostic() const noexcept { return diagnostic_; }

    [[nodiscard]] Encoding encode(std::string_view text) const;
    [[nodiscard]] std::vector<float> encode_vector(std::string_view text) const;

    // WordPiece pieces for `text`, specials never added, "[UNK]" kept so a
    // caller can see what was dropped, capped at the backend's piece cap (512
    // for the English model, 1024 for blink). With the hash backend the text
    // tokens are returned instead.
    [[nodiscard]] std::vector<std::string> pieces(std::string_view text) const;

private:
    struct SdkBackend;

    EncoderBackend backend_ = EncoderBackend::Hash;
    std::shared_ptr<const Model2VecModel> model_;
    std::shared_ptr<const SdkBackend> sdk_;
    mutable std::string diagnostic_;
};

}  // namespace brain
}  // namespace crow
