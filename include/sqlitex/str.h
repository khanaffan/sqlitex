#pragma once

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"
#include "sqlitex/error.h"

namespace sqlitex {

class Database;

/// Control mode for transferring a `SqliteStr` result via
/// `sqlite3_result_str()`.
enum class StrResultMode : int {
    Copy = 0,     ///< Copy the dynamic string content; `SqliteStr` remains
                  ///< unchanged (`SQLITE_COPY`)
    Transfer = 1, ///< Transfer ownership of content and reset `SqliteStr` to
                  ///< empty (`SQLITE_XFER`)
    Finish = 2,   ///< Transfer ownership of content and free `SqliteStr`
                  ///< (`SQLITE_FINISH`)
};

/// RAII wrapper around SQLite's dynamic string builder (`sqlite3_str`).
///
/// Uses SQLite's allocator and respects either the global `SQLITE_MAX_LENGTH`
/// or a specific database connection's `SQLITE_LIMIT_LENGTH`. Can be returned
/// zero-copy from SQL functions via `FunctionContext::set_result_str()`.
class SQLITEX_EXPORT SqliteStr {
    public:
    /// Construct an empty dynamic string using global length limits.
    SqliteStr();

    /// Construct an empty dynamic string using `db`'s `SQLITE_LIMIT_LENGTH`.
    explicit SqliteStr(Database& db);

    /// Construct an empty dynamic string using a raw `sqlite3*` handle (may be
    /// `nullptr`).
    explicit SqliteStr(sqlite3* db);

    ~SqliteStr() noexcept;

    SqliteStr(const SqliteStr&) = delete;
    SqliteStr& operator=(const SqliteStr&) = delete;

    SqliteStr(SqliteStr&& other) noexcept;
    SqliteStr& operator=(SqliteStr&& other) noexcept;

    /// Append raw bytes/characters (`sqlite3_str_append`).
    SqliteStr& append(std::string_view text);

    /// Append `count` copies of character `ch` (`sqlite3_str_appendchar`).
    SqliteStr& append_char(int count, char ch);

    /// Append text formatted with SQLite's built-in printf
    /// (`sqlite3_str_vappendf`). Supports SQLite-specific conversions such as
    /// `%q`, `%Q`, `%w`, and `%z`.
    SqliteStr& append_printf(const char* fmt, ...);

    /// Append text formatted with C++23 `std::format`.
    template <typename... Args>
    SqliteStr& append_format(std::format_string<Args...> fmt, Args&&... args) {
        return append(std::format(fmt, std::forward<Args>(args)...));
    }

    /// Append `text` escaped as an SQL single-quoted string literal (`%Q`).
    SqliteStr& append_sql_quoted(std::string_view text);

    /// Append `ident` escaped as a double-quoted SQL identifier (`"%w"`).
    SqliteStr& append_sql_ident(std::string_view ident);

    /// Truncate the dynamic string to at most `max_len` bytes
    /// (`sqlite3_str_truncate`).
    SqliteStr& truncate(int max_len);

    /// Reset the dynamic string to empty and clear accumulated errors
    /// (`sqlite3_str_reset`).
    SqliteStr& reset();

    /// Current length of the dynamic string in bytes (`sqlite3_str_length`).
    [[nodiscard]] int length() const noexcept;

    /// True if the string currently has zero bytes (or has been
    /// finished/moved-from).
    [[nodiscard]] bool empty() const noexcept {
        return length() == 0;
    }

    /// Current error code (`SQLITE_OK`, `SQLITE_NOMEM`, or `SQLITE_TOOBIG`).
    [[nodiscard]] ErrorCode errcode() const noexcept;

    /// Non-owning view of the current contents (invalidated by further
    /// appends/resets/finish).
    [[nodiscard]] std::string_view view() const noexcept;

    /// Finalize the dynamic string, copy its result into a `std::string`, and
    /// free the builder. Throws `Error` if the builder accumulated
    /// `SQLITE_NOMEM` or `SQLITE_TOOBIG`.
    [[nodiscard]] std::string finish();

    /// Raw underlying `sqlite3_str*` handle (may be `nullptr` if finished or
    /// moved-from).
    [[nodiscard]] sqlite3_str* handle() noexcept {
        return str_;
    }
    [[nodiscard]] const sqlite3_str* handle() const noexcept {
        return str_;
    }

    /// Release ownership of the underlying `sqlite3_str*` handle without
    /// freeing it.
    [[nodiscard]] sqlite3_str* release() noexcept;

    /// True if this object currently holds a non-null `sqlite3_str*`.
    [[nodiscard]] explicit operator bool() const noexcept {
        return str_ != nullptr;
    }

    private:
    sqlite3_str* str_ = nullptr;
};

} // namespace sqlitex
