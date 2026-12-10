#include "engine.h"

#include "formatter.h"

#include <sqlitex/backup.h>
#include <sqlitex/error.h>
#include <sqlitex/prefetch.h>
#include <sqlitex/sqlite.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <atomic>
#endif

namespace sqlitex::shell {

namespace {

#ifdef _WIN32
std::atomic<bool> g_interrupted{false};
#else
volatile std::sig_atomic_t g_interrupted = 0;
#endif

std::string_view trim_view(std::string_view sv) noexcept {
    while (!sv.empty() &&
           std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::expected<std::vector<std::string>, std::string> tokenize_dot_command(
    std::string_view line) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    std::size_t const n = line.size();

    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        if (i >= n) {
            break;
        }

        std::string token;
        char const quote = line[i];
        if (quote == '"' || quote == '\'') {
            ++i;
            bool closed = false;
            while (i < n) {
                if (line[i] == '\\' && quote == '"' && i + 1 < n) {
                    token.push_back(line[i + 1]);
                    i += 2;
                    continue;
                }
                if (line[i] == quote) {
                    ++i;
                    closed = true;
                    break;
                }
                token.push_back(line[i++]);
            }
            if (!closed) {
                return std::unexpected("Unterminated quote in command");
            }
            if (i < n && !std::isspace(static_cast<unsigned char>(line[i]))) {
                return std::unexpected(
                    "Unexpected character after closing quote in command");
            }
        } else {
            while (i < n &&
                   !std::isspace(static_cast<unsigned char>(line[i]))) {
                token.push_back(line[i++]);
            }
        }
        tokens.push_back(std::move(token));
    }

    return tokens;
}

std::optional<int> parse_exit_code(std::string_view text) noexcept {
    int value = 0;
    auto const* begin = text.data();
    auto const* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

std::optional<bool> parse_on_off(std::string_view text) noexcept {
    std::string lower(text);
    for (char& ch : lower) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (lower == "on" || lower == "true" || lower == "1") {
        return true;
    }
    if (lower == "off" || lower == "false" || lower == "0") {
        return false;
    }
    return std::nullopt;
}

std::filesystem::path utf8_to_path(std::string_view utf8) {
    return std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool iequals_prefix(std::string_view candidate,
                    std::string_view prefix) noexcept {
    if (candidate.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        auto const a = std::tolower(static_cast<unsigned char>(candidate[i]));
        auto const b = std::tolower(static_cast<unsigned char>(prefix[i]));
        if (a != b) {
            return false;
        }
    }
    return true;
}

constexpr std::size_t kMaxReadDepth = 16;

constexpr auto kDotCommands = std::to_array<std::string_view>({
    ".backup",  ".bcv",     ".databases", ".dump",   ".eqp",     ".exit",
    ".explain", ".headers", ".help",      ".import", ".indexes", ".mode",
    ".once",    ".open",    ".output",    ".plan",   ".quit",    ".read",
    ".restore", ".schema",  ".tables",    ".timer",
});

struct StmtStatusSnapshot {
    int fullscan_steps = 0;
    int sorts = 0;
    int autoindex = 0;
    int vm_steps = 0;
    int filter_hit = 0;
    int filter_miss = 0;
    int mem_used = 0;
};

StmtStatusSnapshot capture_stmt_status(sqlitex::Statement& stmt) noexcept {
    StmtStatusSnapshot s;
    s.fullscan_steps = stmt.status(sqlitex::StmtStatusOp::FullscanStep);
    s.sorts = stmt.status(sqlitex::StmtStatusOp::Sort);
    s.autoindex = stmt.status(sqlitex::StmtStatusOp::AutoIndex);
    s.vm_steps = stmt.status(sqlitex::StmtStatusOp::VmStep);
    s.filter_hit = stmt.status(sqlitex::StmtStatusOp::FilterHit);
    s.filter_miss = stmt.status(sqlitex::StmtStatusOp::FilterMiss);
    s.mem_used = stmt.status(sqlitex::StmtStatusOp::MemUsed);
    return s;
}

void write_stmt_status_summary(const StmtStatusSnapshot& s,
                               std::optional<std::size_t> rows_returned,
                               double elapsed_ms, std::ostream& os) {
    os << "Stats:";
    if (rows_returned.has_value()) {
        os << " rows=" << *rows_returned << ',';
    }
    os << " fullscan_steps=" << s.fullscan_steps << ", sorts=" << s.sorts
       << ", autoindex=" << s.autoindex << ", vm_steps=" << s.vm_steps
       << ", mem_used=" << s.mem_used << "B";
    if (s.filter_hit > 0 || s.filter_miss > 0) {
        os << ", bloom_hit=" << s.filter_hit
           << ", bloom_miss=" << s.filter_miss;
    }
    std::ostringstream ts;
    ts << std::fixed << std::setprecision(3) << elapsed_ms;
    os << ", time=" << ts.str() << "ms\n";
}

std::vector<QueryPlanRow> collect_query_plan(sqlitex::Statement& stmt) {
    auto const prev_mode = stmt.explain_mode();
    std::vector<QueryPlanRow> rows;
    stmt.reset();
    stmt.set_explain(sqlitex::ExplainMode::QueryPlan);
    try {
        while (stmt.step()) {
            QueryPlanRow row;
            if (stmt.column_count() >= 4) {
                row.id = stmt.column_int(0);
                row.parent = stmt.column_int(1);
                row.detail = std::string(stmt.column_text(3));
            }
            rows.push_back(std::move(row));
        }
        stmt.reset();
        stmt.set_explain(prev_mode);
    } catch (...) {
        try {
            stmt.reset();
            stmt.set_explain(prev_mode);
        } catch (...) {
        }
        throw;
    }
    return rows;
}

constexpr std::array<std::string_view, 10> kBcvSubcommands = {
    "attach",   "detach", "init",   "open",   "poll",
    "prefetch", "revert", "status", "upload", "vtab",
};

constexpr std::array<std::string_view, 48> kSqlKeywords = {
    "ALTER", "AND",     "AS",     "ASC",       "BEGIN",    "BETWEEN",  "BY",
    "CASE",  "COMMIT",  "CREATE", "DELETE",    "DESC",     "DISTINCT", "DROP",
    "ELSE",  "END",     "EXISTS", "EXPLAIN",   "FROM",     "GROUP",    "HAVING",
    "IN",    "INDEX",   "INNER",  "INSERT",    "INTO",     "IS",       "JOIN",
    "LEFT",  "LIKE",    "LIMIT",  "NOT",       "NULL",     "OFFSET",   "ON",
    "OR",    "ORDER",   "PRAGMA", "RETURNING", "ROLLBACK", "SELECT",   "SET",
    "TABLE", "TRIGGER", "UNION",  "UPDATE",    "VALUES",   "WHERE",
};

} // namespace

void request_interrupt() noexcept {
#ifdef _WIN32
    g_interrupted.store(true, std::memory_order_relaxed);
#else
    g_interrupted = 1;
#endif
}

void clear_interrupt() noexcept {
#ifdef _WIN32
    g_interrupted.store(false, std::memory_order_relaxed);
#else
    g_interrupted = 0;
#endif
}

bool is_interrupt_requested() noexcept {
#ifdef _WIN32
    return g_interrupted.load(std::memory_order_relaxed);
#else
    return g_interrupted != 0;
#endif
}

ShellEngine::ShellEngine(sqlitex::Database& db, OutputMode mode,
                         std::ostream& out, std::ostream& err,
                         bool show_headers, bool show_timer, EqpMode eqp_mode)
    : db_(db),
      mode_(mode),
      out_(out),
      err_(err),
      show_headers_(show_headers),
      show_timer_(show_timer),
      eqp_mode_(eqp_mode) {
    attach_progress_handler();
}

ShellEngine::~ShellEngine() {
    reset_output_file();
    try {
        if (static_cast<bool>(db_)) {
            db_.set_progress_handler(0, nullptr);
        }
        // Close database before unregistering a Bcvfs instance it depends on.
        if (db_uses_bcvfs_ && static_cast<bool>(db_)) {
            db_.close();
        }
    } catch (...) {
    }
    bcvfs_.reset();
}

std::ostream& ShellEngine::active_out() noexcept {
    return output_file_ ? static_cast<std::ostream&>(*output_file_) : out_;
}

void ShellEngine::reset_output_file() noexcept {
    if (output_file_) {
        try {
            output_file_->flush();
            output_file_->close();
        } catch (...) {
        }
        output_file_.reset();
    }
    output_once_ = false;
}

void ShellEngine::finish_once_output() noexcept {
    if (output_once_) {
        reset_output_file();
    }
}

void ShellEngine::attach_progress_handler() {
    if (static_cast<bool>(db_)) {
        db_.set_progress_handler(1000,
                                 []() { return is_interrupt_requested(); });
    }
}

bool ShellEngine::execute_sql(std::string_view sql) {
    struct OnceGuard {
        ShellEngine* self;
        ~OnceGuard() {
            self->finish_once_output();
        }
    } once_guard{this};

    std::ostream& target_out = active_out();
    std::string_view remaining = sql;
    while (!remaining.empty()) {
        if (is_interrupt_requested()) {
            err_ << "Error: interrupted\n";
            return false;
        }

        std::string_view tail;
        auto const start_time = std::chrono::steady_clock::now();
        try {
            auto stmt = db_.prepare(remaining, tail);
            if (!stmt) {
                if (tail.data() == remaining.data() &&
                    tail.size() == remaining.size()) {
                    break;
                }
                remaining = tail;
                continue;
            }

            auto const stmt_explain = stmt.explain_mode();
            if (stmt_explain == sqlitex::ExplainMode::QueryPlan &&
                explain_format_ != ExplainFormat::Off) {
                std::vector<QueryPlanRow> rows;
                while (stmt.step()) {
                    QueryPlanRow row;
                    if (stmt.column_count() >= 4) {
                        row.id = stmt.column_int(0);
                        row.parent = stmt.column_int(1);
                        row.detail = std::string(stmt.column_text(3));
                    }
                    rows.push_back(std::move(row));
                }
                if (!write_query_plan_tree(rows, target_out)) {
                    err_ << "Error: failed to write output\n";
                    return false;
                }
            } else {
                if (stmt_explain == sqlitex::ExplainMode::Normal &&
                    (eqp_mode_ == EqpMode::On || eqp_mode_ == EqpMode::Full)) {
                    auto plan_rows = collect_query_plan(stmt);
                    if (!write_query_plan_tree(plan_rows, target_out)) {
                        err_ << "Error: failed to write output\n";
                        return false;
                    }
                    if (eqp_mode_ == EqpMode::Full) {
                        stmt.set_explain(sqlitex::ExplainMode::Explain);
                        if (!write_result_set(stmt, OutputMode::Table,
                                              target_out,
                                              kDefaultTableSampleRows, true)) {
                            err_ << "Error: failed to write output\n";
                            return false;
                        }
                        stmt.reset();
                        stmt.set_explain(sqlitex::ExplainMode::Normal);
                    }
                }

                OutputMode const effective_mode =
                    (stmt_explain == sqlitex::ExplainMode::Explain &&
                     explain_format_ == ExplainFormat::On)
                        ? OutputMode::Table
                        : mode_;
                if (!write_result_set(stmt, effective_mode, target_out,
                                      kDefaultTableSampleRows, show_headers_)) {
                    err_ << "Error: failed to write output\n";
                    return false;
                }

                if (stmt_explain == sqlitex::ExplainMode::Normal &&
                    eqp_mode_ == EqpMode::Stats) {
                    auto const elapsed_ms =
                        std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - start_time)
                            .count();
                    auto const scan_stats =
                        stmt.scanstatus(sqlitex::ScanStatusFlag::Complex);
                    auto const status_snap = capture_stmt_status(stmt);
                    auto const plan_rows = collect_query_plan(stmt);
                    (void)write_query_plan_tree(plan_rows, err_, scan_stats);
                    write_stmt_status_summary(status_snap, std::nullopt,
                                              elapsed_ms, err_);
                }
            }

            target_out.flush();
            if (!target_out.good()) {
                err_ << "Error: failed to flush output\n";
                return false;
            }
            if (show_timer_) {
                auto const elapsed =
                    std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - start_time)
                        .count();
                std::ostringstream ts;
                ts << "Run Time: real " << std::fixed << std::setprecision(3)
                   << elapsed << "s\n";
                err_ << ts.str();
            }
        } catch (const sqlitex::Error& e) {
            if (e.error_code() == sqlitex::ErrorCode::Interrupt) {
                err_ << "Error: interrupted\n";
            } else {
                int const offset = db_.error_offset();
                err_ << "Error: " << e.what();
                if (offset >= 0) {
                    err_ << " (at offset " << offset << ")";
                }
                err_ << '\n';
            }
            return false;
        }

        if (tail.data() == remaining.data() &&
            tail.size() == remaining.size()) {
            break;
        }
        remaining = tail;
    }

    return true;
}

bool ShellEngine::run_tables_command(std::optional<std::string_view> pattern) {
    try {
        sqlitex::Statement stmt;
        if (pattern.has_value()) {
            stmt = db_.prepare(
                "SELECT name FROM ("
                "  SELECT name FROM sqlite_schema "
                "   WHERE type IN ('table', 'view') AND name NOT LIKE "
                "'sqlite\\_%' ESCAPE '\\' "
                "  UNION ALL "
                "  SELECT name FROM sqlite_temp_schema "
                "   WHERE type IN ('table', 'view') AND name NOT LIKE "
                "'sqlite\\_%' ESCAPE '\\'"
                ") WHERE name LIKE ?1 ESCAPE '\\' ORDER BY name COLLATE "
                "NOCASE");
            stmt.bind(1, *pattern);
        } else {
            stmt = db_.prepare(
                "SELECT name FROM ("
                "  SELECT name FROM sqlite_schema "
                "   WHERE type IN ('table', 'view') AND name NOT LIKE "
                "'sqlite\\_%' ESCAPE '\\' "
                "  UNION ALL "
                "  SELECT name FROM sqlite_temp_schema "
                "   WHERE type IN ('table', 'view') AND name NOT LIKE "
                "'sqlite\\_%' ESCAPE '\\'"
                ") ORDER BY name COLLATE NOCASE");
        }

        while (stmt.step()) {
            out_ << sanitize_utf8(stmt.column_text(0)) << '\n';
            if (!out_.good()) {
                err_ << "Error: failed to write output\n";
                return false;
            }
        }
        out_.flush();
        return out_.good();
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

bool ShellEngine::run_schema_command(std::optional<std::string_view> pattern) {
    try {
        sqlitex::Statement stmt;
        if (pattern.has_value()) {
            stmt = db_.prepare(
                "SELECT sql FROM ("
                "  SELECT name, sql, rowid AS ord, 0 AS is_temp FROM "
                "sqlite_schema "
                "   WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\' "
                "  UNION ALL "
                "  SELECT name, sql, rowid AS ord, 1 AS is_temp FROM "
                "sqlite_temp_schema "
                "   WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\'"
                ") WHERE name LIKE ?1 ESCAPE '\\' ORDER BY is_temp, ord");
            stmt.bind(1, *pattern);
        } else {
            stmt = db_.prepare(
                "SELECT sql FROM ("
                "  SELECT sql, rowid AS ord, 0 AS is_temp FROM sqlite_schema "
                "   WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\' "
                "  UNION ALL "
                "  SELECT sql, rowid AS ord, 1 AS is_temp FROM "
                "sqlite_temp_schema "
                "   WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\'"
                ") ORDER BY is_temp, ord");
        }

        while (stmt.step()) {
            std::string const ddl = sanitize_utf8(stmt.column_text(0));
            out_ << ddl;
            if (!ddl.ends_with(';')) {
                out_.put(';');
            }
            out_.put('\n');
            if (!out_.good()) {
                err_ << "Error: failed to write output\n";
                return false;
            }
        }
        out_.flush();
        return out_.good();
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

bool ShellEngine::run_databases_command() {
    try {
        auto stmt = db_.prepare("PRAGMA database_list");
        if (!write_result_set(stmt, mode_, out_, kDefaultTableSampleRows,
                              show_headers_)) {
            err_ << "Error: failed to write output\n";
            return false;
        }
        out_.flush();
        return out_.good();
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

bool ShellEngine::run_indexes_command(
    std::optional<std::string_view> table_pattern) {
    try {
        sqlitex::Statement stmt;
        if (table_pattern.has_value()) {
            stmt = db_.prepare(
                "SELECT name FROM ("
                "  SELECT name, tbl_name FROM sqlite_schema "
                "   WHERE type = 'index' AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\' "
                "  UNION ALL "
                "  SELECT name, tbl_name FROM sqlite_temp_schema "
                "   WHERE type = 'index' AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\'"
                ") WHERE tbl_name LIKE ?1 ESCAPE '\\' ORDER BY name COLLATE "
                "NOCASE");
            stmt.bind(1, *table_pattern);
        } else {
            stmt = db_.prepare(
                "SELECT name FROM ("
                "  SELECT name FROM sqlite_schema "
                "   WHERE type = 'index' AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\' "
                "  UNION ALL "
                "  SELECT name FROM sqlite_temp_schema "
                "   WHERE type = 'index' AND name NOT LIKE 'sqlite\\_%' "
                "ESCAPE '\\'"
                ") ORDER BY name COLLATE NOCASE");
        }

        while (stmt.step()) {
            out_ << sanitize_utf8(stmt.column_text(0)) << '\n';
            if (!out_.good()) {
                err_ << "Error: failed to write output\n";
                return false;
            }
        }
        out_.flush();
        return out_.good();
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

bool ShellEngine::run_dump_command(
    std::optional<std::string_view> table_pattern) {
    struct OnceGuard {
        ShellEngine* self;
        ~OnceGuard() {
            self->finish_once_output();
        }
    } once_guard{this};
    std::ostream& out_ = active_out();
    try {
        out_ << "PRAGMA foreign_keys=OFF;\nBEGIN TRANSACTION;\n";
        if (!out_.good()) {
            err_ << "Error: failed to write output\n";
            return false;
        }

        sqlitex::Statement tables_stmt;
        if (table_pattern.has_value()) {
            tables_stmt = db_.prepare(
                "SELECT name, sql FROM sqlite_schema "
                "WHERE type = 'table' AND sql IS NOT NULL "
                "  AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                "  AND name LIKE ?1 ESCAPE '\\' "
                "ORDER BY rowid");
            tables_stmt.bind(1, *table_pattern);
        } else {
            tables_stmt = db_.prepare(
                "SELECT name, sql FROM sqlite_schema "
                "WHERE type = 'table' AND sql IS NOT NULL "
                "  AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                "ORDER BY rowid");
        }

        struct TableInfo {
            std::string name;
            std::string ddl;
        };
        std::vector<TableInfo> tables;
        while (tables_stmt.step()) {
            tables.push_back({std::string(tables_stmt.column_text(0)),
                              std::string(tables_stmt.column_text(1))});
        }

        for (const auto& t : tables) {
            out_ << sanitize_utf8(t.ddl);
            if (!t.ddl.ends_with(';')) {
                out_.put(';');
            }
            out_.put('\n');

            std::string const quoted_name = quote_sql_identifier(t.name);
            auto rows_stmt = db_.prepare("SELECT * FROM " + quoted_name);
            int const cols = rows_stmt.column_count();
            while (rows_stmt.step()) {
                if (is_interrupt_requested()) {
                    err_ << "Error: interrupted\n";
                    return false;
                }
                out_ << "INSERT INTO " << quoted_name << " VALUES(";
                for (int i = 0; i < cols; ++i) {
                    if (i > 0) {
                        out_.put(',');
                    }
                    out_ << format_sql_literal(rows_stmt, i);
                }
                out_ << ");\n";
                if (!out_.good()) {
                    err_ << "Error: failed to write output\n";
                    return false;
                }
            }
        }

        sqlitex::Statement others_stmt;
        if (table_pattern.has_value()) {
            others_stmt = db_.prepare(
                "SELECT sql FROM sqlite_schema "
                "WHERE type IN ('index', 'trigger', 'view') AND sql IS NOT "
                "NULL "
                "  AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                "  AND tbl_name LIKE ?1 ESCAPE '\\' "
                "ORDER BY rowid");
            others_stmt.bind(1, *table_pattern);
        } else {
            others_stmt = db_.prepare(
                "SELECT sql FROM sqlite_schema "
                "WHERE type IN ('index', 'trigger', 'view') AND sql IS NOT "
                "NULL "
                "  AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                "ORDER BY rowid");
        }
        while (others_stmt.step()) {
            std::string const ddl = sanitize_utf8(others_stmt.column_text(0));
            out_ << ddl;
            if (!ddl.ends_with(';')) {
                out_.put(';');
            }
            out_.put('\n');
        }

        out_ << "COMMIT;\n";
        out_.flush();
        return out_.good();
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

bool ShellEngine::run_import_command(std::string_view file_path,
                                     std::string_view table_name) {
    if (table_name.empty()) {
        err_ << "Error: table name cannot be empty\n";
        return false;
    }

    std::ifstream in(utf8_to_path(file_path), std::ios::binary);
    if (!in) {
        err_ << "Error: cannot open CSV file '" << file_path << "'\n";
        return false;
    }

    try {
        // Check whether target table already exists.
        bool table_exists = false;
        std::size_t expected_cols = 0;
        {
            auto check = db_.prepare(
                "SELECT 1 FROM sqlite_schema WHERE type = 'table' AND name = "
                "?1 "
                "UNION ALL "
                "SELECT 1 FROM sqlite_temp_schema WHERE type = 'table' AND "
                "name = ?1 LIMIT 1");
            check.bind(1, table_name);
            table_exists = check.step();
        }

        std::string const quoted_table = quote_sql_identifier(table_name);
        std::vector<std::string> first_row;
        std::string csv_err;
        if (!read_csv_row(in, first_row, csv_err)) {
            if (!csv_err.empty()) {
                err_ << "Error: " << csv_err << '\n';
                return false;
            }
            err_ << "Error: CSV file '" << file_path << "' is empty\n";
            return false;
        }
        if (first_row.empty()) {
            err_ << "Error: CSV header/row has zero columns\n";
            return false;
        }

        sqlitex::Database::Transaction tx(db_);

        bool insert_first_row = false;
        if (!table_exists) {
            std::string create_sql = "CREATE TABLE " + quoted_table + " (";
            for (std::size_t i = 0; i < first_row.size(); ++i) {
                if (i > 0) {
                    create_sql += ", ";
                }
                std::string col_name = first_row[i].empty()
                                           ? ("col" + std::to_string(i + 1))
                                           : first_row[i];
                create_sql += quote_sql_identifier(col_name) + " TEXT";
            }
            create_sql += ")";
            db_.execute(create_sql);
            expected_cols = first_row.size();
        } else {
            auto info = db_.prepare("PRAGMA table_info(" + quoted_table + ")");
            while (info.step()) {
                ++expected_cols;
            }
            if (expected_cols == 0) {
                err_ << "Error: could not inspect columns of table '"
                     << table_name << "'\n";
                return false;
            }
            insert_first_row = true;
        }

        std::string insert_sql = "INSERT INTO " + quoted_table + " VALUES (";
        for (std::size_t i = 0; i < expected_cols; ++i) {
            if (i > 0) {
                insert_sql += ", ";
            }
            insert_sql.push_back('?');
        }
        insert_sql.push_back(')');
        auto insert_stmt = db_.prepare(insert_sql);

        std::size_t line_no = 1;
        auto insert_row = [&](const std::vector<std::string>& row) -> bool {
            if (row.size() != expected_cols) {
                err_ << "Error: CSV row " << line_no << " has " << row.size()
                     << " columns, expected " << expected_cols << '\n';
                return false;
            }
            insert_stmt.reset();
            for (std::size_t i = 0; i < expected_cols; ++i) {
                insert_stmt.bind(static_cast<int>(i + 1), row[i]);
            }
            (void)insert_stmt.step();
            return true;
        };

        if (insert_first_row) {
            if (!insert_row(first_row)) {
                return false;
            }
        }

        std::vector<std::string> row;
        while (read_csv_row(in, row, csv_err)) {
            ++line_no;
            if (is_interrupt_requested()) {
                err_ << "Error: interrupted\n";
                return false;
            }
            if (!insert_row(row)) {
                return false;
            }
        }
        if (!csv_err.empty()) {
            err_ << "Error: CSV row " << (line_no + 1) << ": " << csv_err
                 << '\n';
            return false;
        }

        tx.commit();
        return true;
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

bool ShellEngine::run_open_command(std::span<const std::string> args) {
    bool readonly = false;
    std::string vfs_name;
    std::string path = ":memory:";
    bool saw_path = false;

    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--readonly") {
            readonly = true;
        } else if (args[i] == "--vfs") {
            if (i + 1 >= args.size()) {
                err_ << "Error: --vfs requires a VFS name\n";
                return false;
            }
            vfs_name = args[++i];
        } else if (args[i].starts_with('-')) {
            err_ << "Error: unknown .open option '" << args[i] << "'\n";
            return false;
        } else if (!saw_path) {
            path = args[i];
            saw_path = true;
        } else {
            err_ << "Error: usage: .open [--readonly] [--vfs <name>] [path]\n";
            return false;
        }
    }

    try {
        sqlitex::OpenFlags const flags =
            readonly
                ? sqlitex::OpenFlag::ReadOnly
                : (sqlitex::OpenFlag::ReadWrite | sqlitex::OpenFlag::Create);
        sqlitex::Database new_db =
            vfs_name.empty() ? sqlitex::Database(path, flags)
                             : sqlitex::Database(path, flags, vfs_name);
        if (static_cast<bool>(db_)) {
            db_.set_progress_handler(0, nullptr);
        }
        db_ = std::move(new_db);
        db_uses_bcvfs_ =
            bcvfs_ && !vfs_name.empty() && vfs_name == bcvfs_->vfs_name();
        attach_progress_handler();
        return true;
    } catch (const sqlitex::Error& e) {
        err_ << "Error: cannot open database '" << path << "': " << e.what()
             << '\n';
        return false;
    }
}

DotCommandResult ShellEngine::run_read_command(std::string_view file_path) {
    if (read_depth_ >= kMaxReadDepth) {
        err_ << "Error: .read nesting limit (" << kMaxReadDepth
             << ") exceeded\n";
        return {DotCommandStatus::Error, 1};
    }

    std::ifstream in(utf8_to_path(file_path));
    if (!in) {
        err_ << "Error: cannot open script file '" << file_path << "'\n";
        return {DotCommandStatus::Error, 1};
    }

    struct DepthGuard {
        std::size_t& depth;
        explicit DepthGuard(std::size_t& d) noexcept : depth(d) {
            ++depth;
        }
        ~DepthGuard() {
            --depth;
        }
    } const guard(read_depth_);

    return run_stream_internal(in);
}

bool ShellEngine::run_bcv_command(std::span<const std::string> args) {
    if (args.empty() || args[0] == "help") {
        out_ << "CloudSQLite (bcVFS) commands:\n"
             << "  .bcv status\n"
             << "  .bcv init <cache_dir> [vfs_name]\n"
             << "  .bcv attach <storage> <account> <container> <alias> "
                "[--secure] [--if-not-exists]\n"
             << "  .bcv detach <alias>\n"
             << "  .bcv poll <container>\n"
             << "  .bcv upload <container>\n"
             << "  .bcv revert <container>\n"
             << "  .bcv prefetch <container> <db_name> [max_req] "
                "[timeout_ms]\n"
             << "  .bcv open <alias/db> [--readonly]\n"
             << "  .bcv vtab\n";
        out_.flush();
        return out_.good();
    }

    std::string_view const sub = args[0];

#ifndef SQLITEX_HAS_BCVFS
    if (sub == "status") {
        out_ << "bcVFS support: disabled (rebuild with -DSQLITEX_BCVFS=ON)\n";
        out_.flush();
        return out_.good();
    }
    err_ << "Error: bcVFS support is not enabled in this build (rebuild with "
            "-DSQLITEX_BCVFS=ON)\n";
    return false;
#else
    if (sub == "status") {
        out_ << "bcVFS support: enabled\n";
        if (bcvfs_ && static_cast<bool>(*bcvfs_)) {
            out_ << "  vfs_name:  " << bcvfs_->vfs_name() << '\n'
                 << "  cache_dir: " << bcvfs_cache_dir_ << '\n'
                 << "  daemon:    " << (bcvfs_->is_daemon() ? "yes" : "no")
                 << '\n';
        } else {
            out_
                << "  active:    no (run '.bcv init <cache_dir> [vfs_name]')\n";
        }
        out_.flush();
        return out_.good();
    }

    try {
        if (sub == "init") {
            if (args.size() < 2 || args.size() > 3) {
                err_ << "Error: usage: .bcv init <cache_dir> [vfs_name]\n";
                return false;
            }
            std::string const cache_dir = args[1];
            std::string const vfs_name =
                (args.size() == 3) ? args[2] : std::string("bcvfs");

            // If current DB uses the previous Bcvfs instance, switch back to
            // :memory: before replacing it.
            if (db_uses_bcvfs_) {
                if (static_cast<bool>(db_)) {
                    db_.set_progress_handler(0, nullptr);
                    db_.close();
                }
                db_ = sqlitex::Database(":memory:");
                db_uses_bcvfs_ = false;
                attach_progress_handler();
            }

            auto next = std::make_unique<sqlitex::Bcvfs>(cache_dir, vfs_name);
            if (const char* env_token = std::getenv("SQLITEX_BCV_AUTH");
                env_token != nullptr && env_token[0] != '\0') {
                std::string token(env_token);
                next->set_auth_callback(
                    [token](std::string_view, std::string_view,
                            std::string_view, std::string& out_token) {
                        out_token = token;
                        return true;
                    });
            }
            bcvfs_ = std::move(next);
            bcvfs_cache_dir_ = cache_dir;
            return true;
        }

        if (!bcvfs_ || !static_cast<bool>(*bcvfs_)) {
            err_ << "Error: bcVFS not initialized (run '.bcv init <cache_dir> "
                    "[vfs_name]' first)\n";
            return false;
        }

        if (sub == "attach") {
            if (args.size() < 5) {
                err_ << "Error: usage: .bcv attach <storage> <account> "
                        "<container> <alias> [--secure] [--if-not-exists]\n";
                return false;
            }
            sqlitex::BcvfsAttachFlags flags = sqlitex::BcvfsAttachFlag::None;
            for (std::size_t i = 5; i < args.size(); ++i) {
                if (args[i] == "--secure") {
                    flags |= sqlitex::BcvfsAttachFlag::Secure;
                } else if (args[i] == "--if-not-exists") {
                    flags |= sqlitex::BcvfsAttachFlag::IfNotExists;
                } else {
                    err_ << "Error: unknown .bcv attach option '" << args[i]
                         << "'\n";
                    return false;
                }
            }
            bcvfs_->attach(args[1], args[2], args[3], args[4], flags);
            return true;
        }

        if (sub == "detach") {
            if (args.size() != 2) {
                err_ << "Error: usage: .bcv detach <alias>\n";
                return false;
            }
            bcvfs_->detach(args[1]);
            return true;
        }

        if (sub == "poll") {
            if (args.size() != 2) {
                err_ << "Error: usage: .bcv poll <container>\n";
                return false;
            }
            bool const changed = bcvfs_->poll(args[1]);
            out_ << (changed ? "updated\n" : "up-to-date\n");
            out_.flush();
            return out_.good();
        }

        if (sub == "upload") {
            if (args.size() != 2) {
                err_ << "Error: usage: .bcv upload <container>\n";
                return false;
            }
            (void)bcvfs_->upload(args[1]);
            out_ << "uploaded\n";
            out_.flush();
            return out_.good();
        }

        if (sub == "revert") {
            if (args.size() != 2) {
                err_ << "Error: usage: .bcv revert <container>\n";
                return false;
            }
            bcvfs_->revert(args[1]);
            out_ << "reverted\n";
            out_.flush();
            return out_.good();
        }

        if (sub == "prefetch") {
            if (args.size() < 3 || args.size() > 5) {
                err_ << "Error: usage: .bcv prefetch <container> <db_name> "
                        "[max_req] [timeout_ms]\n";
                return false;
            }
            int max_req = 4;
            int timeout_ms = 500;
            if (args.size() >= 4) {
                auto parsed = parse_exit_code(args[3]);
                if (!parsed || *parsed <= 0) {
                    err_ << "Error: invalid max_req '" << args[3] << "'\n";
                    return false;
                }
                max_req = *parsed;
            }
            if (args.size() >= 5) {
                auto parsed = parse_exit_code(args[4]);
                if (!parsed || *parsed <= 0) {
                    err_ << "Error: invalid timeout_ms '" << args[4] << "'\n";
                    return false;
                }
                timeout_ms = *parsed;
            }
            auto pf = bcvfs_->prefetch(args[1], args[2]);
            while (!pf.step(max_req, std::chrono::milliseconds(timeout_ms))) {
                if (is_interrupt_requested()) {
                    err_ << "Error: interrupted\n";
                    return false;
                }
            }
            if (pf.status() == sqlitex::PrefetchStatus::Error) {
                err_ << "Error: prefetch failed: " << pf.error_message()
                     << '\n';
                return false;
            }
            out_ << "prefetch complete\n";
            out_.flush();
            return out_.good();
        }

        if (sub == "open") {
            if (args.size() < 2 || args.size() > 3) {
                err_ << "Error: usage: .bcv open <alias/db> [--readonly]\n";
                return false;
            }
            bool readonly = false;
            if (args.size() == 3) {
                if (args[2] == "--readonly") {
                    readonly = true;
                } else {
                    err_ << "Error: unknown .bcv open option '" << args[2]
                         << "'\n";
                    return false;
                }
            }
            std::vector<std::string> open_args;
            if (readonly) {
                open_args.emplace_back("--readonly");
            }
            open_args.emplace_back("--vfs");
            open_args.push_back(bcvfs_->vfs_name());
            open_args.push_back(args[1]);
            if (!run_open_command(open_args)) {
                return false;
            }
            bcvfs_->register_vtab(db_);
            return true;
        }

        if (sub == "vtab") {
            if (args.size() != 1) {
                err_ << "Error: .bcv vtab takes no arguments\n";
                return false;
            }
            bcvfs_->register_vtab(db_);
            return true;
        }

        err_ << "Error: unknown .bcv subcommand '" << sub
             << "'. Run '.bcv help' for usage.\n";
        return false;
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
#endif
}

bool ShellEngine::run_plan_command(std::string_view rest) {
    struct OnceGuard {
        ShellEngine* self;
        ~OnceGuard() {
            self->finish_once_output();
        }
    } once_guard{this};

    std::string_view sql = trim_view(rest);
    bool analyze = false;
    if (sql.starts_with("--analyze")) {
        if (sql.size() == 9 ||
            std::isspace(static_cast<unsigned char>(sql[9]))) {
            analyze = true;
            sql = trim_view(sql.substr(9));
        }
    } else if (sql.starts_with("-a")) {
        if (sql.size() == 2 ||
            std::isspace(static_cast<unsigned char>(sql[2]))) {
            analyze = true;
            sql = trim_view(sql.substr(2));
        }
    }

    if (sql.empty()) {
        err_ << "Error: usage: .plan [--analyze] <SQL>\n";
        return false;
    }

    std::ostream& target_out = active_out();
    try {
        std::string_view tail;
        auto stmt = db_.prepare(sql, tail);
        if (!stmt) {
            err_ << "Error: no SQL statement to plan\n";
            return false;
        }

        if (!analyze) {
            auto const plan_rows = collect_query_plan(stmt);
            if (!write_query_plan_tree(plan_rows, target_out)) {
                err_ << "Error: failed to write output\n";
                return false;
            }
            target_out.flush();
            return target_out.good();
        }

        auto const start_time = std::chrono::steady_clock::now();
        std::size_t rows_returned = 0;
        while (stmt.step()) {
            ++rows_returned;
        }
        auto const elapsed_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start_time)
                .count();
        auto const scan_stats =
            stmt.scanstatus(sqlitex::ScanStatusFlag::Complex);
        auto const status_snap = capture_stmt_status(stmt);
        auto const plan_rows = collect_query_plan(stmt);

        if (!write_query_plan_tree(plan_rows, target_out, scan_stats)) {
            err_ << "Error: failed to write output\n";
            return false;
        }
        write_stmt_status_summary(status_snap, rows_returned, elapsed_ms,
                                  target_out);
        target_out.flush();
        return target_out.good();
    } catch (const sqlitex::Error& e) {
        if (e.error_code() == sqlitex::ErrorCode::Interrupt) {
            err_ << "Error: interrupted\n";
        } else {
            err_ << "Error: " << e.what() << '\n';
        }
        return false;
    }
}

bool ShellEngine::run_output_command(std::optional<std::string_view> path,
                                     bool once) {
    if (!path.has_value() || *path == "stdout") {
        if (once) {
            err_ << "Error: usage: .once <file>\n";
            return false;
        }
        reset_output_file();
        return true;
    }

    auto file = std::make_unique<std::ofstream>(
        utf8_to_path(*path), std::ios::binary | std::ios::trunc);
    if (!file->is_open()) {
        err_ << "Error: cannot open output file '" << *path << "'\n";
        return false;
    }

    reset_output_file();
    output_file_ = std::move(file);
    output_once_ = once;
    return true;
}

bool ShellEngine::run_backup_command(std::string_view file_path, bool restore) {
    try {
        sqlitex::OpenFlags const flags =
            restore
                ? sqlitex::OpenFlags{sqlitex::OpenFlag::ReadOnly}
                : (sqlitex::OpenFlag::ReadWrite | sqlitex::OpenFlag::Create);
        sqlitex::Database other(std::string(file_path), flags);
        sqlitex::Backup backup =
            restore ? sqlitex::Backup(db_, other) : sqlitex::Backup(other, db_);

        for (;;) {
            if (is_interrupt_requested()) {
                err_ << "Error: interrupted\n";
                return false;
            }
            auto const step_res = backup.step_nonblocking(100);
            if (step_res == sqlitex::BackupStepResult::Done) {
                break;
            }
            if (step_res == sqlitex::BackupStepResult::Busy ||
                step_res == sqlitex::BackupStepResult::Locked) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }
        backup.finish();
        return true;
    } catch (const sqlitex::Error& e) {
        err_ << "Error: " << e.what() << '\n';
        return false;
    }
}

std::vector<std::string> ShellEngine::complete_input(std::string_view line,
                                                     std::size_t cursor) {
    cursor = std::min(cursor, line.size());
    std::string_view const before = line.substr(0, cursor);

    // Find start of current token.
    std::size_t token_start = before.size();
    while (token_start > 0) {
        char const c = before[token_start - 1];
        if (std::isspace(static_cast<unsigned char>(c)) || c == ',' ||
            c == '(' || c == ')' || c == ';') {
            break;
        }
        --token_start;
    }
    std::string_view const prefix = before.substr(token_start);
    std::string_view const leading = trim_view(before.substr(0, token_start));

    std::set<std::string> matches;

    // 1. Dot-command completion at start of line.
    if (leading.empty() && prefix.starts_with('.')) {
        for (std::string_view cmd : kDotCommands) {
            if (iequals_prefix(cmd, prefix)) {
                matches.emplace(cmd);
            }
        }
        return {matches.begin(), matches.end()};
    }

    // 2. Dot-command argument completion.
    if (leading == ".mode") {
        for (std::string_view m : {"table", "csv", "json"}) {
            if (iequals_prefix(m, prefix)) {
                matches.emplace(m);
            }
        }
        return {matches.begin(), matches.end()};
    }
    if (leading == ".headers" || leading == ".timer") {
        for (std::string_view v : {"on", "off"}) {
            if (iequals_prefix(v, prefix)) {
                matches.emplace(v);
            }
        }
        return {matches.begin(), matches.end()};
    }
    if (leading == ".eqp") {
        for (std::string_view v : {"off", "on", "full", "stats"}) {
            if (iequals_prefix(v, prefix)) {
                matches.emplace(v);
            }
        }
        return {matches.begin(), matches.end()};
    }
    if (leading == ".explain") {
        for (std::string_view v : {"auto", "on", "off"}) {
            if (iequals_prefix(v, prefix)) {
                matches.emplace(v);
            }
        }
        return {matches.begin(), matches.end()};
    }
    if (leading == ".bcv") {
        for (std::string_view sub : kBcvSubcommands) {
            if (iequals_prefix(sub, prefix)) {
                matches.emplace(sub);
            }
        }
        return {matches.begin(), matches.end()};
    }

    // 3. SQL keyword + live schema (tables, views, columns) completion.
    if (prefix.empty()) {
        return {};
    }

    for (std::string_view kw : kSqlKeywords) {
        if (iequals_prefix(kw, prefix)) {
            matches.emplace(kw);
        }
    }

    try {
        if (static_cast<bool>(db_)) {
            std::vector<std::string> tables;
            auto stmt = db_.prepare(
                "SELECT name FROM sqlite_schema "
                "WHERE type IN ('table', 'view') AND name NOT LIKE "
                "'sqlite\\_%' ESCAPE '\\' "
                "UNION ALL "
                "SELECT name FROM sqlite_temp_schema "
                "WHERE type IN ('table', 'view') AND name NOT LIKE "
                "'sqlite\\_%' ESCAPE '\\'");
            while (stmt.step()) {
                std::string name(stmt.column_text(0));
                if (iequals_prefix(name, prefix)) {
                    matches.insert(name);
                }
                tables.push_back(std::move(name));
            }
            for (const auto& t : tables) {
                auto cols = db_.prepare("PRAGMA table_info(" +
                                        quote_sql_identifier(t) + ")");
                while (cols.step()) {
                    std::string_view const col_name = cols.column_text(1);
                    if (iequals_prefix(col_name, prefix)) {
                        matches.emplace(col_name);
                    }
                }
            }
        }
    } catch (...) {
        // Best-effort completion; never fail editing on schema errors.
    }

    return {matches.begin(), matches.end()};
}

std::string ShellEngine::dot_help_text() {
    std::ostringstream oss;
    oss << "Commands:\n"
        << "  .help                   Show this help message\n"
        << "  .mode [table|csv|json]  Show or set output mode\n"
        << "  .headers [on|off]       Show or set header display for "
           "table/csv\n"
        << "  .timer [on|off]         Show or set query execution timer\n"
        << "  .eqp [off|on|full|stats]\n"
        << "                          Show or set automatic execution plan "
           "mode\n"
        << "  .explain [auto|on|off]  Show or set EXPLAIN / QUERY PLAN "
           "formatting\n"
        << "  .plan [--analyze] <SQL> Show QUERY PLAN tree (with --analyze "
           "runtime stats)\n"
        << "  .output [file|stdout]   Redirect query output to a file or "
           "stdout\n"
        << "  .once <file>            Redirect next command/query output to a "
           "file\n"
        << "  .backup <file>          Save online backup of current database "
           "to file\n"
        << "  .restore <file>         Restore current database from backup "
           "file\n"
        << "  .open [--readonly] [--vfs <name>] [path]\n"
        << "                          Close current database and open another\n"
        << "  .read <file>            Execute SQL and dot-commands from a "
           "file\n"
        << "  .databases              List attached databases\n"
        << "  .tables [pattern]       List tables and views (optional LIKE "
           "pattern)\n"
        << "  .indexes [table]        List indexes (optionally for one table)\n"
        << "  .schema [pattern]       Show CREATE statements (optional LIKE "
           "pattern)\n"
        << "  .dump [table]           Dump database or table as SQL script\n"
        << "  .import <file> <table>  Import RFC 4180 CSV file into a table\n"
        << "  .bcv <subcommand> ...   CloudSQLite (bcVFS) management commands\n"
        << "  .quit [code]            Exit the shell (alias: .exit)\n";
    return oss.str();
}

DotCommandResult ShellEngine::execute_dot_command(std::string_view line) {
    // Handle `.plan` before dot-command tokenization so SQL quotes are
    // preserved verbatim.
    {
        std::string_view const trimmed = trim_view(line);
        if (trimmed == ".plan" ||
            (trimmed.starts_with(".plan") && trimmed.size() > 5 &&
             std::isspace(static_cast<unsigned char>(trimmed[5])))) {
            std::string_view const rest =
                trimmed.size() > 5 ? trimmed.substr(5) : std::string_view{};
            return {run_plan_command(rest) ? DotCommandStatus::Ok
                                           : DotCommandStatus::Error,
                    1};
        }
    }

    auto parsed = tokenize_dot_command(line);
    if (!parsed) {
        err_ << "Error: " << parsed.error() << '\n';
        return {DotCommandStatus::Error, 1};
    }

    const auto& tokens = *parsed;
    if (tokens.empty()) {
        return {DotCommandStatus::Ok, 0};
    }

    std::string_view const cmd = tokens[0];
    if (cmd == ".help") {
        if (tokens.size() > 1) {
            err_ << "Error: .help takes no arguments\n";
            return {DotCommandStatus::Error, 1};
        }
        out_ << dot_help_text();
        out_.flush();
        if (!out_.good()) {
            err_ << "Error: failed to write output\n";
            return {DotCommandStatus::Error, 1};
        }
        return {DotCommandStatus::Ok, 0};
    }

    if (cmd == ".quit" || cmd == ".exit") {
        if (tokens.size() > 2) {
            err_ << "Error: " << cmd
                 << " accepts at most one integer exit code\n";
            return {DotCommandStatus::Error, 1};
        }
        int code = 0;
        if (tokens.size() == 2) {
            auto parsed_code = parse_exit_code(tokens[1]);
            if (!parsed_code) {
                err_ << "Error: invalid exit code '" << tokens[1] << "'\n";
                return {DotCommandStatus::Error, 1};
            }
            code = *parsed_code;
        }
        return {DotCommandStatus::Exit, code};
    }

    if (cmd == ".mode") {
        if (tokens.size() == 1) {
            out_ << output_mode_name(mode_) << '\n';
            out_.flush();
            if (!out_.good()) {
                err_ << "Error: failed to write output\n";
                return {DotCommandStatus::Error, 1};
            }
            return {DotCommandStatus::Ok, 0};
        }
        if (tokens.size() > 2) {
            err_ << "Error: usage: .mode [table|csv|json]\n";
            return {DotCommandStatus::Error, 1};
        }
        auto parsed_mode = parse_output_mode(tokens[1]);
        if (!parsed_mode) {
            err_ << "Error: invalid mode '" << tokens[1]
                 << "' (expected table, csv, or json)\n";
            return {DotCommandStatus::Error, 1};
        }
        mode_ = *parsed_mode;
        return {DotCommandStatus::Ok, 0};
    }

    if (cmd == ".tables") {
        if (tokens.size() > 2) {
            err_ << "Error: usage: .tables [pattern]\n";
            return {DotCommandStatus::Error, 1};
        }
        std::optional<std::string_view> pat;
        if (tokens.size() == 2) {
            pat = tokens[1];
        }
        return {run_tables_command(pat) ? DotCommandStatus::Ok
                                        : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".schema") {
        if (tokens.size() > 2) {
            err_ << "Error: usage: .schema [pattern]\n";
            return {DotCommandStatus::Error, 1};
        }
        std::optional<std::string_view> pat;
        if (tokens.size() == 2) {
            pat = tokens[1];
        }
        return {run_schema_command(pat) ? DotCommandStatus::Ok
                                        : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".headers") {
        if (tokens.size() == 1) {
            out_ << (show_headers_ ? "on\n" : "off\n");
            out_.flush();
            return {
                out_.good() ? DotCommandStatus::Ok : DotCommandStatus::Error,
                1};
        }
        if (tokens.size() > 2) {
            err_ << "Error: usage: .headers [on|off]\n";
            return {DotCommandStatus::Error, 1};
        }
        auto parsed_bool = parse_on_off(tokens[1]);
        if (!parsed_bool) {
            err_ << "Error: invalid .headers value '" << tokens[1]
                 << "' (expected on or off)\n";
            return {DotCommandStatus::Error, 1};
        }
        show_headers_ = *parsed_bool;
        return {DotCommandStatus::Ok, 0};
    }

    if (cmd == ".timer") {
        if (tokens.size() == 1) {
            out_ << (show_timer_ ? "on\n" : "off\n");
            out_.flush();
            return {
                out_.good() ? DotCommandStatus::Ok : DotCommandStatus::Error,
                1};
        }
        if (tokens.size() > 2) {
            err_ << "Error: usage: .timer [on|off]\n";
            return {DotCommandStatus::Error, 1};
        }
        auto parsed_bool = parse_on_off(tokens[1]);
        if (!parsed_bool) {
            err_ << "Error: invalid .timer value '" << tokens[1]
                 << "' (expected on or off)\n";
            return {DotCommandStatus::Error, 1};
        }
        show_timer_ = *parsed_bool;
        return {DotCommandStatus::Ok, 0};
    }

    if (cmd == ".databases") {
        if (tokens.size() > 1) {
            err_ << "Error: .databases takes no arguments\n";
            return {DotCommandStatus::Error, 1};
        }
        return {run_databases_command() ? DotCommandStatus::Ok
                                        : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".indexes") {
        if (tokens.size() > 2) {
            err_ << "Error: usage: .indexes [table]\n";
            return {DotCommandStatus::Error, 1};
        }
        std::optional<std::string_view> pat;
        if (tokens.size() == 2) {
            pat = tokens[1];
        }
        return {run_indexes_command(pat) ? DotCommandStatus::Ok
                                         : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".dump") {
        if (tokens.size() > 2) {
            err_ << "Error: usage: .dump [table]\n";
            return {DotCommandStatus::Error, 1};
        }
        std::optional<std::string_view> pat;
        if (tokens.size() == 2) {
            pat = tokens[1];
        }
        return {run_dump_command(pat) ? DotCommandStatus::Ok
                                      : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".import") {
        if (tokens.size() != 3) {
            err_ << "Error: usage: .import <file> <table>\n";
            return {DotCommandStatus::Error, 1};
        }
        return {run_import_command(tokens[1], tokens[2])
                    ? DotCommandStatus::Ok
                    : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".open") {
        std::span<const std::string> const open_args(tokens.data() + 1,
                                                     tokens.size() - 1);
        return {run_open_command(open_args) ? DotCommandStatus::Ok
                                            : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".read") {
        if (tokens.size() != 2) {
            err_ << "Error: usage: .read <file>\n";
            return {DotCommandStatus::Error, 1};
        }
        return run_read_command(tokens[1]);
    }

    if (cmd == ".bcv") {
        std::span<const std::string> const bcv_args(tokens.data() + 1,
                                                    tokens.size() - 1);
        return {run_bcv_command(bcv_args) ? DotCommandStatus::Ok
                                          : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".eqp") {
        if (tokens.size() == 1) {
            out_ << eqp_mode_name(eqp_mode_) << '\n';
            out_.flush();
            return {
                out_.good() ? DotCommandStatus::Ok : DotCommandStatus::Error,
                1};
        }
        if (tokens.size() > 2) {
            err_ << "Error: usage: .eqp [off|on|full|stats]\n";
            return {DotCommandStatus::Error, 1};
        }
        auto parsed_eqp = parse_eqp_mode(tokens[1]);
        if (!parsed_eqp) {
            err_ << "Error: invalid .eqp value '" << tokens[1]
                 << "' (expected off, on, full, or stats)\n";
            return {DotCommandStatus::Error, 1};
        }
        eqp_mode_ = *parsed_eqp;
        return {DotCommandStatus::Ok, 0};
    }

    if (cmd == ".explain") {
        if (tokens.size() == 1) {
            out_ << explain_format_name(explain_format_) << '\n';
            out_.flush();
            return {
                out_.good() ? DotCommandStatus::Ok : DotCommandStatus::Error,
                1};
        }
        if (tokens.size() > 2) {
            err_ << "Error: usage: .explain [auto|on|off]\n";
            return {DotCommandStatus::Error, 1};
        }
        auto parsed_fmt = parse_explain_format(tokens[1]);
        if (!parsed_fmt) {
            err_ << "Error: invalid .explain value '" << tokens[1]
                 << "' (expected auto, on, or off)\n";
            return {DotCommandStatus::Error, 1};
        }
        explain_format_ = *parsed_fmt;
        return {DotCommandStatus::Ok, 0};
    }

    if (cmd == ".output") {
        if (tokens.size() > 2) {
            err_ << "Error: usage: .output [file|stdout]\n";
            return {DotCommandStatus::Error, 1};
        }
        std::optional<std::string_view> target;
        if (tokens.size() == 2) {
            target = tokens[1];
        }
        return {run_output_command(target, false) ? DotCommandStatus::Ok
                                                  : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".once") {
        if (tokens.size() != 2) {
            err_ << "Error: usage: .once <file>\n";
            return {DotCommandStatus::Error, 1};
        }
        return {run_output_command(tokens[1], true) ? DotCommandStatus::Ok
                                                    : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".backup") {
        if (tokens.size() != 2) {
            err_ << "Error: usage: .backup <file>\n";
            return {DotCommandStatus::Error, 1};
        }
        return {run_backup_command(tokens[1], false) ? DotCommandStatus::Ok
                                                     : DotCommandStatus::Error,
                1};
    }

    if (cmd == ".restore") {
        if (tokens.size() != 2) {
            err_ << "Error: usage: .restore <file>\n";
            return {DotCommandStatus::Error, 1};
        }
        return {run_backup_command(tokens[1], true) ? DotCommandStatus::Ok
                                                    : DotCommandStatus::Error,
                1};
    }

    err_ << "Error: unknown command '" << cmd << "'. Type '.help' for help.\n";
    return {DotCommandStatus::Error, 1};
}

DotCommandResult ShellEngine::run_stream_internal(std::istream& in) {
    std::string sql_buffer;
    std::string line;

    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        if (is_interrupt_requested()) {
            err_ << "Error: interrupted\n";
            return {DotCommandStatus::Error, 1};
        }

        if (sql_buffer.empty()) {
            std::string_view const trimmed = trim_view(line);
            if (trimmed.empty()) {
                continue;
            }
            if (trimmed.starts_with('.')) {
                auto res = execute_dot_command(trimmed);
                if (res.status == DotCommandStatus::Exit) {
                    return res;
                }
                if (res.status == DotCommandStatus::Error) {
                    return {DotCommandStatus::Error, 1};
                }
                continue;
            }
        }

        sql_buffer.append(line);
        sql_buffer.push_back('\n');

        auto const status = sqlitex::incomplete_status(sql_buffer);
        if (status.is_empty()) {
            sql_buffer.clear();
        } else if (status.is_complete()) {
            bool const ok = execute_sql(sql_buffer);
            sql_buffer.clear();
            if (!ok) {
                return {DotCommandStatus::Error, 1};
            }
        }
    }

    if (in.bad()) {
        err_ << "Error: failed reading input stream\n";
        return {DotCommandStatus::Error, 1};
    }

    if (!sql_buffer.empty()) {
        auto const status = sqlitex::incomplete_status(sql_buffer);
        if (!status.is_empty()) {
            if (!execute_sql(sql_buffer)) {
                return {DotCommandStatus::Error, 1};
            }
        }
    }

    return {DotCommandStatus::Ok, 0};
}

int ShellEngine::run_stream(std::istream& in) {
    auto const res = run_stream_internal(in);
    if (res.status == DotCommandStatus::Exit) {
        return res.exit_code;
    }
    return (res.status == DotCommandStatus::Ok) ? 0 : 1;
}

} // namespace sqlitex::shell
