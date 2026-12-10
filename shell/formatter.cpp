#include "formatter.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <map>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace sqlitex::shell {

namespace {

constexpr char kHexDigits[] = "0123456789ABCDEF";
constexpr std::string_view kUtf8Replacement = "\xEF\xBF\xBD";

bool is_cont(unsigned char b) noexcept {
    return (b & 0xC0u) == 0x80u;
}

std::string format_finite_double(double value) {
    if (value == 0.0) {
        return std::signbit(value) ? "-0.0" : "0.0";
    }
    std::array<char, 64> buf{};
    auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value);
    if (ec != std::errc{}) {
        return "0.0";
    }
    return std::string(buf.data(), ptr);
}

std::string format_double_text(double value) {
    if (std::isnan(value)) {
        return "NaN";
    }
    if (std::isinf(value)) {
        return std::signbit(value) ? "-Inf" : "Inf";
    }
    return format_finite_double(value);
}

std::string format_int64(std::int64_t value) {
    std::array<char, 32> buf{};
    auto [ptr, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), value);
    if (ec != std::errc{}) {
        return "0";
    }
    return std::string(buf.data(), ptr);
}

std::string format_table_value(sqlitex::Statement& stmt, int col) {
    switch (stmt.column_type(col)) {
    case sqlitex::Value::Type::Null:
        return "NULL";
    case sqlitex::Value::Type::Integer:
        return format_int64(stmt.column_int64(col));
    case sqlitex::Value::Type::Float:
        return format_double_text(stmt.column_double(col));
    case sqlitex::Value::Type::Text:
        return escape_table_cell(stmt.column_text(col));
    case sqlitex::Value::Type::Blob:
        return format_blob_hex_literal(stmt.column_blob(col));
    }
    return {};
}

void write_table_row(std::ostream& out, const std::vector<std::string>& cells,
                     const std::vector<std::size_t>& widths) {
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (i > 0) {
            out << " | ";
        }
        out << cells[i];
        std::size_t const len = utf8_display_width(cells[i]);
        if (i + 1 < cells.size() && len < widths[i]) {
            for (std::size_t pad = 0; pad < widths[i] - len; ++pad) {
                out.put(' ');
            }
        }
    }
    out.put('\n');
}

void write_table_separator(std::ostream& out,
                           const std::vector<std::size_t>& widths) {
    for (std::size_t i = 0; i < widths.size(); ++i) {
        if (i > 0) {
            out << "-+-";
        }
        std::size_t const w = std::max<std::size_t>(widths[i], 1);
        for (std::size_t j = 0; j < w; ++j) {
            out.put('-');
        }
    }
    out.put('\n');
}

bool write_table_result(sqlitex::Statement& stmt, std::ostream& out,
                        std::size_t sample_rows, bool show_headers) {
    int const cols = stmt.column_count();
    std::vector<std::string> headers;
    headers.reserve(static_cast<std::size_t>(cols));
    std::vector<std::size_t> widths;
    widths.reserve(static_cast<std::size_t>(cols));

    for (int i = 0; i < cols; ++i) {
        headers.push_back(escape_table_cell(stmt.column_name(i)));
        widths.push_back(show_headers ? utf8_display_width(headers.back()) : 0);
    }

    std::size_t const cap = std::max<std::size_t>(sample_rows, 1);
    std::vector<std::vector<std::string>> buffered;
    buffered.reserve(std::min<std::size_t>(cap, 256));

    bool header_printed = false;
    auto flush_header_and_buffer = [&]() -> bool {
        if (header_printed) {
            return out.good();
        }
        header_printed = true;
        if (show_headers) {
            write_table_row(out, headers, widths);
            write_table_separator(out, widths);
        }
        for (const auto& row : buffered) {
            write_table_row(out, row, widths);
            if (!out.good()) {
                return false;
            }
        }
        buffered.clear();
        return out.good();
    };

    while (stmt.step()) {
        std::vector<std::string> row;
        row.reserve(static_cast<std::size_t>(cols));
        for (int i = 0; i < cols; ++i) {
            row.push_back(format_table_value(stmt, i));
        }

        if (!header_printed) {
            for (int i = 0; i < cols; ++i) {
                std::size_t const idx = static_cast<std::size_t>(i);
                widths[idx] =
                    std::max(widths[idx], utf8_display_width(row[idx]));
            }
            buffered.push_back(std::move(row));
            if (buffered.size() >= cap) {
                if (!flush_header_and_buffer()) {
                    return false;
                }
            }
        } else {
            write_table_row(out, row, widths);
            if (!out.good()) {
                return false;
            }
        }
    }

    return flush_header_and_buffer();
}

bool write_csv_result(sqlitex::Statement& stmt, std::ostream& out,
                      bool show_headers) {
    int const cols = stmt.column_count();
    if (show_headers) {
        for (int i = 0; i < cols; ++i) {
            if (i > 0) {
                out.put(',');
            }
            write_csv_field(out, sanitize_utf8(stmt.column_name(i)));
        }
        out.put('\n');
        if (!out.good()) {
            return false;
        }
    }

    while (stmt.step()) {
        for (int i = 0; i < cols; ++i) {
            if (i > 0) {
                out.put(',');
            }
            switch (stmt.column_type(i)) {
            case sqlitex::Value::Type::Null:
                break;
            case sqlitex::Value::Type::Integer:
                out << format_int64(stmt.column_int64(i));
                break;
            case sqlitex::Value::Type::Float:
                out << format_double_text(stmt.column_double(i));
                break;
            case sqlitex::Value::Type::Text:
                write_csv_field(out, sanitize_utf8(stmt.column_text(i)));
                break;
            case sqlitex::Value::Type::Blob:
                write_csv_field(out,
                                format_blob_hex_literal(stmt.column_blob(i)));
                break;
            }
        }
        out.put('\n');
        if (!out.good()) {
            return false;
        }
    }

    return out.good();
}

bool write_json_result(sqlitex::Statement& stmt, std::ostream& out) {
    int const cols = stmt.column_count();
    out << "{\"columns\":[";
    for (int i = 0; i < cols; ++i) {
        if (i > 0) {
            out.put(',');
        }
        write_json_string(out, stmt.column_name(i));
    }
    out << "],\"rows\":[";
    if (!out.good()) {
        return false;
    }

    bool first_row = true;
    while (stmt.step()) {
        if (!first_row) {
            out.put(',');
        }
        first_row = false;
        out.put('[');
        for (int i = 0; i < cols; ++i) {
            if (i > 0) {
                out.put(',');
            }
            switch (stmt.column_type(i)) {
            case sqlitex::Value::Type::Null:
                out << "null";
                break;
            case sqlitex::Value::Type::Integer:
                out << format_int64(stmt.column_int64(i));
                break;
            case sqlitex::Value::Type::Float: {
                double const v = stmt.column_double(i);
                if (std::isfinite(v)) {
                    out << format_finite_double(v);
                } else {
                    out << "null";
                }
                break;
            }
            case sqlitex::Value::Type::Text:
                write_json_string(out, stmt.column_text(i));
                break;
            case sqlitex::Value::Type::Blob:
                write_json_string(out,
                                  format_blob_hex_raw(stmt.column_blob(i)));
                break;
            }
        }
        out.put(']');
        if (!out.good()) {
            return false;
        }
    }

    out << "]}\n";
    return out.good();
}

} // namespace

std::string sanitize_utf8(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    std::size_t i = 0;
    std::size_t const n = input.size();

    while (i < n) {
        auto const b0 = static_cast<unsigned char>(input[i]);
        if (b0 < 0x80u) {
            out.push_back(static_cast<char>(b0));
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu && i + 1 < n) {
            auto const b1 = static_cast<unsigned char>(input[i + 1]);
            if (is_cont(b1)) {
                out.append(input.substr(i, 2));
                i += 2;
                continue;
            }
        } else if (b0 >= 0xE0u && b0 <= 0xEFu && i + 2 < n) {
            auto const b1 = static_cast<unsigned char>(input[i + 1]);
            auto const b2 = static_cast<unsigned char>(input[i + 2]);
            bool const valid_b1 = (b0 == 0xE0u)   ? (b1 >= 0xA0u && b1 <= 0xBFu)
                                  : (b0 == 0xEDu) ? (b1 >= 0x80u && b1 <= 0x9Fu)
                                                  : is_cont(b1);
            if (valid_b1 && is_cont(b2)) {
                out.append(input.substr(i, 3));
                i += 3;
                continue;
            }
        } else if (b0 >= 0xF0u && b0 <= 0xF4u && i + 3 < n) {
            auto const b1 = static_cast<unsigned char>(input[i + 1]);
            auto const b2 = static_cast<unsigned char>(input[i + 2]);
            auto const b3 = static_cast<unsigned char>(input[i + 3]);
            bool const valid_b1 = (b0 == 0xF0u)   ? (b1 >= 0x90u && b1 <= 0xBFu)
                                  : (b0 == 0xF4u) ? (b1 >= 0x80u && b1 <= 0x8Fu)
                                                  : is_cont(b1);
            if (valid_b1 && is_cont(b2) && is_cont(b3)) {
                out.append(input.substr(i, 4));
                i += 4;
                continue;
            }
        }
        out.append(kUtf8Replacement);
        ++i;
    }

    return out;
}

std::size_t utf8_codepoint_count(std::string_view text) noexcept {
    std::size_t count = 0;
    for (char ch : text) {
        if ((static_cast<unsigned char>(ch) & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

std::string escape_table_cell(std::string_view text) {
    std::string const clean = sanitize_utf8(text);
    std::string out;
    out.reserve(clean.size());

    for (char ch : clean) {
        auto const b = static_cast<unsigned char>(ch);
        if (b == '\t') {
            out += "\\t";
        } else if (b == '\n') {
            out += "\\n";
        } else if (b == '\r') {
            out += "\\r";
        } else if (b < 0x20u || b == 0x7Fu) {
            out += "\\x";
            out.push_back(kHexDigits[(b >> 4u) & 0x0Fu]);
            out.push_back(kHexDigits[b & 0x0Fu]);
        } else {
            out.push_back(ch);
        }
    }

    return out;
}

std::string format_blob_hex_raw(std::span<const std::byte> bytes) {
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::byte b : bytes) {
        auto const u = static_cast<unsigned char>(b);
        out.push_back(kHexDigits[(u >> 4u) & 0x0Fu]);
        out.push_back(kHexDigits[u & 0x0Fu]);
    }
    return out;
}

std::string format_blob_hex_literal(std::span<const std::byte> bytes) {
    std::string out;
    out.reserve(bytes.size() * 2 + 3);
    out += "X'";
    for (std::byte b : bytes) {
        auto const u = static_cast<unsigned char>(b);
        out.push_back(kHexDigits[(u >> 4u) & 0x0Fu]);
        out.push_back(kHexDigits[u & 0x0Fu]);
    }
    out.push_back('\'');
    return out;
}

void write_csv_field(std::ostream& out, std::string_view field) {
    bool const needs_quotes =
        field.find_first_of(",\"\r\n") != std::string_view::npos;
    if (!needs_quotes) {
        out.write(field.data(), static_cast<std::streamsize>(field.size()));
        return;
    }
    out.put('"');
    for (char ch : field) {
        if (ch == '"') {
            out << "\"\"";
        } else {
            out.put(ch);
        }
    }
    out.put('"');
}

void write_json_string(std::ostream& out, std::string_view text) {
    std::string const clean = sanitize_utf8(text);
    out.put('"');
    for (char ch : clean) {
        auto const b = static_cast<unsigned char>(ch);
        switch (ch) {
        case '"':
            out << "\\\"";
            break;
        case '\\':
            out << "\\\\";
            break;
        case '\b':
            out << "\\b";
            break;
        case '\f':
            out << "\\f";
            break;
        case '\n':
            out << "\\n";
            break;
        case '\r':
            out << "\\r";
            break;
        case '\t':
            out << "\\t";
            break;
        default:
            if (b < 0x20u) {
                out << "\\u00";
                out.put(kHexDigits[(b >> 4u) & 0x0Fu]);
                out.put(kHexDigits[b & 0x0Fu]);
            } else {
                out.put(ch);
            }
            break;
        }
    }
    out.put('"');
}

std::string quote_sql_identifier(std::string_view ident) {
    std::string out;
    out.reserve(ident.size() + 2);
    out.push_back('"');
    for (char ch : ident) {
        if (ch == '"') {
            out += "\"\"";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('"');
    return out;
}

std::string format_sql_literal(sqlitex::Statement& stmt, int col) {
    switch (stmt.column_type(col)) {
    case sqlitex::Value::Type::Null:
        return "NULL";
    case sqlitex::Value::Type::Integer:
        return format_int64(stmt.column_int64(col));
    case sqlitex::Value::Type::Float: {
        double const v = stmt.column_double(col);
        if (std::isnan(v)) {
            return "NULL";
        }
        if (std::isinf(v)) {
            return std::signbit(v) ? "-9.0e999" : "9.0e999";
        }
        return format_finite_double(v);
    }
    case sqlitex::Value::Type::Text: {
        std::string_view const text = stmt.column_text(col);
        std::string out;
        out.reserve(text.size() + 2);
        out.push_back('\'');
        for (char ch : text) {
            if (ch == '\'') {
                out += "''";
            } else if (ch == '\0') {
                out += "'||char(0)||'";
            } else {
                out.push_back(ch);
            }
        }
        out.push_back('\'');
        return out;
    }
    case sqlitex::Value::Type::Blob:
        return format_blob_hex_literal(stmt.column_blob(col));
    }
    return "NULL";
}

bool read_csv_row(std::istream& in, std::vector<std::string>& row,
                  std::string& error) {
    row.clear();
    error.clear();

    int first = in.peek();
    if (first == std::char_traits<char>::eof()) {
        return false;
    }

    std::string field;
    bool in_quotes = false;
    bool at_field_start = true;
    bool saw_any = false;

    while (true) {
        int const ch = in.get();
        if (ch == std::char_traits<char>::eof()) {
            if (in_quotes) {
                error = "Unterminated quoted CSV field";
                return false;
            }
            if (saw_any) {
                row.push_back(std::move(field));
                return true;
            }
            return false;
        }
        saw_any = true;
        char const c = static_cast<char>(ch);

        if (in_quotes) {
            if (c == '"') {
                if (in.peek() == '"') {
                    (void)in.get();
                    field.push_back('"');
                } else {
                    in_quotes = false;
                }
            } else {
                field.push_back(c);
            }
            continue;
        }

        if (at_field_start && c == '"') {
            in_quotes = true;
            at_field_start = false;
            continue;
        }

        if (c == ',') {
            row.push_back(std::move(field));
            field.clear();
            at_field_start = true;
            continue;
        }

        if (c == '\r') {
            if (in.peek() == '\n') {
                (void)in.get();
            }
            row.push_back(std::move(field));
            return true;
        }

        if (c == '\n') {
            row.push_back(std::move(field));
            return true;
        }

        field.push_back(c);
        at_field_start = false;
    }
}

std::size_t codepoint_display_width(char32_t cp) noexcept {
    // Control characters
    if (cp == 0 || cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
        return 0;
    }
    // Zero-width / combining marks (common Unicode Mn/Me/Cf blocks)
    if ((cp >= 0x0300 && cp <= 0x036F) || // Combining Diacritical Marks
        (cp >= 0x1AB0 && cp <= 0x1AFF) || // Combining Diacritical Extended
        (cp >= 0x1DC0 && cp <= 0x1DFF) || // Combining Diacritical Supplement
        (cp >= 0x200B && cp <= 0x200F) || // ZWSP, ZWNJ, ZWJ, LRM, RLM
        (cp >= 0x202A && cp <= 0x202E) || // Bidi formatting
        (cp >= 0x2060 && cp <= 0x206F) || // Word Joiner, invisible ops
        (cp >= 0x20D0 && cp <= 0x20FF) || // Combining Marks for Symbols
        (cp >= 0xFE00 && cp <= 0xFE0F) || // Variation Selectors
        (cp >= 0xFE20 && cp <= 0xFE2F) || // Combining Half Marks
        cp == 0xFEFF ||                   // BOM / ZWNBSP
        (cp >= 0xE0100 && cp <= 0xE01EF)) {
        return 0;
    }
    // East Asian Wide / Fullwidth / Emoji
    if (cp >= 0x1100 &&
        (cp <= 0x115F || // Hangul Jamo init
         cp == 0x2329 || cp == 0x232A ||
         (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) || // CJK..Yi
         (cp >= 0xAC00 && cp <= 0xD7A3) ||                 // Hangul Syllables
         (cp >= 0xF900 && cp <= 0xFAFF) ||   // CJK Compatibility Ideographs
         (cp >= 0xFE10 && cp <= 0xFE19) ||   // Vertical forms
         (cp >= 0xFE30 && cp <= 0xFE6F) ||   // CJK Compatibility Forms
         (cp >= 0xFF00 && cp <= 0xFF60) ||   // Fullwidth Forms
         (cp >= 0xFFE0 && cp <= 0xFFE6) ||   // Fullwidth Symbols
         (cp >= 0x1F300 && cp <= 0x1FAFF) || // Emoji & Pictographs
         (cp >= 0x20000 && cp <= 0x3FFFD))) {
        return 2;
    }
    return 1;
}

std::size_t utf8_display_width(std::string_view text) noexcept {
    std::size_t width = 0;
    std::size_t i = 0;
    std::size_t const n = text.size();
    while (i < n) {
        auto const b0 = static_cast<unsigned char>(text[i]);
        char32_t cp = 0xFFFD;
        if (b0 < 0x80u) {
            cp = b0;
            ++i;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < n) {
            auto const b1 = static_cast<unsigned char>(text[i + 1]);
            cp = (static_cast<char32_t>(b0 & 0x1Fu) << 6u) |
                 static_cast<char32_t>(b1 & 0x3Fu);
            i += 2;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < n) {
            auto const b1 = static_cast<unsigned char>(text[i + 1]);
            auto const b2 = static_cast<unsigned char>(text[i + 2]);
            cp = (static_cast<char32_t>(b0 & 0x0Fu) << 12u) |
                 (static_cast<char32_t>(b1 & 0x3Fu) << 6u) |
                 static_cast<char32_t>(b2 & 0x3Fu);
            i += 3;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < n) {
            auto const b1 = static_cast<unsigned char>(text[i + 1]);
            auto const b2 = static_cast<unsigned char>(text[i + 2]);
            auto const b3 = static_cast<unsigned char>(text[i + 3]);
            cp = (static_cast<char32_t>(b0 & 0x07u) << 18u) |
                 (static_cast<char32_t>(b1 & 0x3Fu) << 12u) |
                 (static_cast<char32_t>(b2 & 0x3Fu) << 6u) |
                 static_cast<char32_t>(b3 & 0x3Fu);
            i += 4;
        } else {
            ++i;
        }
        width += codepoint_display_width(cp);
    }
    return width;
}

bool write_query_plan_tree(
    std::span<const QueryPlanRow> rows, std::ostream& out,
    std::span<const sqlitex::ScanStatusEntry> scan_stats) {
    out << "QUERY PLAN\n";
    if (rows.empty()) {
        return out.good();
    }

    // Index runtime scanstatus entries by select_id (keep first/aggregate).
    std::unordered_map<int, const sqlitex::ScanStatusEntry*> stats_by_id;
    for (const auto& entry : scan_stats) {
        if (entry.select_id != 0 && !stats_by_id.contains(entry.select_id)) {
            stats_by_id.emplace(entry.select_id, &entry);
        }
    }

    // Build parent -> child index lists preserving original row order.
    std::map<int, std::vector<std::size_t>> children;
    std::unordered_map<int, bool> known_ids;
    for (const auto& r : rows) {
        known_ids.emplace(r.id, true);
    }
    std::vector<std::size_t> roots;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].parent == 0 || !known_ids.contains(rows[i].parent)) {
            roots.push_back(i);
        } else {
            children[rows[i].parent].push_back(i);
        }
    }

    auto format_stats = [&](int id) -> std::string {
        auto it = stats_by_id.find(id);
        if (it == stats_by_id.end()) {
            return {};
        }
        const auto& s = *it->second;
        std::ostringstream oss;
        oss << " [loops=" << s.nloop << ", rows=" << s.nvisit
            << ", est=" << std::fixed << std::setprecision(1) << s.est;
        if (s.ncycle > 0) {
            oss << ", cycles=" << s.ncycle;
        }
        oss << "]";
        return oss.str();
    };

    std::vector<bool> visited(rows.size(), false);
    auto render = [&](auto& self, const std::vector<std::size_t>& list,
                      const std::string& prefix) -> void {
        for (std::size_t k = 0; k < list.size(); ++k) {
            std::size_t const idx = list[k];
            if (visited[idx]) {
                continue;
            }
            visited[idx] = true;
            bool const is_last = (k + 1 == list.size());
            out << prefix << (is_last ? "`--" : "|--")
                << escape_table_cell(rows[idx].detail)
                << format_stats(rows[idx].id) << '\n';
            auto it = children.find(rows[idx].id);
            if (it != children.end()) {
                self(self, it->second, prefix + (is_last ? "   " : "|  "));
            }
        }
    };

    render(render, roots, "");
    return out.good();
}

bool write_result_set(sqlitex::Statement& stmt, OutputMode mode,
                      std::ostream& out, std::size_t table_sample_rows,
                      bool show_headers) {
    if (stmt.column_count() == 0) {
        while (stmt.step()) {
        }
        return out.good();
    }

    switch (mode) {
    case OutputMode::Table:
        return write_table_result(stmt, out, table_sample_rows, show_headers);
    case OutputMode::Csv:
        return write_csv_result(stmt, out, show_headers);
    case OutputMode::Json:
        return write_json_result(stmt, out);
    }
    return false;
}

} // namespace sqlitex::shell
