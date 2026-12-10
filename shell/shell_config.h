#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sqlitex::shell {

enum class OutputMode {
    Table,
    Csv,
    Json,
};

[[nodiscard]] std::string_view output_mode_name(OutputMode mode) noexcept;
[[nodiscard]] std::optional<OutputMode> parse_output_mode(
    std::string_view text) noexcept;

struct CliOptions {
    std::string database_path = ":memory:";
    std::vector<std::string> commands;
    OutputMode mode = OutputMode::Table;
    bool readonly = false;
    bool show_headers = true;
    bool show_timer = false;
    bool no_color = false;
    bool no_history = false;
    std::optional<std::string> history_file;
    bool show_help = false;
    bool show_version = false;
};

[[nodiscard]] std::expected<CliOptions, std::string> parse_cli_args(
    std::span<const std::string> args);

[[nodiscard]] std::string format_usage();
[[nodiscard]] std::string format_version();

} // namespace sqlitex::shell
