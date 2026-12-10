#include "shell_config.h"

#include <sqlitex/sqlite.h>

#include <algorithm>
#include <cctype>
#include <sstream>

namespace sqlitex::shell {

namespace {

std::string to_lower_ascii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

} // namespace

std::string_view output_mode_name(OutputMode mode) noexcept {
    switch (mode) {
    case OutputMode::Table:
        return "table";
    case OutputMode::Csv:
        return "csv";
    case OutputMode::Json:
        return "json";
    }
    return "table";
}

std::optional<OutputMode> parse_output_mode(std::string_view text) noexcept {
    std::string const lower = to_lower_ascii(text);
    if (lower == "table") {
        return OutputMode::Table;
    }
    if (lower == "csv") {
        return OutputMode::Csv;
    }
    if (lower == "json") {
        return OutputMode::Json;
    }
    return std::nullopt;
}

std::expected<CliOptions, std::string> parse_cli_args(
    std::span<const std::string> args) {
    CliOptions opts;
    std::vector<std::string> positionals;
    bool end_of_options = false;

    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string_view const arg = args[i];

        if (!end_of_options && arg == "--") {
            end_of_options = true;
            continue;
        }

        if (!end_of_options && arg.starts_with('-') && arg.size() > 1) {
            if (arg == "-h" || arg == "--help") {
                opts.show_help = true;
                return opts;
            }
            if (arg == "-v" || arg == "--version") {
                opts.show_version = true;
                return opts;
            }
            if (arg == "--readonly") {
                opts.readonly = true;
                continue;
            }
            if (arg == "-m" || arg == "--mode") {
                if (i + 1 >= args.size()) {
                    return std::unexpected("Missing value for " +
                                           std::string(arg));
                }
                auto parsed = parse_output_mode(args[++i]);
                if (!parsed) {
                    return std::unexpected("Invalid output mode '" + args[i] +
                                           "' (expected table, csv, or json)");
                }
                opts.mode = *parsed;
                continue;
            }
            if (arg.starts_with("--mode=")) {
                std::string_view const val = arg.substr(7);
                auto parsed = parse_output_mode(val);
                if (!parsed) {
                    return std::unexpected("Invalid output mode '" +
                                           std::string(val) +
                                           "' (expected table, csv, or json)");
                }
                opts.mode = *parsed;
                continue;
            }
            if (arg == "-c" || arg == "--command") {
                if (i + 1 >= args.size()) {
                    return std::unexpected("Missing SQL argument for " +
                                           std::string(arg));
                }
                opts.commands.push_back(args[++i]);
                continue;
            }
            if (arg.starts_with("--command=")) {
                opts.commands.emplace_back(arg.substr(10));
                continue;
            }
            return std::unexpected("Unknown option: " + std::string(arg));
        }

        positionals.emplace_back(arg);
    }

    if (positionals.size() > 2) {
        return std::unexpected(
            "Too many positional arguments (expected at most [database] "
            "[SQL])");
    }

    if (!positionals.empty()) {
        opts.database_path = positionals[0];
    }

    if (positionals.size() == 2) {
        if (!opts.commands.empty()) {
            return std::unexpected(
                "Cannot combine -c/--command with a positional SQL argument");
        }
        opts.commands.push_back(positionals[1]);
    }

    return opts;
}

std::string format_usage() {
    std::ostringstream oss;
    oss << "Usage: sqlitex-shell [options] [database [SQL]]\n"
        << "\n"
        << "Options:\n"
        << "  -c, --command <SQL>     Execute SQL (repeatable; uses :memory: "
           "if no database given)\n"
        << "  -m, --mode <mode>       Output mode: table (default), csv, json\n"
        << "      --readonly          Open database in read-only mode\n"
        << "  -h, --help              Show this help message and exit\n"
        << "  -v, --version           Show sqlitex and SQLite versions and "
           "exit\n"
        << "  --                      Stop parsing options\n"
        << "\n"
        << "Positional arguments:\n"
        << "  database                Path to SQLite database file (default: "
           ":memory:)\n"
        << "  SQL                     Optional SQL string to execute and exit\n"
        << "\n"
        << "Dot-commands (at a fresh prompt or script line):\n"
        << "  .help                   Show dot-command help\n"
        << "  .mode [table|csv|json]  Show or set output mode\n"
        << "  .tables [pattern]       List tables and views (optional LIKE "
           "pattern)\n"
        << "  .schema [pattern]       Show CREATE statements (optional LIKE "
           "pattern)\n"
        << "  .quit [code]            Exit shell (alias: .exit)\n";
    return oss.str();
}

std::string format_version() {
    std::ostringstream oss;
    oss << "sqlitex-shell " << SQLITEX_VERSION_STRING << " (SQLite "
        << sqlitex::libversion() << ")\n";
    return oss.str();
}

} // namespace sqlitex::shell
