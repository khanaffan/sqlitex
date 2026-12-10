#pragma once

#include "shell_config.h"

#include <sqlitex/bcvfs.h>
#include <sqlitex/database.h>

#include <cstddef>
#include <istream>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace sqlitex::shell {

/// Signal/console-ctrl safe interrupt flag API.
void request_interrupt() noexcept;
void clear_interrupt() noexcept;
[[nodiscard]] bool is_interrupt_requested() noexcept;

enum class DotCommandStatus {
    Ok,
    Exit,
    Error,
};

struct DotCommandResult {
    DotCommandStatus status = DotCommandStatus::Ok;
    int exit_code = 0;
};

class ShellEngine {
    public:
    ShellEngine(sqlitex::Database& db, OutputMode mode, std::ostream& out,
                std::ostream& err, bool show_headers = true,
                bool show_timer = false);
    ~ShellEngine();

    ShellEngine(const ShellEngine&) = delete;
    ShellEngine& operator=(const ShellEngine&) = delete;

    [[nodiscard]] OutputMode mode() const noexcept {
        return mode_;
    }
    void set_mode(OutputMode mode) noexcept {
        mode_ = mode;
    }

    [[nodiscard]] bool show_headers() const noexcept {
        return show_headers_;
    }
    void set_show_headers(bool show) noexcept {
        show_headers_ = show;
    }

    [[nodiscard]] bool show_timer() const noexcept {
        return show_timer_;
    }
    void set_show_timer(bool show) noexcept {
        show_timer_ = show;
    }

    /// Execute one or more SQL statements. Returns false on first error or
    /// write failure.
    [[nodiscard]] bool execute_sql(std::string_view sql);

    /// Execute a dot-command line (must begin with '.' after optional leading
    /// whitespace).
    [[nodiscard]] DotCommandResult execute_dot_command(std::string_view line);

    /// Execute a non-interactive script stream (piped stdin or file).
    /// Stops at the first error and returns nonzero.
    [[nodiscard]] int run_stream(std::istream& in);

    /// Return tab-completion candidates for the current line and byte cursor.
    [[nodiscard]] std::vector<std::string> complete_input(std::string_view line,
                                                          std::size_t cursor);

    /// Format dot-command help text.
    [[nodiscard]] static std::string dot_help_text();

    private:
    void attach_progress_handler();
    DotCommandResult run_stream_internal(std::istream& in);

    bool run_tables_command(std::optional<std::string_view> pattern);
    bool run_schema_command(std::optional<std::string_view> pattern);
    bool run_databases_command();
    bool run_indexes_command(std::optional<std::string_view> table_pattern);
    bool run_dump_command(std::optional<std::string_view> table_pattern);
    bool run_import_command(std::string_view file_path,
                            std::string_view table_name);
    bool run_open_command(std::span<const std::string> args);
    DotCommandResult run_read_command(std::string_view file_path);
    bool run_bcv_command(std::span<const std::string> args);

    sqlitex::Database& db_;
    OutputMode mode_;
    std::ostream& out_;
    std::ostream& err_;
    bool show_headers_ = true;
    bool show_timer_ = false;
    std::size_t read_depth_ = 0;

    std::unique_ptr<sqlitex::Bcvfs> bcvfs_;
    std::string bcvfs_cache_dir_;
    bool db_uses_bcvfs_ = false;
};

} // namespace sqlitex::shell
