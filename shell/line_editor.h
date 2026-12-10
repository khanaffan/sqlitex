#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sqlitex::shell {

/// UTF-8 codepoint-aware single-line edit buffer.
class LineBuffer {
    public:
    [[nodiscard]] const std::string& text() const noexcept {
        return text_;
    }
    [[nodiscard]] std::size_t cursor_bytes() const noexcept {
        return cursor_;
    }
    [[nodiscard]] std::size_t cursor_codepoints() const noexcept;
    [[nodiscard]] std::size_t cursor_display_width() const noexcept;
    [[nodiscard]] bool empty() const noexcept {
        return text_.empty();
    }

    void set(std::string text);
    void clear() noexcept;

    void insert_utf8(std::string_view utf8);
    void replace_range(std::size_t start_bytes, std::size_t end_bytes,
                       std::string_view replacement);
    bool move_left() noexcept;
    bool move_right() noexcept;
    bool move_home() noexcept;
    bool move_end() noexcept;
    bool backspace();
    bool del();
    bool kill_to_start();
    bool kill_to_end();

    private:
    std::string text_;
    std::size_t cursor_ = 0;
};

/// Command history with optional file persistence.
class SessionHistory {
    public:
    explicit SessionHistory(std::size_t max_entries = 1000) noexcept
        : max_entries_(max_entries) {
    }

    void add(std::string_view line);
    void reset_navigation() noexcept;

    [[nodiscard]] std::optional<std::string> navigate_up(
        std::string_view current_input);
    [[nodiscard]] std::optional<std::string> navigate_down();

    [[nodiscard]] bool load_from_file(std::string_view path);
    [[nodiscard]] bool save_to_file(std::string_view path) const;

    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }

    private:
    std::size_t max_entries_;
    std::vector<std::string> entries_;
    std::optional<std::size_t> index_;
    std::string draft_;
};

/// Resolve the default history file path (respects SQLITEX_HISTORY env var).
/// Returns nullopt if disabled or home directory cannot be determined.
[[nodiscard]] std::optional<std::string> default_history_path();

/// Apply ANSI syntax highlighting to a SQL or dot-command line.
[[nodiscard]] std::string highlight_sql_line(std::string_view line);

/// Apply Tab completion candidates to the token immediately before the cursor.
/// Returns true if the buffer was modified (unique match or LCP extension).
[[nodiscard]] bool apply_completion(LineBuffer& buf,
                                    const std::vector<std::string>& candidates);

enum class ReadStatus {
    Line,
    Eof,
    Interrupted,
    Error,
};

using CompletionCallback =
    std::function<std::vector<std::string>(std::string_view, std::size_t)>;
using HighlightCallback = std::function<std::string(std::string_view)>;

/// Native cross-platform interactive terminal line reader.
class Terminal {
    public:
    [[nodiscard]] static bool is_interactive() noexcept;

    void set_completer(CompletionCallback cb) {
        completer_ = std::move(cb);
    }
    void set_highlighter(HighlightCallback cb) {
        highlighter_ = std::move(cb);
    }

    [[nodiscard]] ReadStatus read_line(std::string_view prompt,
                                       std::string& out_line);

    void add_history(std::string_view line) {
        history_.add(line);
    }
    [[nodiscard]] bool load_history(std::string_view path) {
        return history_.load_from_file(path);
    }
    [[nodiscard]] bool save_history(std::string_view path) const {
        return history_.save_to_file(path);
    }

    private:
    SessionHistory history_;
    CompletionCallback completer_;
    HighlightCallback highlighter_;
};

} // namespace sqlitex::shell
