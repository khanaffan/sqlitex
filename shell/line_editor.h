#pragma once

#include <cstddef>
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
    [[nodiscard]] bool empty() const noexcept {
        return text_.empty();
    }

    void set(std::string text);
    void clear() noexcept;

    void insert_utf8(std::string_view utf8);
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

/// In-session-only command history (never persisted to disk).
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

    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }

    private:
    std::size_t max_entries_;
    std::vector<std::string> entries_;
    std::optional<std::size_t> index_;
    std::string draft_;
};

enum class ReadStatus {
    Line,
    Eof,
    Interrupted,
    Error,
};

/// Native cross-platform interactive terminal line reader.
class Terminal {
    public:
    [[nodiscard]] static bool is_interactive() noexcept;

    [[nodiscard]] ReadStatus read_line(std::string_view prompt,
                                       std::string& out_line);

    void add_history(std::string_view line) {
        history_.add(line);
    }

    private:
    SessionHistory history_;
};

} // namespace sqlitex::shell
