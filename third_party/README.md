# Vendored third-party sources

Crow Memory builds and tests completely offline. Every file in this directory is
committed, pinned to one upstream artifact, and verified by `CMakeLists.txt` at
configure time. Nothing here is fetched during configure, build, or test.

## Inventory

| Component | Version | Upstream artifact | Vendored files | SHA-256 of vendored file | License |
|---|---|---|---|---|---|
| SQLite amalgamation | 3.54.1 (`SQLITE_VERSION_NUMBER` 3054001) | `https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip` (archive SHA-256 `0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9`) | `sqlite3.c` | `0c657666d819f261cc4007526ad57e1669de9949df7a8ea847aa284a2bf0ee52` | Public domain (`LICENSES/sqlite-public-domain.txt`) |
| SQLite amalgamation | 3.54.1 | same archive | `sqlite3.h` | `d6c84557261893439b341d2e6c35187ae3ea24fbfd843ad94616f72d89242b8c` | Public domain |
| SQLite amalgamation | 3.54.1 | same archive | `sqlite3ext.h` | `48963abfefb41ac329ef9d706acb5eadba952a99a748285c9ded6b5e0942721b` | Public domain |
| JSON for Modern C++ (nlohmann/json) | 3.12.0 | `https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp` | `nlohmann/json.hpp` | `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63` | MIT (`LICENSES/nlohmann-json-MIT.txt`) |

## One-time acquisition (development only)

These commands produced the files above. They are recorded so the vendoring can
be reproduced or audited; they are **not** part of the build, and no script,
CMake target, or test runs them.

```bash
curl -L -o sqlite-amalgamation-3540100.zip https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip
sha256sum sqlite-amalgamation-3540100.zip   # 0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9
unzip sqlite-amalgamation-3540100.zip && cp sqlite-amalgamation-3540100/sqlite3.{c,h} sqlite-amalgamation-3540100/sqlite3ext.h third_party/

curl -L -o third_party/nlohmann/json.hpp https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp
sha256sum third_party/nlohmann/json.hpp      # aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63
```

`shell.c` from the SQLite archive is intentionally not vendored: Crow Memory
never ships the SQLite CLI. `sqlite3ext.h` is kept because the extension API
header is part of the pinned amalgamation and later code may reference the
extension entry points.

## Compile contract

`CMakeLists.txt` compiles `sqlite3.c` in its own static target (`crow_sqlite`)
with these definitions, and nothing else overrides them:

| Definition | Why |
|---|---|
| `SQLITE_ENABLE_FTS5` | Full-text search tables (`memories_fts`) are part of the v2.1 schema. Without this the schema cannot be created or opened. |
| `SQLITE_THREADSAFE=1` | Serialized mode. Hooks, MCP stdio, and the CLI can share one `crow.db`; short write transactions rely on SQLite's own busy handling. |
| `SQLITE_DEFAULT_MEMSTATUS=0` | Removes per-allocation statistics overhead from the hot recall path. |
| `SQLITE_OMIT_DEPRECATED` | Drops APIs that no current code path uses. |

Extension loading stays compiled in and must be disabled by the database layer
at runtime; `SQLITE_OMIT_LOAD_EXTENSION` is not defined because the database
unit is required to call `sqlite3_enable_load_extension(db, 0)`.

## Verification

At configure time `CMakeLists.txt`:

1. hashes each file above and fails with a fatal error on any mismatch,
2. reads `SQLITE_VERSION` from `sqlite3.h` and the `NLOHMANN_JSON_VERSION_*`
   macros from `json.hpp` and fails if they differ from the pinned versions.

Restoring a file therefore means re-downloading the exact upstream artifact from
the URL in the table, not re-formatting or regenerating anything locally.
