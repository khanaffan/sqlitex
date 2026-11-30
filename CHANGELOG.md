# Changelog

All notable changes to `sqlitex` will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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

[Unreleased]: https://github.com/khanaffan/sqlitex/compare/v0.2.0...HEAD
[0.2.0]: https://github.com/khanaffan/sqlitex/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/khanaffan/sqlitex/releases/tag/v0.1.0
