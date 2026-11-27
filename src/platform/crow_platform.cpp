#include "platform/crow_platform.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <optional>
#include <sstream>
#include <utility>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <pwd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace crow {
namespace platform {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

bool is_ascii_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

void trim_ascii(std::string& text) {
    while (!text.empty() && is_ascii_space(text.front())) {
        text.erase(text.begin());
    }
    while (!text.empty() && is_ascii_space(text.back())) {
        text.pop_back();
    }
}

std::uint32_t read_be32(const unsigned char* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

void write_be32(unsigned char* p, std::uint32_t value) {
    p[0] = static_cast<unsigned char>(value >> 24);
    p[1] = static_cast<unsigned char>(value >> 16);
    p[2] = static_cast<unsigned char>(value >> 8);
    p[3] = static_cast<unsigned char>(value);
}

std::uint32_t rotr32(std::uint32_t value, unsigned bits) {
    return (value >> bits) | (value << (32u - bits));
}

std::uint32_t rotl32(std::uint32_t value, unsigned bits) {
    return (value << bits) | (value >> (32u - bits));
}

// Appends the 0x80 byte, zero padding to 56 mod 64, and the 64-bit big-endian
// bit length. Both hashers below share this FIPS 180-4 / RFC 3174 padding.
template <typename Hasher>
void pad_message(Hasher& hasher, std::uint64_t total_bits) {
    static const unsigned char kZeroBlock[64] = {};
    const unsigned char kFirstPadByte = 0x80;
    hasher.feed(&kFirstPadByte, 1);
    while (hasher.buffered_length() != 56) {
        hasher.feed(kZeroBlock, 1);
    }
    unsigned char length_be[8];
    for (int i = 0; i < 8; ++i) {
        length_be[i] = static_cast<unsigned char>(total_bits >> (56 - 8 * i));
    }
    hasher.feed(length_be, 8);
}

class Sha256Hasher {
public:
    Sha256Hasher() { reset(); }

    void reset() {
        static const std::uint32_t kInit[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                               0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
        std::memcpy(state_, kInit, sizeof(state_));
        length_ = 0;
        buffered_ = 0;
    }

    void update(const void* data, std::size_t size) {
        length_ += static_cast<std::uint64_t>(size);
        feed(static_cast<const unsigned char*>(data), size);
    }

    void final(unsigned char out[32]) {
        const std::uint64_t total_bits = length_ * 8u;
        pad_message(*this, total_bits);
        for (int i = 0; i < 8; ++i) {
            write_be32(out + 4 * i, state_[i]);
        }
        reset();
    }

    // Consumes bytes without counting them toward the message length; used by
    // the shared padding helper.
    void feed(const unsigned char* data, std::size_t size) {
        while (size > 0) {
            const std::size_t take = std::min<std::size_t>(size, sizeof(buffer_) - buffered_);
            std::memcpy(buffer_ + buffered_, data, take);
            buffered_ += take;
            data += take;
            size -= take;
            if (buffered_ == sizeof(buffer_)) {
                process(buffer_);
                buffered_ = 0;
            }
        }
    }

    std::size_t buffered_length() const { return buffered_; }

private:
    void process(const unsigned char* p) {
        static const std::uint32_t kK[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
            0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
            0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
            0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
            0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
            0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = read_be32(p + 4 * i);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (int i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ (~e & g);
            const std::uint32_t t1 = h + s1 + ch + kK[i] + w[i];
            const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t t2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::uint32_t state_[8];
    std::uint64_t length_ = 0;
    unsigned char buffer_[64];
    std::size_t buffered_ = 0;
};

class Sha1Hasher {
public:
    Sha1Hasher() { reset(); }

    void reset() {
        static const std::uint32_t kInit[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu,
                                               0x10325476u, 0xc3d2e1f0u};
        std::memcpy(state_, kInit, sizeof(state_));
        length_ = 0;
        buffered_ = 0;
    }

    void update(const void* data, std::size_t size) {
        length_ += static_cast<std::uint64_t>(size);
        feed(static_cast<const unsigned char*>(data), size);
    }

    void final(unsigned char out[20]) {
        const std::uint64_t total_bits = length_ * 8u;
        pad_message(*this, total_bits);
        for (int i = 0; i < 5; ++i) {
            write_be32(out + 4 * i, state_[i]);
        }
        reset();
    }

    void feed(const unsigned char* data, std::size_t size) {
        while (size > 0) {
            const std::size_t take = std::min<std::size_t>(size, sizeof(buffer_) - buffered_);
            std::memcpy(buffer_ + buffered_, data, take);
            buffered_ += take;
            data += take;
            size -= take;
            if (buffered_ == sizeof(buffer_)) {
                process(buffer_);
                buffered_ = 0;
            }
        }
    }

    std::size_t buffered_length() const { return buffered_; }

private:
    void process(const unsigned char* p) {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = read_be32(p + 4 * i);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];

        for (int i = 0; i < 80; ++i) {
            std::uint32_t f = 0;
            std::uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5a827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ed9eba1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8f1bbcdcu;
            } else {
                f = b ^ c ^ d;
                k = 0xca62c1d6u;
            }
            const std::uint32_t temp = rotl32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl32(b, 30);
            b = a;
            a = temp;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
    }

    std::uint32_t state_[5];
    std::uint64_t length_ = 0;
    unsigned char buffer_[64];
    std::size_t buffered_ = 0;
};

#ifdef _WIN32
using native_handle = HANDLE;

bool handle_invalid(native_handle handle) { return handle == INVALID_HANDLE_VALUE; }

std::wstring read_env_wide(const wchar_t* name) {
    const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return std::wstring();
    }
    std::wstring value(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = ::GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed) {
        return std::wstring();
    }
    value.resize(static_cast<std::size_t>(written));
    return value;
}

// Windows has no POSIX create mode; the permission fix-up below covers it.
native_handle open_for_write(const std::filesystem::path& path, bool create_new,
                             unsigned int /*create_mode*/, std::string* error) {
    const DWORD creation = create_new ? CREATE_NEW : CREATE_ALWAYS;
    const HANDLE handle =
        ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, creation,
                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        set_error(error, "cannot create " + path_to_utf8(path) + ": Win32 error " +
                             std::to_string(static_cast<long long>(::GetLastError())));
        return INVALID_HANDLE_VALUE;
    }
    return handle;
}

bool write_all(native_handle handle, const char* data, std::size_t size, std::string* error) {
    std::size_t done = 0;
    while (done < size) {
        const DWORD chunk =
            static_cast<DWORD>(std::min<std::size_t>(size - done, static_cast<std::size_t>(1) << 20));
        DWORD written = 0;
        if (::WriteFile(handle, data + done, chunk, &written, nullptr) == 0) {
            set_error(error, "write failed: Win32 error " +
                                 std::to_string(static_cast<long long>(::GetLastError())));
            return false;
        }
        if (written == 0) {
            set_error(error, "write made no progress");
            return false;
        }
        done += static_cast<std::size_t>(written);
    }
    return true;
}

bool flush_and_close(native_handle handle, std::string* error) {
    if (::FlushFileBuffers(handle) == 0) {
        const DWORD code = ::GetLastError();
        ::CloseHandle(handle);
        set_error(error, "flush failed: Win32 error " + std::to_string(static_cast<long long>(code)));
        return false;
    }
    if (::CloseHandle(handle) == 0) {
        set_error(error, "close failed: Win32 error " +
                             std::to_string(static_cast<long long>(::GetLastError())));
        return false;
    }
    return true;
}

#else  // POSIX

using native_handle = int;

bool handle_invalid(native_handle handle) { return handle < 0; }

native_handle open_for_write(const std::filesystem::path& path, bool create_new,
                             unsigned int create_mode, std::string* error) {
    const int flags = O_WRONLY | O_CREAT | (create_new ? O_EXCL : O_TRUNC);
    const int fd = ::open(path.c_str(), flags, static_cast<mode_t>(create_mode));
    if (fd < 0) {
        set_error(error, "cannot create " + path_to_utf8(path) + ": " + std::strerror(errno));
        return -1;
    }
    return fd;
}

bool write_all(native_handle handle, const char* data, std::size_t size, std::string* error) {
    std::size_t done = 0;
    while (done < size) {
        const ssize_t written = ::write(handle, data + done, size - done);
        if (written > 0) {
            done += static_cast<std::size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        set_error(error, std::string("write failed: ") + std::strerror(errno));
        return false;
    }
    return true;
}

bool flush_and_close(native_handle handle, std::string* error) {
    if (::fsync(handle) != 0) {
        const int code = errno;
        ::close(handle);
        set_error(error, std::string("flush failed: ") + std::strerror(code));
        return false;
    }
    if (::close(handle) != 0) {
        set_error(error, std::string("close failed: ") + std::strerror(errno));
        return false;
    }
    return true;
}

#endif

// OneDrive lock backoff state machine: 1 initial try + 5 retries, 10 ms x 2^n.
constexpr int kReplaceAttempts = 6;
constexpr unsigned kBackoffBaseMs = 10;

// Per-process counter so two writers in one process never share a temp name.
std::atomic<unsigned> g_temp_counter{0};

}  // namespace

bool atomic_replace(const std::filesystem::path& temp, const std::filesystem::path& target,
                    std::string* error) {
#ifdef _WIN32
    for (int attempt = 0; attempt < kReplaceAttempts; ++attempt) {
        if (::MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
            return true;
        }
        const DWORD code = ::GetLastError();
        const bool retryable = code == ERROR_SHARING_VIOLATION || code == ERROR_ACCESS_DENIED ||
                               code == ERROR_LOCK_VIOLATION;
        if (!retryable || attempt + 1 == kReplaceAttempts) {
            set_error(error, "atomic replace of " + path_to_utf8(target) + " failed: Win32 error " +
                                 std::to_string(static_cast<long long>(code)));
            return false;
        }
        sleep_ms(kBackoffBaseMs << attempt);
    }
    return false;
#else
    for (int attempt = 0; attempt < kReplaceAttempts; ++attempt) {
        if (::rename(temp.c_str(), target.c_str()) == 0) {
            return true;
        }
        const int code = errno;
        const bool retryable = code == EACCES || code == ETXTBSY || code == EBUSY;
        if (!retryable || attempt + 1 == kReplaceAttempts) {
            set_error(error, "atomic replace of " + path_to_utf8(target) + " failed: " +
                                 std::strerror(code));
            return false;
        }
        sleep_ms(kBackoffBaseMs << attempt);
    }
    return false;
#endif
}

namespace {

bool ensure_parent_directory(const std::filesystem::path& target, std::string* error) {
    const std::filesystem::path parent = target.parent_path();
    if (parent.empty()) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
        set_error(error, "cannot create directory " + path_to_utf8(parent) + ": " + ec.message());
        return false;
    }
    return true;
}

std::optional<double> test_now_override() {
    const std::string raw = getenv_trimmed("CROW_TEST_NOW");
    if (raw.empty()) {
        return std::nullopt;
    }
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(raw.c_str(), &end);
    if (end == raw.c_str() || end == nullptr || *end != '\0') {
        return std::nullopt;
    }
    if (errno == ERANGE) {
        return std::nullopt;
    }
    return value;
}

}  // namespace

// ---------------------------------------------------------------------------
// UTF-8 text codecs
// ---------------------------------------------------------------------------

#ifdef _WIN32

std::string wide_to_utf8(const wchar_t* text) {
    if (text == nullptr) {
        return std::string();
    }
    return wide_to_utf8(std::wstring_view(text));
}

std::string wide_to_utf8(std::wstring_view text) {
    if (text.empty() || text.size() > static_cast<std::size_t>(INT_MAX)) {
        return std::string();
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                             static_cast<int>(text.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) {
        return std::string();
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    const int written = ::WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                              static_cast<int>(text.size()), out.data(), needed,
                                              nullptr, nullptr);
    if (written <= 0) {
        return std::string();
    }
    out.resize(static_cast<std::size_t>(written));
    return out;
}

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty() || utf8.size() > static_cast<std::size_t>(INT_MAX)) {
        return std::wstring();
    }
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                             static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return std::wstring();
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    const int written = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                              static_cast<int>(utf8.size()), out.data(), needed);
    if (written <= 0) {
        return std::wstring();
    }
    out.resize(static_cast<std::size_t>(written));
    return out;
}

std::vector<std::string> argv_to_utf8(int argc, wchar_t** argv) {
    std::vector<std::string> out;
    if (argc <= 0 || argv == nullptr) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        out.push_back(argv[i] != nullptr ? wide_to_utf8(argv[i]) : std::string());
    }
    return out;
}

void prepare_standard_streams() {
    // Console text is UTF-8 so Korean and other non-ASCII text never turns into
    // CP949 garbage. Pipes get raw bytes so machine-readable output stays LF
    // only; a console keeps CRLF translation, which LF alone would not provide.
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);
    if (::_isatty(::_fileno(stdin)) == 0) {
        ::_setmode(::_fileno(stdin), _O_BINARY);
    }
    if (::_isatty(::_fileno(stdout)) == 0) {
        ::_setmode(::_fileno(stdout), _O_BINARY);
    }
    if (::_isatty(::_fileno(stderr)) == 0) {
        ::_setmode(::_fileno(stderr), _O_BINARY);
    }
}

bool stdin_is_tty() { return ::_isatty(::_fileno(stdin)) != 0; }
bool stdout_is_tty() { return ::_isatty(::_fileno(stdout)) != 0; }
bool stderr_is_tty() { return ::_isatty(::_fileno(stderr)) != 0; }

#else  // POSIX

std::vector<std::string> argv_to_utf8(int argc, char** argv) {
    std::vector<std::string> out;
    if (argc <= 0 || argv == nullptr) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        out.push_back(argv[i] != nullptr ? std::string(argv[i]) : std::string());
    }
    return out;
}

void prepare_standard_streams() {
    // POSIX streams are already byte streams: no code page, no text translation.
}

bool stdin_is_tty() { return ::isatty(STDIN_FILENO) != 0; }
bool stdout_is_tty() { return ::isatty(STDOUT_FILENO) != 0; }
bool stderr_is_tty() { return ::isatty(STDERR_FILENO) != 0; }

#endif

// Hook stdin budget (R3-S3): the post-tool payload can embed arbitrary build
// or test output, which an anonymous attacker can make gigabytes large. The
// hook must fail open, so an over-budget stream is still read to its end (the
// writer must never block on a full pipe) but only the first kMaxStdinBytes
// are kept; the missing tail makes any JSON document invalid, and the hook
// then behaves exactly as it does for garbage stdin. Within the budget the
// bytes are returned unchanged.
constexpr std::size_t kMaxStdinBytes = 8 * 1024 * 1024;

std::string read_all_stdin() {
    std::string out;
    std::array<char, 65536> buffer{};
    for (;;) {
#ifdef _WIN32
        const int n = ::_read(0, buffer.data(), static_cast<unsigned>(buffer.size()));
        if (n > 0) {
            const std::size_t room = kMaxStdinBytes - out.size();
            out.append(buffer.data(), std::min(room, static_cast<std::size_t>(n)));
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        break;
#else
        const ssize_t n = ::read(STDIN_FILENO, buffer.data(), buffer.size());
        if (n > 0) {
            const std::size_t room = kMaxStdinBytes - out.size();
            out.append(buffer.data(), std::min(room, static_cast<std::size_t>(n)));
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        break;
#endif
    }
    return out;
}

// ---------------------------------------------------------------------------
// JSON nesting guard
// ---------------------------------------------------------------------------

bool json_nesting_within(std::string_view text, std::size_t max_depth) {
    std::size_t depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '[' || c == '{') {
            ++depth;
            if (depth > max_depth) {
                return false;
            }
        } else if (c == ']' || c == '}') {
            if (depth == 0) {
                return false;  // unbalanced: let the parser report it
            }
            --depth;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Environment
// ---------------------------------------------------------------------------

std::string getenv_string(const char* name) {
    if (name == nullptr) {
        return std::string();
    }
#ifdef _WIN32
    const std::wstring wide_name = utf8_to_wide(name);
    const DWORD needed = ::GetEnvironmentVariableW(wide_name.c_str(), nullptr, 0);
    if (needed == 0) {
        return std::string();
    }
    std::wstring value(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = ::GetEnvironmentVariableW(wide_name.c_str(), value.data(), needed);
    if (written == 0 || written >= needed) {
        return std::string();
    }
    value.resize(static_cast<std::size_t>(written));
    return wide_to_utf8(value);
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

std::string getenv_trimmed(const char* name) {
    std::string value = getenv_string(name);
    trim_ascii(value);
    return value;
}

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------

std::filesystem::path path_from_utf8(std::string_view utf8) {
#ifdef _WIN32
    return std::filesystem::path(utf8_to_wide(utf8));
#else
    return std::filesystem::path(std::string(utf8));
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
    return wide_to_utf8(path.wstring());
#else
    return path.string();
#endif
}

std::filesystem::path home_directory() {
#ifdef _WIN32
    const std::wstring user_profile = read_env_wide(L"USERPROFILE");
    if (!user_profile.empty()) {
        return std::filesystem::path(user_profile);
    }
    const std::wstring drive = read_env_wide(L"HOMEDRIVE");
    const std::wstring path = read_env_wide(L"HOMEPATH");
    if (!drive.empty() && !path.empty()) {
        return std::filesystem::path(drive + path);
    }
    return std::filesystem::path();
#else
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        return std::filesystem::path(home);
    }
    struct passwd pwd{};
    struct passwd* result = nullptr;
    std::array<char, 4096> buffer{};
    if (::getpwuid_r(::getuid(), &pwd, buffer.data(), buffer.size(), &result) == 0 &&
        result != nullptr && result->pw_dir != nullptr && result->pw_dir[0] != '\0') {
        return std::filesystem::path(result->pw_dir);
    }
    return std::filesystem::path();
#endif
}

std::filesystem::path expand_user(std::string_view raw) {
    if (raw.empty()) {
        return std::filesystem::path();
    }
    if (raw.front() == '~' &&
        (raw.size() == 1 || raw[1] == '/' || raw[1] == '\\')) {
        std::string_view rest = raw.substr(1);
        while (!rest.empty() && (rest.front() == '/' || rest.front() == '\\')) {
            rest.remove_prefix(1);
        }
        if (rest.empty()) {
            return home_directory();
        }
        return home_directory() / path_from_utf8(rest);
    }
    return path_from_utf8(raw);
}

std::filesystem::path crow_home() {
    const std::string raw = getenv_trimmed("CROW_HOME");
    if (!raw.empty()) {
        return expand_user(raw);
    }
    return home_directory() / ".crow-memory";
}

bool file_exists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

bool create_directories(const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return !ec;
}

std::uint64_t process_id() {
#ifdef _WIN32
    return static_cast<std::uint64_t>(::GetCurrentProcessId());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

// ---------------------------------------------------------------------------
// Clocks
// ---------------------------------------------------------------------------

double now_seconds() {
    if (const std::optional<double> override_now = test_now_override()) {
        return *override_now;
    }
    return static_cast<double>(std::time(nullptr));
}

std::int64_t now_time_ns() {
    const double nanos = now_seconds() * 1e9;
    if (!(nanos >= -9.0e18 && nanos <= 9.0e18)) {
        return 0;
    }
    return static_cast<std::int64_t>(nanos < 0.0 ? nanos - 0.5 : nanos + 0.5);
}

std::string now_iso8601_seconds() {
    const std::time_t stamp = static_cast<std::time_t>(now_seconds());
    std::tm fields{};
#ifdef _WIN32
    if (::localtime_s(&fields, &stamp) != 0) {
        return std::string();
    }
#else
    if (::localtime_r(&stamp, &fields) == nullptr) {
        return std::string();
    }
#endif
    char out[24];
    std::snprintf(out, sizeof(out), "%04d-%02d-%02dT%02d:%02d:%02d", fields.tm_year + 1900,
                  fields.tm_mon + 1, fields.tm_mday, fields.tm_hour, fields.tm_min,
                  fields.tm_sec);
    return std::string(out);
}

// ---------------------------------------------------------------------------
// File IO
// ---------------------------------------------------------------------------

bool read_file(const std::filesystem::path& path, std::string& out, std::string* error) {
    out.clear();
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        set_error(error, "cannot open " + path_to_utf8(path) + " for reading");
        return false;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    if (stream.bad()) {
        set_error(error, "read failed on " + path_to_utf8(path));
        return false;
    }
    out = buffer.str();
    return true;
}

bool write_file(const std::filesystem::path& path, std::string_view content, std::string* error) {
    if (path.empty()) {
        set_error(error, "write_file: empty path");
        return false;
    }
    if (!ensure_parent_directory(path, error)) {
        return false;
    }
    const native_handle handle = open_for_write(path, false, 0666, error);
    if (handle_invalid(handle)) {
        return false;
    }
    bool ok = write_all(handle, content.data(), content.size(), error);
    if (!flush_and_close(handle, error)) {
        ok = false;
    }
    if (!ok) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    return ok;
}

bool atomic_write_text(const std::filesystem::path& path, std::string_view content,
                       std::string* error) {
    if (path.empty()) {
        set_error(error, "atomic_write_text: empty path");
        return false;
    }

    // A symlinked target is written through the link instead of being replaced
    // by a regular file, matching the oracle installer.
    std::error_code ec;
    std::filesystem::path target = path;
    if (std::filesystem::is_symlink(target, ec)) {
        const std::filesystem::path resolved = std::filesystem::weakly_canonical(target, ec);
        if (!ec && !resolved.empty()) {
            target = resolved;
        }
    }
    if (!ensure_parent_directory(target, error)) {
        return false;
    }

    // Same-directory temp file (rename must stay on one volume) named after the
    // target, the pid and a per-process counter.
    const std::string suffix = ".tmp." + std::to_string(process_id()) + "." +
                               std::to_string(g_temp_counter.fetch_add(1));
#ifdef _WIN32
    std::filesystem::path temp = target.parent_path() /
                                 (target.filename().wstring() + utf8_to_wide(suffix));
    const DWORD target_attributes = ::GetFileAttributesW(target.c_str());
    const bool target_read_only =
        target_attributes != INVALID_FILE_ATTRIBUTES &&
        (target_attributes & FILE_ATTRIBUTE_READONLY) != 0;
#else
    std::filesystem::path temp =
        target.parent_path() / (target.filename().string() + suffix);
    struct stat target_stat{};
    const bool have_mode = ::stat(target.c_str(), &target_stat) == 0;
#endif

    // A stale temp file from a crashed run must not block the write.
    {
        std::error_code remove_ec;
        std::filesystem::remove(temp, remove_ec);
    }
    // 0600 like the oracle's mkstemp; the original file's mode is restored
    // below when the target already exists.
    native_handle handle = open_for_write(temp, /*create_new=*/true, 0600, error);
    if (handle_invalid(handle)) {
        return false;
    }

    bool ok = write_all(handle, content.data(), content.size(), error);
    if (!flush_and_close(handle, error)) {
        ok = false;
    }
    if (!ok) {
        std::error_code remove_ec;
        std::filesystem::remove(temp, remove_ec);
        return false;
    }

#ifdef _WIN32
    if (target_read_only) {
        ::SetFileAttributesW(temp.c_str(), FILE_ATTRIBUTE_READONLY);
    }
#else
    if (have_mode) {
        ::chmod(temp.c_str(), target_stat.st_mode & 0777);
    }
#endif

    if (!atomic_replace(temp, target, error)) {
        std::error_code remove_ec;
        std::filesystem::remove(temp, remove_ec);
        return false;
    }
    return true;
}
void sleep_ms(unsigned milliseconds) {
#ifdef _WIN32
    ::Sleep(static_cast<DWORD>(milliseconds));
#else
    ::usleep(static_cast<useconds_t>(milliseconds) * 1000u);
#endif
}

// ---------------------------------------------------------------------------
// Read-only shared mapping
// ---------------------------------------------------------------------------

ReadOnlyMapping::~ReadOnlyMapping() { close(); }

ReadOnlyMapping::ReadOnlyMapping(ReadOnlyMapping&& other) noexcept
    : data_(other.data_), size_(other.size_), mapped_(other.mapped_) {
    other.data_ = nullptr;
    other.size_ = 0;
    other.mapped_ = false;
#ifdef _WIN32
    section_ = other.section_;
    other.section_ = nullptr;
#endif
}

ReadOnlyMapping& ReadOnlyMapping::operator=(ReadOnlyMapping&& other) noexcept {
    if (this != &other) {
        close();
        data_ = other.data_;
        size_ = other.size_;
        mapped_ = other.mapped_;
#ifdef _WIN32
        section_ = other.section_;
        other.section_ = nullptr;
#endif
        other.data_ = nullptr;
        other.size_ = 0;
        other.mapped_ = false;
    }
    return *this;
}

bool ReadOnlyMapping::open(const std::filesystem::path& path, std::string* error) {
    close();
    if (path.empty()) {
        set_error(error, "mmap: empty path");
        return false;
    }
#ifdef _WIN32
    // Share everything: OneDrive, an editor or a virus scanner may hold the
    // same file open at the same time.
    const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        set_error(error, "mmap: cannot open " + path_to_utf8(path) + ": Win32 error " +
                             std::to_string(static_cast<long long>(::GetLastError())));
        return false;
    }
    LARGE_INTEGER file_size{};
    if (::GetFileSizeEx(file, &file_size) == 0 || file_size.QuadPart < 0) {
        set_error(error, "mmap: cannot size " + path_to_utf8(path) + ": Win32 error " +
                             std::to_string(static_cast<long long>(::GetLastError())));
        ::CloseHandle(file);
        return false;
    }
    size_ = static_cast<std::size_t>(file_size.QuadPart);
    if (size_ == 0) {
        // An empty file has a valid, empty mapping; there is no view to hold.
        ::CloseHandle(file);
        mapped_ = true;
        return true;
    }
    const HANDLE section = ::CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (section == nullptr) {
        set_error(error, "mmap: cannot map " + path_to_utf8(path) + ": Win32 error " +
                             std::to_string(static_cast<long long>(::GetLastError())));
        ::CloseHandle(file);
        return false;
    }
    ::CloseHandle(file);  // the section keeps the file alive
    void* view = ::MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0);
    if (view == nullptr) {
        set_error(error, "mmap: cannot view " + path_to_utf8(path) + ": Win32 error " +
                             std::to_string(static_cast<long long>(::GetLastError())));
        ::CloseHandle(section);
        return false;
    }
    data_ = static_cast<std::byte*>(view);
    section_ = section;
    mapped_ = true;
    return true;
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        set_error(error, "mmap: cannot open " + path_to_utf8(path) + ": " + std::strerror(errno));
        return false;
    }
    struct stat info{};
    if (::fstat(fd, &info) != 0) {
        set_error(error, "mmap: cannot stat " + path_to_utf8(path) + ": " + std::strerror(errno));
        ::close(fd);
        return false;
    }
    if (S_ISDIR(info.st_mode)) {
        set_error(error, "mmap: " + path_to_utf8(path) + " is a directory");
        ::close(fd);
        return false;
    }
    if (info.st_size < 0) {
        set_error(error, "mmap: " + path_to_utf8(path) + " reports a negative size");
        ::close(fd);
        return false;
    }
    size_ = static_cast<std::size_t>(info.st_size);
    if (size_ == 0) {
        ::close(fd);
        mapped_ = true;
        return true;
    }
    void* view = ::mmap(nullptr, size_, PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);  // the mapping outlives the descriptor
    if (view == MAP_FAILED) {
        set_error(error, "mmap: cannot map " + path_to_utf8(path) + ": " + std::strerror(errno));
        return false;
    }
    data_ = static_cast<std::byte*>(view);
    mapped_ = true;
    return true;
#endif
}

void ReadOnlyMapping::close() noexcept {
#ifdef _WIN32
    if (data_ != nullptr) {
        ::UnmapViewOfFile(data_);
        data_ = nullptr;
    }
    if (section_ != nullptr) {
        ::CloseHandle(section_);
        section_ = nullptr;
    }
#else
    if (data_ != nullptr) {
        ::munmap(data_, size_);
        data_ = nullptr;
    }
#endif
    size_ = 0;
    mapped_ = false;
}

// ---------------------------------------------------------------------------
// Digests
// ---------------------------------------------------------------------------

std::string to_hex_lower(const unsigned char* data, std::size_t size) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out(size * 2, '\0');
    for (std::size_t i = 0; i < size; ++i) {
        out[2 * i] = kDigits[data[i] >> 4];
        out[2 * i + 1] = kDigits[data[i] & 0x0fu];
    }
    return out;
}

std::string to_hex_lower(std::string_view bytes) {
    return to_hex_lower(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size());
}

std::string sha256_hex(std::string_view data) {
    Sha256Hasher hasher;
    hasher.update(data.data(), data.size());
    unsigned char digest[32];
    hasher.final(digest);
    return to_hex_lower(digest, sizeof(digest));
}

bool sha256_file_hex(const std::filesystem::path& path, std::string& out_hex,
                     std::string* error) {
    out_hex.clear();
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open()) {
        set_error(error, "cannot open " + path_to_utf8(path) + " for hashing");
        return false;
    }
    Sha256Hasher hasher;
    std::array<char, 65536> buffer{};
    while (stream.good()) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = stream.gcount();
        if (got > 0) {
            hasher.update(buffer.data(), static_cast<std::size_t>(got));
        }
        if (stream.bad()) {
            set_error(error, "read failed on " + path_to_utf8(path) + " while hashing");
            return false;
        }
    }
    unsigned char digest[32];
    hasher.final(digest);
    out_hex = to_hex_lower(digest, sizeof(digest));
    return true;
}

std::string sha1_hex(std::string_view data) {
    Sha1Hasher hasher;
    hasher.update(data.data(), data.size());
    unsigned char digest[20];
    hasher.final(digest);
    return to_hex_lower(digest, sizeof(digest));
}

}  // namespace platform
}  // namespace crow
