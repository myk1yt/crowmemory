#include "support.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ct {
namespace {

constexpr char kHex[] = "0123456789abcdef";

std::string hex_of(const unsigned char* data, std::size_t n) {
  std::string out;
  out.reserve(n * 2);
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(kHex[data[i] >> 4]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

// -- minimal SHA-256 (FIPS 180-4) -----------------------------------------
struct Sha256 {
  std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  unsigned char buffer[64] = {};
  std::uint64_t bit_count = 0;
  std::size_t buffered = 0;

  static std::uint32_t rotr(std::uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
  }

  void compress(const unsigned char* block) {
    static const std::uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
        0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
        0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
        0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
        0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
        0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
        0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
        0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
        0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
        0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (std::uint32_t(block[i * 4]) << 24) |
             (std::uint32_t(block[i * 4 + 1]) << 16) |
             (std::uint32_t(block[i * 4 + 2]) << 8) |
             std::uint32_t(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^
                         (w[i - 15] >> 3);
      std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^
                         (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5],
                  g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      std::uint32_t ch = (e & f) ^ (~e & g);
      std::uint32_t t1 = hh + S1 + ch + k[i] + w[i];
      std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      std::uint32_t t2 = S0 + maj;
      hh = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  }

  void update(const unsigned char* data, std::size_t n) {
    bit_count += static_cast<std::uint64_t>(n) * 8u;
    while (n > 0) {
      std::size_t take = std::min<std::size_t>(n, 64 - buffered);
      std::memcpy(buffer + buffered, data, take);
      buffered += take;
      data += take;
      n -= take;
      if (buffered == 64) {
        compress(buffer);
        buffered = 0;
      }
    }
  }

  std::string finish_hex() {
    unsigned char pad[72] = {0x80};
    std::uint64_t bits = bit_count;
    std::size_t pad_len = (buffered < 56) ? (56 - buffered) : (120 - buffered);
    unsigned char len_be[8];
    for (int i = 0; i < 8; ++i) {
      len_be[i] = static_cast<unsigned char>((bits >> (56 - i * 8)) & 0xFF);
    }
    update(pad, pad_len);
    update(len_be, 8);
    unsigned char out[32];
    for (int i = 0; i < 8; ++i) {
      out[i * 4] = static_cast<unsigned char>(h[i] >> 24);
      out[i * 4 + 1] = static_cast<unsigned char>(h[i] >> 16);
      out[i * 4 + 2] = static_cast<unsigned char>(h[i] >> 8);
      out[i * 4 + 3] = static_cast<unsigned char>(h[i]);
    }
    return hex_of(out, sizeof(out));
  }
};

void sleep_ms(int ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

fs::path temp_root_dir() {
  std::error_code ec;
  fs::path p = fs::temp_directory_path(ec);
  if (ec || p.empty()) {
    p = fs::path(".");
  }
  return p;
}

}  // namespace

// -- encoding -------------------------------------------------------------
std::string to_utf8(const std::wstring& w) {
#ifdef _WIN32
  if (w.empty()) return {};
  int need = ::WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                   static_cast<int>(w.size()), nullptr, 0,
                                   nullptr, nullptr);
  if (need <= 0) return {};
  std::string out(static_cast<std::size_t>(need), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), need, nullptr, nullptr);
  return out;
#else
  std::string out;
  out.reserve(w.size());
  for (wchar_t c : w) {
    std::uint32_t cp = static_cast<std::uint32_t>(c);
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  return out;
#endif
}

std::wstring to_wide(const std::string& s) {
#ifdef _WIN32
  if (s.empty()) return {};
  int need = ::MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                   static_cast<int>(s.size()), nullptr, 0);
  if (need <= 0) return {};
  std::wstring out(static_cast<std::size_t>(need), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), need);
  return out;
#else
  std::wstring out;
  for (unsigned char c : s) out.push_back(static_cast<wchar_t>(c));
  return out;
#endif
}

fs::path path_from_utf8(const std::string& s) { return fs::path(to_wide(s)); }

std::string path_to_utf8(const fs::path& p) { return to_utf8(p.wstring()); }

// -- files ----------------------------------------------------------------
std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) throw std::runtime_error("cannot read " + path_to_utf8(p));
  std::string data((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  return data;
}

bool read_file_ok(const fs::path& p, std::string* out) {
  std::error_code ec;
  if (!fs::is_regular_file(p, ec)) return false;
  std::ifstream in(p, std::ios::binary);
  if (!in) return false;
  out->assign((std::istreambuf_iterator<char>(in)),
              std::istreambuf_iterator<char>());
  return true;
}

void write_file(const fs::path& p, std::string_view data) {
  std::error_code ec;
  if (!p.parent_path().empty()) fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out) throw std::runtime_error("cannot write " + path_to_utf8(p));
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  if (!out) throw std::runtime_error("short write " + path_to_utf8(p));
}

void append_file(const fs::path& p, std::string_view data) {
  std::error_code ec;
  if (!p.parent_path().empty()) fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::app);
  if (!out) throw std::runtime_error("cannot append " + path_to_utf8(p));
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

bool file_exists(const fs::path& p) {
  std::error_code ec;
  return fs::is_regular_file(p, ec);
}

bool dir_exists(const fs::path& p) {
  std::error_code ec;
  return fs::is_directory(p, ec);
}

uint64_t file_size(const fs::path& p) {
  std::error_code ec;
  auto n = fs::file_size(p, ec);
  return ec ? 0u : static_cast<uint64_t>(n);
}

std::int64_t file_mtime_ticks(const fs::path& p) {
  std::error_code ec;
  auto t = fs::last_write_time(p, ec);
  if (ec) return 0;
  return static_cast<std::int64_t>(
      t.time_since_epoch().count());
}

void remove_tree_retry(const fs::path& p) {
  // Windows keeps handles open for a moment after a child exits, and OneDrive
  // can hold a directory handle briefly; retry with backoff before giving up.
  const int backoff[] = {0, 250, 500, 1000, 2000};
  for (int i = 0; i < 5; ++i) {
    if (backoff[i] > 0) sleep_ms(backoff[i]);
    std::error_code ec;
    fs::remove_all(p, ec);
    if (!ec) return;
    if (!fs::exists(p, ec)) return;
  }
}

std::vector<fs::path> list_dir(const fs::path& p) {
  std::vector<fs::path> out;
  std::error_code ec;
  if (!fs::is_directory(p, ec)) return out;
  for (auto it = fs::directory_iterator(p, ec);
       !ec && it != fs::directory_iterator(); it.increment(ec)) {
    out.push_back(it->path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::vector<fs::path> walk_files(const fs::path& p) {
  std::vector<fs::path> out;
  std::error_code ec;
  if (!fs::is_directory(p, ec)) return out;
  for (auto it = fs::recursive_directory_iterator(
           p, fs::directory_options::skip_permission_denied, ec);
       !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    std::error_code fec;
    if (it->is_regular_file(fec)) out.push_back(it->path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

std::string sha256_hex(std::string_view data) {
  Sha256 h;
  h.update(reinterpret_cast<const unsigned char*>(data.data()), data.size());
  return h.finish_hex();
}

std::string sha256_file(const fs::path& p) { return sha256_hex(read_file(p)); }

// -- strings --------------------------------------------------------------
std::string trim(std::string_view s) {
  std::size_t b = 0;
  std::size_t e = s.size();
  auto space = [](char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
           c == '\f';
  };
  while (b < e && space(s[b])) ++b;
  while (e > b && space(s[e - 1])) --e;
  return std::string(s.substr(b, e - b));
}

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

bool contains(std::string_view hay, std::string_view needle) {
  return hay.find(needle) != std::string_view::npos;
}

bool starts_with(std::string_view s, std::string_view prefix) {
  return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool ends_with(std::string_view s, std::string_view suffix) {
  return s.size() >= suffix.size() &&
         s.substr(s.size() - suffix.size()) == suffix;
}

std::vector<std::string> split_lines(std::string_view s) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start <= s.size()) {
    std::size_t nl = s.find('\n', start);
    if (nl == std::string_view::npos) {
      if (start < s.size()) out.emplace_back(s.substr(start));
      break;
    }
    std::string_view line = s.substr(start, nl - start);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    out.emplace_back(line);
    start = nl + 1;
  }
  return out;
}

std::vector<std::string> split(std::string_view s, char sep) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (true) {
    std::size_t pos = s.find(sep, start);
    if (pos == std::string_view::npos) {
      out.emplace_back(s.substr(start));
      return out;
    }
    out.emplace_back(s.substr(start, pos - start));
    start = pos + 1;
  }
}

std::vector<std::string> split_whitespace(std::string_view s) {
  auto space = [](char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
           c == '\f';
  };
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && space(s[i])) ++i;
    std::size_t start = i;
    while (i < s.size() && !space(s[i])) ++i;
    if (i > start) out.emplace_back(s.substr(start, i - start));
  }
  return out;
}

std::vector<std::string> split_path_list(std::string_view s) {
#ifdef _WIN32
  return split(s, ';');
#else
  return split(s, ':');
#endif
}

std::string join(const std::vector<std::string>& parts, std::string_view sep) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i) out.append(sep);
    out.append(parts[i]);
  }
  return out;
}

std::string fmt_num(double v, int decimals) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
  return buf;
}

std::string replace_all(std::string s, std::string_view from,
                        std::string_view to) {
  if (from.empty()) return s;
  std::size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

bool is_ascii(std::string_view s) {
  for (unsigned char c : s) {
    if (c >= 0x80) return false;
  }
  return true;
}

// -- time / ids -----------------------------------------------------------
double monotonic_ms() {
  using namespace std::chrono;
  static const steady_clock::time_point start = steady_clock::now();
  return duration<double, std::milli>(steady_clock::now() - start).count();
}

std::int64_t unix_seconds_now() {
  using namespace std::chrono;
  return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string random_hex(std::size_t bytes) {
  static std::mt19937_64 rng([] {
    std::random_device rd;
    std::uint64_t seed = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
    seed ^= static_cast<std::uint64_t>(unix_seconds_now());
    seed ^= static_cast<std::uint64_t>(current_pid()) << 16;
    return seed;
  }());
  std::string out;
  out.reserve(bytes * 2);
  for (std::size_t i = 0; i < bytes; ++i) {
    unsigned char b = static_cast<unsigned char>(rng() & 0xFF);
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0x0F]);
  }
  return out;
}

std::uint32_t current_pid() {
#ifdef _WIN32
  return static_cast<std::uint32_t>(::GetCurrentProcessId());
#else
  return static_cast<std::uint32_t>(::getpid());
#endif
}

TempDir::TempDir(std::string_view tag) {
  fs::path base = temp_root_dir();
  std::string name = "crowt-";
  name.append(tag.substr(0, 8));
  name.append("-");
  name.append(random_hex(4));
  path_ = base / name;
  std::error_code ec;
  fs::create_directories(path_, ec);
  if (ec) {
    throw std::runtime_error("cannot create temp dir " + path_to_utf8(path_) +
                             ": " + ec.message());
  }
}

TempDir::~TempDir() { remove_tree_retry(path_); }

fs::path TempDir::child(std::string_view name) const {
  return path_ / path_from_utf8(std::string(name));
}

bool is_within(const fs::path& child, const fs::path& parent) {
  std::error_code ec;
  fs::path c = fs::weakly_canonical(child, ec);
  if (ec) c = child.lexically_normal();
  fs::path p = fs::weakly_canonical(parent, ec);
  if (ec) p = parent.lexically_normal();
  auto ci = c.begin();
  auto pi = p.begin();
  for (; pi != p.end(); ++pi, ++ci) {
    if (ci == c.end()) return false;
    if (*ci != *pi) return false;
  }
  return true;
}

}  // namespace ct
