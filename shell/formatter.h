#pragma once

#include "shell_config.h"

#include <sqlitex/statement.h>

#include <cstddef>
#include <istream>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sqlitex::shell {

inline constexpr std::size_t kDefaultTableSampleRows = 100;

/// Replace invalid UTF-8 byte sequences with U+FFFD (EF BF BD).
[[nodiscard]] std::string sanitize_utf8(std::string_view input);

/// Count UTF-8 codepoints in a valid (or sanitized) UTF-8 string.
[[nodiscard]] std::size_t utf8_codepoint_count(std::string_view text) noexcept;

/// Terminal display width of a single Unicode codepoint (0 for combining /
/// zero-width marks, 2 for East-Asian Wide / Fullwidth / Emoji, 1 otherwise).
[[nodiscard]] std::size_t codepoint_display_width(char32_t cp) noexcept;

/// Terminal display width of a UTF-8 string (sum of codepoint display widths).
[[nodiscard]] std::size_t utf8_display_width(std::string_view text) noexcept;

struct QueryPlanRow {
    int id = 0;
    int parent = 0;
    std::string detail;
};

/// Render an indented ASCII `QUERY PLAN` tree from `EXPLAIN QUERY PLAN` rows,
/// optionally annotated with `Statement::scanstatus(Complex)` runtime metrics.
[[nodiscard]] bool write_query_plan_tree(
    std::span<const QueryPlanRow> rows, std::ostream& out,
    std::span<const sqlitex::ScanStatusEntry> scan_stats = {});

/// Escape control characters (including ESC/ANSI sequences, CR, LF, TAB) for
/// safe table display.
[[nodiscard]] std::string escape_table_cell(std::string_view text);

/// Format bytes as uppercase hex (e.g. "DEADBEEF").
[[nodiscard]] std::string format_blob_hex_raw(std::span<const std::byte> bytes);

/// Format bytes as SQLite hex literal (e.g. "X'DEADBEEF'").
[[nodiscard]] std::string format_blob_hex_literal(
    std::span<const std::byte> bytes);

/// Write an RFC 4180 CSV field.
void write_csv_field(std::ostream& out, std::string_view field);

/// Write an RFC 8259 JSON string (including surrounding quotes) with UTF-8
/// sanitization.
void write_json_string(std::ostream& out, std::string_view text);

/// Quote a SQLite identifier with double quotes (escaping embedded `"`).
[[nodiscard]] std::string quote_sql_identifier(std::string_view ident);

/// Format a statement column value as a SQLite SQL literal for `.dump`.
[[nodiscard]] std::string format_sql_literal(sqlitex::Statement& stmt, int col);

/// Read one RFC 4180 CSV record from `in` into `row`.
/// Returns true if a record was read, false on clean EOF. Sets `error` on
/// malformed CSV (e.g. unterminated quote).
[[nodiscard]] bool read_csv_row(std::istream& in, std::vector<std::string>& row,
                                std::string& error);

/// Execute/step a prepared statement to completion and write its result set (if
/// any). Returns false if writing to `out` fails; throws sqlitex::Error on
/// SQLite step failure.
[[nodiscard]] bool write_result_set(
    sqlitex::Statement& stmt, OutputMode mode, std::ostream& out,
    std::size_t table_sample_rows = kDefaultTableSampleRows,
    bool show_headers = true);

} // namespace sqlitex::shell
