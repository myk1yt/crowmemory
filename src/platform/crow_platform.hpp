#pragma once

// Crow Brain v2 platform boundary. Every OS trap the six-pitfall checklist
// names lives here and nowhere else: Windows UTF-8 argv, console and binary
// stdio, UTF-8 <-> wide path codecs, <CROW_HOME> resolution, whole-file IO,
// atomic replace with the OneDrive lock backoff state machine, read-only
// shared mmap RAII, CROW_TEST_NOW-aware clocks, and the SHA-1/SHA-256 hex
// digests the database, hooks and installer share. No other translation unit
// calls a Win32 or POSIX API directly.
//
// The narrow string type is UTF-8 on every platform, so callers above this
// header are branch-free: Windows converts at the edge, POSIX passes bytes
// through unchanged.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace crow {
namespace platform {

// ---------------------------------------------------------------------------
// UTF-8 text codecs
// ---------------------------------------------------------------------------

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t* text);
std::string wide_to_utf8(std::wstring_view text);
std::wstring utf8_to_wide(std::string_view utf8);
#endif

// argv conversion. Windows wmain passes wchar_t** (the UTF-16 command line, so
// non-ASCII arguments survive), POSIX main passes char** (already bytes).
#ifdef _WIN32
std::vector<std::string> argv_to_utf8(int argc, wchar_t** argv);
#else
std::vector<std::string> argv_to_utf8(int argc, char** argv);
#endif

// ---------------------------------------------------------------------------
// Console and standard streams
// ---------------------------------------------------------------------------

// Sets the console code page to UTF-8 and puts piped stdin/stdout/stderr in
// binary mode so machine-readable output stays LF only and Korean never turns
// into CP949 bytes. A console keeps CRLF translation, which bare LF would not
// provide on screen. Safe to call more than once; no-op on POSIX.
void prepare_standard_streams();

bool stdin_is_tty();
bool stdout_is_tty();
bool stderr_is_tty();

// Reads stdin to EOF in binary mode, keeping at most the first 8 MiB: the
// hook payload can embed unbounded build output, and a truncated tail fails
// the payload open the same way malformed JSON does. Callers that must not
// block on an interactive session check stdin_is_tty() first, matching the
// oracle.
std::string read_all_stdin();

// ---------------------------------------------------------------------------
// JSON nesting guard
// ---------------------------------------------------------------------------

// True when no JSON container in `text` nests deeper than `max_depth`. The
// scan walks the raw bytes once, tracking string state, so it cannot recurse.
// nlohmann 3.12.0 parses and destroys a document iteratively, so the danger
// is not json::parse itself but the recursive DOM consumers downstream
// (value.dump() and per-element walkers), which descend one frame per
// nesting level; a hostile document (a repo-shipped value_bank.json, a CLI
// --args blob) nesting tens of thousands of levels deep would overflow the
// stack there. Shared by the units that parse repo- or user-supplied
// untrusted JSON (hook stdin payloads, CLI --args, install auto-migrate
// banks); other parse sites either accept only bounded frames (MCP) or
// trusted local content. Refusal must happen before the DOM is built. Returns false for an unbalanced
// closer too, which the parser would reject anyway (an unbalanced opener
// passes the scan but fails json::parse). Lives here, dependency-free
// like the digests below, so the db/cli/mcp units can share one
// implementation.
[[nodiscard]] bool json_nesting_within(std::string_view text, std::size_t max_depth);

// ---------------------------------------------------------------------------
// Environment
// ---------------------------------------------------------------------------

// Raw lookup ("" when unset) and whitespace-trimmed lookup ("" when unset or
// blank). Same trimming semantics as the reference implementation's
// os.environ.get(name, "").strip().
std::string getenv_string(const char* name);
std::string getenv_trimmed(const char* name);

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

// UTF-8 <-> std::filesystem::path codec. On Windows the conversion goes
// through the UTF-16 API so non-ASCII paths survive; on POSIX the bytes pass
// through unchanged.
std::filesystem::path path_from_utf8(std::string_view utf8);
std::string path_to_utf8(const std::filesystem::path& path);

// USERPROFILE (Windows) or HOME (POSIX), with the documented fallbacks. An
// empty result means the host has no home directory at all.
std::filesystem::path home_directory();

// Expands a leading "~" the way os.path.expanduser does. "~user" is not
// supported and is returned unchanged.
std::filesystem::path expand_user(std::string_view raw);

// CROW_HOME (trimmed, ~-expanded) or ~/.crow-memory. Read fresh on every call
// so a test can move it between operations inside one process.
std::filesystem::path crow_home();

bool file_exists(const std::filesystem::path& path);
bool create_directories(const std::filesystem::path& path);
std::uint64_t process_id();

// ---------------------------------------------------------------------------
// Clocks
// ---------------------------------------------------------------------------

// Wall clock in seconds, honoring CROW_TEST_NOW (decimal Unix epoch seconds).
// A malformed CROW_TEST_NOW falls back to the real clock instead of failing,
// so a broken test environment degrades instead of blocking the process.
double now_seconds();
std::int64_t now_time_ns();

// Local-time ISO-8601 with second precision ("YYYY-MM-DDTHH:MM:SS"), the audit
// log format. Honors CROW_TEST_NOW the same way.
std::string now_iso8601_seconds();

// ---------------------------------------------------------------------------
// File IO
// ---------------------------------------------------------------------------

bool read_file(const std::filesystem::path& path, std::string& out,
               std::string* error = nullptr);
bool write_file(const std::filesystem::path& path, std::string_view content,
                std::string* error = nullptr);

// Atomic replace state machine (OneDrive pitfall): write <name>.tmp.<pid>.<n> in
// the target directory, flush it to disk, then replace the target. On Windows
// a sharing or access violation (OneDrive or another process holds the file)
// is retried five times with 10 ms x 2^n backoff; POSIX rename cannot hit that
// class of error, but EACCES/ETXTBSY/EBUSY are retried the same way. Failure
// is reported through the return value and error string, never thrown, so hook
// callers stay fail-open. A symlinked target is written through the link, and
// existing permission bits are preserved.
bool atomic_write_text(const std::filesystem::path& path, std::string_view content,
                       std::string* error = nullptr);

// Replaces target with an already-written temp file using the same OneDrive
// backoff ladder. The temp file must be on the same volume as the target (a
// sibling file in the target directory always is). The installer uses this for
// the atomic binary copy into <CROW_HOME>/bin.
bool atomic_replace(const std::filesystem::path& temp, const std::filesystem::path& target,
                    std::string* error = nullptr);

void sleep_ms(unsigned milliseconds);

// ---------------------------------------------------------------------------
// Read-only shared mapping
// ---------------------------------------------------------------------------

// RAII view over a read-only file mapping. Windows opens the file with
// FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE so OneDrive, an
// editor or a virus scanner can hold the same file at the same time; POSIX
// maps PROT_READ / MAP_SHARED. The mapping is shared and never written, so the
// encoder may read floats straight out of it, but unaligned mapped bytes must
// still be loaded with memcpy, never with aligned SIMD instructions. A mapping
// lives no longer than the owning object and is never held across an atomic
// replace of the same path.
class ReadOnlyMapping {
public:
    ReadOnlyMapping() noexcept = default;
    ~ReadOnlyMapping();

    ReadOnlyMapping(const ReadOnlyMapping&) = delete;
    ReadOnlyMapping& operator=(const ReadOnlyMapping&) = delete;

    ReadOnlyMapping(ReadOnlyMapping&& other) noexcept;
    ReadOnlyMapping& operator=(ReadOnlyMapping&& other) noexcept;

    // Returns false with a message in error when the path is missing, is a
    // directory, or cannot be mapped. An existing empty file maps successfully
    // with size() == 0 and data() == nullptr.
    bool open(const std::filesystem::path& path, std::string* error = nullptr);
    void close() noexcept;

    const std::byte* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool mapped() const noexcept { return mapped_; }
    std::string_view bytes() const noexcept {
        return data_ == nullptr ? std::string_view{}
                                : std::string_view(reinterpret_cast<const char*>(data_), size_);
    }

private:
    std::byte* data_ = nullptr;
    std::size_t size_ = 0;
    bool mapped_ = false;
#ifdef _WIN32
    void* section_ = nullptr;  // HANDLE, kept until unmap
#endif
};

// ---------------------------------------------------------------------------
// Digests
// ---------------------------------------------------------------------------

// Lowercase hex. SHA-256 backs entry_uid, the recall-stats query digest, the
// ingest ledger keys and the installer manifest; SHA-1 backs the audit-log
// detail digest. Both are dependency-free FIPS/RFC 180-4 / 3174
// implementations over the whole input.
std::string to_hex_lower(const unsigned char* data, std::size_t size);
std::string to_hex_lower(std::string_view bytes);
std::string sha256_hex(std::string_view data);
bool sha256_file_hex(const std::filesystem::path& path, std::string& out_hex,
                     std::string* error = nullptr);
std::string sha1_hex(std::string_view data);

}  // namespace platform
}  // namespace crow
