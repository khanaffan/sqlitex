#pragma once

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"
#include "sqlitex/error.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sqlitex {

class Database;

/// SQLite threading modes (matches SQLITE_THREADSAFE compile-time values and
/// sqlite3_config() threading verbs).
enum class ThreadingMode : int {
    SingleThread = 0,
    Serialized = 1,
    MultiThread = 2,
};

// ============================================================================
// Library Version, Compile Options & Error Strings
// ============================================================================

/// Return the SQLite version string (e.g. "3.54.1").
[[nodiscard]] SQLITEX_EXPORT std::string_view libversion() noexcept;

/// Return the SQLite version number (e.g. 3054001 for 3.54.1).
[[nodiscard]] SQLITEX_EXPORT int libversion_number() noexcept;

/// Return the SQLite source check-in identifier string.
[[nodiscard]] SQLITEX_EXPORT std::string_view sourceid() noexcept;

/// Return the SQLite thread-safety compile-time mode.
[[nodiscard]] SQLITEX_EXPORT ThreadingMode threadsafe() noexcept;

/// Check whether SQLite was compiled with a given option (e.g. "ENABLE_FTS5").
[[nodiscard]] SQLITEX_EXPORT bool compileoption_used(
    std::string_view option_name) noexcept;

/// Return the Nth compile option string, or std::nullopt if out of range.
[[nodiscard]] SQLITEX_EXPORT std::optional<std::string_view> compileoption_get(
    int index) noexcept;

/// Return all compile options compiled into SQLite.
[[nodiscard]] SQLITEX_EXPORT std::vector<std::string> compile_options();

/// Return the English description of an SQLite result code.
[[nodiscard]] SQLITEX_EXPORT std::string_view errstr(int sqlite_rc) noexcept;

// ============================================================================
// Library Lifecycle & Global Configuration
// ============================================================================

/// Initialize the SQLite library. Throws on error.
SQLITEX_EXPORT void initialize();

/// Shut down the SQLite library and release global resources. Throws on error.
SQLITEX_EXPORT void shutdown();

/// Enable or disable shared-cache mode globally. Throws on error.
SQLITEX_EXPORT void enable_shared_cache(bool enabled);

/// Emit a message to SQLite's global error log callback (sqlite3_log).
SQLITEX_EXPORT void log(int errcode, std::string_view message) noexcept;

/// Log callback type for config_log().
using LogCallback = std::function<void(int errcode, std::string_view message)>;

/// Configure SQLite global options (sqlite3_config).
/// Most sqlite3_config options must be called before initialize() (or after
/// shutdown()). Throws on error.
SQLITEX_EXPORT void config_threading_mode(ThreadingMode mode);
SQLITEX_EXPORT void config_memstatus(bool enabled);
SQLITEX_EXPORT void config_lookaside(int slot_size, int slot_count);
SQLITEX_EXPORT void config_uri(bool enabled);
SQLITEX_EXPORT void config_covering_index_scan(bool enabled);
SQLITEX_EXPORT void config_mmap_size(int64_t default_size, int64_t max_size);
SQLITEX_EXPORT void config_pmasz(unsigned int min_size);
SQLITEX_EXPORT void config_stmtjrnl_spill(int threshold_bytes);
SQLITEX_EXPORT void config_small_malloc(bool enabled);
SQLITEX_EXPORT void config_sorterref_size(int threshold_bytes);
SQLITEX_EXPORT void config_memdb_maxsize(int64_t max_bytes);
SQLITEX_EXPORT int config_rowid_in_view(int value = -1);
SQLITEX_EXPORT int config_pcache_hdrsz();

/// Register or clear the global SQLite error log callback (SQLITE_CONFIG_LOG).
/// Pass an empty LogCallback{} to unregister.
SQLITEX_EXPORT void config_log(LogCallback callback);

/// Event type delivered to a `SqlLogCallback` (`SQLITE_CONFIG_SQLLOG`).
enum class SqlLogEvent : int {
    Open = 0,  ///< Database connection opened (`message` is main db filename)
    Exec = 1,  ///< SQL statement executed (`message` is SQL text)
    Close = 2, ///< Database connection closing (`message` is empty)
};

/// Callback type for `config_sqllog()` (`SQLITE_CONFIG_SQLLOG`).
using SqlLogCallback = std::function<void(sqlite3* db, std::string_view message,
                                          SqlLogEvent event)>;

/// Register or clear the global SQLite SQL log callback
/// (`SQLITE_CONFIG_SQLLOG`). Only succeeds if SQLite was compiled with
/// `SQLITE_ENABLE_SQLLOG`. Pass an empty callback to unregister.
SQLITEX_EXPORT void config_sqllog(SqlLogCallback callback);

/// Configure the maximum Windows heap size (`SQLITE_CONFIG_WIN32_HEAPSIZE`).
/// Only succeeds if SQLite was compiled with `SQLITE_WIN32_MALLOC` on Windows.
SQLITEX_EXPORT void config_win32_heapsize(uint32_t max_bytes);

/// Initialize or shut down the SQLite OS interface layer (`sqlite3_os_init` /
/// `sqlite3_os_end`). Normally invoked automatically by `initialize()` /
/// `shutdown()`, but exposed for custom startup sequences.
SQLITEX_EXPORT void os_init();
SQLITEX_EXPORT void os_end();

// ============================================================================
// Global Memory & Runtime Status
// ============================================================================

/// Current number of bytes of memory currently outstanding
/// (sqlite3_memory_used).
SQLITEX_EXPORT int64_t memory_used() noexcept;

/// Maximum number of bytes outstanding since last reset.
SQLITEX_EXPORT int64_t memory_highwater(bool reset = false) noexcept;

/// Query or set the soft heap limit in bytes. Pass negative to query without
/// modifying; returns the previous limit.
SQLITEX_EXPORT int64_t soft_heap_limit(int64_t limit = -1) noexcept;

/// Query or set the hard heap limit in bytes. Pass negative to query without
/// modifying; returns the previous limit.
SQLITEX_EXPORT int64_t hard_heap_limit(int64_t limit = -1) noexcept;

/// Attempt to free at least `bytes` of heap memory across all connections.
/// Returns the number of bytes actually freed.
SQLITEX_EXPORT int release_memory(int bytes) noexcept;

/// Global runtime status parameters (sqlite3_status64).
enum class StatusOp : int {
    MemoryUsed = SQLITE_STATUS_MEMORY_USED,
    PagecacheUsed = SQLITE_STATUS_PAGECACHE_USED,
    PagecacheOverflow = SQLITE_STATUS_PAGECACHE_OVERFLOW,
    MallocSize = SQLITE_STATUS_MALLOC_SIZE,
    ParserStack = SQLITE_STATUS_PARSER_STACK,
    PagecacheSize = SQLITE_STATUS_PAGECACHE_SIZE,
    MallocCount = SQLITE_STATUS_MALLOC_COUNT,
};

struct StatusResult {
    int64_t current = 0;
    int64_t highwater = 0;
};

/// Query a global SQLite status counter (sqlite3_status64).
SQLITEX_EXPORT StatusResult status(StatusOp op, bool reset = false);

// ============================================================================
// SQL Completeness & Keyword Introspection
// ============================================================================

/// Return true if `sql` appears to be a complete SQL statement
/// (sqlite3_complete).
SQLITEX_EXPORT bool complete(std::string_view sql);

/// Inspect whether `sql` is complete, empty, or incomplete
/// (sqlite3_incomplete). Returns SQLITE_OK (0) when complete, SQLITE_EMPTY (16)
/// when whitespace or comments only, or a non-zero diagnostic code describing
/// what is needed.
SQLITEX_EXPORT int64_t incomplete(std::string_view sql);

/// Termination hint decoded from the `yy` byte of `sqlite3_incomplete()`.
enum class IncompleteHint : uint8_t {
    None = 0,
    Semicolon = 1,
    EndSemicolon = 2,
    SemicolonEndSemicolon = 3,
};

/// Decoded result of `sqlite3_incomplete()` (`0xwwwwwwww00xxyyzz`).
struct IncompleteStatus {
    int64_t raw = 0;

    /// Primary status byte (`zz`): `Ok` (0), `Error` (1), `Empty` (16), or
    /// `Misuse` (21).
    [[nodiscard]] ErrorCode code() const noexcept {
        return map_error_code(static_cast<int>(raw & 0xFF));
    }

    /// True if the SQL text forms a complete statement (`zz == SQLITE_OK`).
    [[nodiscard]] bool is_complete() const noexcept {
        return (raw & 0xFF) == 0;
    }

    /// True if the SQL text contains only whitespace/comments (`zz ==
    /// SQLITE_EMPTY`).
    [[nodiscard]] bool is_empty() const noexcept {
        return (raw & 0xFF) == SQLITE_EMPTY;
    }

    /// Expected terminating sequence hint (`yy` byte).
    [[nodiscard]] IncompleteHint hint() const noexcept {
        return static_cast<IncompleteHint>((raw >> 8) & 0xFF);
    }

    /// Unmatched quoting/comment delimiter character (`xx` byte), or `'\0'` if
    /// none.
    [[nodiscard]] char unmatched_delimiter() const noexcept {
        return static_cast<char>((raw >> 16) & 0xFF);
    }

    /// Signed count of unmatched opening parentheses (`wwwwwwww` upper 32
    /// bits).
    [[nodiscard]] int32_t unmatched_parens() const noexcept {
        return static_cast<int32_t>(static_cast<uint64_t>(raw) >> 32);
    }

    /// True if more input is required (neither complete nor empty).
    [[nodiscard]] explicit operator bool() const noexcept {
        return !is_complete() && !is_empty();
    }
};

/// Decoded version of `incomplete()` exposing status code, expected terminator,
/// unmatched delimiter, and parenthesis depth.
[[nodiscard]] SQLITEX_EXPORT IncompleteStatus
incomplete_status(std::string_view sql);

// ============================================================================
// String Matching, PRNG, Sleep & Platform Helpers
// ============================================================================

/// Case-insensitive ASCII string comparison (`sqlite3_stricmp`).
[[nodiscard]] SQLITEX_EXPORT int stricmp(std::string_view a,
                                         std::string_view b) noexcept;

/// Bounded case-insensitive ASCII string comparison (`sqlite3_strnicmp`).
[[nodiscard]] SQLITEX_EXPORT int strnicmp(std::string_view a,
                                          std::string_view b,
                                          int max_bytes) noexcept;

/// Return true if `str` matches SQLite GLOB pattern `glob` (`sqlite3_strglob ==
/// 0`).
[[nodiscard]] SQLITEX_EXPORT bool strglob(std::string_view glob,
                                          std::string_view str) noexcept;

/// Return true if `str` matches SQLite LIKE pattern `pattern` with optional
/// escape character (`sqlite3_strlike == 0`).
[[nodiscard]] SQLITEX_EXPORT bool strlike(std::string_view pattern,
                                          std::string_view str,
                                          char escape = 0) noexcept;

/// Fill `out` with pseudo-random bytes from SQLite's built-in PRNG
/// (`sqlite3_randomness`).
SQLITEX_EXPORT void randomness(std::span<std::byte> out) noexcept;

/// Generate `count` pseudo-random bytes using SQLite's built-in PRNG.
[[nodiscard]] SQLITEX_EXPORT std::vector<std::byte> random_bytes(
    std::size_t count);

/// Sleep for at least `duration` using the default VFS (`sqlite3_sleep`).
/// Returns the actual number of milliseconds requested/slept as reported by
/// SQLite.
SQLITEX_EXPORT int sleep(std::chrono::milliseconds duration) noexcept;

/// Directory slot for `win32_set_directory()`
/// (`SQLITE_WIN32_*_DIRECTORY_TYPE`).
enum class Win32DirectoryType : unsigned long {
    Data = SQLITE_WIN32_DATA_DIRECTORY_TYPE,
    Temp = SQLITE_WIN32_TEMP_DIRECTORY_TYPE,
};

/// Configure the Windows data or temp directory
/// (`sqlite3_win32_set_directory8`). Throws `Error` on non-Windows platforms or
/// if SQLite reports an error.
SQLITEX_EXPORT void win32_set_directory(Win32DirectoryType type,
                                        std::string_view path);

// ============================================================================
// Test Control (`sqlite3_test_control`)
// ============================================================================

/// `sqlite3_test_control` operation codes (`SQLITE_TESTCTRL_*`).
enum class TestControlOp : int {
    PrngSave = SQLITE_TESTCTRL_PRNG_SAVE,
    PrngRestore = SQLITE_TESTCTRL_PRNG_RESTORE,
    FkNoAction = SQLITE_TESTCTRL_FK_NO_ACTION,
    BitvecTest = SQLITE_TESTCTRL_BITVEC_TEST,
    FaultInstall = SQLITE_TESTCTRL_FAULT_INSTALL,
    BenignMallocHooks = SQLITE_TESTCTRL_BENIGN_MALLOC_HOOKS,
    PendingByte = SQLITE_TESTCTRL_PENDING_BYTE,
    Assert = SQLITE_TESTCTRL_ASSERT,
    Always = SQLITE_TESTCTRL_ALWAYS,
    JsonSelfcheck = SQLITE_TESTCTRL_JSON_SELFCHECK,
    Optimizations = SQLITE_TESTCTRL_OPTIMIZATIONS,
    GetOpt = SQLITE_TESTCTRL_GETOPT,
    InternalFunctions = SQLITE_TESTCTRL_INTERNAL_FUNCTIONS,
    LocaltimeFault = SQLITE_TESTCTRL_LOCALTIME_FAULT,
    OnceResetThreshold = SQLITE_TESTCTRL_ONCE_RESET_THRESHOLD,
    NeverCorrupt = SQLITE_TESTCTRL_NEVER_CORRUPT,
    VdbeCoverage = SQLITE_TESTCTRL_VDBE_COVERAGE,
    Byteorder = SQLITE_TESTCTRL_BYTEORDER,
    IsInit = SQLITE_TESTCTRL_ISINIT,
    SorterMmap = SQLITE_TESTCTRL_SORTER_MMAP,
    Imposter = SQLITE_TESTCTRL_IMPOSTER,
    ParserCoverage = SQLITE_TESTCTRL_PARSER_COVERAGE,
    ResultIntReal = SQLITE_TESTCTRL_RESULT_INTREAL,
    PrngSeed = SQLITE_TESTCTRL_PRNG_SEED,
    ExtraSchemaChecks = SQLITE_TESTCTRL_EXTRA_SCHEMA_CHECKS,
    SeekCount = SQLITE_TESTCTRL_SEEK_COUNT,
    TraceFlags = SQLITE_TESTCTRL_TRACEFLAGS,
    Tune = SQLITE_TESTCTRL_TUNE,
    LogEst = SQLITE_TESTCTRL_LOGEST,
    Atof = SQLITE_TESTCTRL_ATOF,
};

/// Query SQLite's compiled byte-order signature (`SQLITE_TESTCTRL_BYTEORDER`).
[[nodiscard]] SQLITEX_EXPORT int test_control_byteorder() noexcept;

/// Return true if SQLite is currently initialized (`SQLITE_TESTCTRL_ISINIT ==
/// SQLITE_OK`).
[[nodiscard]] SQLITEX_EXPORT bool test_control_isinit() noexcept;

/// Enable/disable SQLite's never-corrupt flag
/// (`SQLITE_TESTCTRL_NEVER_CORRUPT`).
SQLITEX_EXPORT void test_control_never_corrupt(bool enable);

/// Query or modify SQLite's pending-byte lock offset
/// (`SQLITE_TESTCTRL_PENDING_BYTE`). Pass `0` to query without modifying;
/// returns the previous pending byte offset.
SQLITEX_EXPORT unsigned int test_control_pending_byte(
    unsigned int new_offset = 0) noexcept;

/// Disable specific query optimizer flags on `db`
/// (`SQLITE_TESTCTRL_OPTIMIZATIONS`). Pass `0` to re-enable all optimizations.
SQLITEX_EXPORT void test_control_optimizations(Database& db, uint32_t mask);

/// Query the current optimization-disable mask on `db`
/// (`SQLITE_TESTCTRL_GETOPT`).
[[nodiscard]] SQLITEX_EXPORT uint32_t
test_control_get_optimizations(Database& db);

/// Save/restore/seed SQLite's internal PRNG (`SQLITE_TESTCTRL_PRNG_*`).
SQLITEX_EXPORT void test_control_prng_save() noexcept;
SQLITEX_EXPORT void test_control_prng_restore() noexcept;
SQLITEX_EXPORT void test_control_prng_seed(int seed,
                                           Database* db = nullptr) noexcept;

/// Configure imposter-table mode on `db` (`SQLITE_TESTCTRL_IMPOSTER`).
/// `mode`: 0 = off, 1 = on (writable), 2 = on (read-only).
SQLITEX_EXPORT void test_control_imposter(Database& db, std::string_view schema,
                                          int mode, int root_page);

/// Total number of SQL keywords understood by SQLite.
SQLITEX_EXPORT int keyword_count() noexcept;

/// Return the Nth SQL keyword, or std::nullopt if out of range.
SQLITEX_EXPORT std::optional<std::string_view> keyword_name(int index) noexcept;

/// Return true if `word` is an SQLite SQL keyword.
SQLITEX_EXPORT bool keyword_check(std::string_view word) noexcept;

// ============================================================================
// URI & Filename Helpers
// ============================================================================

/// RAII wrapper for a SQLite URI filename created with
/// sqlite3_create_filename() and freed with sqlite3_free_filename().
class SQLITEX_EXPORT UriFilename {
    public:
    UriFilename() noexcept = default;

    /// Create a SQLite filename object with optional URI query parameters.
    UriFilename(std::string_view database, std::string_view journal = {},
                std::string_view wal = {},
                std::span<const std::pair<std::string_view, std::string_view>>
                    params = {});

    UriFilename(
        std::string_view database, std::string_view journal,
        std::string_view wal,
        std::initializer_list<std::pair<std::string_view, std::string_view>>
            params)
        : UriFilename(
              database, journal, wal,
              std::span<const std::pair<std::string_view, std::string_view>>(
                  params.begin(), params.size())) {
    }

    ~UriFilename();

    UriFilename(UriFilename&& other) noexcept;
    UriFilename& operator=(UriFilename&& other) noexcept;
    UriFilename(const UriFilename&) = delete;
    UriFilename& operator=(const UriFilename&) = delete;

    explicit operator bool() const noexcept {
        return filename_ != nullptr;
    }

    sqlite3_filename c_str() const noexcept {
        return filename_;
    }

    std::string_view database() const noexcept;
    std::string_view journal() const noexcept;
    std::string_view wal() const noexcept;

    std::optional<std::string_view> parameter(std::string_view name) const;
    bool boolean_parameter(std::string_view name, bool default_val) const;
    int64_t int64_parameter(std::string_view name, int64_t default_val) const;
    std::optional<std::string_view> key(int index) const noexcept;

    private:
    sqlite3_filename filename_ = nullptr;
};

/// Non-owning URI / filename query helpers operating on an existing
/// sqlite3_filename (for example from Database::db_filename() or a VFS).
SQLITEX_EXPORT std::optional<std::string_view> uri_parameter(
    sqlite3_filename filename, std::string_view param);
SQLITEX_EXPORT bool uri_boolean(sqlite3_filename filename,
                                std::string_view param, bool default_val);
SQLITEX_EXPORT int64_t uri_int64(sqlite3_filename filename,
                                 std::string_view param, int64_t default_val);
SQLITEX_EXPORT std::optional<std::string_view> uri_key(
    sqlite3_filename filename, int index) noexcept;

SQLITEX_EXPORT std::string_view filename_database(
    sqlite3_filename filename) noexcept;
SQLITEX_EXPORT std::string_view filename_journal(
    sqlite3_filename filename) noexcept;
SQLITEX_EXPORT std::string_view filename_wal(
    sqlite3_filename filename) noexcept;

/// Return the sqlite3_file* associated with a database filename passed into
/// a VFS's `xOpen` method (not a raw path string). Returns `nullptr` for
/// non-database files or unrecognized filenames.
SQLITEX_EXPORT sqlite3_file* database_file_object(
    sqlite3_filename filename) noexcept;

// ============================================================================
// VFS Registry
// ============================================================================

/// Find a registered VFS by name (empty string returns the default VFS).
SQLITEX_EXPORT sqlite3_vfs* vfs_find(std::string_view name = {});

/// Register a VFS with SQLite. Throws on error.
SQLITEX_EXPORT void vfs_register(sqlite3_vfs* vfs, bool make_default = false);

/// Unregister a VFS from SQLite. Throws on error.
SQLITEX_EXPORT void vfs_unregister(sqlite3_vfs* vfs);

// ============================================================================
// Global Auto-Extension Registry
// ============================================================================

/// Entry point signature required by sqlite3_auto_extension().
using AutoExtensionEntryPoint = void (*)();

/// Register an automatic extension loaded for every new database connection.
SQLITEX_EXPORT void auto_extension(AutoExtensionEntryPoint entry_point);

/// Cancel a previously registered automatic extension.
/// Returns true if the extension was found and removed.
SQLITEX_EXPORT bool cancel_auto_extension(
    AutoExtensionEntryPoint entry_point) noexcept;

/// Remove all registered automatic extensions.
SQLITEX_EXPORT void reset_auto_extension() noexcept;

} // namespace sqlitex
