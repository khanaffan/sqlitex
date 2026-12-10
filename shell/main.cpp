#include "engine.h"
#include "line_editor.h"
#include "shell_config.h"

#include <sqlitex/database.h>
#include <sqlitex/error.h>
#include <sqlitex/sqlite.h>

#include <cctype>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on
#endif

namespace {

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

#ifdef _WIN32

struct ConsoleUtf8Guard {
    UINT orig_out_cp = 0;
    ConsoleUtf8Guard() : orig_out_cp(GetConsoleOutputCP()) {
        if (orig_out_cp != 0) {
            SetConsoleOutputCP(CP_UTF8);
        }
    }
    ~ConsoleUtf8Guard() {
        if (orig_out_cp != 0) {
            SetConsoleOutputCP(orig_out_cp);
        }
    }
};

BOOL WINAPI win_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT) {
        sqlitex::shell::request_interrupt();
        return TRUE;
    }
    return FALSE;
}

void install_signal_handlers() {
    SetConsoleCtrlHandler(win_ctrl_handler, TRUE);
}

std::vector<std::string> collect_utf8_args(int argc, char* argv[]) {
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv != nullptr && wargc > 0) {
        std::vector<std::string> out;
        out.reserve(static_cast<std::size_t>(wargc - 1));
        for (int i = 1; i < wargc; ++i) {
            int const needed = WideCharToMultiByte(
                CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
            if (needed > 1) {
                std::string s(static_cast<std::size_t>(needed - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), needed,
                                    nullptr, nullptr);
                out.push_back(std::move(s));
            } else {
                out.emplace_back();
            }
        }
        LocalFree(wargv);
        return out;
    }

    std::vector<std::string> fallback;
    for (int i = 1; i < argc; ++i) {
        fallback.emplace_back(argv[i]);
    }
    return fallback;
}

#else

void posix_sigint_handler(int) {
    sqlitex::shell::request_interrupt();
}

void install_signal_handlers() {
    struct sigaction sa{};
    sa.sa_handler = posix_sigint_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
}

std::vector<std::string> collect_utf8_args(int argc, char* argv[]) {
    std::vector<std::string> out;
    if (argc > 1) {
        out.reserve(static_cast<std::size_t>(argc - 1));
        for (int i = 1; i < argc; ++i) {
            out.emplace_back(argv[i]);
        }
    }
    return out;
}

#endif

int run_interactive(sqlitex::shell::ShellEngine& engine,
                    const sqlitex::shell::CliOptions& opts) {
    std::cout << sqlitex::shell::format_version()
              << "Type \".help\" for usage hints.\n";

    sqlitex::shell::Terminal term;
    term.set_completer([&engine](std::string_view line, std::size_t cursor) {
        return engine.complete_input(line, cursor);
    });

    bool const no_color_env = []() {
        const char* val = std::getenv("NO_COLOR");
        return val != nullptr && val[0] != '\0';
    }();
    if (!opts.no_color && !no_color_env) {
        term.set_highlighter(sqlitex::shell::highlight_sql_line);
    }

    std::optional<std::string> history_path;
    if (!opts.no_history) {
        history_path = opts.history_file.has_value()
                           ? opts.history_file
                           : sqlitex::shell::default_history_path();
        if (history_path && !history_path->empty()) {
            (void)term.load_history(*history_path);
        }
    }

    struct HistorySaveGuard {
        const sqlitex::shell::Terminal& term;
        const std::optional<std::string>& path;
        ~HistorySaveGuard() {
            if (path && !path->empty()) {
                (void)term.save_history(*path);
            }
        }
    } const save_guard{term, history_path};

    std::string sql_buffer;

    for (;;) {
        sqlitex::shell::clear_interrupt();
        std::string_view const prompt =
            sql_buffer.empty() ? "sqlitex> " : "   ...> ";
        std::string line;
        auto const status = term.read_line(prompt, line);

        if (status == sqlitex::shell::ReadStatus::Interrupted) {
            sql_buffer.clear();
            continue;
        }
        if (status == sqlitex::shell::ReadStatus::Eof) {
            if (!sql_buffer.empty() &&
                !sqlitex::incomplete_status(sql_buffer).is_empty()) {
                std::cerr << "Warning: incomplete SQL discarded at EOF\n";
            }
            return 0;
        }
        if (status == sqlitex::shell::ReadStatus::Error) {
            std::cerr << "Error: terminal read failed\n";
            return 1;
        }

        if (sql_buffer.empty()) {
            std::string_view const trimmed = trim_view(line);
            if (trimmed.empty()) {
                continue;
            }
            term.add_history(line);
            if (trimmed.starts_with('.')) {
                auto res = engine.execute_dot_command(trimmed);
                if (res.status == sqlitex::shell::DotCommandStatus::Exit) {
                    return res.exit_code;
                }
                continue;
            }
        } else {
            term.add_history(line);
        }

        sql_buffer.append(line);
        sql_buffer.push_back('\n');

        auto const inc = sqlitex::incomplete_status(sql_buffer);
        if (inc.is_empty()) {
            sql_buffer.clear();
        } else if (inc.is_complete()) {
            sqlitex::shell::clear_interrupt();
            (void)engine.execute_sql(sql_buffer);
            sql_buffer.clear();
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
#ifdef _WIN32
    ConsoleUtf8Guard utf8_guard;
#endif
    install_signal_handlers();

    auto const args = collect_utf8_args(argc, argv);
    auto parsed = sqlitex::shell::parse_cli_args(args);
    if (!parsed) {
        std::cerr << "Error: " << parsed.error() << "\n"
                  << "Try 'sqlitex-shell --help' for usage.\n";
        return 2;
    }

    const auto& opts = *parsed;
    if (opts.show_help) {
        std::cout << sqlitex::shell::format_usage();
        return std::cout.good() ? 0 : 1;
    }
    if (opts.show_version) {
        std::cout << sqlitex::shell::format_version();
        return std::cout.good() ? 0 : 1;
    }

    sqlitex::Database db;
    try {
        sqlitex::OpenFlags const flags =
            opts.readonly
                ? sqlitex::OpenFlags{sqlitex::OpenFlag::ReadOnly}
                : (sqlitex::OpenFlag::ReadWrite | sqlitex::OpenFlag::Create);
        db = sqlitex::Database(opts.database_path, flags);
    } catch (const sqlitex::Error& e) {
        std::cerr << "Error: failed to open database '" << opts.database_path
                  << "': " << e.what() << "\n";
        return 1;
    }

    sqlitex::shell::ShellEngine engine(db, opts.mode, std::cout, std::cerr,
                                       opts.show_headers, opts.show_timer,
                                       opts.eqp_mode);

    if (!opts.commands.empty()) {
        for (const auto& cmd : opts.commands) {
            if (!engine.execute_sql(cmd)) {
                return 1;
            }
        }
        return 0;
    }

    if (!sqlitex::shell::Terminal::is_interactive()) {
        return engine.run_stream(std::cin);
    }

    return run_interactive(engine, opts);
}
