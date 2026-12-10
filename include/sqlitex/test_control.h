#pragma once

#include "sqlitex_export.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace sqlitex {

class Database;

/// Opt-in wrappers around SQLite's internal `sqlite3_test_control()` hooks.
///
/// These functions are intended for test harnesses and diagnostics; they are
/// intentionally excluded from the umbrella `<sqlitex/sqlitex.h>` header.
namespace test_control {

/// Mode for `imposter()` (`SQLITE_TESTCTRL_IMPOSTER`).
enum class ImposterMode : int {
    Off = 0,
    Writable = 1,
    ReadOnly = 2,
};

/// Query SQLite's compiled byte-order signature (`SQLITE_TESTCTRL_BYTEORDER`).
[[nodiscard]] SQLITEX_EXPORT int byteorder() noexcept;

/// Return true if SQLite is currently initialized
/// (`SQLITE_TESTCTRL_ISINIT == SQLITE_OK`).
[[nodiscard]] SQLITEX_EXPORT bool is_initialized() noexcept;

/// Enable or disable SQLite's never-corrupt flag
/// (`SQLITE_TESTCTRL_NEVER_CORRUPT`).
SQLITEX_EXPORT void never_corrupt(bool enable);

/// Query SQLite's current pending-byte lock offset
/// (`SQLITE_TESTCTRL_PENDING_BYTE`).
[[nodiscard]] SQLITEX_EXPORT unsigned int pending_byte() noexcept;

/// Set SQLite's pending-byte lock offset (`SQLITE_TESTCTRL_PENDING_BYTE`).
/// Returns the previous offset. Throws `RangeError` if `new_offset == 0`.
SQLITEX_EXPORT unsigned int set_pending_byte(unsigned int new_offset);

/// Disable specific query optimizer flags on `db`
/// (`SQLITE_TESTCTRL_OPTIMIZATIONS`). Pass `0` to re-enable all optimizations.
/// Throws `MisuseError` if `db` is closed.
SQLITEX_EXPORT void set_optimizations(Database& db, uint64_t mask);

/// Query the current optimization-disable mask on `db`
/// (`SQLITE_TESTCTRL_GETOPT`). Throws `MisuseError` if `db` is closed.
[[nodiscard]] SQLITEX_EXPORT uint64_t optimizations(const Database& db);

/// Save/restore SQLite's internal PRNG state (`SQLITE_TESTCTRL_PRNG_SAVE` /
/// `SQLITE_TESTCTRL_PRNG_RESTORE`).
SQLITEX_EXPORT void prng_save() noexcept;
SQLITEX_EXPORT void prng_restore() noexcept;

/// Seed SQLite's internal PRNG (`SQLITE_TESTCTRL_PRNG_SEED`).
SQLITEX_EXPORT void prng_seed(int seed = 0) noexcept;

/// Seed SQLite's internal PRNG from `db`'s main schema cookie, falling back to
/// `fallback_seed` if the schema cookie is zero (`SQLITE_TESTCTRL_PRNG_SEED`).
/// Throws `MisuseError` if `db` is closed.
SQLITEX_EXPORT void prng_seed(const Database& db, int fallback_seed = 0);

/// Configure imposter-table mode on `db` (`SQLITE_TESTCTRL_IMPOSTER`).
/// Throws `MisuseError` if `db` is closed or `RangeError` if `schema` does not
/// match any attached database.
SQLITEX_EXPORT void imposter(Database& db, std::string_view schema,
                             ImposterMode mode, int root_page);

/// Expire prepared statements on `db` (`SQLITE_TESTCTRL_EXPIRE_STMTS`).
/// Pass `std::nullopt` to expire all prepared statements, or a 0-based
/// attached-database index to expire statements referencing that schema.
/// Throws `MisuseError` if `db` is closed or `RangeError` if `db_index` is out
/// of range.
SQLITEX_EXPORT void expire_stmts(Database& db,
                                 std::optional<int> db_index = std::nullopt);

/// Expire prepared statements referencing `schema` on `db`
/// (`SQLITE_TESTCTRL_EXPIRE_STMTS`). Throws `MisuseError` if `db` is closed or
/// `RangeError` if `schema` does not match any attached database.
SQLITEX_EXPORT void expire_stmts(Database& db, std::string_view schema);

/// Query the floating-point formatting digit count on `db`
/// (`SQLITE_TESTCTRL_FP_DIGITS`). Throws `MisuseError` if `db` is closed.
[[nodiscard]] SQLITEX_EXPORT int fp_digits(const Database& db);

/// Set the floating-point formatting digit count on `db`
/// (`SQLITE_TESTCTRL_FP_DIGITS`). Valid range is `[4, 23]`. Returns the
/// effective digit count. Throws `MisuseError` if `db` is closed or
/// `RangeError` if `digits` is outside `[4, 23]`.
SQLITEX_EXPORT int set_fp_digits(Database& db, int digits);

} // namespace test_control
} // namespace sqlitex
