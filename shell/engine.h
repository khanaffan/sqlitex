#pragma once

#include "shell_config.h"

#include <sqlitex/database.h>

#include <istream>
#include <ostream>
#include <string>
#include <string_view>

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
                std::ostream& err);
    ~ShellEngine();

    ShellEngine(const ShellEngine&) = delete;
    ShellEngine& operator=(const ShellEngine&) = delete;

    [[nodiscard]] OutputMode mode() const noexcept {
        return mode_;
    }
    void set_mode(OutputMode mode) noexcept {
        mode_ = mode;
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

    /// Format dot-command help text.
    [[nodiscard]] static std::string dot_help_text();

    private:
    bool run_tables_command(std::optional<std::string_view> pattern);
    bool run_schema_command(std::optional<std::string_view> pattern);

    sqlitex::Database& db_;
    OutputMode mode_;
    std::ostream& out_;
    std::ostream& err_;
};

} // namespace sqlitex::shell
