# Changelog

All notable changes to `sqlitex` will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.3.0] - 2026-12-10

### Added

- Added standalone cross-platform C++23 CLI shell (`sqlitex-shell`, gated by
  `SQLITEX_BUILD_SHELL`, defaulting to `PROJECT_IS_TOP_LEVEL`) with:
  - Interactive native POSIX/Windows line editing with Unicode display width
    (East-Asian wide & combining marks), persistent history
    (`--history`/`--no-history`/`SQLITEX_HISTORY`), `Tab` completion
    (dot-commands, SQL keywords, live table/column names), ANSI syntax
    highlighting (`--no-color`/`NO_COLOR`), and signal-safe `Ctrl-C` query
    cancellation.
  - Piped/script execution, `-c/--command`, `--mode table|csv|json`,
    `--headers on|off`, `--timer`, `--eqp off|on|full|stats`, and `--readonly`.
  - Execution plan & diagnostics: `.eqp [off|on|full|stats]`,
    `.explain [auto|on|off]`, and `.plan [--analyze] <SQL>` (ASCII `QUERY PLAN`
    tree annotated with `Statement::scanstatus(Complex)` loop/row/cycle counters
    and VM status summary).
  - Extended dot-commands: `.help`, `.mode`, `.headers`, `.timer`,
    `.output [file|stdout]`, `.once <file>`, `.backup <file>`,
    `.restore <file>`, `.open`, `.read`, `.databases`, `.tables`, `.indexes`,
    `.schema`, `.dump`, `.import`, `.quit`/`.exit`, and CloudSQLite `.bcv`
    commands (`init`, `attach`, `detach`, `poll`, `upload`, `revert`,
    `prefetch`, `open`, `vtab`, `status`) when `SQLITEX_BCVFS=ON`.

### Changed

- Upgraded bundled SQLite amalgamation from 3.54.1 to **3.55.0** (`3055000`)
  and enabled `SQLITE_ENABLE_API_ARMOR`.
- Synced bundled CloudSQLite (bcVFS) reference to latest `trunk` check-in
  `997acb171b` (retaining local MSVC/OpenSSL portability and synchronous
  dispatch re-entrancy fixes).
- **Breaking API improvements**:
  - Removed dead `Database::fp_digits()` / `Database::set_fp_digits()` (removed
    upstream in SQLite 3.55.0) and dead `BcvConfigOp` enum.
  - Moved SQLite test-control wrappers out of `sqlitex/sqlite.h` into a
    dedicated opt-in header `sqlitex/test_control.h` (`namespace
    sqlitex::test_control`, excluded from `sqlitex/sqlitex.h`) with typed
    `ImposterMode`, `uint64_t` optimization masks, `const Database&` query
    overloads, and bounds/handle validation.
  - Split query-or-set sentinel APIs into explicit getters and setters:
    `Database::limit()` / `set_limit()`, `file_control_*()` /
    `file_control_set_*()` (plus `file_control_set_lock_timeout(std::chrono::milliseconds)`),
    `soft_heap_limit()` / `set_soft_heap_limit()`, `hard_heap_limit()` /
    `set_hard_heap_limit()`, and `bool config_rowid_in_view()` /
    `config_rowid_in_view(bool)`.
  - Guarded all `Database` methods against closed/moved-from handles (throwing
    `MisuseError` or returning safe defaults for `noexcept` accessors) and
    dropped inaccurate `noexcept` qualifiers on methods that can throw or
    allocate.
  - Changed `sqlitex::sleep()` to clamp durations safely without 32-bit
    overflow and return `std::chrono::milliseconds`, changed `strnicmp()` to
    accept `std::size_t` with zero-allocation ASCII comparison, made `log()`
    zero-allocation, and chunked `randomness()` for spans larger than `INT_MAX`.
  - Enforced SQLite 3.55.0's strict `xDelete` return-code contract (`SQLITE_OK`
    or `SQLITE_IOERR*`) inside the custom `Vfs` delete shim.

### Added

- SQLite 3.55.0 API coverage: `LimitCategory::Ctes` (`SQLITE_LIMIT_CTES`),
  `DbConfig::VdbeTrace` (`SQLITE_DBCONFIG_VDBE_TRACE`),
  `test_control::expire_stmts()`, and `test_control::fp_digits()` /
  `set_fp_digits()`.
- `ScopedPolicy::limit(LimitCategory, int)` and `ScopedPolicy::max_ctes(int)`
  for RAII limit enforcement and restoration.
- `to_string_view(BcvfsStorage)` and typed `Bcvfs::attach(BcvfsStorage, ...)`
  overload.
- C++23 `std::formatter` and `to_string_view` support in `sqlitex/format.h` for
  `DbReadOnlyState`, `DbConfig`, `LimitCategory`, and `BcvfsStorage`.

## [0.2.0] - 2026-11-30

### Added

- Complete wrappers for additional SQLite 3.54.1 subsystems, including custom
  VFS implementations and registration, mutex providers, memory allocators,
  page-cache providers, and `sqlite3_str`.
- Expanded coverage across database configuration and file controls,
  statements, values, scalar/aggregate/window functions, virtual tables, FTS5,
  R-Tree, Session, changesets, changegroups, rebasers, Blob I/O, backup,
  snapshots, errors, and global SQLite configuration/status APIs.
- Portable UUIDv4 and UUIDv7 generation with canonical text and 16-byte binary
  conversion.
- Explicit per-connection SQL functions `uuid()`, `uuid_v7()`, `uuid_blob(x)`,
  and `uuid_str(x)` for UUID primary-key defaults.
- Comprehensive regression tests for the expanded APIs, callback lifetimes,
  exception propagation, UUID constraints, and Session replication with binary
  UUID primary keys.

### Changed

- Strengthened public API documentation for Session, Changeset, and Patchset
  behavior and SQLite limitations.
- Hardened lifetime and exception safety for database dependents, Session
  filters, changeset callbacks, Blob I/O authorization, FTS5 tokenizers, custom
  VFS registration, deserialized buffers, and virtual-table overloads.

### Fixed

- Treat `SQLITE_FCNTL_HAS_MOVED` as false when the active VFS does not
  implement it, including the standard Windows VFS.

## [0.1.0] - 2026-11-26

### Added

- Modern **C++23** RAII wrapper around bundled **SQLite 3.54.1** with clean,
  `<sqlite3.h>`-free public headers.
- Type-safe `Flags<E>` bitmasks, C++20/23 concepts (`Bindable`, `ColumnValue`,
  `OwnedColumnValue`, `SqlInteger`, `ConstByteRange`), `std::span<const std::byte>`
  binary views, `<ranges>` typed row and changeset views, `std::expected<T, Error>`
  non-throwing entry points (`try_*`), `std::filesystem::path` overloads,
  `std::chrono` timeouts, `<=>` comparisons, and `std::format` specializations.
- Full coverage of core SQLite UTF-8 APIs: `Database`, `Transaction`,
  `Savepoint`, `Statement`, `Value` / `ValueRef`, `BlobIO`, `Backup`,
  `Snapshot`, custom SQL functions (scalar, aggregate, window), virtual tables,
  FTS5, R-Tree, CArray, hooks, WAL, and database serialization.
- Thread-safe bounded LRU `StatementCache` and `Database::prepare_cached()` with
  RAII `CachedStatement` leases and automatic `ScopedPolicy` bypass.
- `ScopedPolicy` RAII authorizer and connection-hardening guard.
- SQLite Session extension wrappers (`Session`, `Changeset`, `ChangesetIterator`,
  `Changegroup`, `ChangeBuilder`, `Rebaser`).
- CloudSQLite / bcVFS wrappers (`Bcvfs`, `PrefetchHandle`, `BcvClient`,
  `BcvContainer`, `BcvJob`, `BcvRequest`) bundled from upstream check-in
  `843dff88c1`, plus `blockcachevfsd` daemon target.
- CMake install/export support (`find_package(sqlitex CONFIG REQUIRED)`),
  DLL-safe public headers (`SQLITEX_EXPORT`), `CMakePresets.json`, MIT license,
  and vcpkg overlay port (`ports/sqlitex/`).
- Standalone examples (`basic_usage`, `statement_cache`, `scoped_policy`,
  `session_tracking`, `changeset_apply`, `changegroup_merge`, `bcvfs_basic`) and
  comprehensive Google Test suite.

### Fixed

- Re-entrancy use-after-free / out-of-bounds read in CloudSQLite
  `bcvfsUploadOneBlockTry` and `nOutstanding` underflow in `bcvfsPrefetchRun`
  when custom `BcvContainer` modules complete synchronously without queuing
  HTTP requests.
- Enabled Winsock2 loopback HTTP server support in `CloudSqliteOfflineTest` so
  Windows exercises both HTTP-backed and synchronous `BcvContainer` paths.

[Unreleased]: https://github.com/khanaffan/sqlitex/compare/v0.3.0...HEAD
[0.3.0]: https://github.com/khanaffan/sqlitex/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/khanaffan/sqlitex/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/khanaffan/sqlitex/releases/tag/v0.1.0
