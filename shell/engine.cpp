#include "engine.h"

#include "formatter.h"

#include <sqlitex/error.h>
#include <sqlitex/sqlite.h>

#include <cctype>
#include <charconv>
#include <csignal>
#include <expected>
#include <optional>
#include <sstream>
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
                         std::ostream& out, std::ostream& err)
    : db_(db), mode_(mode), out_(out), err_(err) {
    db_.set_progress_handler(1000, []() { return is_interrupt_requested(); });
}

ShellEngine::~ShellEngine() {
    try {
        if (static_cast<bool>(db_)) {
            db_.set_progress_handler(0, nullptr);
        }
    } catch (...) {
    }
}

bool ShellEngine::execute_sql(std::string_view sql) {
    std::string_view remaining = sql;
    while (!remaining.empty()) {
        if (is_interrupt_requested()) {
            err_ << "Error: interrupted\n";
            return false;
        }

        std::string_view tail;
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

            if (!write_result_set(stmt, mode_, out_)) {
                err_ << "Error: failed to write output\n";
                return false;
            }
            out_.flush();
            if (!out_.good()) {
                err_ << "Error: failed to flush output\n";
                return false;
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

std::string ShellEngine::dot_help_text() {
    std::ostringstream oss;
    oss << "Commands:\n"
        << "  .help                   Show this help message\n"
        << "  .mode [table|csv|json]  Show or set output mode\n"
        << "  .tables [pattern]       List tables and views (optional LIKE "
           "pattern)\n"
        << "  .schema [pattern]       Show CREATE statements (optional LIKE "
           "pattern)\n"
        << "  .quit [code]            Exit the shell (alias: .exit)\n";
    return oss.str();
}

DotCommandResult ShellEngine::execute_dot_command(std::string_view line) {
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

    err_ << "Error: unknown command '" << cmd << "'. Type '.help' for help.\n";
    return {DotCommandStatus::Error, 1};
}

int ShellEngine::run_stream(std::istream& in) {
    std::string sql_buffer;
    std::string line;

    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }

        if (is_interrupt_requested()) {
            err_ << "Error: interrupted\n";
            return 1;
        }

        if (sql_buffer.empty()) {
            std::string_view const trimmed = trim_view(line);
            if (trimmed.empty()) {
                continue;
            }
            if (trimmed.starts_with('.')) {
                auto res = execute_dot_command(trimmed);
                if (res.status == DotCommandStatus::Exit) {
                    return res.exit_code;
                }
                if (res.status == DotCommandStatus::Error) {
                    return 1;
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
                return 1;
            }
        }
    }

    if (in.bad()) {
        err_ << "Error: failed reading input stream\n";
        return 1;
    }

    if (!sql_buffer.empty()) {
        auto const status = sqlitex::incomplete_status(sql_buffer);
        if (!status.is_empty()) {
            if (!execute_sql(sql_buffer)) {
                return 1;
            }
        }
    }

    return 0;
}

} // namespace sqlitex::shell
