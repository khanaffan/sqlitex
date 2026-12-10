#include "line_editor.h"

#include "formatter.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

namespace sqlitex::shell {

namespace {

bool is_utf8_cont(unsigned char b) noexcept {
    return (b & 0xC0u) == 0x80u;
}

std::size_t prev_codepoint_offset(std::string_view s,
                                  std::size_t pos) noexcept {
    if (pos == 0) {
        return 0;
    }
    --pos;
    while (pos > 0 && is_utf8_cont(static_cast<unsigned char>(s[pos]))) {
        --pos;
    }
    return pos;
}

std::size_t next_codepoint_offset(std::string_view s,
                                  std::size_t pos) noexcept {
    if (pos >= s.size()) {
        return s.size();
    }
    ++pos;
    while (pos < s.size() && is_utf8_cont(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
    return pos;
}

bool is_all_whitespace(std::string_view s) noexcept {
    for (char ch : s) {
        if (!std::isspace(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    return true;
}

} // namespace

std::size_t LineBuffer::cursor_codepoints() const noexcept {
    return utf8_codepoint_count(std::string_view(text_.data(), cursor_));
}

std::size_t LineBuffer::cursor_display_width() const noexcept {
    return utf8_display_width(std::string_view(text_.data(), cursor_));
}

void LineBuffer::set(std::string text) {
    text_ = std::move(text);
    cursor_ = text_.size();
}

void LineBuffer::clear() noexcept {
    text_.clear();
    cursor_ = 0;
}

void LineBuffer::insert_utf8(std::string_view utf8) {
    if (utf8.empty()) {
        return;
    }
    text_.insert(cursor_, utf8);
    cursor_ += utf8.size();
}

void LineBuffer::replace_range(std::size_t start_bytes, std::size_t end_bytes,
                               std::string_view replacement) {
    start_bytes = std::min(start_bytes, text_.size());
    end_bytes = std::min(end_bytes, text_.size());
    if (end_bytes < start_bytes) {
        end_bytes = start_bytes;
    }
    text_.replace(start_bytes, end_bytes - start_bytes, replacement);
    cursor_ = start_bytes + replacement.size();
}

bool LineBuffer::move_left() noexcept {
    if (cursor_ == 0) {
        return false;
    }
    cursor_ = prev_codepoint_offset(text_, cursor_);
    return true;
}

bool LineBuffer::move_right() noexcept {
    if (cursor_ >= text_.size()) {
        return false;
    }
    cursor_ = next_codepoint_offset(text_, cursor_);
    return true;
}

bool LineBuffer::move_home() noexcept {
    if (cursor_ == 0) {
        return false;
    }
    cursor_ = 0;
    return true;
}

bool LineBuffer::move_end() noexcept {
    if (cursor_ == text_.size()) {
        return false;
    }
    cursor_ = text_.size();
    return true;
}

bool LineBuffer::backspace() {
    if (cursor_ == 0) {
        return false;
    }
    std::size_t const prev = prev_codepoint_offset(text_, cursor_);
    text_.erase(prev, cursor_ - prev);
    cursor_ = prev;
    return true;
}

bool LineBuffer::del() {
    if (cursor_ >= text_.size()) {
        return false;
    }
    std::size_t const next = next_codepoint_offset(text_, cursor_);
    text_.erase(cursor_, next - cursor_);
    return true;
}

bool LineBuffer::kill_to_start() {
    if (cursor_ == 0) {
        return false;
    }
    text_.erase(0, cursor_);
    cursor_ = 0;
    return true;
}

bool LineBuffer::kill_to_end() {
    if (cursor_ >= text_.size()) {
        return false;
    }
    text_.erase(cursor_);
    return true;
}

void SessionHistory::add(std::string_view line) {
    reset_navigation();
    if (max_entries_ == 0 || is_all_whitespace(line)) {
        return;
    }
    if (!entries_.empty() && entries_.back() == line) {
        return;
    }
    if (entries_.size() >= max_entries_) {
        entries_.erase(entries_.begin());
    }
    entries_.emplace_back(line);
}

void SessionHistory::reset_navigation() noexcept {
    index_.reset();
    draft_.clear();
}

std::optional<std::string> SessionHistory::navigate_up(
    std::string_view current_input) {
    if (entries_.empty()) {
        return std::nullopt;
    }
    if (!index_.has_value()) {
        draft_ = std::string(current_input);
        index_ = entries_.size() - 1;
        return entries_[*index_];
    }
    if (*index_ == 0) {
        return std::nullopt;
    }
    --(*index_);
    return entries_[*index_];
}

std::optional<std::string> SessionHistory::navigate_down() {
    if (!index_.has_value()) {
        return std::nullopt;
    }
    if (*index_ + 1 < entries_.size()) {
        ++(*index_);
        return entries_[*index_];
    }
    index_.reset();
    std::string restored = std::move(draft_);
    draft_.clear();
    return restored;
}

namespace {

std::filesystem::path utf8_history_path(std::string_view utf8) {
    return std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string encode_history_entry(std::string_view entry) {
    std::string out;
    out.reserve(entry.size());
    for (char ch : entry) {
        if (ch == '\\') {
            out += "\\\\";
        } else if (ch == '\n') {
            out += "\\n";
        } else if (ch == '\r') {
            out += "\\r";
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string decode_history_entry(std::string_view encoded) {
    std::string out;
    out.reserve(encoded.size());
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '\\' && i + 1 < encoded.size()) {
            char const next = encoded[i + 1];
            if (next == '\\') {
                out.push_back('\\');
                ++i;
                continue;
            }
            if (next == 'n') {
                out.push_back('\n');
                ++i;
                continue;
            }
            if (next == 'r') {
                out.push_back('\r');
                ++i;
                continue;
            }
        }
        out.push_back(encoded[i]);
    }
    return out;
}

constexpr auto kHighlightKeywords = std::to_array<std::string_view>({
    "ALTER",   "AND",    "AS",      "ASC",        "BEGIN",     "BETWEEN",
    "BY",      "CASE",   "CHECK",   "COLLATE",    "COMMIT",    "CREATE",
    "DEFAULT", "DELETE", "DESC",    "DISTINCT",   "DROP",      "ELSE",
    "END",     "EXISTS", "EXPLAIN", "FOREIGN",    "FROM",      "GROUP",
    "HAVING",  "IN",     "INDEX",   "INNER",      "INSERT",    "INTO",
    "IS",      "JOIN",   "KEY",     "LEFT",       "LIKE",      "LIMIT",
    "NOT",     "NULL",   "OFFSET",  "ON",         "OR",        "ORDER",
    "OUTER",   "PRAGMA", "PRIMARY", "REFERENCES", "RETURNING", "ROLLBACK",
    "SELECT",  "SET",    "TABLE",   "THEN",       "TRIGGER",   "UNION",
    "UPDATE",  "VALUES", "VIEW",    "WHEN",       "WHERE",
});

bool is_sql_keyword(std::string_view word) noexcept {
    if (word.empty() || word.size() > 16) {
        return false;
    }
    std::string upper(word);
    for (char& ch : upper) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return std::binary_search(kHighlightKeywords.begin(),
                              kHighlightKeywords.end(),
                              std::string_view(upper));
}

bool is_ident_char(char ch) noexcept {
    auto const u = static_cast<unsigned char>(ch);
    return std::isalnum(u) != 0 || ch == '_';
}

std::size_t find_token_start(std::string_view text,
                             std::size_t cursor) noexcept {
    std::size_t pos = std::min(cursor, text.size());
    while (pos > 0) {
        char const c = text[pos - 1];
        if (std::isspace(static_cast<unsigned char>(c)) || c == ',' ||
            c == '(' || c == ')' || c == ';') {
            break;
        }
        --pos;
    }
    return pos;
}

} // namespace

bool SessionHistory::load_from_file(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    std::ifstream in(utf8_history_path(path));
    if (!in) {
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        add(decode_history_entry(line));
    }
    return true;
}

bool SessionHistory::save_to_file(std::string_view path) const {
    if (path.empty()) {
        return false;
    }
    std::error_code ec;
    auto const target = utf8_history_path(path);
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }
    auto tmp = target;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        for (const auto& entry : entries_) {
            out << encode_history_entry(entry) << '\n';
            if (!out.good()) {
                return false;
            }
        }
        out.flush();
        if (!out.good()) {
            return false;
        }
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

std::optional<std::string> default_history_path() {
    if (const char* env_hist = std::getenv("SQLITEX_HISTORY");
        env_hist != nullptr) {
        if (env_hist[0] == '\0') {
            return std::nullopt;
        }
        return std::string(env_hist);
    }
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    if (home == nullptr || home[0] == '\0') {
        return std::nullopt;
    }
    std::filesystem::path p = utf8_history_path(home) / ".sqlitex_history";
    auto const u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string highlight_sql_line(std::string_view line) {
    static constexpr std::string_view kReset = "\x1b[0m";
    static constexpr std::string_view kKeyword = "\x1b[1;34m";
    static constexpr std::string_view kString = "\x1b[32m";
    static constexpr std::string_view kNumber = "\x1b[33m";
    static constexpr std::string_view kComment = "\x1b[90m";
    static constexpr std::string_view kDotCmd = "\x1b[36m";

    std::string out;
    out.reserve(line.size() + 32);

    std::size_t i = 0;
    std::size_t const n = line.size();

    // Leading whitespace
    while (i < n && std::isspace(static_cast<unsigned char>(line[i]))) {
        out.push_back(line[i++]);
    }

    // Highlight leading dot-command token
    if (i < n && line[i] == '.') {
        std::size_t const start = i;
        while (i < n && !std::isspace(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        out.append(kDotCmd);
        out.append(line.substr(start, i - start));
        out.append(kReset);
        out.append(line.substr(i));
        return out;
    }

    while (i < n) {
        char const c = line[i];

        // Line comment --
        if (c == '-' && i + 1 < n && line[i + 1] == '-') {
            out.append(kComment);
            out.append(line.substr(i));
            out.append(kReset);
            break;
        }

        // Block comment /* ... */
        if (c == '/' && i + 1 < n && line[i + 1] == '*') {
            std::size_t const start = i;
            i += 2;
            while (i + 1 < n && !(line[i] == '*' && line[i + 1] == '/')) {
                ++i;
            }
            if (i + 1 < n) {
                i += 2;
            } else {
                i = n;
            }
            out.append(kComment);
            out.append(line.substr(start, i - start));
            out.append(kReset);
            continue;
        }

        // Single-quoted SQL string
        if (c == '\'') {
            std::size_t const start = i++;
            while (i < n) {
                if (line[i] == '\'') {
                    ++i;
                    if (i < n && line[i] == '\'') {
                        ++i;
                        continue;
                    }
                    break;
                }
                ++i;
            }
            out.append(kString);
            out.append(line.substr(start, i - start));
            out.append(kReset);
            continue;
        }

        // Numeric literal
        if (std::isdigit(static_cast<unsigned char>(c))) {
            std::size_t const start = i++;
            while (i < n &&
                   (std::isdigit(static_cast<unsigned char>(line[i])) ||
                    line[i] == '.')) {
                ++i;
            }
            out.append(kNumber);
            out.append(line.substr(start, i - start));
            out.append(kReset);
            continue;
        }

        // Identifier or keyword
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            std::size_t const start = i++;
            while (i < n && is_ident_char(line[i])) {
                ++i;
            }
            std::string_view const word = line.substr(start, i - start);
            if (is_sql_keyword(word)) {
                out.append(kKeyword);
                out.append(word);
                out.append(kReset);
            } else {
                out.append(word);
            }
            continue;
        }

        out.push_back(line[i++]);
    }

    return out;
}

bool apply_completion(LineBuffer& buf,
                      const std::vector<std::string>& candidates) {
    if (candidates.empty()) {
        return false;
    }

    std::size_t const cursor = buf.cursor_bytes();
    std::size_t const start = find_token_start(buf.text(), cursor);
    std::string_view const current =
        std::string_view(buf.text()).substr(start, cursor - start);

    if (candidates.size() == 1) {
        if (candidates[0] == current) {
            return false;
        }
        buf.replace_range(start, cursor, candidates[0]);
        return true;
    }

    // Compute longest common prefix among all candidates.
    std::string_view lcp = candidates[0];
    for (std::size_t i = 1; i < candidates.size(); ++i) {
        std::size_t len = 0;
        std::size_t const limit = std::min(lcp.size(), candidates[i].size());
        while (len < limit && lcp[len] == candidates[i][len]) {
            ++len;
        }
        lcp = lcp.substr(0, len);
    }

    if (lcp.size() > current.size()) {
        buf.replace_range(start, cursor, lcp);
        return true;
    }
    return false;
}

#ifdef _WIN32

namespace {

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    int const needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        wide.data(), needed);
    return wide;
}

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    int const needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                           static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

struct WinConsoleGuard {
    HANDLE in_handle = INVALID_HANDLE_VALUE;
    HANDLE out_handle = INVALID_HANDLE_VALUE;
    DWORD orig_in_mode = 0;
    DWORD orig_out_mode = 0;
    UINT orig_in_cp = 0;
    UINT orig_out_cp = 0;
    bool active = false;
    bool vt_enabled = false;

    WinConsoleGuard(bool want_vt) {
        in_handle = GetStdHandle(STD_INPUT_HANDLE);
        out_handle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (in_handle == INVALID_HANDLE_VALUE ||
            out_handle == INVALID_HANDLE_VALUE) {
            return;
        }
        if (!GetConsoleMode(in_handle, &orig_in_mode) ||
            !GetConsoleMode(out_handle, &orig_out_mode)) {
            return;
        }
        orig_in_cp = GetConsoleCP();
        orig_out_cp = GetConsoleOutputCP();

        DWORD new_in_mode = orig_in_mode;
        new_in_mode &=
            ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT);
        if (!SetConsoleMode(in_handle, new_in_mode)) {
            return;
        }
        if (want_vt) {
            DWORD const new_out =
                orig_out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
            if (SetConsoleMode(out_handle, new_out)) {
                vt_enabled = true;
            }
        }
        SetConsoleCP(CP_UTF8);
        SetConsoleOutputCP(CP_UTF8);
        active = true;
    }

    ~WinConsoleGuard() {
        if (active) {
            SetConsoleMode(in_handle, orig_in_mode);
            SetConsoleMode(out_handle, orig_out_mode);
            if (orig_in_cp != 0) {
                SetConsoleCP(orig_in_cp);
            }
            if (orig_out_cp != 0) {
                SetConsoleOutputCP(orig_out_cp);
            }
        }
    }
};

void write_console_utf8(HANDLE out_handle, std::string_view text) {
    std::wstring const wide = utf8_to_wide(text);
    if (!wide.empty()) {
        DWORD written = 0;
        WriteConsoleW(out_handle, wide.data(), static_cast<DWORD>(wide.size()),
                      &written, nullptr);
    }
}

void render_win_line(HANDLE out_handle, SHORT start_y, std::string_view prompt,
                     const LineBuffer& buf, std::size_t& prev_display_len,
                     const HighlightCallback& highlighter, bool vt_enabled) {
    CONSOLE_SCREEN_BUFFER_INFO csbi{};
    if (!GetConsoleScreenBufferInfo(out_handle, &csbi)) {
        return;
    }

    COORD origin{0, start_y};
    SetConsoleCursorPosition(out_handle, origin);

    std::string const rendered =
        (vt_enabled && highlighter) ? highlighter(buf.text()) : buf.text();
    std::string combined;
    combined.reserve(prompt.size() + rendered.size());
    combined.append(prompt);
    combined.append(rendered);
    write_console_utf8(out_handle, combined);

    std::size_t const cur_len =
        utf8_display_width(prompt) + utf8_display_width(buf.text());
    if (prev_display_len > cur_len) {
        std::string spaces(prev_display_len - cur_len, ' ');
        write_console_utf8(out_handle, spaces);
    }
    prev_display_len = cur_len;

    std::size_t const cursor_col =
        utf8_display_width(prompt) + buf.cursor_display_width();
    SHORT const width = csbi.dwSize.X > 0 ? csbi.dwSize.X : 80;
    COORD target{
        static_cast<SHORT>(cursor_col % static_cast<std::size_t>(width)),
        static_cast<SHORT>(
            start_y +
            static_cast<SHORT>(cursor_col / static_cast<std::size_t>(width))),
    };
    SetConsoleCursorPosition(out_handle, target);
}

} // namespace

bool Terminal::is_interactive() noexcept {
    if (!_isatty(_fileno(stdin)) || !_isatty(_fileno(stdout))) {
        return false;
    }
    DWORD mode = 0;
    HANDLE in_h = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out_h = GetStdHandle(STD_OUTPUT_HANDLE);
    return in_h != INVALID_HANDLE_VALUE && out_h != INVALID_HANDLE_VALUE &&
           GetConsoleMode(in_h, &mode) && GetConsoleMode(out_h, &mode);
}

ReadStatus Terminal::read_line(std::string_view prompt, std::string& out_line) {
    out_line.clear();
    history_.reset_navigation();

    WinConsoleGuard guard(static_cast<bool>(highlighter_));
    if (!guard.active) {
        return ReadStatus::Error;
    }

    CONSOLE_SCREEN_BUFFER_INFO csbi{};
    if (!GetConsoleScreenBufferInfo(guard.out_handle, &csbi)) {
        return ReadStatus::Error;
    }
    SHORT start_y = csbi.dwCursorPosition.Y;

    LineBuffer buf;
    std::size_t prev_len = 0;
    wchar_t pending_high_surrogate = 0;
    auto redraw = [&]() {
        render_win_line(guard.out_handle, start_y, prompt, buf, prev_len,
                        highlighter_, guard.vt_enabled);
    };
    redraw();

    for (;;) {
        INPUT_RECORD rec{};
        DWORD count = 0;
        if (!ReadConsoleInputW(guard.in_handle, &rec, 1, &count) ||
            count == 0) {
            return ReadStatus::Error;
        }
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) {
            continue;
        }

        auto const& ke = rec.Event.KeyEvent;
        bool const ctrl = (ke.dwControlKeyState &
                           (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
        WORD const vk = ke.wVirtualKeyCode;
        wchar_t const wc = ke.uChar.UnicodeChar;

        if (ctrl && (vk == 'C' || wc == 3)) {
            write_console_utf8(guard.out_handle, "^C\r\n");
            return ReadStatus::Interrupted;
        }
        if (ctrl && (vk == 'D' || vk == 'Z' || wc == 4 || wc == 26)) {
            if (buf.empty()) {
                write_console_utf8(guard.out_handle, "\r\n");
                return ReadStatus::Eof;
            }
            if (vk == 'D' && buf.del()) {
                redraw();
            }
            continue;
        }
        if (ctrl && vk == 'A') {
            if (buf.move_home()) {
                redraw();
            }
            continue;
        }
        if (ctrl && vk == 'E') {
            if (buf.move_end()) {
                redraw();
            }
            continue;
        }
        if (ctrl && vk == 'U') {
            if (buf.kill_to_start()) {
                redraw();
            }
            continue;
        }
        if (ctrl && vk == 'K') {
            if (buf.kill_to_end()) {
                redraw();
            }
            continue;
        }

        switch (vk) {
        case VK_RETURN:
            write_console_utf8(guard.out_handle, "\r\n");
            out_line = buf.text();
            return ReadStatus::Line;
        case VK_TAB:
            if (completer_) {
                auto candidates = completer_(buf.text(), buf.cursor_bytes());
                if (apply_completion(buf, candidates)) {
                    redraw();
                } else if (candidates.size() > 1) {
                    write_console_utf8(guard.out_handle, "\r\n");
                    for (std::size_t i = 0; i < candidates.size(); ++i) {
                        if (i > 0) {
                            write_console_utf8(guard.out_handle, "  ");
                        }
                        write_console_utf8(guard.out_handle, candidates[i]);
                    }
                    write_console_utf8(guard.out_handle, "\r\n");
                    if (GetConsoleScreenBufferInfo(guard.out_handle, &csbi)) {
                        start_y = csbi.dwCursorPosition.Y;
                    }
                    prev_len = 0;
                    redraw();
                }
            }
            continue;
        case VK_LEFT:
            if (buf.move_left()) {
                redraw();
            }
            continue;
        case VK_RIGHT:
            if (buf.move_right()) {
                redraw();
            }
            continue;
        case VK_HOME:
            if (buf.move_home()) {
                redraw();
            }
            continue;
        case VK_END:
            if (buf.move_end()) {
                redraw();
            }
            continue;
        case VK_BACK:
            if (buf.backspace()) {
                redraw();
            }
            continue;
        case VK_DELETE:
            if (buf.del()) {
                redraw();
            }
            continue;
        case VK_UP:
            if (auto prev = history_.navigate_up(buf.text())) {
                buf.set(std::move(*prev));
                redraw();
            }
            continue;
        case VK_DOWN:
            if (auto next = history_.navigate_down()) {
                buf.set(std::move(*next));
                redraw();
            }
            continue;
        default:
            break;
        }

        if (wc >= 0xD800 && wc <= 0xDBFF) {
            pending_high_surrogate = wc;
            continue;
        }
        if (wc >= 0xDC00 && wc <= 0xDFFF && pending_high_surrogate != 0) {
            wchar_t pair[2] = {pending_high_surrogate, wc};
            pending_high_surrogate = 0;
            buf.insert_utf8(wide_to_utf8(std::wstring_view(pair, 2)));
            redraw();
            continue;
        }
        pending_high_surrogate = 0;

        if (wc >= 0x20) {
            buf.insert_utf8(wide_to_utf8(std::wstring_view(&wc, 1)));
            redraw();
        }
    }
}

#else // POSIX

namespace {

bool write_all(int fd, std::string_view data) noexcept {
    const char* p = data.data();
    std::size_t rem = data.size();
    while (rem > 0) {
        ssize_t const n = ::write(fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        p += n;
        rem -= static_cast<std::size_t>(n);
    }
    return true;
}

ssize_t read_byte(int fd, unsigned char& out) noexcept {
    for (;;) {
        ssize_t const n = ::read(fd, &out, 1);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return n;
    }
}

struct PosixRawModeGuard {
    termios orig{};
    bool active = false;

    PosixRawModeGuard() {
        if (::tcgetattr(STDIN_FILENO, &orig) != 0) {
            return;
        }
        termios raw = orig;
        raw.c_iflag &=
            ~static_cast<tcflag_t>(IXON | ICRNL | BRKINT | INPCK | ISTRIP);
        raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN | ISIG);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        if (::tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
            active = true;
        }
    }

    ~PosixRawModeGuard() {
        if (active) {
            ::tcsetattr(STDIN_FILENO, TCSANOW, &orig);
        }
    }
};

void render_posix_line(std::string_view prompt, const LineBuffer& buf,
                       const HighlightCallback& highlighter) {
    std::string const rendered =
        highlighter ? highlighter(buf.text()) : buf.text();
    std::string out;
    out.reserve(prompt.size() + rendered.size() + 32);
    out.push_back('\r');
    out.append(prompt);
    out.append(rendered);
    out.append("\x1b[K");

    std::size_t const total_w = utf8_display_width(buf.text());
    std::size_t const cur_w = buf.cursor_display_width();
    if (total_w > cur_w) {
        out.append("\x1b[");
        out.append(std::to_string(total_w - cur_w));
        out.push_back('D');
    }
    write_all(STDOUT_FILENO, out);
}

std::size_t utf8_expected_len(unsigned char lead) noexcept {
    if (lead < 0x80u) {
        return 1;
    }
    if ((lead & 0xE0u) == 0xC0u) {
        return 2;
    }
    if ((lead & 0xF0u) == 0xE0u) {
        return 3;
    }
    if ((lead & 0xF8u) == 0xF0u) {
        return 4;
    }
    return 1;
}

} // namespace

bool Terminal::is_interactive() noexcept {
    return ::isatty(STDIN_FILENO) != 0 && ::isatty(STDOUT_FILENO) != 0;
}

ReadStatus Terminal::read_line(std::string_view prompt, std::string& out_line) {
    out_line.clear();
    history_.reset_navigation();

    PosixRawModeGuard guard;
    if (!guard.active) {
        return ReadStatus::Error;
    }

    LineBuffer buf;
    auto redraw = [&]() { render_posix_line(prompt, buf, highlighter_); };
    redraw();

    for (;;) {
        unsigned char b = 0;
        ssize_t const n = read_byte(STDIN_FILENO, b);
        if (n < 0) {
            return ReadStatus::Error;
        }
        if (n == 0) {
            write_all(STDOUT_FILENO, "\n");
            return ReadStatus::Eof;
        }

        if (b == '\r' || b == '\n') {
            write_all(STDOUT_FILENO, "\n");
            out_line = buf.text();
            return ReadStatus::Line;
        }
        if (b == '\t') {
            if (completer_) {
                auto candidates = completer_(buf.text(), buf.cursor_bytes());
                if (apply_completion(buf, candidates)) {
                    redraw();
                } else if (candidates.size() > 1) {
                    write_all(STDOUT_FILENO, "\n");
                    for (std::size_t i = 0; i < candidates.size(); ++i) {
                        if (i > 0) {
                            write_all(STDOUT_FILENO, "  ");
                        }
                        write_all(STDOUT_FILENO, candidates[i]);
                    }
                    write_all(STDOUT_FILENO, "\n");
                    redraw();
                }
            }
            continue;
        }
        if (b == 3) { // Ctrl-C
            write_all(STDOUT_FILENO, "^C\n");
            return ReadStatus::Interrupted;
        }
        if (b == 4) { // Ctrl-D
            if (buf.empty()) {
                write_all(STDOUT_FILENO, "\n");
                return ReadStatus::Eof;
            }
            if (buf.del()) {
                redraw();
            }
            continue;
        }
        if (b == 127 || b == 8) { // Backspace
            if (buf.backspace()) {
                redraw();
            }
            continue;
        }
        if (b == 1) { // Ctrl-A
            if (buf.move_home()) {
                redraw();
            }
            continue;
        }
        if (b == 5) { // Ctrl-E
            if (buf.move_end()) {
                redraw();
            }
            continue;
        }
        if (b == 21) { // Ctrl-U
            if (buf.kill_to_start()) {
                redraw();
            }
            continue;
        }
        if (b == 11) { // Ctrl-K
            if (buf.kill_to_end()) {
                redraw();
            }
            continue;
        }
        if (b == 27) { // ESC sequence
            unsigned char seq0 = 0;
            if (read_byte(STDIN_FILENO, seq0) <= 0) {
                continue;
            }
            if (seq0 == '[') {
                unsigned char seq1 = 0;
                if (read_byte(STDIN_FILENO, seq1) <= 0) {
                    continue;
                }
                if (seq1 >= '0' && seq1 <= '9') {
                    unsigned char seq2 = 0;
                    if (read_byte(STDIN_FILENO, seq2) <= 0) {
                        continue;
                    }
                    if (seq2 == '~') {
                        if (seq1 == '3' && buf.del()) {
                            redraw();
                        } else if ((seq1 == '1' || seq1 == '7') &&
                                   buf.move_home()) {
                            redraw();
                        } else if ((seq1 == '4' || seq1 == '8') &&
                                   buf.move_end()) {
                            redraw();
                        }
                    }
                } else {
                    switch (seq1) {
                    case 'A':
                        if (auto prev = history_.navigate_up(buf.text())) {
                            buf.set(std::move(*prev));
                            redraw();
                        }
                        break;
                    case 'B':
                        if (auto next = history_.navigate_down()) {
                            buf.set(std::move(*next));
                            redraw();
                        }
                        break;
                    case 'C':
                        if (buf.move_right()) {
                            redraw();
                        }
                        break;
                    case 'D':
                        if (buf.move_left()) {
                            redraw();
                        }
                        break;
                    case 'H':
                        if (buf.move_home()) {
                            redraw();
                        }
                        break;
                    case 'F':
                        if (buf.move_end()) {
                            redraw();
                        }
                        break;
                    default:
                        break;
                    }
                }
            } else if (seq0 == 'O') {
                unsigned char seq1 = 0;
                if (read_byte(STDIN_FILENO, seq1) <= 0) {
                    continue;
                }
                if (seq1 == 'H' && buf.move_home()) {
                    redraw();
                } else if (seq1 == 'F' && buf.move_end()) {
                    redraw();
                }
            }
            continue;
        }

        if (b < 0x20u) {
            continue;
        }

        std::size_t const expected = utf8_expected_len(b);
        std::string utf8;
        utf8.push_back(static_cast<char>(b));
        for (std::size_t i = 1; i < expected; ++i) {
            unsigned char cont = 0;
            if (read_byte(STDIN_FILENO, cont) <= 0) {
                break;
            }
            utf8.push_back(static_cast<char>(cont));
        }
        buf.insert_utf8(sanitize_utf8(utf8));
        redraw();
    }
}

#endif

} // namespace sqlitex::shell
