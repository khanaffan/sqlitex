#include "engine.h"
#include "formatter.h"
#include "line_editor.h"
#include "shell_config.h"

#include <gtest/gtest.h>
#include <sqlitex/database.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

using namespace sqlitex::shell;

std::string current_pid_str() {
#ifdef _WIN32
    return std::to_string(_getpid());
#else
    return std::to_string(static_cast<long>(::getpid()));
#endif
}

struct ProcessResult {
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
};

#ifdef SQLITEX_SHELL_EXECUTABLE

std::string shell_quote(std::string_view arg) {
#ifdef _WIN32
    std::string out = "\"";
    for (char ch : arg) {
        if (ch == '"') {
            out += "\\\"";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('"');
    return out;
#else
    std::string out = "'";
    for (char ch : arg) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
#endif
}

std::string read_file_text(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream oss;
    oss << f.rdbuf();
    return oss.str();
}

ProcessResult run_shell(const std::vector<std::string>& args,
                        std::string_view stdin_data = {}) {
    auto const tmp_dir = std::filesystem::temp_directory_path();
    static int counter = 0;
    std::string const prefix = "sqlitex_shell_test_" + current_pid_str() + "_" +
                               std::to_string(++counter) + "_";
    auto const in_path = tmp_dir / (prefix + "in.txt");
    auto const out_path = tmp_dir / (prefix + "out.txt");
    auto const err_path = tmp_dir / (prefix + "err.txt");

    {
        std::ofstream in_file(in_path, std::ios::binary);
        in_file.write(stdin_data.data(),
                      static_cast<std::streamsize>(stdin_data.size()));
    }

    std::string cmd = shell_quote(SQLITEX_SHELL_EXECUTABLE);
    for (const auto& a : args) {
        cmd += " ";
        cmd += shell_quote(a);
    }
    cmd += " < " + shell_quote(in_path.string());
    cmd += " > " + shell_quote(out_path.string());
    cmd += " 2> " + shell_quote(err_path.string());

    int raw_rc = std::system(cmd.c_str());
    ProcessResult res;
#ifdef _WIN32
    res.exit_code = raw_rc;
#else
    res.exit_code = WIFEXITED(raw_rc) ? WEXITSTATUS(raw_rc) : -1;
#endif
    res.stdout_text = read_file_text(out_path);
    res.stderr_text = read_file_text(err_path);

    std::error_code ec;
    std::filesystem::remove(in_path, ec);
    std::filesystem::remove(out_path, ec);
    std::filesystem::remove(err_path, ec);
    return res;
}

#endif

// ============================================================================
// CLI Argument Parsing Tests
// ============================================================================

TEST(ShellCliTest, DefaultsToInMemoryTable) {
    std::vector<std::string> args;
    auto parsed = parse_cli_args(args);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->database_path, ":memory:");
    EXPECT_EQ(parsed->mode, OutputMode::Table);
    EXPECT_FALSE(parsed->readonly);
    EXPECT_TRUE(parsed->commands.empty());
}

TEST(ShellCliTest, CommandFlagWithoutDatabaseUsesInMemory) {
    std::vector<std::string> args = {"-m", "json", "-c", "SELECT 1",
                                     "--command=SELECT 2"};
    auto parsed = parse_cli_args(args);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->database_path, ":memory:");
    EXPECT_EQ(parsed->mode, OutputMode::Json);
    ASSERT_EQ(parsed->commands.size(), 2u);
    EXPECT_EQ(parsed->commands[0], "SELECT 1");
    EXPECT_EQ(parsed->commands[1], "SELECT 2");
}

TEST(ShellCliTest, PositionalDatabaseAndSql) {
    std::vector<std::string> args = {"--mode=csv", "--readonly", "app.db",
                                     "SELECT 1"};
    auto parsed = parse_cli_args(args);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->database_path, "app.db");
    EXPECT_EQ(parsed->mode, OutputMode::Csv);
    EXPECT_TRUE(parsed->readonly);
    ASSERT_EQ(parsed->commands.size(), 1u);
    EXPECT_EQ(parsed->commands[0], "SELECT 1");
}

TEST(ShellCliTest, DoubleDashAllowsDashPrefixedPath) {
    std::vector<std::string> args = {"--", "-weird.db"};
    auto parsed = parse_cli_args(args);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->database_path, "-weird.db");
}

TEST(ShellCliTest, RejectsInvalidOptionsAndAmbiguousCombos) {
    EXPECT_FALSE(
        parse_cli_args(std::vector<std::string>{"--unknown"}).has_value());
    EXPECT_FALSE(
        parse_cli_args(std::vector<std::string>{"--mode", "xml"}).has_value());
    EXPECT_FALSE(parse_cli_args(std::vector<std::string>{"-c"}).has_value());
    EXPECT_FALSE(
        parse_cli_args(std::vector<std::string>{"a.db", "SELECT 1", "extra"})
            .has_value());
    EXPECT_FALSE(parse_cli_args(std::vector<std::string>{"-c", "SELECT 1",
                                                         "a.db", "SELECT 2"})
                     .has_value());
}

// ============================================================================
// Formatter & Sanitization Tests
// ============================================================================

TEST(ShellFormatterTest, SanitizesInvalidUtf8AndEscapesTableControls) {
    std::string bad = "ok";
    bad.push_back(static_cast<char>(0xFF));
    bad += "end";
    EXPECT_EQ(sanitize_utf8(bad),
              "ok\xEF\xBF\xBD"
              "end");

    std::string ctrl = "a\tb\nc\x1b[31mred";
    EXPECT_EQ(escape_table_cell(ctrl), "a\\tb\\nc\\x1B[31mred");
}

TEST(ShellFormatterTest, JsonStreamingHandlesEdgeCases) {
    sqlitex::Database db(":memory:");
    auto stmt = db.prepare(
        "SELECT 1 AS a, 1 AS a, NULL AS n, 9e999 AS inf_v, "
        "X'DEADBEEF' AS b, 'hi\"\\''' || char(10) AS t, CAST(X'FF' AS TEXT) AS "
        "bad");

    std::ostringstream out;
    ASSERT_TRUE(write_result_set(stmt, OutputMode::Json, out));
    EXPECT_EQ(out.str(),
              "{\"columns\":[\"a\",\"a\",\"n\",\"inf_v\",\"b\",\"t\",\"bad\"],"
              "\"rows\":[[1,1,null,null,\"DEADBEEF\",\"hi\\\"\\\\'\\n\","
              "\"\xEF\xBF\xBD\"]]}\n");
}

TEST(ShellFormatterTest, CsvQuotingAndEmptySelectAndDml) {
    sqlitex::Database db(":memory:");
    db.execute("CREATE TABLE t(a TEXT, b BLOB, c INTEGER)");
    db.execute("INSERT INTO t VALUES ('a, \"b\"\nc', X'01AB', NULL)");

    {
        auto stmt = db.prepare("SELECT a, b, c FROM t");
        std::ostringstream out;
        ASSERT_TRUE(write_result_set(stmt, OutputMode::Csv, out));
        EXPECT_EQ(out.str(), "a,b,c\n\"a, \"\"b\"\"\nc\",X'01AB',\n");
    }

    // 0-row SELECT still emits header
    {
        auto stmt = db.prepare("SELECT a, b FROM t WHERE 0");
        std::ostringstream out;
        ASSERT_TRUE(write_result_set(stmt, OutputMode::Csv, out));
        EXPECT_EQ(out.str(), "a,b\n");
    }

    // DML without RETURNING emits nothing
    {
        auto stmt = db.prepare("DELETE FROM t");
        std::ostringstream out;
        ASSERT_TRUE(write_result_set(stmt, OutputMode::Csv, out));
        EXPECT_TRUE(out.str().empty());
    }
}

TEST(ShellFormatterTest, TableBoundedSamplingStreamsLargeResults) {
    sqlitex::Database db(":memory:");
    auto stmt = db.prepare(
        "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM cnt "
        "WHERE x < 15) "
        "SELECT x, CASE WHEN x > 10 THEN 'very_long_late_value' ELSE 'v' END "
        "AS val FROM cnt");

    std::ostringstream out;
    ASSERT_TRUE(write_result_set(stmt, OutputMode::Table, out,
                                 /*table_sample_rows=*/5));
    std::string const text = out.str();
    EXPECT_NE(text.find("x | val\n"), std::string::npos);
    EXPECT_NE(text.find("15 | very_long_late_value\n"), std::string::npos);
}

// ============================================================================
// Line Editor & History Unit Tests
// ============================================================================

TEST(ShellLineEditorTest, Utf8CodepointCursorAndBackspace) {
    LineBuffer buf;
    buf.insert_utf8("aé日😀b");
    EXPECT_EQ(buf.cursor_codepoints(), 5u);

    EXPECT_TRUE(buf.move_left());
    EXPECT_EQ(buf.cursor_codepoints(), 4u);
    EXPECT_TRUE(buf.backspace()); // removes 😀 (4 bytes)
    EXPECT_EQ(buf.text(), "aé日b");
    EXPECT_EQ(buf.cursor_codepoints(), 3u);

    EXPECT_TRUE(buf.move_left()); // before 日
    EXPECT_TRUE(buf.del());       // deletes 日 (3 bytes)
    EXPECT_EQ(buf.text(), "aéb");
    EXPECT_EQ(buf.cursor_codepoints(), 2u);

    EXPECT_TRUE(buf.move_home());
    EXPECT_EQ(buf.cursor_bytes(), 0u);
    EXPECT_TRUE(buf.move_end());
    EXPECT_EQ(buf.cursor_bytes(), buf.text().size());
}

TEST(ShellLineEditorTest, InSessionHistoryNavigation) {
    SessionHistory hist(10);
    hist.add("SELECT 1;");
    hist.add("SELECT 1;"); // duplicate skipped
    hist.add("   ");       // whitespace skipped
    hist.add("SELECT 2;");
    EXPECT_EQ(hist.size(), 2u);

    auto up1 = hist.navigate_up("draft");
    ASSERT_TRUE(up1.has_value());
    EXPECT_EQ(*up1, "SELECT 2;");

    auto up2 = hist.navigate_up("ignored");
    ASSERT_TRUE(up2.has_value());
    EXPECT_EQ(*up2, "SELECT 1;");

    EXPECT_FALSE(hist.navigate_up("ignored").has_value());

    auto dn1 = hist.navigate_down();
    ASSERT_TRUE(dn1.has_value());
    EXPECT_EQ(*dn1, "SELECT 2;");

    auto dn2 = hist.navigate_down();
    ASSERT_TRUE(dn2.has_value());
    EXPECT_EQ(*dn2, "draft");
}

// ============================================================================
// Engine & Stream Execution Tests
// ============================================================================

TEST(ShellEngineTest, MultilineTriggersReturningAndDotCommands) {
    sqlitex::Database db(":memory:");
    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Json, out, err);

    std::istringstream script(
        "CREATE TABLE items(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT);\n"
        "CREATE TABLE log(msg TEXT);\n"
        "CREATE TRIGGER tr_items AFTER INSERT ON items\n"
        "BEGIN\n"
        "  INSERT INTO log VALUES ('added:' || NEW.name);\n"
        "END;\n"
        "INSERT INTO items(name) VALUES ('a;b') RETURNING id, name;\n"
        ".tables\n"
        ".schema items\n"
        "-- trailing comment only\n");

    int const rc = engine.run_stream(script);
    EXPECT_EQ(rc, 0) << err.str();
    EXPECT_TRUE(err.str().empty());
    EXPECT_NE(out.str().find(
                  "{\"columns\":[\"id\",\"name\"],\"rows\":[[1,\"a;b\"]]}\n"),
              std::string::npos);
    EXPECT_NE(out.str().find("items\nlog\n"), std::string::npos);
    // sqlite_sequence must be excluded from .tables
    EXPECT_EQ(out.str().find("sqlite_sequence"), std::string::npos);
    EXPECT_NE(out.str().find("CREATE TABLE items("), std::string::npos);
}

TEST(ShellEngineTest, StopsOnFirstErrorAndRejectsSqlInjectionInTables) {
    sqlitex::Database db(":memory:");
    db.execute("CREATE TABLE t1(x INTEGER)");
    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Json, out, err);

    // Parameterized .tables must not execute SQL injection payload
    auto res = engine.execute_dot_command(".tables \"' OR 1=1 --\"");
    EXPECT_EQ(res.status, DotCommandStatus::Ok);
    EXPECT_TRUE(out.str().empty());

    // Script stops at first error without executing subsequent statements
    std::istringstream script(
        "INSERT INTO t1 VALUES (1);\n"
        "SELECT * FROM nonexistent_table;\n"
        "INSERT INTO t1 VALUES (2);\n");
    int const rc = engine.run_stream(script);
    EXPECT_NE(rc, 0);
    EXPECT_FALSE(err.str().empty());
    EXPECT_EQ(db.query_value<int64_t>("SELECT COUNT(*) FROM t1"), 1);
}

TEST(ShellEngineTest,
     ScriptEofExecutesValidSemicolonlessSqlAndRejectsIncomplete) {
    {
        sqlitex::Database db(":memory:");
        std::ostringstream out;
        std::ostringstream err;
        ShellEngine engine(db, OutputMode::Json, out, err);
        std::istringstream script("SELECT 42 AS answer");
        EXPECT_EQ(engine.run_stream(script), 0);
        EXPECT_EQ(out.str(), "{\"columns\":[\"answer\"],\"rows\":[[42]]}\n");
    }
    {
        sqlitex::Database db(":memory:");
        std::ostringstream out;
        std::ostringstream err;
        ShellEngine engine(db, OutputMode::Json, out, err);
        std::istringstream script("SELECT 'unterminated");
        EXPECT_NE(engine.run_stream(script), 0);
        EXPECT_FALSE(err.str().empty());
    }
}

TEST(ShellEngineTest, ProgressHandlerInterruptsLongQuery) {
    sqlitex::Database db(":memory:");
    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Json, out, err);

    request_interrupt();
    bool const ok = engine.execute_sql(
        "WITH RECURSIVE r(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM r) "
        "SELECT * FROM r");
    clear_interrupt();

    EXPECT_FALSE(ok);
    EXPECT_NE(err.str().find("interrupted"), std::string::npos);
}

// ============================================================================
// Subprocess Integration Tests against sqlitex-shell executable
// ============================================================================

#ifdef SQLITEX_SHELL_EXECUTABLE

TEST(ShellIntegrationTest, HelpAndVersionAndPipedModes) {
    auto help = run_shell({"--help"});
    EXPECT_EQ(help.exit_code, 0);
    EXPECT_NE(help.stdout_text.find("Usage: sqlitex-shell"), std::string::npos);

    auto ver = run_shell({"--version"});
    EXPECT_EQ(ver.exit_code, 0);
    EXPECT_NE(ver.stdout_text.find("sqlitex-shell"), std::string::npos);

    auto piped = run_shell({"--mode", "json"},
                           "SELECT 1 AS x, 'hello' AS y;\n.mode csv\nSELECT 2 "
                           "AS a, 'b,c' AS d;\n");
    EXPECT_EQ(piped.exit_code, 0) << piped.stderr_text;
    EXPECT_TRUE(piped.stderr_text.empty());
    EXPECT_EQ(piped.stdout_text,
              "{\"columns\":[\"x\",\"y\"],\"rows\":[[1,\"hello\"]]}\n"
              "a,d\n2,\"b,c\"\n");
}

TEST(ShellIntegrationTest, FileDatabaseAndUnicodePathAndReadonly) {
    auto const db_path =
        std::filesystem::temp_directory_path() / "sqlitex_shell_caf\xC3\xA9.db";
    std::error_code ec;
    std::filesystem::remove(db_path, ec);

    auto create =
        run_shell({db_path.string(),
                   "CREATE TABLE t(v TEXT); INSERT INTO t VALUES ('ok');"});
    EXPECT_EQ(create.exit_code, 0) << create.stderr_text;

    auto read = run_shell(
        {"--readonly", "--mode=json", db_path.string(), "SELECT v FROM t"});
    EXPECT_EQ(read.exit_code, 0) << read.stderr_text;
    EXPECT_EQ(read.stdout_text, "{\"columns\":[\"v\"],\"rows\":[[\"ok\"]]}\n");

    auto ro_write = run_shell(
        {"--readonly", db_path.string(), "INSERT INTO t VALUES ('fail')"});
    EXPECT_NE(ro_write.exit_code, 0);
    EXPECT_FALSE(ro_write.stderr_text.empty());

    std::filesystem::remove(db_path, ec);
}

TEST(ShellIntegrationTest, ExitCodeAndErrorStopping) {
    auto custom_exit = run_shell({}, ".exit 7\nSELECT 1;\n");
    EXPECT_EQ(custom_exit.exit_code, 7);
    EXPECT_TRUE(custom_exit.stdout_text.empty());

    auto bad_cli = run_shell({"--nope"});
    EXPECT_EQ(bad_cli.exit_code, 2);
    EXPECT_FALSE(bad_cli.stderr_text.empty());
}

#ifndef _WIN32
TEST(ShellIntegrationTest, InteractivePtyEditingHistoryAndCtrlC) {
    int master_fd = ::posix_openpt(O_RDWR | O_NOCTTY);
    ASSERT_GE(master_fd, 0);
    ASSERT_EQ(::grantpt(master_fd), 0);
    ASSERT_EQ(::unlockpt(master_fd), 0);
    const char* slave_name = ::ptsname(master_fd);
    ASSERT_NE(slave_name, nullptr);

    int slave_fd = ::open(slave_name, O_RDWR | O_NOCTTY);
    ASSERT_GE(slave_fd, 0);

    termios orig_tio{};
    ASSERT_EQ(::tcgetattr(slave_fd, &orig_tio), 0);

    pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        ::close(master_fd);
        ::setsid();
        ::ioctl(slave_fd, TIOCSCTTY, 0);
        ::dup2(slave_fd, STDIN_FILENO);
        ::dup2(slave_fd, STDOUT_FILENO);
        ::dup2(slave_fd, STDERR_FILENO);
        if (slave_fd > STDERR_FILENO) {
            ::close(slave_fd);
        }
        ::execl(SQLITEX_SHELL_EXECUTABLE, SQLITEX_SHELL_EXECUTABLE, "--mode",
                "json", "--no-history", "--no-color",
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(slave_fd);

    auto read_until = [&](std::string& acc, std::string_view needle,
                          std::size_t from_pos = 0, int timeout_ms = 5000) {
        auto const deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (acc.find(needle, from_pos) == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(master_fd, &rfds);
            timeval tv{0, 50'000};
            int const sr =
                ::select(master_fd + 1, &rfds, nullptr, nullptr, &tv);
            if (sr > 0 && FD_ISSET(master_fd, &rfds)) {
                char buf[4096];
                ssize_t const n = ::read(master_fd, buf, sizeof(buf));
                if (n > 0) {
                    acc.append(buf, static_cast<std::size_t>(n));
                } else {
                    break;
                }
            }
        }
        return acc.find(needle, from_pos) != std::string::npos;
    };

    auto send = [&](std::string_view data) {
        ssize_t const n = ::write(master_fd, data.data(), data.size());
        EXPECT_EQ(n, static_cast<ssize_t>(data.size()));
    };

    std::string transcript;
    ASSERT_TRUE(read_until(transcript, "sqlitex> ")) << transcript;

    // Type "SELECT 19;", move left once (before ';'), backspace '9' -> "SELECT
    // 1;", Enter
    send("SELECT 19;\x1b[D\x7f\r");
    ASSERT_TRUE(read_until(transcript, "{\"columns\":[\"1\"],\"rows\":[[1]]}"))
        << transcript;
    ASSERT_TRUE(read_until(transcript, "sqlitex> ", transcript.rfind("rows")))
        << transcript;

    // Recall previous command with Up arrow and run it again
    std::size_t const before_up = transcript.size();
    send("\x1b[A\r");
    ASSERT_TRUE(read_until(transcript, "{\"columns\":[\"1\"],\"rows\":[[1]]}",
                           before_up))
        << transcript;
    ASSERT_TRUE(read_until(transcript, "sqlitex> ", transcript.rfind("rows")))
        << transcript;

    // Multiline SQL canceled with Ctrl-C returns cleanly to primary prompt
    std::size_t const before_multi = transcript.size();
    send("SELECT\r");
    ASSERT_TRUE(read_until(transcript, "   ...> ", before_multi)) << transcript;
    std::size_t const after_multi = transcript.size();
    send("\x03");
    ASSERT_TRUE(read_until(transcript, "sqlitex> ", after_multi)) << transcript;

    // Exit cleanly with Ctrl-D
    send("\x04");
    int status = 0;
    pid_t waited = 0;
    for (int i = 0; i < 60; ++i) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(master_fd, &rfds);
        timeval tv{0, 50'000};
        if (::select(master_fd + 1, &rfds, nullptr, nullptr, &tv) > 0 &&
            FD_ISSET(master_fd, &rfds)) {
            char buf[256];
            (void)::read(master_fd, buf, sizeof(buf));
        }
        waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            break;
        }
    }
    if (waited != pid) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
        FAIL() << "Shell did not exit after Ctrl-D. Transcript:\n"
               << transcript;
    }
    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);

    // Verify terminal ICANON/ECHO flags were restored
    termios final_tio{};
    ASSERT_EQ(::tcgetattr(master_fd, &final_tio), 0);
    EXPECT_EQ(final_tio.c_lflag & (ICANON | ECHO),
              orig_tio.c_lflag & (ICANON | ECHO));

    ::close(master_fd);
}

TEST(ShellIntegrationTest, InteractivePtyTabCompletionAndPersistentHistory) {
    auto const tmp_dir = std::filesystem::temp_directory_path() /
                         ("sqlitex_pty_hist_" + std::to_string(::getpid()));
    std::filesystem::create_directories(tmp_dir);
    auto const hist_path = tmp_dir / "history.txt";

    int master_fd = ::posix_openpt(O_RDWR | O_NOCTTY);
    ASSERT_GE(master_fd, 0);
    ASSERT_EQ(::grantpt(master_fd), 0);
    ASSERT_EQ(::unlockpt(master_fd), 0);
    const char* slave_name = ::ptsname(master_fd);
    ASSERT_NE(slave_name, nullptr);
    int slave_fd = ::open(slave_name, O_RDWR | O_NOCTTY);
    ASSERT_GE(slave_fd, 0);

    std::string const hist_str = hist_path.string();
    pid_t const pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        ::close(master_fd);
        ::setsid();
        ::ioctl(slave_fd, TIOCSCTTY, 0);
        ::dup2(slave_fd, STDIN_FILENO);
        ::dup2(slave_fd, STDOUT_FILENO);
        ::dup2(slave_fd, STDERR_FILENO);
        if (slave_fd > STDERR_FILENO) {
            ::close(slave_fd);
        }
        ::execl(SQLITEX_SHELL_EXECUTABLE, SQLITEX_SHELL_EXECUTABLE, "--mode",
                "json", "--no-color", "--history", hist_str.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(slave_fd);

    auto read_until = [&](std::string& acc, std::string_view needle,
                          std::size_t from_pos = 0, int timeout_ms = 5000) {
        auto const deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (acc.find(needle, from_pos) == std::string::npos &&
               std::chrono::steady_clock::now() < deadline) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(master_fd, &rfds);
            timeval tv{0, 50'000};
            if (::select(master_fd + 1, &rfds, nullptr, nullptr, &tv) > 0 &&
                FD_ISSET(master_fd, &rfds)) {
                char buf[4096];
                ssize_t const n = ::read(master_fd, buf, sizeof(buf));
                if (n > 0) {
                    acc.append(buf, static_cast<std::size_t>(n));
                } else {
                    break;
                }
            }
        }
        return acc.find(needle, from_pos) != std::string::npos;
    };
    auto send = [&](std::string_view data) {
        ASSERT_EQ(::write(master_fd, data.data(), data.size()),
                  static_cast<ssize_t>(data.size()));
    };

    std::string transcript;
    ASSERT_TRUE(read_until(transcript, "sqlitex> ")) << transcript;

    // Create a table and insert a row
    std::size_t pos = transcript.size();
    send(
        "CREATE TABLE gadgets(widget_label TEXT); INSERT INTO gadgets VALUES "
        "('sprocket');\r");
    ASSERT_TRUE(read_until(transcript, "('sprocket');\x1b[K\r\n", pos))
        << transcript;
    ASSERT_TRUE(
        read_until(transcript, "sqlitex> ", transcript.rfind("sprocket")))
        << transcript;

    // Tab-complete column name `widget_label` and table name `gadgets`
    pos = transcript.size();
    send("SELECT widget_\t FROM gadg\t;\r");
    ASSERT_TRUE(read_until(
        transcript,
        "{\"columns\":[\"widget_label\"],\"rows\":[[\"sprocket\"]]}", pos))
        << transcript;
    ASSERT_TRUE(read_until(transcript, "sqlitex> ", transcript.rfind("rows")))
        << transcript;

    // Exit with Ctrl-D so history is saved
    send("\x04");
    int status = 0;
    pid_t waited = 0;
    for (int i = 0; i < 60; ++i) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(master_fd, &rfds);
        timeval tv{0, 50'000};
        if (::select(master_fd + 1, &rfds, nullptr, nullptr, &tv) > 0 &&
            FD_ISSET(master_fd, &rfds)) {
            char buf[256];
            (void)::read(master_fd, buf, sizeof(buf));
        }
        waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            break;
        }
    }
    if (waited != pid) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
        FAIL() << "Shell did not exit cleanly";
    }
    ::close(master_fd);

    EXPECT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);

    // Verify history file was persisted with the completed command
    ASSERT_TRUE(std::filesystem::exists(hist_path));
    SessionHistory loaded;
    ASSERT_TRUE(loaded.load_from_file(hist_str));
    EXPECT_GE(loaded.size(), 2u);
    auto last = loaded.navigate_up("");
    ASSERT_TRUE(last.has_value());
    EXPECT_EQ(*last, "SELECT widget_label FROM gadgets;");

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}
#endif

#endif

// ============================================================================
// Phase 2 unit and engine tests
// ============================================================================

TEST(ShellCliTest, Phase2OptionsParsing) {
    auto res = parse_cli_args(std::vector<std::string>{
        "--no-color", "--no-history", "--history", "/tmp/h.txt", "--headers",
        "off", "--timer", "-c", "SELECT 1"});
    ASSERT_TRUE(res.has_value()) << res.error();
    EXPECT_TRUE(res->no_color);
    EXPECT_TRUE(res->no_history);
    ASSERT_TRUE(res->history_file.has_value());
    EXPECT_EQ(*res->history_file, "/tmp/h.txt");
    EXPECT_FALSE(res->show_headers);
    EXPECT_TRUE(res->show_timer);

    auto bad = parse_cli_args(std::vector<std::string>{"--headers=maybe"});
    EXPECT_FALSE(bad.has_value());
}

TEST(ShellFormatterTest, CsvParserAndHeadersToggle) {
    // RFC 4180 CSV parser: quotes, doubled quotes, embedded newline, CRLF
    std::istringstream csv(
        "id,note\r\n1,\"hello, \"\"world\"\"\"\r\n2,\"line1\nline2\"\n");
    std::vector<std::string> row;
    std::string err;

    ASSERT_TRUE(read_csv_row(csv, row, err)) << err;
    ASSERT_EQ(row.size(), 2u);
    EXPECT_EQ(row[0], "id");
    EXPECT_EQ(row[1], "note");

    ASSERT_TRUE(read_csv_row(csv, row, err)) << err;
    ASSERT_EQ(row.size(), 2u);
    EXPECT_EQ(row[0], "1");
    EXPECT_EQ(row[1], "hello, \"world\"");

    ASSERT_TRUE(read_csv_row(csv, row, err)) << err;
    ASSERT_EQ(row.size(), 2u);
    EXPECT_EQ(row[0], "2");
    EXPECT_EQ(row[1], "line1\nline2");

    EXPECT_FALSE(read_csv_row(csv, row, err));
    EXPECT_TRUE(err.empty());

    // Unterminated quote produces an error
    std::istringstream bad_csv("1,\"unterminated");
    EXPECT_FALSE(read_csv_row(bad_csv, row, err));
    EXPECT_FALSE(err.empty());

    // show_headers = false suppresses header in table and csv modes
    sqlitex::Database db(":memory:");
    {
        auto stmt = db.prepare("SELECT 42 AS answer");
        std::ostringstream out;
        ASSERT_TRUE(write_result_set(stmt, OutputMode::Csv, out,
                                     kDefaultTableSampleRows, false));
        EXPECT_EQ(out.str(), "42\n");
    }
    {
        auto stmt = db.prepare("SELECT 42 AS answer");
        std::ostringstream out;
        ASSERT_TRUE(write_result_set(stmt, OutputMode::Table, out,
                                     kDefaultTableSampleRows, false));
        EXPECT_EQ(out.str(), "42\n");
    }
}

TEST(ShellLineEditorTest, PersistentHistoryRoundTrip) {
    auto const tmp_dir =
        std::filesystem::temp_directory_path() / "sqlitex_hist_unit_test";
    std::filesystem::create_directories(tmp_dir);
    auto const hist_file = tmp_dir / "hist.txt";

    {
        SessionHistory hist;
        hist.add("SELECT 1;");
        hist.add("SELECT 'a\\b'\nFROM t;");
        hist.add("SELECT 'a\\b'\nFROM t;"); // deduplicated
        ASSERT_TRUE(hist.save_to_file(hist_file.string()));
    }

    SessionHistory loaded;
    ASSERT_TRUE(loaded.load_from_file(hist_file.string()));
    ASSERT_EQ(loaded.size(), 2u);
    EXPECT_EQ(loaded.navigate_up(""), "SELECT 'a\\b'\nFROM t;");
    EXPECT_EQ(loaded.navigate_up(""), "SELECT 1;");

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(ShellLineEditorTest, TabCompletionAndSyntaxHighlighting) {
    // Single match replaces token
    LineBuffer buf;
    buf.set("SEL");
    EXPECT_TRUE(apply_completion(buf, {"SELECT"}));
    EXPECT_EQ(buf.text(), "SELECT");

    // Multiple matches extend to longest common prefix
    buf.set("us");
    EXPECT_TRUE(apply_completion(buf, {"users_active", "users_archived"}));
    EXPECT_EQ(buf.text(), "users_a");
    // Second call at LCP returns false so caller can list options
    EXPECT_FALSE(apply_completion(buf, {"users_active", "users_archived"}));

    // Syntax highlighter wraps keywords, strings, numbers, comments, dot-cmds
    std::string const hl_sql = highlight_sql_line("SELECT 'hi', 42 -- comment");
    EXPECT_NE(hl_sql.find("\x1b[1;34mSELECT\x1b[0m"), std::string::npos);
    EXPECT_NE(hl_sql.find("\x1b[32m'hi'\x1b[0m"), std::string::npos);
    EXPECT_NE(hl_sql.find("\x1b[33m42\x1b[0m"), std::string::npos);
    EXPECT_NE(hl_sql.find("\x1b[90m-- comment\x1b[0m"), std::string::npos);

    std::string const hl_dot = highlight_sql_line(".tables foo");
    EXPECT_NE(hl_dot.find("\x1b[36m.tables\x1b[0m"), std::string::npos);
}

TEST(ShellEngineTest, ExtendedDotCommandsOpenReadDumpImport) {
    auto const tmp_dir =
        std::filesystem::temp_directory_path() / "sqlitex_p2_engine_test";
    std::filesystem::create_directories(tmp_dir);
    auto const csv_path = tmp_dir / "people.csv";
    auto const script_path = tmp_dir / "init.sql";
    auto const cycle_path = tmp_dir / "cycle.sql";
    auto const file_db_path = tmp_dir / "other.db";

    {
        std::ofstream f(csv_path, std::ios::binary);
        f << "name,bio\nAlice,\"likes, commas\"\nBob,\"line1\nline2\"\n";
    }
    {
        std::ofstream f(script_path);
        f << "CREATE TABLE from_script(k INTEGER);\n"
             "INSERT INTO from_script VALUES (99);\n";
    }
    {
        std::ofstream f(cycle_path);
        f << ".read \"" << cycle_path.string() << "\"\n";
    }

    sqlitex::Database db(":memory:");
    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Json, out, err);

    // .import creates table from CSV header and imports quoted/multiline rows
    auto imp =
        engine.execute_dot_command(".import \"" + csv_path.string() + "\" ppl");
    EXPECT_EQ(imp.status, DotCommandStatus::Ok) << err.str();

    ASSERT_TRUE(engine.execute_sql("SELECT name, bio FROM ppl ORDER BY name;"));
    EXPECT_EQ(out.str(),
              "{\"columns\":[\"name\",\"bio\"],"
              "\"rows\":[[\"Alice\",\"likes, commas\"],"
              "[\"Bob\",\"line1\\nline2\"]]}\n");
    out.str("");

    // .indexes and .databases
    ASSERT_TRUE(engine.execute_sql("CREATE INDEX idx_ppl_name ON ppl(name);"));
    auto idx_res = engine.execute_dot_command(".indexes ppl");
    EXPECT_EQ(idx_res.status, DotCommandStatus::Ok) << err.str();
    EXPECT_EQ(out.str(), "idx_ppl_name\n");
    out.str("");

    auto dbs_res = engine.execute_dot_command(".databases");
    EXPECT_EQ(dbs_res.status, DotCommandStatus::Ok) << err.str();
    EXPECT_NE(out.str().find("\"main\""), std::string::npos);
    out.str("");

    // .timer on writes timing to stderr, not stdout
    EXPECT_EQ(engine.execute_dot_command(".timer on").status,
              DotCommandStatus::Ok);
    ASSERT_TRUE(engine.execute_sql("SELECT 1;"));
    EXPECT_NE(err.str().find("Run Time: real "), std::string::npos);
    EXPECT_EQ(engine.execute_dot_command(".timer off").status,
              DotCommandStatus::Ok);
    out.str("");
    err.str("");

    // .headers off
    EXPECT_EQ(engine.execute_dot_command(".mode csv").status,
              DotCommandStatus::Ok);
    EXPECT_EQ(engine.execute_dot_command(".headers off").status,
              DotCommandStatus::Ok);
    ASSERT_TRUE(engine.execute_sql("SELECT 7 AS v;"));
    EXPECT_EQ(out.str(), "7\n");
    out.str("");
    EXPECT_EQ(engine.execute_dot_command(".headers on").status,
              DotCommandStatus::Ok);
    EXPECT_EQ(engine.execute_dot_command(".mode json").status,
              DotCommandStatus::Ok);

    // .dump round-trip into a brand-new database
    ASSERT_TRUE(engine.execute_sql(
        "CREATE TABLE mixed(a INT, b REAL, c TEXT, d BLOB);"
        "INSERT INTO mixed VALUES(1, 2.5, 'it''s ok', X'CAFE'), "
        "(NULL, NULL, NULL, NULL);"));
    auto dump_res = engine.execute_dot_command(".dump");
    EXPECT_EQ(dump_res.status, DotCommandStatus::Ok) << err.str();
    std::string const dump_sql = out.str();
    out.str("");

    {
        sqlitex::Database restored(":memory:");
        std::ostringstream rout;
        std::ostringstream rerr;
        ShellEngine reng(restored, OutputMode::Json, rout, rerr);
        ASSERT_TRUE(reng.execute_sql(dump_sql)) << rerr.str();
        ASSERT_TRUE(
            reng.execute_sql("SELECT a, b, c, d FROM mixed ORDER BY a;"));
        EXPECT_EQ(rout.str(),
                  "{\"columns\":[\"a\",\"b\",\"c\",\"d\"],"
                  "\"rows\":[[null,null,null,null],[1,2.5,\"it's ok\",\"CAFE\"]"
                  "]}\n");
    }

    // .read executes script and blocks infinite recursion
    auto read_ok =
        engine.execute_dot_command(".read \"" + script_path.string() + "\"");
    EXPECT_EQ(read_ok.status, DotCommandStatus::Ok) << err.str();
    ASSERT_TRUE(engine.execute_sql("SELECT k FROM from_script;"));
    EXPECT_EQ(out.str(), "{\"columns\":[\"k\"],\"rows\":[[99]]}\n");
    out.str("");

    auto read_cycle =
        engine.execute_dot_command(".read \"" + cycle_path.string() + "\"");
    EXPECT_EQ(read_cycle.status, DotCommandStatus::Error);
    EXPECT_NE(err.str().find("nesting limit"), std::string::npos);
    err.str("");

    // Tab completion includes dot-commands, subcommands, and live tables/cols
    auto dot_cands = engine.complete_input(".da", 3);
    ASSERT_EQ(dot_cands.size(), 1u);
    EXPECT_EQ(dot_cands[0], ".databases");

    auto bcv_cands = engine.complete_input(".bcv st", 7);
    ASSERT_EQ(bcv_cands.size(), 1u);
    EXPECT_EQ(bcv_cands[0], "status");

    auto schema_cands = engine.complete_input("SELECT from_sc", 14);
    ASSERT_EQ(schema_cands.size(), 1u);
    EXPECT_EQ(schema_cands[0], "from_script");

    // .open switches database; failed .open preserves current database
    auto bad_open = engine.execute_dot_command(
        ".open --readonly \"" + (tmp_dir / "missing.db").string() + "\"");
    EXPECT_EQ(bad_open.status, DotCommandStatus::Error);
    err.str("");
    // Old DB is still intact
    ASSERT_TRUE(engine.execute_sql("SELECT k FROM from_script;"));
    EXPECT_EQ(out.str(), "{\"columns\":[\"k\"],\"rows\":[[99]]}\n");
    out.str("");

    auto good_open =
        engine.execute_dot_command(".open \"" + file_db_path.string() + "\"");
    EXPECT_EQ(good_open.status, DotCommandStatus::Ok) << err.str();
    ASSERT_TRUE(engine.execute_sql("CREATE TABLE persisted(x INT);"));

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

TEST(ShellEngineTest, BcvCommandsBehavior) {
    sqlitex::Database db(":memory:");
    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Table, out, err);

    EXPECT_EQ(engine.execute_dot_command(".bcv help").status,
              DotCommandStatus::Ok);
    EXPECT_NE(out.str().find(".bcv init"), std::string::npos);
    out.str("");

    EXPECT_EQ(engine.execute_dot_command(".bcv status").status,
              DotCommandStatus::Ok);
#ifdef SQLITEX_HAS_BCVFS
    EXPECT_NE(out.str().find("bcVFS support: enabled"), std::string::npos);
    out.str("");

    auto const cache_dir =
        std::filesystem::temp_directory_path() / "sqlitex_bcv_shell_test";
    std::filesystem::create_directories(cache_dir);
    auto init_res = engine.execute_dot_command(
        ".bcv init \"" + cache_dir.string() + "\" shell_test_bcv");
    EXPECT_EQ(init_res.status, DotCommandStatus::Ok) << err.str();

    EXPECT_EQ(engine.execute_dot_command(".bcv status").status,
              DotCommandStatus::Ok);
    EXPECT_NE(out.str().find("shell_test_bcv"), std::string::npos);

    EXPECT_EQ(engine.execute_dot_command(".bcv vtab").status,
              DotCommandStatus::Ok)
        << err.str();

    std::error_code ec;
    std::filesystem::remove_all(cache_dir, ec);
#else
    EXPECT_NE(out.str().find("bcVFS support: disabled"), std::string::npos);
    auto init_res = engine.execute_dot_command(".bcv init /tmp/unused");
    EXPECT_EQ(init_res.status, DotCommandStatus::Error);
    EXPECT_NE(err.str().find("-DSQLITEX_BCVFS=ON"), std::string::npos);
#endif
}

TEST(ShellCliTest, Phase3EqpOption) {
    auto ok1 = parse_cli_args(
        std::vector<std::string>{"--eqp", "stats", "-c", "SELECT 1"});
    ASSERT_TRUE(ok1.has_value()) << ok1.error();
    EXPECT_EQ(ok1->eqp_mode, EqpMode::Stats);

    auto ok2 = parse_cli_args(std::vector<std::string>{"--eqp=full"});
    ASSERT_TRUE(ok2.has_value()) << ok2.error();
    EXPECT_EQ(ok2->eqp_mode, EqpMode::Full);

    EXPECT_FALSE(parse_cli_args(std::vector<std::string>{"--eqp", "bogus"}));
    EXPECT_FALSE(parse_cli_args(std::vector<std::string>{"--eqp"}));
}

TEST(ShellFormatterTest, UnicodeDisplayWidthAndQueryPlanTree) {
    EXPECT_EQ(utf8_display_width("hello"), 5u);
    // "日本" = 2 wide chars => 4 columns
    EXPECT_EQ(utf8_display_width("\xE6\x97\xA5\xE6\x9C\xAC"), 4u);
    // "e\u0301" (e + combining acute accent) => 1 display column
    EXPECT_EQ(utf8_display_width("e\xCC\x81"), 1u);

    // Table alignment with CJK wide chars
    sqlitex::Database db(":memory:");
    auto stmt = db.prepare("SELECT '\xE6\x97\xA5\xE6\x9C\xAC' AS k, 1 AS v");
    std::ostringstream out;
    ASSERT_TRUE(write_result_set(stmt, OutputMode::Table, out));
    // Header "k" (width 1) must be padded to 4 spaces to align with "日本"
    EXPECT_NE(out.str().find("k    | v\n"), std::string::npos) << out.str();
    EXPECT_NE(out.str().find("-----+--\n"), std::string::npos) << out.str();

    // Query plan tree with nested child + scanstatus annotation
    std::vector<QueryPlanRow> plan = {
        {2, 0, "SCAN items"},
        {5, 2, "SEARCH tags USING INDEX idx_tags (item_id=?)"},
    };
    sqlitex::ScanStatusEntry st;
    st.select_id = 2;
    st.nloop = 1;
    st.nvisit = 42;
    st.est = 40.0;
    std::ostringstream pout;
    ASSERT_TRUE(write_query_plan_tree(plan, pout, std::span{&st, 1}));
    EXPECT_NE(pout.str().find("QUERY PLAN\n"), std::string::npos);
    EXPECT_NE(pout.str().find("`--SCAN items [loops=1, rows=42, est=40.0]\n"),
              std::string::npos)
        << pout.str();
    EXPECT_NE(
        pout.str().find("   `--SEARCH tags USING INDEX idx_tags (item_id=?)\n"),
        std::string::npos)
        << pout.str();
}

TEST(ShellEngineTest, ExecutionPlanEqpExplainAndPlanAnalyze) {
    sqlitex::Database db(":memory:");
    db.execute(
        "CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT, score INT);"
        "CREATE INDEX idx_items_name ON items(name);"
        "INSERT INTO items VALUES (1, 'alpha', 10), (2, 'beta', 20), "
        "(3, 'gamma', 30);");

    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Json, out, err);

    // .plan <SQL> shows QUERY PLAN without mutating data
    auto p1 = engine.execute_dot_command(
        ".plan DELETE FROM items WHERE name = 'alpha'");
    EXPECT_EQ(p1.status, DotCommandStatus::Ok) << err.str();
    EXPECT_NE(out.str().find("QUERY PLAN\n"), std::string::npos);
    EXPECT_NE(out.str().find("idx_items_name"), std::string::npos) << out.str();
    EXPECT_EQ(db.query_value<int64_t>("SELECT COUNT(*) FROM items"), 3);
    out.str("");

    // .plan --analyze <SQL> executes and prints scanstatus + Stats summary
    auto p2 = engine.execute_dot_command(
        ".plan --analyze SELECT id FROM items WHERE name = 'beta'");
    EXPECT_EQ(p2.status, DotCommandStatus::Ok) << err.str();
    EXPECT_NE(out.str().find("QUERY PLAN\n"), std::string::npos);
    EXPECT_NE(out.str().find("loops="), std::string::npos) << out.str();
    EXPECT_NE(out.str().find("Stats: rows=1,"), std::string::npos) << out.str();
    out.str("");

    // EXPLAIN QUERY PLAN uses tree formatting in auto mode, raw rows when off
    ASSERT_TRUE(engine.execute_sql(
        "EXPLAIN QUERY PLAN SELECT * FROM items WHERE name = 'gamma';"));
    EXPECT_NE(out.str().find("QUERY PLAN\n`--"), std::string::npos)
        << out.str();
    out.str("");

    EXPECT_EQ(engine.execute_dot_command(".explain off").status,
              DotCommandStatus::Ok);
    ASSERT_TRUE(engine.execute_sql(
        "EXPLAIN QUERY PLAN SELECT * FROM items WHERE name = 'gamma';"));
    EXPECT_NE(out.str().find("\"columns\":[\"id\",\"parent\","),
              std::string::npos)
        << out.str();
    out.str("");
    EXPECT_EQ(engine.execute_dot_command(".explain auto").status,
              DotCommandStatus::Ok);

    // .eqp on prints plan before query results
    EXPECT_EQ(engine.execute_dot_command(".eqp on").status,
              DotCommandStatus::Ok);
    ASSERT_TRUE(
        engine.execute_sql("SELECT id FROM items WHERE name = 'alpha';"));
    EXPECT_NE(out.str().find("QUERY PLAN\n"), std::string::npos) << out.str();
    EXPECT_NE(out.str().find("\"rows\":[[1]]"), std::string::npos) << out.str();
    out.str("");

    // .eqp stats keeps stdout clean JSON and writes plan+stats to stderr
    EXPECT_EQ(engine.execute_dot_command(".eqp stats").status,
              DotCommandStatus::Ok);
    ASSERT_TRUE(
        engine.execute_sql("SELECT id FROM items WHERE name = 'beta';"));
    EXPECT_EQ(out.str(), "{\"columns\":[\"id\"],\"rows\":[[2]]}\n");
    EXPECT_NE(err.str().find("QUERY PLAN\n"), std::string::npos) << err.str();
    EXPECT_NE(err.str().find("Stats:"), std::string::npos) << err.str();
    out.str("");
    err.str("");

    // Completion for Phase 3 dot-commands and .eqp subcommands
    auto eqp_cands = engine.complete_input(".eqp st", 7);
    ASSERT_EQ(eqp_cands.size(), 1u);
    EXPECT_EQ(eqp_cands[0], "stats");

    auto plan_cands = engine.complete_input(".pl", 3);
    ASSERT_EQ(plan_cands.size(), 1u);
    EXPECT_EQ(plan_cands[0], ".plan");
}

TEST(ShellEngineTest, OutputRedirectionOnceAndBackupRestore) {
    auto const tmp_dir = std::filesystem::temp_directory_path() /
                         ("sqlitex_p3_io_test_" + current_pid_str());
    std::filesystem::create_directories(tmp_dir);
    auto const out_path = tmp_dir / "out.json";
    auto const once_path = tmp_dir / "once.json";
    auto const backup_path = tmp_dir / "backup.db";

    sqlitex::Database db(":memory:");
    db.execute(
        "CREATE TABLE kv(k TEXT PRIMARY KEY, v INT);"
        "INSERT INTO kv VALUES ('a', 1), ('b', 2);");

    std::ostringstream out;
    std::ostringstream err;
    ShellEngine engine(db, OutputMode::Json, out, err);

    // .output <file> redirects until .output stdout
    EXPECT_EQ(
        engine.execute_dot_command(".output \"" + out_path.string() + "\"")
            .status,
        DotCommandStatus::Ok)
        << err.str();
    ASSERT_TRUE(engine.execute_sql("SELECT k, v FROM kv ORDER BY k;"));
    EXPECT_TRUE(out.str().empty());
    EXPECT_EQ(engine.execute_dot_command(".output stdout").status,
              DotCommandStatus::Ok);
    EXPECT_EQ(read_file_text(out_path),
              "{\"columns\":[\"k\",\"v\"],\"rows\":[[\"a\",1],[\"b\",2]]}\n");

    // .once <file> redirects only the next statement, then restores stdout
    EXPECT_EQ(engine.execute_dot_command(".once \"" + once_path.string() + "\"")
                  .status,
              DotCommandStatus::Ok)
        << err.str();
    ASSERT_TRUE(engine.execute_sql("SELECT 10 AS x;"));
    EXPECT_TRUE(out.str().empty());
    EXPECT_EQ(read_file_text(once_path),
              "{\"columns\":[\"x\"],\"rows\":[[10]]}\n");

    ASSERT_TRUE(engine.execute_sql("SELECT 20 AS y;"));
    EXPECT_EQ(out.str(), "{\"columns\":[\"y\"],\"rows\":[[20]]}\n");
    out.str("");

    // .backup + .restore round-trip into a separate in-memory database
    EXPECT_EQ(
        engine.execute_dot_command(".backup \"" + backup_path.string() + "\"")
            .status,
        DotCommandStatus::Ok)
        << err.str();

    sqlitex::Database fresh(":memory:");
    std::ostringstream fout;
    std::ostringstream ferr;
    ShellEngine fengine(fresh, OutputMode::Json, fout, ferr);
    EXPECT_EQ(
        fengine.execute_dot_command(".restore \"" + backup_path.string() + "\"")
            .status,
        DotCommandStatus::Ok)
        << ferr.str();
    ASSERT_TRUE(fengine.execute_sql("SELECT k, v FROM kv ORDER BY k;"));
    EXPECT_EQ(fout.str(),
              "{\"columns\":[\"k\",\"v\"],\"rows\":[[\"a\",1],[\"b\",2]]}\n");

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

} // namespace
