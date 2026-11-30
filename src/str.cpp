#include <sqlitex/database.h>
#include <sqlitex/str.h>

#include <cstdarg>
#include <sqlite3.h>
#include <utility>

namespace sqlitex {

static_assert(static_cast<int>(StrResultMode::Copy) == SQLITE_COPY);
static_assert(static_cast<int>(StrResultMode::Transfer) == SQLITE_XFER);
static_assert(static_cast<int>(StrResultMode::Finish) == SQLITE_FINISH);

SqliteStr::SqliteStr() : str_(sqlite3_str_new(nullptr)) {
}

SqliteStr::SqliteStr(Database& db) : str_(sqlite3_str_new(db.handle())) {
}

SqliteStr::SqliteStr(sqlite3* db) : str_(sqlite3_str_new(db)) {
}

SqliteStr::~SqliteStr() noexcept {
    if (str_) {
        sqlite3_str_free(str_);
    }
}

SqliteStr::SqliteStr(SqliteStr&& other) noexcept
    : str_(std::exchange(other.str_, nullptr)) {
}

SqliteStr& SqliteStr::operator=(SqliteStr&& other) noexcept {
    if (this != &other) {
        if (str_) {
            sqlite3_str_free(str_);
        }
        str_ = std::exchange(other.str_, nullptr);
    }
    return *this;
}

SqliteStr& SqliteStr::append(std::string_view text) {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    if (!text.empty()) {
        sqlite3_str_append(str_, text.data(), static_cast<int>(text.size()));
    }
    return *this;
}

SqliteStr& SqliteStr::append_char(int count, char ch) {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    if (count > 0) {
        sqlite3_str_appendchar(str_, count, ch);
    }
    return *this;
}

SqliteStr& SqliteStr::append_printf(const char* fmt, ...) {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    va_list ap;
    va_start(ap, fmt);
    sqlite3_str_vappendf(str_, fmt, ap);
    va_end(ap);
    return *this;
}

SqliteStr& SqliteStr::append_sql_quoted(std::string_view text) {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    std::string nul_terminated(text);
    sqlite3_str_appendf(str_, "%Q", nul_terminated.c_str());
    return *this;
}

SqliteStr& SqliteStr::append_sql_ident(std::string_view ident) {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    std::string nul_terminated(ident);
    sqlite3_str_appendf(str_, "\"%w\"", nul_terminated.c_str());
    return *this;
}

SqliteStr& SqliteStr::truncate(int max_len) {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    sqlite3_str_truncate(str_, max_len);
    return *this;
}

SqliteStr& SqliteStr::reset() {
    if (!str_) {
        throw MisuseError(ErrorCode::Misuse,
                          "SqliteStr has been finished or moved from");
    }
    sqlite3_str_reset(str_);
    return *this;
}

int SqliteStr::length() const noexcept {
    return str_ ? sqlite3_str_length(str_) : 0;
}

ErrorCode SqliteStr::errcode() const noexcept {
    return str_ ? map_error_code(sqlite3_str_errcode(str_)) : ErrorCode::Ok;
}

std::string_view SqliteStr::view() const noexcept {
    if (!str_) {
        return {};
    }
    const char* data = sqlite3_str_value(str_);
    int len = sqlite3_str_length(str_);
    if (!data || len <= 0) {
        return {};
    }
    return {data, static_cast<std::size_t>(len)};
}

std::string SqliteStr::finish() {
    if (!str_) {
        return {};
    }
    int err = sqlite3_str_errcode(str_);
    int len = sqlite3_str_length(str_);
    char* raw = sqlite3_str_finish(str_);
    str_ = nullptr;

    if (err != SQLITE_OK) {
        sqlite3_free(raw);
        throw_on_error(err, "sqlite3_str_finish");
    }
    if (!raw || len <= 0) {
        sqlite3_free(raw);
        return {};
    }
    std::string result(raw, static_cast<std::size_t>(len));
    sqlite3_free(raw);
    return result;
}

sqlite3_str* SqliteStr::release() noexcept {
    return std::exchange(str_, nullptr);
}

} // namespace sqlitex
