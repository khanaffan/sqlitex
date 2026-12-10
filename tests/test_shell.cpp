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

#ifndef _WIN32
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
    std::string const prefix =
        "sqlitex_shell_test_" + std::to_string(++counter) + "_";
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
                "json", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(slave_fd);

    auto read_until = [&](std::string& acc, std::string_view needle,
                          std::size_t from_pos = 0, int timeout_ms = 3000) {
        int elapsed = 0;
        while (acc.find(needle, from_pos) == std::string::npos &&
               elapsed < timeout_ms) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(master_fd, &rfds);
            timeval tv{0, 50'000};
            int const sr =
                ::select(master_fd + 1, &rfds, nullptr, nullptr, &tv);
            if (sr > 0 && FD_ISSET(master_fd, &rfds)) {
                char buf[512];
                ssize_t const n = ::read(master_fd, buf, sizeof(buf));
                if (n > 0) {
                    acc.append(buf, static_cast<std::size_t>(n));
                } else {
                    break;
                }
            }
            elapsed += 50;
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
#endif

#endif

} // namespace
