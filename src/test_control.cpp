#include "sqlitex/test_control.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"
#include "sqlitex/sqlite.h"

#include <sqlite3.h>

#include <string>
#include <utility>

namespace sqlitex::test_control {

namespace {

sqlite3* require_open_db(const Database& db, const char* fn_name) {
    if (!db) {
        throw MisuseError(ErrorCode::Misuse,
                          std::string(fn_name) + " on closed database");
    }
    return const_cast<sqlite3*>(db.handle());
}

std::optional<int> find_db_index(const Database& db, std::string_view schema) {
    // Match SQLite's sqlite3FindDbName(): scan from highest index down to 0,
    // and treat "main" as an alias for database 0 even after MAINDBNAME rename.
    int count = 0;
    while (db.db_name(count).has_value()) {
        ++count;
    }
    for (int i = count - 1; i >= 0; --i) {
        auto name = db.db_name(i);
        if (name && sqlitex::stricmp(*name, schema) == 0) {
            return i;
        }
        if (i == 0 && sqlitex::stricmp("main", schema) == 0) {
            return 0;
        }
    }
    return std::nullopt;
}

} // anonymous namespace

int byteorder() noexcept {
    return sqlite3_test_control(SQLITE_TESTCTRL_BYTEORDER);
}

bool is_initialized() noexcept {
    return sqlite3_test_control(SQLITE_TESTCTRL_ISINIT) == SQLITE_OK;
}

void never_corrupt(bool enable) {
    int rc =
        sqlite3_test_control(SQLITE_TESTCTRL_NEVER_CORRUPT, enable ? 1 : 0);
    throw_on_error(rc, "sqlite3_test_control(NEVER_CORRUPT) failed");
}

unsigned int pending_byte() noexcept {
    return static_cast<unsigned int>(
        sqlite3_test_control(SQLITE_TESTCTRL_PENDING_BYTE, 0U));
}

unsigned int set_pending_byte(unsigned int new_offset) {
    if (new_offset == 0U) {
        throw RangeError(ErrorCode::Range,
                         "test_control::set_pending_byte(): offset must be "
                         "non-zero");
    }
    return static_cast<unsigned int>(
        sqlite3_test_control(SQLITE_TESTCTRL_PENDING_BYTE, new_offset));
}

void set_optimizations(Database& db, uint64_t mask) {
    sqlite3* h = require_open_db(db, "test_control::set_optimizations()");
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_OPTIMIZATIONS, h,
                                  static_cast<sqlite3_uint64>(mask));
    throw_on_error(rc, "sqlite3_test_control(OPTIMIZATIONS) failed");
}

uint64_t optimizations(const Database& db) {
    sqlite3* h = require_open_db(db, "test_control::optimizations()");
    sqlite3_uint64 mask = 0;
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_GETOPT, h, &mask);
    throw_on_error(rc, "sqlite3_test_control(GETOPT) failed");
    return static_cast<uint64_t>(mask);
}

void prng_save() noexcept {
    sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SAVE);
}

void prng_restore() noexcept {
    sqlite3_test_control(SQLITE_TESTCTRL_PRNG_RESTORE);
}

void prng_seed(int seed) noexcept {
    sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, seed,
                         static_cast<sqlite3*>(nullptr));
}

void prng_seed(const Database& db, int fallback_seed) {
    sqlite3* h = require_open_db(db, "test_control::prng_seed()");
    sqlite3_test_control(SQLITE_TESTCTRL_PRNG_SEED, fallback_seed, h);
}

void imposter(Database& db, std::string_view schema, ImposterMode mode,
              int root_page) {
    sqlite3* h = require_open_db(db, "test_control::imposter()");
    if (!find_db_index(db, schema).has_value()) {
        throw RangeError(ErrorCode::Range,
                         "test_control::imposter(): unknown schema");
    }
    std::string s(schema);
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_IMPOSTER, h, s.c_str(),
                                  std::to_underlying(mode), root_page);
    throw_on_error(rc, "sqlite3_test_control(IMPOSTER) failed");
}

void expire_stmts(Database& db, std::optional<int> db_index) {
    sqlite3* h = require_open_db(db, "test_control::expire_stmts()");
    int raw_index = -1;
    if (db_index.has_value()) {
        if (*db_index < 0 || !db.db_name(*db_index).has_value()) {
            throw RangeError(
                ErrorCode::Range,
                "test_control::expire_stmts(): db_index out of range");
        }
        raw_index = *db_index;
    }
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_EXPIRE_STMTS, h, raw_index);
    throw_on_error(rc, "sqlite3_test_control(EXPIRE_STMTS) failed");
}

void expire_stmts(Database& db, std::string_view schema) {
    sqlite3* h = require_open_db(db, "test_control::expire_stmts()");
    auto idx = find_db_index(db, schema);
    if (!idx.has_value()) {
        throw RangeError(ErrorCode::Range,
                         "test_control::expire_stmts(): unknown schema");
    }
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_EXPIRE_STMTS, h, *idx);
    throw_on_error(rc, "sqlite3_test_control(EXPIRE_STMTS) failed");
}

int fp_digits(const Database& db) {
    sqlite3* h = require_open_db(db, "test_control::fp_digits()");
    int out = 0;
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_FP_DIGITS, h, 0, &out);
    throw_on_error(rc, "sqlite3_test_control(FP_DIGITS) failed");
    return out;
}

int set_fp_digits(Database& db, int digits) {
    sqlite3* h = require_open_db(db, "test_control::set_fp_digits()");
    if (digits < 4 || digits > 23) {
        throw RangeError(ErrorCode::Range,
                         "test_control::set_fp_digits(): digits must be in "
                         "range [4, 23]");
    }
    int out = 0;
    int rc = sqlite3_test_control(SQLITE_TESTCTRL_FP_DIGITS, h, digits, &out);
    throw_on_error(rc, "sqlite3_test_control(FP_DIGITS) failed");
    return out;
}

} // namespace sqlitex::test_control
