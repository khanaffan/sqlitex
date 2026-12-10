#include <sqlitex/sqlitex.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <string>
#include <vector>

namespace sqlitex {
namespace {

// ============================================================================
// Update, Commit, Rollback, Preupdate Hooks
// ============================================================================

TEST(DatabaseAdvancedTest, UpdateCommitRollbackHooks) {
    Database db(":memory:");
    db.execute("CREATE TABLE items(id INTEGER PRIMARY KEY, v INT);");

    std::vector<std::pair<ChangeOperation, int64_t>> updates;
    db.set_update_hook([&](ChangeOperation op, std::string_view schema,
                           std::string_view table, int64_t rowid) {
        EXPECT_EQ(schema, "main");
        EXPECT_EQ(table, "items");
        updates.emplace_back(op, rowid);
    });

    int commits = 0;
    int rollbacks = 0;
    bool allow_commit = true;

    db.set_commit_hook([&]() -> bool {
        ++commits;
        return allow_commit;
    });
    db.set_rollback_hook([&]() { ++rollbacks; });

    db.execute("INSERT INTO items VALUES (1, 10);");
    EXPECT_EQ(commits, 1);
    EXPECT_EQ(rollbacks, 0);
    ASSERT_EQ(updates.size(), 1U);
    EXPECT_EQ(updates[0].first, ChangeOperation::Insert);
    EXPECT_EQ(updates[0].second, 1);

    // Veto commit -> update_hook fires during INSERT before commit veto rolls
    // back
    allow_commit = false;
    EXPECT_THROW(db.execute("INSERT INTO items VALUES (2, 20);"), Error);
    EXPECT_EQ(commits, 2);
    EXPECT_EQ(rollbacks, 1);
    EXPECT_EQ(updates.size(), 2U);
    EXPECT_EQ(db.query_value<int64_t>("SELECT COUNT(*) FROM items;"), 1);

    // Clear hooks
    db.set_commit_hook({});
    db.set_rollback_hook({});
    db.set_update_hook({});
    db.execute("INSERT INTO items VALUES (3, 30);");
    EXPECT_EQ(commits, 2);
    EXPECT_EQ(updates.size(), 2U);
}

TEST(DatabaseAdvancedTest, PreupdateHook) {
    Database db(":memory:");
    db.execute("CREATE TABLE kv(k INTEGER PRIMARY KEY, v TEXT);");

    struct Event {
        ChangeOperation op = ChangeOperation::Insert;
        int64_t old_id = 0;
        int64_t new_id = 0;
        int cols = 0;
        int depth = 0;
        int blobwrite = -1;
        std::string old_v;
        std::string new_v;
    };
    std::vector<Event> events;

    db.set_preupdate_hook([&](const PreupdateContext& ctx) {
        Event ev;
        ev.op = ctx.op();
        ev.old_id = ctx.old_rowid();
        ev.new_id = ctx.new_rowid();
        ev.cols = ctx.count();
        ev.depth = ctx.depth();
        ev.blobwrite = ctx.blobwrite();
        if (ev.op == ChangeOperation::Update ||
            ev.op == ChangeOperation::Delete) {
            ev.old_v = std::string(ctx.old_value(1).get_text());
        }
        if (ev.op == ChangeOperation::Insert ||
            ev.op == ChangeOperation::Update) {
            ev.new_v = std::string(ctx.new_value(1).get_text());
        }
        events.push_back(std::move(ev));
    });

    db.execute("INSERT INTO kv VALUES (1, 'alpha');");
    db.execute("UPDATE kv SET v = 'beta' WHERE k = 1;");
    db.execute("DELETE FROM kv WHERE k = 1;");
    db.set_preupdate_hook({});

    ASSERT_EQ(events.size(), 3U);
    EXPECT_EQ(events[0].op, ChangeOperation::Insert);
    EXPECT_EQ(events[0].new_id, 1);
    EXPECT_EQ(events[0].cols, 2);
    EXPECT_EQ(events[0].depth, 0);
    EXPECT_EQ(events[0].blobwrite, -1);
    EXPECT_EQ(events[0].new_v, "alpha");

    EXPECT_EQ(events[1].op, ChangeOperation::Update);
    EXPECT_EQ(events[1].old_v, "alpha");
    EXPECT_EQ(events[1].new_v, "beta");

    EXPECT_EQ(events[2].op, ChangeOperation::Delete);
    EXPECT_EQ(events[2].old_v, "beta");
}

TEST(DatabaseAdvancedTest, TraceHookAndProgressHandler) {
    Database db(":memory:");
    db.execute("CREATE TABLE nums(n INT);");

    int stmt_traces = 0;
    int profile_traces = 0;
    int row_traces = 0;
    db.set_trace_hook(TraceFlag::Stmt | TraceFlag::Profile | TraceFlag::Row,
                      [&](const TraceEvent& ev) {
                          if (ev.type == TraceFlag::Stmt) {
                              ++stmt_traces;
                          } else if (ev.type == TraceFlag::Profile) {
                              ++profile_traces;
                              EXPECT_GE(ev.duration.count(), 0);
                          } else if (ev.type == TraceFlag::Row) {
                              ++row_traces;
                          }
                      });

    db.execute("INSERT INTO nums VALUES (1), (2), (3);");
    auto rows = db.query("SELECT n FROM nums;");
    EXPECT_EQ(rows.size(), 3U);
    EXPECT_GE(stmt_traces, 2);
    EXPECT_GE(profile_traces, 2);
    EXPECT_EQ(row_traces, 3);
    db.set_trace_hook(TraceFlag::None, {});

    // Progress handler interrupts a large recursive CTE
    int ticks = 0;
    db.set_progress_handler(10, [&]() -> bool { return ++ticks >= 3; });
    EXPECT_THROW(
        (void)db.query(
            "WITH RECURSIVE c(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM "
            "c WHERE x < 1000000) SELECT SUM(x) FROM c;"),
        Error);
    EXPECT_GE(ticks, 3);
    db.set_progress_handler(0, {});
}

// ============================================================================
// Savepoints (nested + exception rollback)
// ============================================================================

TEST(DatabaseAdvancedTest, SavepointsNestedAndRollback) {
    Database db(":memory:");
    db.execute("CREATE TABLE t(v INT);");

    {
        Database::Savepoint sp1(db, "outer");
        db.execute("INSERT INTO t VALUES (1);");

        {
            Database::Savepoint sp2(db, "inner");
            db.execute("INSERT INTO t VALUES (2);");
            sp2.rollback();
        }
        EXPECT_EQ(db.query_value<int64_t>("SELECT COUNT(*) FROM t;"), 1);

        try {
            Database::Savepoint sp3(db, "throwing");
            db.execute("INSERT INTO t VALUES (3);");
            throw std::runtime_error("boom");
        } catch (const std::runtime_error&) {
        }
        EXPECT_EQ(db.query_value<int64_t>("SELECT COUNT(*) FROM t;"), 1);

        db.execute("INSERT INTO t VALUES (4);");
        sp1.release();
    }

    EXPECT_EQ(db.query_value<int64_t>("SELECT SUM(v) FROM t;"), 5);
}

// ============================================================================
// Custom Collations & Collation-Needed Hook
// ============================================================================

TEST(DatabaseAdvancedTest, CollationsAndCollationNeeded) {
    Database db(":memory:");

    // Reverse ASCII collation
    db.create_collation("REV", [](std::string_view a, std::string_view b) {
        if (a < b) {
            return 1;
        }
        if (a > b) {
            return -1;
        }
        return 0;
    });

    db.execute("CREATE TABLE words(w TEXT);");
    db.execute("INSERT INTO words VALUES ('apple'), ('banana'), ('cherry');");

    auto rows = db.query("SELECT w FROM words ORDER BY w COLLATE REV;");
    ASSERT_EQ(rows.size(), 3U);
    EXPECT_EQ(rows[0][0].get_text(), "cherry");
    EXPECT_EQ(rows[2][0].get_text(), "apple");

    // On-demand collation registration via set_collation_needed
    int needed_calls = 0;
    db.set_collation_needed(
        [&](Database& d, TextEncoding /*rep*/, std::string_view name) {
            ++needed_calls;
            if (name == "LEN_ORDER") {
                d.create_collation(
                    name, [](std::string_view a, std::string_view b) -> int {
                        if (a.size() != b.size()) {
                            return a.size() < b.size() ? -1 : 1;
                        }
                        return a.compare(b);
                    });
            }
        });

    auto len_rows =
        db.query("SELECT w FROM words ORDER BY w COLLATE LEN_ORDER;");
    EXPECT_EQ(needed_calls, 1);
    ASSERT_EQ(len_rows.size(), 3U);
    EXPECT_EQ(len_rows[0][0].get_text(), "apple"); // len 5

    db.set_collation_needed({});
    db.drop_collation("REV");
}

// ============================================================================
// DbConfig, Limits, Status, Introspection, ClientData, FileControl
// ============================================================================

TEST(DatabaseAdvancedTest, ConfigLimitsStatusAndIntrospection) {
    Database db(":memory:");
    db.execute(
        "CREATE TABLE t(id INTEGER PRIMARY KEY AUTOINCREMENT, "
        "name TEXT NOT NULL COLLATE NOCASE);");

    // DbConfig boolean toggle
    bool prev_fk = db.db_config_get(DbConfig::EnableFKey);
    EXPECT_EQ(db.db_config(DbConfig::EnableFKey, prev_fk ? 0 : 1), !prev_fk);
    EXPECT_EQ(db.db_config_get(DbConfig::EnableFKey), !prev_fk);

    // SQLITE_DBCONFIG_VDBE_TRACE is only active in SQLITE_DEBUG builds
    if (compileoption_used("DEBUG")) {
        bool prev_trace = db.db_config_get(DbConfig::VdbeTrace);
        EXPECT_EQ(db.db_config(DbConfig::VdbeTrace, !prev_trace), !prev_trace);
        EXPECT_EQ(db.db_config(DbConfig::VdbeTrace, prev_trace), prev_trace);
    } else {
        EXPECT_THROW((void)db.db_config_get(DbConfig::VdbeTrace), Error);
    }

    // MainDbName (Database owns string storage!)
    db.set_main_db_name("primary_schema");
    EXPECT_EQ(db.db_name(0), std::optional<std::string_view>("primary_schema"));
    auto names = db.db_names();
    ASSERT_FALSE(names.empty());
    EXPECT_EQ(names[0], "primary_schema");
    db.set_main_db_name("main");

    // Limits
    int prev_max_sql = db.limit(LimitCategory::SqlLength);
    EXPECT_GT(prev_max_sql, 0);
    int old_val = db.set_limit(LimitCategory::SqlLength, 50000);
    EXPECT_EQ(old_val, prev_max_sql);
    EXPECT_EQ(db.limit(LimitCategory::SqlLength), 50000);
    EXPECT_EQ(db.set_limit(LimitCategory::SqlLength, prev_max_sql), 50000);
    EXPECT_THROW((void)db.set_limit(LimitCategory::SqlLength, -1), RangeError);

    // LimitCategory::Ctes (SQLITE_LIMIT_CTES, added in SQLite 3.55.0)
    int prev_ctes = db.limit(LimitCategory::Ctes);
    EXPECT_GT(prev_ctes, 0);
    EXPECT_EQ(db.set_limit(LimitCategory::Ctes, 1), prev_ctes);
    EXPECT_THROW(
        (void)db.query("WITH a AS (SELECT 1), b AS (SELECT 2), c AS (SELECT 3) "
                       "SELECT * FROM a, b, c;"),
        Error);
    EXPECT_EQ(db.set_limit(LimitCategory::Ctes, prev_ctes), 1);
    EXPECT_EQ(
        db.query_value<int64_t>(
            "WITH a AS (SELECT 1 x), b AS (SELECT 2 y), c AS (SELECT 3 z) "
            "SELECT x + y + z FROM a, b, c;"),
        6);

    // Status
    auto st = db.db_status(DbStatusOp::CacheUsed);
    EXPECT_GE(st.current, 0);

    // Rowid / changes / txn state / readonly / extended errcode / error_offset
    db.execute("INSERT INTO t(name) VALUES ('one'), ('two');");
    EXPECT_EQ(db.changes(), 2);
    EXPECT_EQ(db.changes64(), 2);
    EXPECT_EQ(db.total_changes(), 2);
    EXPECT_EQ(db.total_changes64(), 2);
    db.set_last_insert_rowid(42);
    EXPECT_EQ(db.last_insert_rowid(), 42);

    EXPECT_TRUE(db.is_autocommit());
    EXPECT_EQ(db.txn_state("main"), TxnState::None);
    EXPECT_EQ(db.db_readonly("main"), DbReadOnlyState::ReadWrite);
    EXPECT_FALSE(db.is_readonly("main"));
    EXPECT_EQ(db.db_readonly("no_such_db"), DbReadOnlyState::NoSuchSchema);

    db.begin_transaction(TransactionMode::Immediate);
    EXPECT_FALSE(db.is_autocommit());
    EXPECT_EQ(db.txn_state("main"), TxnState::Write);
    db.commit();

    EXPECT_FALSE(db.is_interrupted());
    db.set_extended_result_codes(true);

    // error_offset on syntax error
    EXPECT_THROW(db.execute("SELECT * FORM t;"), Error);
    EXPECT_GE(db.error_offset(), 0);

    // Table column metadata
    EXPECT_TRUE(db.table_exists("t"));
    EXPECT_FALSE(db.table_exists("does_not_exist"));
    auto meta_id = db.table_column_metadata("t", "id");
    EXPECT_EQ(meta_id.data_type, "INTEGER");
    EXPECT_TRUE(meta_id.primary_key);
    EXPECT_TRUE(meta_id.auto_increment);
    auto meta_name = db.table_column_metadata("t", "name");
    EXPECT_EQ(meta_name.data_type, "TEXT");
    EXPECT_EQ(meta_name.collation_sequence, "NOCASE");
    EXPECT_TRUE(meta_name.not_null);

    // Active statements iteration
    {
        auto s1 = db.prepare("SELECT 1;");
        auto s2 = db.prepare("SELECT 2;");
        auto active = db.active_statements();
        EXPECT_EQ(active.size(), 2U);
        EXPECT_NE(db.next_stmt(nullptr), nullptr);
    }

    // Memory / cache maintenance & setlk_timeout / busy_handler / autovacuum
    EXPECT_NO_THROW(db.db_release_memory());
    EXPECT_NO_THROW(db.db_cacheflush());
    EXPECT_NO_THROW(
        db.setlk_timeout(std::chrono::milliseconds{100}, SetlkFlag::None));
    EXPECT_NO_THROW(db.set_busy_handler([](int) { return false; }));
    EXPECT_NO_THROW(db.set_busy_handler({}));
    EXPECT_NO_THROW(
        db.set_autovacuum_pages([](std::string_view, unsigned int, unsigned int,
                                   unsigned int) { return 0U; }));
    EXPECT_NO_THROW(db.set_autovacuum_pages({}));
    EXPECT_NO_THROW(db.enable_load_extension(false));
    EXPECT_NO_THROW(db.unlock_notify({}));

    // file_control (SQLITE_FCNTL_PERSIST_WAL = 10 -> query with -1)
    int persist = -1;
    int fc_rc = db.file_control("main", 10, &persist);
    EXPECT_TRUE(fc_rc == SQLITE_OK || fc_rc == SQLITE_NOTFOUND);
}

TEST(DatabaseAdvancedTest, ClientDataLifetime) {
    static std::atomic<int> destroyed{0};
    destroyed.store(0);
    {
        Database db(":memory:");
        int* payload = new int(12345);
        db.set_clientdata("test.key", payload, [](void* p) {
            delete static_cast<int*>(p);
            destroyed.fetch_add(1);
        });
        auto* got = static_cast<int*>(db.get_clientdata("test.key"));
        ASSERT_NE(got, nullptr);
        EXPECT_EQ(*got, 12345);
        EXPECT_EQ(db.get_clientdata("missing.key"), nullptr);
    }
    // Closing the database must invoke the clientdata destructor!
    EXPECT_EQ(destroyed.load(), 1);
}

TEST(DatabaseAdvancedTest, ExecCallbackAbortHandling) {
    Database db(":memory:");
    db.execute(
        "CREATE TABLE nums(n INT); INSERT INTO nums VALUES (1),(2),(3);");

    int rows_seen = 0;
    // Returning false from RowCallback aborts cleanly without throwing.
    EXPECT_NO_THROW(
        db.exec("SELECT n FROM nums ORDER BY n;",
                [&](std::span<const std::optional<std::string_view>> /*vals*/,
                    std::span<const std::string_view> /*cols*/) -> bool {
                    ++rows_seen;
                    return false; // stop after first row
                }));
    EXPECT_EQ(rows_seen, 1);

    // SQLITE_ABORT raised by SQL/UDF (not by row callback returning false)
    // must NOT be swallowed.
    db.create_function("force_abort", 0,
                       [](FunctionContext& ctx, std::span<const Value>) {
                           ctx.set_error("forced abort");
                           ctx.set_error_code(ErrorCode::Abort);
                       });
    EXPECT_THROW(
        db.exec("SELECT force_abort();",
                [](std::span<const std::optional<std::string_view>>,
                   std::span<const std::string_view>) { return true; }),
        AbortError);
}

TEST(DatabaseAdvancedTest, CloseStrictAndTryClose) {
    Database db(":memory:");
    db.execute("CREATE TABLE t(x INT);");

    {
        auto stmt = db.prepare("SELECT x FROM t;");
        // Active unfinalized statement causes sqlite3_close() -> SQLITE_BUSY
        auto res = db.try_close();
        EXPECT_FALSE(res.has_value());
        EXPECT_EQ(res.error().error_code(), ErrorCode::Busy);
        EXPECT_TRUE(static_cast<bool>(db));

        EXPECT_THROW(db.close_strict(), BusyError);
        EXPECT_TRUE(static_cast<bool>(db));
    }

    // Once statement is finalized, close_strict() succeeds cleanly
    EXPECT_NO_THROW(db.close_strict());
    EXPECT_FALSE(static_cast<bool>(db));
    EXPECT_TRUE(db.try_close().has_value());
}

TEST(DatabaseAdvancedTest, SerializedDatabaseAllocateAndCapacity) {
    Database src(":memory:");
    src.execute("CREATE TABLE t(x INT); INSERT INTO t VALUES (77);");
    auto serialized = src.serialize();

    const int64_t cap = serialized.size() + 4096;
    auto buf = SerializedDatabase::allocate(serialized.size(), cap);
    ASSERT_TRUE(buf);
    EXPECT_EQ(buf.size(), serialized.size());
    EXPECT_EQ(buf.capacity(), cap);
    std::copy_n(serialized.data(), serialized.size(), buf.data());

    Database dst(":memory:");
    dst.deserialize("main", std::move(buf),
                    DeserializeFlag::FreeOnClose | DeserializeFlag::Resizeable);
    EXPECT_EQ(dst.query_value<int64_t>("SELECT x FROM t;"), 77);
    dst.execute("INSERT INTO t VALUES (88);");
    EXPECT_EQ(dst.query_value<int64_t>("SELECT COUNT(*) FROM t;"), 2);
}

TEST(DatabaseAdvancedTest, TypedFileControlsAndTxnAndLimit) {
    auto tmp = std::filesystem::temp_directory_path() /
               "sqlitex_test_file_controls.db";
    std::filesystem::remove(tmp);

    {
        Database db(tmp.string());
        db.execute("CREATE TABLE fc(x INT); INSERT INTO fc VALUES (1);");

        EXPECT_FALSE(db.file_control_vfs_name().empty());
        EXPECT_NO_THROW(db.file_control_size_hint(8192));
        EXPECT_NO_THROW(db.file_control_chunk_size(4096));
        EXPECT_FALSE(db.file_control_has_moved());
        EXPECT_GE(db.file_control_lockstate(), 0);
        EXPECT_GE(db.file_control_data_version(), 0U);
        EXPECT_NE(db.file_control_file_pointer(), nullptr);
        EXPECT_NE(db.file_control_vfs_pointer(), nullptr);
        EXPECT_GE(db.file_control_reserve_bytes(), 0);
        // SQLITE_FCNTL_LOCK_TIMEOUT sets the timeout and returns the previous
        // value (no separate query mode exists in SQLite).
        EXPECT_EQ(
            db.file_control_set_lock_timeout(std::chrono::milliseconds{250}),
            std::chrono::milliseconds{0});
        EXPECT_EQ(
            db.file_control_set_lock_timeout(std::chrono::milliseconds{0}),
            std::chrono::milliseconds{250});
        EXPECT_THROW((void)db.file_control_set_lock_timeout(
                         std::chrono::milliseconds{-1}),
                     RangeError);
        EXPECT_THROW((void)db.file_control_set_mmap_size(-1), RangeError);
        EXPECT_THROW((void)db.file_control_set_reserve_bytes(-1), RangeError);
        EXPECT_THROW((void)db.file_control_set_reserve_bytes(256), RangeError);
        EXPECT_THROW((void)db.file_control_set_size_limit(-1), RangeError);

        bool orig_psow = db.file_control_powersafe_overwrite();
        EXPECT_EQ(db.file_control_set_powersafe_overwrite(!orig_psow),
                  !orig_psow);
        EXPECT_EQ(db.file_control_powersafe_overwrite(), !orig_psow);
        EXPECT_EQ(db.file_control_set_powersafe_overwrite(orig_psow),
                  orig_psow);

        EXPECT_NO_THROW(db.file_control_reset_cache());

        // TxnState::NoSuchSchema for missing schema
        EXPECT_EQ(db.txn_state("no_such_schema_xyz"), TxnState::NoSuchSchema);
        // LimitCategory::ParserDepth
        EXPECT_GT(db.limit(LimitCategory::ParserDepth), 0);
    }

    std::filesystem::remove(tmp);
}

TEST(DatabaseAdvancedTest, ClosedDatabaseGuards) {
    Database closed;
    EXPECT_FALSE(static_cast<bool>(closed));

    // Operations requiring an open handle throw MisuseError instead of UB.
    EXPECT_THROW(closed.execute("SELECT 1;"), MisuseError);
    EXPECT_THROW(
        closed.exec("SELECT 1;",
                    [](std::span<const std::optional<std::string_view>>,
                       std::span<const std::string_view>) { return true; }),
        MisuseError);
    EXPECT_THROW((void)closed.prepare("SELECT 1;"), MisuseError);
    EXPECT_THROW((void)closed.db_config(DbConfig::Defensive, true),
                 MisuseError);
    EXPECT_THROW((void)closed.db_config_get(DbConfig::Defensive), MisuseError);
    EXPECT_THROW((void)closed.limit(LimitCategory::SqlLength), MisuseError);
    EXPECT_THROW((void)closed.set_limit(LimitCategory::SqlLength, 1024),
                 MisuseError);
    EXPECT_THROW((void)closed.db_status(DbStatusOp::CacheUsed), MisuseError);
    EXPECT_THROW((void)closed.txn_state(), MisuseError);
    EXPECT_THROW((void)closed.db_readonly(), MisuseError);
    EXPECT_THROW((void)closed.is_readonly(), MisuseError);
    EXPECT_THROW((void)closed.db_filename(), MisuseError);
    EXPECT_THROW((void)closed.db_names(), MisuseError);
    EXPECT_THROW((void)closed.active_statements(), MisuseError);
    EXPECT_THROW((void)closed.get_clientdata("k"), MisuseError);
    EXPECT_THROW((void)closed.file_control_vfs_name(), MisuseError);
    EXPECT_THROW((void)closed.file_control_set_lock_timeout(
                     std::chrono::milliseconds{10}),
                 MisuseError);
    EXPECT_THROW(closed.set_busy_timeout(std::chrono::milliseconds{10}),
                 MisuseError);
    EXPECT_THROW(closed.interrupt(), MisuseError);
    EXPECT_THROW(closed.wal_checkpoint(), MisuseError);
    EXPECT_THROW(closed.create_collation(
                     "c", [](std::string_view, std::string_view) { return 0; }),
                 MisuseError);

    auto try_res = closed.try_prepare("SELECT 1;");
    ASSERT_FALSE(try_res.has_value());
    EXPECT_EQ(try_res.error().error_code(), ErrorCode::Misuse);

    // noexcept accessors safely return sentinel defaults on a closed handle.
    EXPECT_EQ(closed.last_insert_rowid(), 0);
    EXPECT_EQ(closed.changes(), 0);
    EXPECT_EQ(closed.changes64(), 0);
    EXPECT_EQ(closed.total_changes(), 0);
    EXPECT_EQ(closed.total_changes64(), 0);
    EXPECT_EQ(closed.error_code(), ErrorCode::Misuse);
    EXPECT_TRUE(closed.errmsg().empty());
    EXPECT_EQ(closed.error_offset(), -1);
    EXPECT_EQ(closed.system_errno(), 0);
    EXPECT_FALSE(closed.is_interrupted());
    EXPECT_TRUE(closed.is_autocommit());
    EXPECT_FALSE(closed.db_name(0).has_value());
    EXPECT_EQ(closed.next_stmt(), nullptr);
}

TEST(DatabaseAdvancedTest, TraceEventTriggerExpandedSqlAndClose) {
    bool saw_expanded = false;
    bool saw_trigger = false;
    bool saw_close = false;

    {
        Database db(":memory:");
        db.execute(
            "CREATE TABLE a(x INT);"
            "CREATE TABLE b(y INT);"
            "CREATE TRIGGER tr AFTER INSERT ON a BEGIN "
            "  INSERT INTO b VALUES (NEW.x * 2); "
            "END;");

        db.set_trace_hook(
            TraceFlag::Stmt | TraceFlag::Close, [&](const TraceEvent& ev) {
                if (ev.type == TraceFlag::Stmt) {
                    if (ev.is_trigger()) {
                        saw_trigger = true;
                    }
                    if (ev.expanded_sql().find("42") != std::string::npos) {
                        saw_expanded = true;
                    }
                } else if (ev.type == TraceFlag::Close) {
                    saw_close = (ev.close_db() != nullptr);
                }
            });

        auto stmt = db.prepare("INSERT INTO a VALUES (?);");
        stmt.bind(1, 42);
        stmt.execute();
    }

    EXPECT_TRUE(saw_expanded);
    EXPECT_TRUE(saw_trigger);
    EXPECT_TRUE(saw_close);
}

TEST(DatabaseAdvancedTest, PersistentAuthorizerAndScopedPolicyCoexistence) {
    Database db(":memory:");
    db.execute("CREATE TABLE t(x INT);");

    int persistent_calls = 0;
    db.set_authorizer([&](const AuthorizerRequest& req) -> AuthorizerResult {
        ++persistent_calls;
        return req.action == AuthorizerAction::Delete ? AuthorizerResult::Deny
                                                      : AuthorizerResult::Allow;
    });

    db.execute("INSERT INTO t VALUES (1);");
    EXPECT_GT(persistent_calls, 0);
    EXPECT_THROW(db.execute("DELETE FROM t;"), Error);

    // ScopedPolicy takes precedence while active, then restores persistent
    // authorizer on scope exit.
    {
        ScopedPolicy ro(db);
        ro.read_only();
        // Installing a new persistent authorizer while ScopedPolicy is active
        // is rejected.
        EXPECT_THROW(db.set_authorizer([](const AuthorizerRequest&) {
            return AuthorizerResult::Allow;
        }),
                     MisuseError);
        EXPECT_THROW(db.execute("INSERT INTO t VALUES (2);"), Error);
    }

    // Back to persistent authorizer: INSERT allowed, DELETE still denied.
    EXPECT_NO_THROW(db.execute("INSERT INTO t VALUES (2);"));
    EXPECT_THROW(db.execute("DELETE FROM t;"), Error);

    // Clearing restores unrestricted access.
    db.set_authorizer({});
    EXPECT_NO_THROW(db.execute("DELETE FROM t;"));
}

TEST(DatabaseAdvancedTest, DeserializeValidationAndMutableSpanOverload) {
    Database src(":memory:");
    src.execute("CREATE TABLE t(x INT); INSERT INTO t VALUES (10);");
    auto image = src.serialize();
    const auto image_bytes = image.bytes();

    // 1. SerializedDatabase without FreeOnClose rejects Resizeable and
    //    max_buf_size > capacity.
    {
        Database dst(":memory:");
        auto copy1 = SerializedDatabase::copy_from(image_bytes);
        EXPECT_THROW(dst.deserialize("main", std::move(copy1),
                                     DeserializeFlag::Resizeable),
                     MisuseError);

        auto copy2 = SerializedDatabase::copy_from(image_bytes);
        const int64_t oversized = copy2.capacity() + 4096;
        EXPECT_THROW(dst.deserialize("main", std::move(copy2),
                                     DeserializeFlag::ReadOnly, oversized),
                     MisuseError);
    }

    // 2. Borrowed const span without FreeOnClose rejects non-ReadOnly,
    //    Resizeable, and max_buf_size > data.size(); allows ReadOnly.
    {
        Database dst(":memory:");
        EXPECT_THROW(dst.deserialize("main", image_bytes, DeserializeFlags{}),
                     MisuseError);
        EXPECT_THROW(dst.deserialize("main", image_bytes,
                                     DeserializeFlag::ReadOnly |
                                         DeserializeFlag::Resizeable),
                     MisuseError);
        EXPECT_THROW(
            dst.deserialize("main", image_bytes, DeserializeFlag::ReadOnly,
                            static_cast<int64_t>(image_bytes.size()) + 4096),
            MisuseError);

        EXPECT_NO_THROW(
            dst.deserialize("main", image_bytes, DeserializeFlag::ReadOnly));
        EXPECT_EQ(dst.query_value<int64_t>("SELECT x FROM t;"), 10);
    }

    // 3. Mutable span overload validates db_size and supports in-place writes
    //    bounded by buffer.size() without FreeOnClose.
    {
        std::vector<std::byte> caller_buf(image_bytes.size() + 16384,
                                          std::byte{0});
        std::copy(image_bytes.begin(), image_bytes.end(), caller_buf.begin());

        Database dst(":memory:");
        EXPECT_THROW(
            dst.deserialize("main", std::span<std::byte>(caller_buf), -1),
            MisuseError);
        EXPECT_THROW(
            dst.deserialize("main", std::span<std::byte>(caller_buf),
                            static_cast<int64_t>(caller_buf.size()) + 1),
            MisuseError);
        EXPECT_THROW(dst.deserialize("main", std::span<std::byte>(caller_buf),
                                     static_cast<int64_t>(image_bytes.size()),
                                     DeserializeFlag::Resizeable),
                     MisuseError);

        ASSERT_NO_THROW(
            dst.deserialize("main", std::span<std::byte>(caller_buf),
                            static_cast<int64_t>(image_bytes.size())));
        EXPECT_EQ(dst.query_value<int64_t>("SELECT x FROM t;"), 10);
        EXPECT_NO_THROW(dst.execute("INSERT INTO t VALUES (20);"));
        EXPECT_EQ(dst.query_value<int64_t>("SELECT SUM(x) FROM t;"), 30);
    }
}

} // namespace
} // namespace sqlitex
