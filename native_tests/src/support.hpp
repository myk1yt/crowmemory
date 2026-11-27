// Crow Brain v2 native black-box test suite - platform/utility support.
//
// Pure C++20 + the platform SDK. No third-party dependency, no Python, no
// network: the suite must be buildable and runnable from a clean checkout
// after the one-time vendoring the bootstrap unit performs.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ct {

namespace fs = std::filesystem;

// -- encoding (Windows argv/console are UTF-16; every stored/printed value is
//    UTF-8, so the two conversions live in one place) -----------------------
std::string to_utf8(const std::wstring& w);
std::wstring to_wide(const std::string& s);
fs::path path_from_utf8(const std::string& s);
std::string path_to_utf8(const fs::path& p);

// -- files ----------------------------------------------------------------
std::string read_file(const fs::path& p);
bool read_file_ok(const fs::path& p, std::string* out);
void write_file(const fs::path& p, std::string_view data);
void append_file(const fs::path& p, std::string_view data);
bool file_exists(const fs::path& p);
bool dir_exists(const fs::path& p);
uint64_t file_size(const fs::path& p);
std::int64_t file_mtime_ticks(const fs::path& p);
void remove_tree_retry(const fs::path& p);
std::vector<fs::path> list_dir(const fs::path& p);
std::vector<fs::path> walk_files(const fs::path& p);
std::string sha256_hex(std::string_view data);
std::string sha256_file(const fs::path& p);

// -- strings --------------------------------------------------------------
std::string trim(std::string_view s);
std::string lower(std::string_view s);
bool contains(std::string_view hay, std::string_view needle);
bool starts_with(std::string_view s, std::string_view prefix);
bool ends_with(std::string_view s, std::string_view suffix);
std::vector<std::string> split_lines(std::string_view s);
std::vector<std::string> split(std::string_view s, char sep);
// Splits on any run of ASCII whitespace (sha256sum/MANIFEST lines, ls output).
std::vector<std::string> split_whitespace(std::string_view s);
// Splits a PATH-style list with the platform separator.
std::vector<std::string> split_path_list(std::string_view s);
std::string join(const std::vector<std::string>& parts, std::string_view sep);
std::string fmt_num(double v, int decimals);
std::string replace_all(std::string s, std::string_view from,
                        std::string_view to);
bool is_ascii(std::string_view s);

// -- time / ids -----------------------------------------------------------
double monotonic_ms();
std::int64_t unix_seconds_now();
std::string random_hex(std::size_t bytes);
std::uint32_t current_pid();

// A private scratch directory. Every path the suite touches lives underneath
// it, so a test can never write into the repository or the real home.
class TempDir {
 public:
  explicit TempDir(std::string_view tag);
  ~TempDir();
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  const fs::path& path() const { return path_; }
  fs::path child(std::string_view name) const;

 private:
  fs::path path_;
};

// True when `p` is the temp directory itself or anything below it.
bool is_within(const fs::path& child, const fs::path& parent);

}  // namespace ct
