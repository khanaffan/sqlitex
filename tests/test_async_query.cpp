#include <sqlitex/sqlitex.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace sqlitex {
namespace {

using namespace std::chrono_literals;

struct TempDb {
    std::filesystem::path path;

    explicit TempDb(const char* tag) {
        static std::atomic<int> counter{0};
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("sqlitex_async_" + std::string(tag) + "_" +
                std::to_string(now) + "_" + std::to_string(++counter) + ".db");
    }

    ~TempDb() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + "-wal", ec);
        std::filesystem::remove(path.string() + "-shm", ec);
        std::filesystem::remove(path.string() + "-journal", ec);
    }

    std::string str() const {
        return path.string();
    }
};

Database make_seeded_db(const TempDb& tmp, int rows = 20, bool wal = true) {
    Database db(tmp.str());
    if (wal) {
        db.execute("PRAGMA journal_mode = WAL;");
    }
    db.execute(
        "CREATE TABLE items("
        "  id INTEGER PRIMARY KEY,"
        "  name TEXT NOT NULL,"
        "  payload BLOB,"
        "  score REAL"
        ");");
    auto tx = db.transaction();
    auto ins = db.prepare(
        "INSERT INTO items(id, name, payload, score) VALUES (?, ?, ?, ?);");
    for (int i = 1; i <= rows; ++i) {
        std::vector<std::byte> blob{std::byte{static_cast<unsigned char>(i)},
                                    std::byte{0xAB}};
        ins.bind(1, i)
            .bind(2, "item_" + std::to_string(i))
            .bind(3, std::span<const std::byte>(blob))
            .bind(4, static_cast<double>(i) * 1.5)
            .execute();
        ins.reset();
    }
    tx.commit();
    return db;
}

// ============================================================================
// Pre-existing helper fixes
// ============================================================================

TEST(PreexistingFixesTest, ColumnValueHandlesEmptyTextAndBlobSafely) {
    Database db(":memory:");
    auto stmt = db.prepare("SELECT '', X'', NULL, 42, 3.25");
    ASSERT_TRUE(stmt.step());

    Value v0 = stmt.column_value(0);
    EXPECT_TRUE(v0.is_text());
    EXPECT_EQ(v0.get_text(), "");

    Value v1 = stmt.column_value(1);
    EXPECT_TRUE(v1.is_blob());
    EXPECT_TRUE(v1.get_blob().empty());

    Value v2 = stmt.column_value(2);
    EXPECT_TRUE(v2.is_null());

    Value v3 = stmt.column_value(3);
    EXPECT_EQ(v3.get_int(), 42);

    Value v4 = stmt.column_value(4);
    EXPECT_DOUBLE_EQ(v4.get_double(), 3.25);
}

TEST(PreexistingFixesTest, TryPreparePreservesPolicyDenialDetails) {
    Database db(":memory:");
    db.execute("CREATE TABLE t(x INTEGER);");
    ScopedPolicy guard(db);
    guard.read_only();

    auto res = db.try_prepare("INSERT INTO t VALUES (1);");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().error_code(), ErrorCode::Auth);
    EXPECT_NE(std::string_view(res.error().what()).find("[denied by policy:"),
              std::string_view::npos);
}

// ============================================================================
// Secondary read-only connection
// ============================================================================

TEST(SecondaryReadonlyTest, SeesOnlyCommittedDataAndIsReadOnly) {
    TempDb tmp("sec_commit");
    Database primary = make_seeded_db(tmp, 5);

    auto sec = primary.open_secondary_readonly();
    ASSERT_TRUE(sec);
    EXPECT_TRUE(sec.is_readonly());

    // Uncommitted write on primary is invisible to secondary.
    auto tx = primary.transaction();
    primary.execute("INSERT INTO items(id, name) VALUES (99, 'uncommitted');");
    {
        auto q = sec.prepare("SELECT COUNT(*) FROM items;");
        ASSERT_TRUE(q.step());
        EXPECT_EQ(q.column_int(0), 5);
    }

    // Committed write becomes visible.
    tx.commit();
    {
        auto q = sec.prepare("SELECT COUNT(*) FROM items;");
        ASSERT_TRUE(q.step());
        EXPECT_EQ(q.column_int(0), 6);
    }

    // Secondary rejects writes.
    auto w = sec.try_prepare("INSERT INTO items(id, name) VALUES (100, 'no');");
    if (w) {
        auto s = w->try_step();
        EXPECT_FALSE(s.has_value());
    } else {
        EXPECT_EQ(w.error().error_code(), ErrorCode::ReadOnly);
    }
}

TEST(SecondaryReadonlyTest, OutlivesClosedAndMovedPrimary) {
    TempDb tmp("sec_life");
    Database primary = make_seeded_db(tmp, 3);
    Database moved_primary = std::move(primary);
    Database sec = moved_primary.open_secondary_readonly();
    moved_primary.close();

    auto q = sec.prepare("SELECT COUNT(*) FROM items;");
    ASSERT_TRUE(q.step());
    EXPECT_EQ(q.column_int(0), 3);
}

TEST(SecondaryReadonlyTest, WorksAfterSetMainDbName) {
    TempDb tmp("sec_mainname");
    Database primary = make_seeded_db(tmp, 4);
    primary.set_main_db_name("primary_alias");

    auto sec = primary.try_open_secondary_readonly();
    ASSERT_TRUE(sec.has_value()) << sec.error().what();
    auto q = sec->prepare("SELECT COUNT(*) FROM items;");
    ASSERT_TRUE(q.step());
    EXPECT_EQ(q.column_int(0), 4);
}

TEST(SecondaryReadonlyTest, RejectsUnsupportedDatabaseTypes) {
    // Closed database
    {
        Database closed;
        auto res = closed.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
    // :memory:
    {
        Database mem(":memory:");
        auto res = mem.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
    // Temporary / anonymous database
    {
        Database temp("");
        auto res = temp.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
    // OpenFlag::Memory
    {
        TempDb tmp("sec_memflag");
        Database mem(tmp.str(),
                     OpenFlag::ReadWrite | OpenFlag::Create | OpenFlag::Memory);
        auto res = mem.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
    // URI database
    {
        TempDb tmp("sec_uri");
        Database uri("file:" + tmp.str() + "?mode=rwc",
                     OpenFlag::ReadWrite | OpenFlag::Create | OpenFlag::Uri);
        auto res = uri.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
    // Attached database
    {
        TempDb tmp1("sec_att1");
        TempDb tmp2("sec_att2");
        Database primary = make_seeded_db(tmp1, 2);
        {
            Database other(tmp2.str());
            other.execute("CREATE TABLE aux(x INTEGER);");
        }
        primary.execute("ATTACH DATABASE '" + tmp2.str() + "' AS auxdb;");
        auto res = primary.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
    // Post-open deserialize("main", ...) replaces VFS with memdb
    {
        TempDb tmp("sec_deser");
        Database primary = make_seeded_db(tmp, 2);
        auto bytes = primary.serialize();
        primary.deserialize("main", std::move(bytes));
        auto res = primary.try_open_secondary_readonly();
        EXPECT_FALSE(res.has_value());
    }
}

TEST(SecondaryReadonlyTest, UsesPrivateCacheUnderSharedCacheMode) {
    enable_shared_cache(true);
    struct RestoreSharedCache {
        ~RestoreSharedCache() {
            enable_shared_cache(false);
        }
    } restore;

    TempDb tmp("sec_privcache");
    Database primary = make_seeded_db(tmp, 3);
    auto sec = primary.try_open_secondary_readonly();
    ASSERT_TRUE(sec.has_value()) << sec.error().what();
    auto q = sec->prepare("SELECT COUNT(*) FROM items;");
    ASSERT_TRUE(q.step());
    EXPECT_EQ(q.column_int(0), 3);
}

#ifndef _WIN32
TEST(SecondaryReadonlyTest, RejectsReplacedFileOnPosix) {
    TempDb tmp("sec_replaced");
    Database primary = make_seeded_db(tmp, 2, /*wal=*/false);

    // Replace the file on disk with a new inode while primary holds old inode.
    std::filesystem::remove(tmp.path);
    {
        Database replacement(tmp.str());
        replacement.execute("CREATE TABLE other(x INTEGER);");
    }

    auto res = primary.try_open_secondary_readonly();
    EXPECT_FALSE(res.has_value());
}
#endif

// ============================================================================
// AsyncReadPool core behavior
// ============================================================================

TEST(AsyncQueryTest, RejectsInvalidPoolOptions) {
    TempDb tmp("opts");
    Database primary = make_seeded_db(tmp, 5);

    {
        AsyncReadPoolOptions opts;
        opts.worker_count = 0;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
    {
        AsyncReadPoolOptions opts;
        opts.worker_count = 4;
        opts.max_connections = 2;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
    {
        AsyncReadPoolOptions opts;
        opts.max_queue_size = 0;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
    {
        AsyncReadPoolOptions opts;
        opts.default_page_rows = 0;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
    {
        AsyncReadPoolOptions opts;
        opts.default_page_bytes = 0;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
    {
        AsyncReadPoolOptions opts;
        opts.default_timeout = 0ms;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
    {
        AsyncReadPoolOptions opts;
        opts.progress_handler_ops = 0;
        EXPECT_FALSE(AsyncReadPool::try_open(primary, opts).has_value());
    }
}

TEST(AsyncQueryTest, MultiPageStableSnapshotAcrossPrimaryCommits) {
    TempDb tmp("snapshot");
    Database primary = make_seeded_db(tmp, 10, /*wal=*/true);

    AsyncReadPoolOptions opts;
    opts.worker_count = 2;
    opts.max_connections = 4;
    opts.default_page_rows = 3;
    auto pool = AsyncReadPool::open(primary, opts);

    auto reader =
        pool.submit(AsyncQuery("SELECT id, name FROM items ORDER BY id ASC"));

    auto p1 = reader.next_page().get();
    ASSERT_TRUE(p1.has_value()) << p1.error().message;
    EXPECT_EQ(p1->columns, (std::vector<std::string>{"id", "name"}));
    ASSERT_EQ(p1->rows.size(), 3u);
    EXPECT_TRUE(p1->has_more);
    EXPECT_EQ(p1->rows[0][0].get_int(), 1);
    EXPECT_EQ(p1->rows[2][0].get_int(), 3);

    // Commit mutations on primary while reader is parked between pages.
    primary.execute("INSERT INTO items(id, name) VALUES (11, 'item_11');");
    primary.execute("UPDATE items SET name = 'MUTATED' WHERE id = 5;");

    // Remaining pages must see the original snapshot (10 rows, unmutated).
    std::vector<int64_t> ids{1, 2, 3};
    while (true) {
        auto pn = reader.next_page().get();
        ASSERT_TRUE(pn.has_value()) << pn.error().message;
        for (const auto& r : pn->rows) {
            ids.push_back(r[0].get_int());
            if (r[0].get_int() == 5) {
                EXPECT_EQ(r[1].get_text(), "item_5");
            }
        }
        if (!pn->has_more) {
            break;
        }
    }

    EXPECT_EQ(ids.size(), 10u);
    EXPECT_TRUE(reader.is_done());

    // Calling next_page() after EOF returns a clean empty page.
    auto after_eof = reader.next_page().get();
    ASSERT_TRUE(after_eof.has_value());
    EXPECT_TRUE(after_eof->rows.empty());
    EXPECT_FALSE(after_eof->has_more);
}

TEST(AsyncQueryTest, ExactPageBoundaryHasNoSpuriousEmptyTrailingPage) {
    TempDb tmp("exact_boundary");
    Database primary = make_seeded_db(tmp, 6);

    AsyncReadPoolOptions opts;
    opts.default_page_rows = 3;
    auto pool = AsyncReadPool::open(primary, opts);

    auto reader = pool.submit(AsyncQuery("SELECT id FROM items ORDER BY id"));
    auto p1 = reader.next_page().get();
    ASSERT_TRUE(p1.has_value());
    EXPECT_EQ(p1->rows.size(), 3u);
    EXPECT_TRUE(p1->has_more);

    auto p2 = reader.next_page().get();
    ASSERT_TRUE(p2.has_value());
    EXPECT_EQ(p2->rows.size(), 3u);
    EXPECT_FALSE(p2->has_more);
    EXPECT_TRUE(reader.is_done());
}

TEST(AsyncQueryTest, EmptyResultSetReturnsColumnsAndNoRows) {
    TempDb tmp("empty_res");
    Database primary = make_seeded_db(tmp, 5);
    auto pool = AsyncReadPool::open(primary);

    auto reader =
        pool.submit(AsyncQuery("SELECT id, name FROM items WHERE id > 999"));
    auto p = reader.next_page().get();
    ASSERT_TRUE(p.has_value());
    EXPECT_EQ(p->columns, (std::vector<std::string>{"id", "name"}));
    EXPECT_TRUE(p->rows.empty());
    EXPECT_FALSE(p->has_more);
    EXPECT_TRUE(reader.is_done());
}

TEST(AsyncQueryTest, DecoupledWorkersAndConnectionsDoNotStall) {
    TempDb tmp("decoupled");
    Database primary = make_seeded_db(tmp, 10);

    AsyncReadPoolOptions opts;
    opts.worker_count = 2;
    opts.max_connections = 4;
    opts.default_page_rows = 2;
    auto pool = AsyncReadPool::open(primary, opts);

    // Park 3 cursors (> worker_count) after page 1.
    std::vector<AsyncQueryReader> parked;
    for (int i = 0; i < 3; ++i) {
        auto r = pool.submit(AsyncQuery("SELECT id FROM items ORDER BY id"));
        auto p1 = r.next_page().get();
        ASSERT_TRUE(p1.has_value());
        ASSERT_TRUE(p1->has_more);
        parked.push_back(std::move(r));
    }

    // A 4th query must still execute immediately using the 4th connection slot
    // and one of the free workers!
    auto r4 = pool.submit(AsyncQuery("SELECT COUNT(*) FROM items"));
    auto f4 = r4.next_page();
    ASSERT_EQ(f4.wait_for(5s), std::future_status::ready);
    auto p4 = f4.get();
    ASSERT_TRUE(p4.has_value()) << p4.error().message;
    EXPECT_EQ(p4->rows[0][0].get_int(), 10);
}

TEST(AsyncQueryTest, AllBindableTypesAndOwnedLifetime) {
    TempDb tmp("bindings");
    Database primary = make_seeded_db(tmp, 5);
    auto pool = AsyncReadPool::open(primary);

    // Positional bindings with temporary values destroyed before execution.
    {
        AsyncQuery q("SELECT ?, ?, ?, ?, ?, ?, ?");
        {
            std::string tmp_str = "hello_owned";
            std::string empty_str;
            std::vector<std::byte> tmp_blob{std::byte{0x01}, std::byte{0x02}};
            std::vector<std::byte> empty_blob;
            q.bind(1, nullptr)
                .bind(2, int64_t{1234567890123LL})
                .bind(3, 2.5)
                .bind(4, tmp_str)
                .bind(5, empty_str)
                .bind(6, std::span<const std::byte>(tmp_blob))
                .bind(7, std::span<const std::byte>(empty_blob));
        }

        auto reader = pool.submit(std::move(q));
        auto p = reader.next_page().get();
        ASSERT_TRUE(p.has_value()) << p.error().message;
        ASSERT_EQ(p->rows.size(), 1u);
        const auto& row = p->rows[0];
        EXPECT_TRUE(row[0].is_null());
        EXPECT_EQ(row[1].get_int(), 1234567890123LL);
        EXPECT_DOUBLE_EQ(row[2].get_double(), 2.5);
        EXPECT_EQ(row[3].get_text(), "hello_owned");
        EXPECT_EQ(row[4].get_text(), "");
        ASSERT_EQ(row[5].get_blob().size(), 2u);
        EXPECT_EQ(row[5].get_blob()[0], std::byte{0x01});
        EXPECT_TRUE(row[6].get_blob().empty());
    }

    // Named bindings
    {
        AsyncQuery q(
            "SELECT id, name FROM items WHERE id >= :min_id AND id <= @max_id "
            "ORDER BY id");
        q.bind(":min_id", 2).bind("@max_id", 4);
        auto reader = pool.submit(std::move(q));
        auto p = reader.next_page().get();
        ASSERT_TRUE(p.has_value()) << p.error().message;
        ASSERT_EQ(p->rows.size(), 3u);
        EXPECT_EQ(p->rows[0][0].get_int(), 2);
        EXPECT_EQ(p->rows[2][0].get_int(), 4);
    }
}

TEST(AsyncQueryTest, ByteCapSplitsPagesAndRejectsOversizedRow) {
    TempDb tmp("bytes");
    Database primary(tmp.str());
    primary.execute("CREATE TABLE big(id INTEGER PRIMARY KEY, txt TEXT);");
    primary.execute("INSERT INTO big VALUES (1, '" + std::string(100, 'a') +
                    "');");
    primary.execute("INSERT INTO big VALUES (2, '" + std::string(100, 'b') +
                    "');");
    primary.execute("INSERT INTO big VALUES (3, '" + std::string(100, 'c') +
                    "');");

    auto pool = AsyncReadPool::open(primary);

    // 1 row ~= 2*sizeof(Value) + 100 bytes. Cap at 2*sizeof(Value) + 150 so
    // each page holds exactly 1 row without losing/duplicating any rows.
    std::size_t const one_row_budget = 2 * sizeof(Value) + 150;
    {
        auto reader =
            pool.submit(AsyncQuery("SELECT id, txt FROM big ORDER BY id")
                            .page_rows(100)
                            .page_bytes(one_row_budget));

        std::vector<int64_t> seen;
        int pages = 0;
        while (true) {
            auto p = reader.next_page().get();
            ASSERT_TRUE(p.has_value()) << p.error().message;
            ++pages;
            EXPECT_EQ(p->rows.size(), 1u);
            seen.push_back(p->rows[0][0].get_int());
            if (!p->has_more) {
                break;
            }
        }
        EXPECT_EQ(pages, 3);
        EXPECT_EQ(seen, (std::vector<int64_t>{1, 2, 3}));
    }

    // Oversized single row fails with RowTooLarge.
    {
        auto reader = pool.submit(
            AsyncQuery("SELECT id, txt FROM big ORDER BY id").page_bytes(50));
        auto p = reader.next_page().get();
        ASSERT_FALSE(p.has_value());
        EXPECT_EQ(p.error().code, AsyncErrorCode::RowTooLarge);
    }

    // INTEGER-only rows still have non-zero byte accounting (sizeof(Value)).
    {
        auto reader = pool.submit(AsyncQuery("SELECT id FROM big ORDER BY id")
                                      .page_rows(100)
                                      .page_bytes(sizeof(Value)));
        int pages = 0;
        while (true) {
            auto p = reader.next_page().get();
            ASSERT_TRUE(p.has_value()) << p.error().message;
            ++pages;
            EXPECT_EQ(p->rows.size(), 1u);
            if (!p->has_more) {
                break;
            }
        }
        EXPECT_EQ(pages, 3);
    }
}

TEST(AsyncQueryTest, RejectsInvalidSqlAndMutationsAndBadBindings) {
    TempDb tmp("invalid_sql");
    Database primary = make_seeded_db(tmp, 3);
    auto pool = AsyncReadPool::open(primary);

    // Empty SQL rejected synchronously at submit.
    {
        auto r = pool.try_submit(AsyncQuery(""));
        ASSERT_FALSE(r.has_value());
        EXPECT_EQ(r.error().code, AsyncErrorCode::InvalidRequest);
    }

    // Embedded NUL rejected synchronously at submit.
    {
        std::string nul_sql = "SELECT 1";
        nul_sql.push_back('\0');
        nul_sql += "SELECT 2";
        auto r = pool.try_submit(AsyncQuery(std::move(nul_sql)));
        ASSERT_FALSE(r.has_value());
        EXPECT_EQ(r.error().code, AsyncErrorCode::InvalidRequest);
    }

    const std::vector<std::string> disallowed = {
        "SELECT 1; SELECT 2",
        "INSERT INTO items(id, name) VALUES (99, 'x')",
        "UPDATE items SET name = 'x'",
        "DELETE FROM items",
        "CREATE TEMP TABLE hack(x INTEGER)",
        "PRAGMA user_version = 1",
        "PRAGMA journal_mode",
        "BEGIN TRANSACTION",
        "   ;  ",
    };

    for (const auto& sql : disallowed) {
        auto r = pool.try_submit(AsyncQuery(sql));
        ASSERT_TRUE(r.has_value()) << "Unexpected submit error for: " << sql;
        auto p = r->next_page().get();
        EXPECT_FALSE(p.has_value()) << "Expected failure for: " << sql;
        if (!p.has_value()) {
            EXPECT_EQ(p.error().code, AsyncErrorCode::InvalidRequest)
                << "SQL: " << sql << " msg: " << p.error().message;
        }
    }

    // Bad positional & named bindings
    {
        auto r = pool.submit(AsyncQuery("SELECT ?").bind(2, 42));
        auto p = r.next_page().get();
        ASSERT_FALSE(p.has_value());
        EXPECT_EQ(p.error().code, AsyncErrorCode::InvalidRequest);
    }
    {
        auto r = pool.submit(AsyncQuery("SELECT :a").bind(":missing", 42));
        auto p = r.next_page().get();
        ASSERT_FALSE(p.has_value());
        EXPECT_EQ(p.error().code, AsyncErrorCode::InvalidRequest);
    }

    // Moved-from reader
    {
        auto r1 = pool.submit(AsyncQuery("SELECT 1"));
        AsyncQueryReader r2 = std::move(r1);
        auto p = r1.next_page().get();
        ASSERT_FALSE(p.has_value());
        EXPECT_EQ(p.error().code, AsyncErrorCode::InvalidRequest);
        auto p2 = r2.next_page().get();
        ASSERT_TRUE(p2.has_value());
    }
}

TEST(AsyncQueryTest, QueueFullWhenSaturated) {
    TempDb tmp("qfull");
    Database primary = make_seeded_db(tmp, 10);

    AsyncReadPoolOptions opts;
    opts.worker_count = 1;
    opts.max_connections = 1;
    opts.max_queue_size = 2;
    opts.default_page_rows = 1;
    auto pool = AsyncReadPool::open(primary, opts);

    // Occupy the single connection slot with a parked cursor.
    auto holder = pool.submit(AsyncQuery("SELECT id FROM items ORDER BY id"));
    auto p1 = holder.next_page().get();
    ASSERT_TRUE(p1.has_value());
    ASSERT_TRUE(p1->has_more);

    // Fill the 2 pending queue slots.
    auto q1 = pool.try_submit(AsyncQuery("SELECT 1"));
    auto q2 = pool.try_submit(AsyncQuery("SELECT 2"));
    ASSERT_TRUE(q1.has_value());
    ASSERT_TRUE(q2.has_value());

    // 3rd pending submission must be rejected with QueueFull.
    auto q3 = pool.try_submit(AsyncQuery("SELECT 3"));
    ASSERT_FALSE(q3.has_value());
    EXPECT_EQ(q3.error().code, AsyncErrorCode::QueueFull);

    // Releasing the holder allows queued queries to complete.
    holder.cancel();
    auto r1 = q1->next_page().get();
    auto r2 = q2->next_page().get();
    ASSERT_TRUE(r1.has_value());
    ASSERT_TRUE(r2.has_value());
}

TEST(AsyncQueryTest, CancelRunningQueuedParkedAndStopToken) {
    TempDb tmp("cancel");
    Database primary = make_seeded_db(tmp, 10);

    AsyncReadPoolOptions opts;
    opts.worker_count = 1;
    opts.max_connections = 1;
    opts.progress_handler_ops = 500;
    auto pool = AsyncReadPool::open(primary, opts);

    // 1. Cancel a running long recursive CTE query via cancel().
    {
        auto r = pool.submit(AsyncQuery(
            "WITH RECURSIVE cnt(x) AS ("
            "  SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 50000000"
            ") SELECT MAX(x) FROM cnt"));
        auto fut = r.next_page();
        std::this_thread::sleep_for(30ms);
        r.cancel();
        ASSERT_EQ(fut.wait_for(5s), std::future_status::ready);
        auto res = fut.get();
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error().code, AsyncErrorCode::Cancelled);
    }

    // 2. Cancel via std::stop_token (mid-flight and pre-cancelled).
    {
        std::stop_source ss;
        auto r = pool.submit(
            AsyncQuery(
                "WITH RECURSIVE cnt(x) AS ("
                "  SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 50000000"
                ") SELECT MAX(x) FROM cnt")
                .stop_token(ss.get_token()));
        auto fut = r.next_page();
        std::this_thread::sleep_for(30ms);
        ss.request_stop();
        ASSERT_EQ(fut.wait_for(5s), std::future_status::ready);
        auto res = fut.get();
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error().code, AsyncErrorCode::Cancelled);

        // Pre-cancelled token rejected immediately on try_submit.
        auto pre =
            pool.try_submit(AsyncQuery("SELECT 1").stop_token(ss.get_token()));
        ASSERT_FALSE(pre.has_value());
        EXPECT_EQ(pre.error().code, AsyncErrorCode::Cancelled);
    }

    // 3. Cancel parked cursor and queued query.
    {
        auto parked = pool.submit(
            AsyncQuery("SELECT id FROM items ORDER BY id").page_rows(2));
        auto p1 = parked.next_page().get();
        ASSERT_TRUE(p1.has_value());
        ASSERT_TRUE(p1->has_more);

        auto queued = pool.submit(AsyncQuery("SELECT 1"));
        queued.cancel();
        auto qp = queued.next_page().get();
        ASSERT_FALSE(qp.has_value());
        EXPECT_EQ(qp.error().code, AsyncErrorCode::Cancelled);

        parked.cancel();
        auto p2 = parked.next_page().get();
        ASSERT_FALSE(p2.has_value());
        EXPECT_EQ(p2.error().code, AsyncErrorCode::Cancelled);
    }
}

TEST(AsyncQueryTest, DeadlinesExpireRunningIdleQueuedAndBusyContended) {
    TempDb tmp("deadlines");
    Database primary = make_seeded_db(tmp, 10, /*wal=*/false);

    AsyncReadPoolOptions opts;
    opts.worker_count = 1;
    opts.max_connections = 1;
    opts.progress_handler_ops = 500;
    auto pool = AsyncReadPool::open(primary, opts);

    // 1. Running query hits deadline.
    {
        auto r = pool.submit(
            AsyncQuery(
                "WITH RECURSIVE cnt(x) AS ("
                "  SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 50000000"
                ") SELECT MAX(x) FROM cnt")
                .timeout(80ms));
        auto fut = r.next_page();
        ASSERT_EQ(fut.wait_for(5s), std::future_status::ready);
        auto res = fut.get();
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error().code, AsyncErrorCode::DeadlineExceeded);
    }

    // 2. Idle parked cursor expires between pages and releases connection.
    {
        auto r = pool.submit(AsyncQuery("SELECT id FROM items ORDER BY id")
                                 .page_rows(2)
                                 .timeout(100ms));
        auto p1 = r.next_page().get();
        ASSERT_TRUE(p1.has_value());
        ASSERT_TRUE(p1->has_more);

        std::this_thread::sleep_for(160ms);
        auto p2 = r.next_page().get();
        ASSERT_FALSE(p2.has_value());
        EXPECT_EQ(p2.error().code, AsyncErrorCode::DeadlineExceeded);
    }

    // 3. Busy-contended query (rollback journal + exclusive write lock on
    // primary) respects deadline promptly via custom busy handler.
    {
        primary.execute("BEGIN EXCLUSIVE;");
        auto start = std::chrono::steady_clock::now();
        auto r = pool.submit(
            AsyncQuery("SELECT COUNT(*) FROM items").timeout(120ms));
        auto fut = r.next_page();
        ASSERT_EQ(fut.wait_for(5s), std::future_status::ready);
        auto elapsed = std::chrono::steady_clock::now() - start;
        auto res = fut.get();
        primary.execute("ROLLBACK;");

        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error().code, AsyncErrorCode::DeadlineExceeded);
        EXPECT_LT(elapsed, 2s);
    }
}

TEST(AsyncQueryTest, PageInFlightAndReaderDestructionAndPoolShutdown) {
    TempDb tmp("lifecycle");
    Database primary = make_seeded_db(tmp, 10);

    // PageInFlight while a slow query is running.
    {
        AsyncReadPoolOptions opts;
        opts.worker_count = 1;
        opts.max_connections = 1;
        opts.progress_handler_ops = 500;
        auto pool = AsyncReadPool::open(primary, opts);

        auto r = pool.submit(AsyncQuery(
            "WITH RECURSIVE cnt(x) AS ("
            "  SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 50000000"
            ") SELECT MAX(x) FROM cnt"));
        auto f1 = r.next_page();
        auto f2 = r.next_page();
        ASSERT_EQ(f2.wait_for(1s), std::future_status::ready);
        auto p2 = f2.get();
        ASSERT_FALSE(p2.has_value());
        EXPECT_EQ(p2.error().code, AsyncErrorCode::PageInFlight);

        r.cancel();
        auto p1 = f1.get();
        ASSERT_FALSE(p1.has_value());
        EXPECT_EQ(p1.error().code, AsyncErrorCode::Cancelled);
    }

    // Pool shutdown fulfills pending futures with PoolShutdown (no
    // broken_promise) and returned QueryPage outlives reader & pool.
    QueryPage surviving_page;
    {
        auto pool = std::make_unique<AsyncReadPool>(
            AsyncReadPool::open(primary, AsyncReadPoolOptions{
                                             .worker_count = 1,
                                             .max_connections = 1,
                                             .progress_handler_ops = 500,
                                         }));
        // Grab a page that will outlive pool & reader.
        {
            auto r_ok = pool->submit(
                AsyncQuery("SELECT id, name FROM items WHERE id = 1"));
            auto p_ok = r_ok.next_page().get();
            ASSERT_TRUE(p_ok.has_value());
            surviving_page = std::move(*p_ok);
        }

        // Start a long query and shut down the pool while it is in flight.
        auto r_long = pool->submit(AsyncQuery(
            "WITH RECURSIVE cnt(x) AS ("
            "  SELECT 1 UNION ALL SELECT x + 1 FROM cnt WHERE x < 50000000"
            ") SELECT MAX(x) FROM cnt"));
        auto fut = r_long.next_page();
        std::this_thread::sleep_for(25ms);

        pool->close();
        ASSERT_EQ(fut.wait_for(5s), std::future_status::ready);
        auto res = fut.get();
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error().code, AsyncErrorCode::PoolShutdown);
    }

    ASSERT_EQ(surviving_page.rows.size(), 1u);
    EXPECT_EQ(surviving_page.rows[0][0].get_int(), 1);
    EXPECT_EQ(surviving_page.rows[0][1].get_text(), "item_1");
}

TEST(AsyncQueryTest, PoolOutlivesClosedPrimaryAndReaderDestructorReleasesSlot) {
    TempDb tmp("outlive");
    Database primary = make_seeded_db(tmp, 10);

    AsyncReadPoolOptions opts;
    opts.worker_count = 1;
    opts.max_connections = 1;
    opts.default_page_rows = 2;
    auto pool = AsyncReadPool::open(primary, opts);
    primary.close();

    std::optional<AsyncQueryReader> parked;
    parked.emplace(pool.submit(AsyncQuery("SELECT id FROM items ORDER BY id")));
    auto p1 = parked->next_page().get();
    ASSERT_TRUE(p1.has_value());
    ASSERT_TRUE(p1->has_more);

    auto queued = pool.submit(AsyncQuery("SELECT COUNT(*) FROM items"));
    auto fut = queued.next_page();

    // Destroying parked reader immediately releases the single connection slot.
    parked.reset();

    ASSERT_EQ(fut.wait_for(5s), std::future_status::ready);
    auto p2 = fut.get();
    ASSERT_TRUE(p2.has_value()) << p2.error().message;
    EXPECT_EQ(p2->rows[0][0].get_int(), 10);
}

} // namespace
} // namespace sqlitex
