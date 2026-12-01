#pragma once

// The single definition point for the product version. CMakeLists.txt reads this
// file at configure time and fails if the string differs from the CMake project
// version, so the binary, the build system, and the documents cannot drift apart.

#define CROW_VERSION "1.5.1"
#define CROW_VERSION_MAJOR 1
#define CROW_VERSION_MINOR 5
#define CROW_VERSION_PATCH 1

#define CROW_REPO_OWNER "myk1yt"
#define CROW_REPO_NAME "crowmemory"
#define CROW_REPO_URL "https://github.com/myk1yt/crowmemory"

namespace crow {

inline constexpr char kProductName[] = "crow-memory";
inline constexpr char kVersion[] = CROW_VERSION;
inline constexpr char kRepoUrl[] = CROW_REPO_URL;
inline constexpr char kUserAgent[] = "crow/" CROW_VERSION " (+" CROW_REPO_URL ")";

}  // namespace crow
