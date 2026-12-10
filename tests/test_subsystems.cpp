#include <sqlitex/sqlitex.h>
#include <sqlitex/test_control.h>

#include <sqlite3.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sqlitex {
namespace {

// ============================================================================
// SqliteStr (`sqlite3_str`)
// ============================================================================

TEST(SubsystemsTest, SqliteStrOperationsAndFormatting) {
    SqliteStr s;
    ASSERT_TRUE(static_cast<bool>(s));
    EXPECT_TRUE(s.empty());
    EXPECT_EQ(s.length(), 0);
    EXPECT_EQ(s.errcode(), ErrorCode::Ok);

    s.append("SELECT ")
        .append_sql_ident("my \"col\"")
        .append(" FROM ")
        .append_sql_ident("tbl")
        .append(" WHERE name = ")
        .append_sql_quoted("O'Brien")
        .append_format(" AND n = {}", 42)
        .append_char(3, '!');

    EXPECT_EQ(s.view(),
              "SELECT \"my \"\"col\"\"\" FROM \"tbl\" WHERE name = 'O''Brien' "
              "AND n = 42!!!");
    EXPECT_EQ(s.length(), static_cast<int>(s.view().size()));

    s.truncate(10);
    EXPECT_EQ(s.length(), 10);
    EXPECT_EQ(s.view(), "SELECT \"my");

    s.reset();
    EXPECT_TRUE(s.empty());

    s.append_printf("x=%d, y=%Q", 7, "hi");
    EXPECT_EQ(s.view(), "x=7, y='hi'");

    // Move semantics
    SqliteStr s2(std::move(s));
    EXPECT_FALSE(static_cast<bool>(s)); // NOLINT(bugprone-use-after-move)
    ASSERT_TRUE(static_cast<bool>(s2));

    std::string result = s2.finish();
    EXPECT_EQ(result, "x=7, y='hi'");
    EXPECT_FALSE(static_cast<bool>(s2));
    EXPECT_EQ(s2.length(), 0);

    // Database-scoped SqliteStr respects SQLITE_LIMIT_LENGTH
    Database db(":memory:");
    (void)db.set_limit(LimitCategory::Length, 16);
    SqliteStr bounded(db);
    bounded.append("0123456789ABCDEF");
    EXPECT_EQ(bounded.errcode(), ErrorCode::Ok);
    bounded.append("overflow-past-16-bytes");
    EXPECT_EQ(bounded.errcode(), ErrorCode::TooBig);
    EXPECT_THROW((void)bounded.finish(), Error);
}

// ============================================================================
// Mutex, MutexRef, MutexLock & Database::mutex()/lock()
// ============================================================================

TEST(SubsystemsTest, MutexTypesLocksAndDatabaseMutex) {
    // Dynamic Fast mutex
    Mutex fast(MutexType::Fast);
    ASSERT_TRUE(static_cast<bool>(fast));
    {
        std::lock_guard<Mutex> guard(fast);
        EXPECT_TRUE(fast.is_held());
    }

    // Dynamic Recursive mutex
    Mutex rec(MutexType::Recursive);
    ASSERT_TRUE(static_cast<bool>(rec));
    {
        std::lock_guard<Mutex> g1(rec);
        EXPECT_TRUE(rec.try_lock());
        rec.unlock();
    }

    // Move semantics
    Mutex moved(std::move(rec));
    EXPECT_FALSE(static_cast<bool>(rec)); // NOLINT(bugprone-use-after-move)
    EXPECT_TRUE(static_cast<bool>(moved));

    // Static mutex via MutexRef + MutexLock
    MutexRef app1 = MutexRef::static_mutex(MutexType::StaticApp1);
    EXPECT_TRUE(static_cast<bool>(app1));
    {
        MutexLock lk(app1);
        EXPECT_TRUE(lk.owns_lock());
        MutexLock lk2(std::move(lk));
        EXPECT_FALSE(lk.owns_lock()); // NOLINT(bugprone-use-after-move)
        EXPECT_TRUE(lk2.owns_lock());
        lk2.unlock();
        EXPECT_FALSE(lk2.owns_lock());
    }

    // Database::mutex() & Database::lock()
    Database db(":memory:",
                OpenFlag::ReadWrite | OpenFlag::Create | OpenFlag::FullMutex);
    MutexRef db_mtx = db.mutex();
    EXPECT_TRUE(static_cast<bool>(db_mtx));
    {
        auto lk = db.lock();
        EXPECT_TRUE(lk.owns_lock());
        EXPECT_EQ(db.query_value<int64_t>("SELECT 1 + 1;"), 2);
    }
}

// ============================================================================
// Memory allocator helpers & SqliteBuffer
// ============================================================================

TEST(SubsystemsTest, SqliteMallocAndSqliteBuffer) {
    void* raw = sqlite_malloc(128);
    ASSERT_NE(raw, nullptr);
    EXPECT_GE(sqlite_msize(raw), 128U);
    raw = sqlite_realloc(raw, 512);
    ASSERT_NE(raw, nullptr);
    EXPECT_GE(sqlite_msize(raw), 512U);
    sqlite_free(raw);
    EXPECT_EQ(sqlite_msize(nullptr), 0U);

    SqliteBuffer buf(64);
    ASSERT_TRUE(static_cast<bool>(buf));
    EXPECT_GE(buf.allocated_size(), 64U);
    std::memset(buf.data(), 0x5A, 64);

    buf.resize(256);
    EXPECT_GE(buf.allocated_size(), 256U);
    EXPECT_EQ(buf.bytes()[0], std::byte{0x5A});
    EXPECT_EQ(buf.bytes()[63], std::byte{0x5A});

    SqliteBuffer moved(std::move(buf));
    EXPECT_FALSE(static_cast<bool>(buf)); // NOLINT(bugprone-use-after-move)
    ASSERT_TRUE(static_cast<bool>(moved));

    void* released = moved.release();
    EXPECT_FALSE(static_cast<bool>(moved));
    ASSERT_NE(released, nullptr);

    SqliteBuffer adopted = SqliteBuffer::adopt(released);
    ASSERT_TRUE(static_cast<bool>(adopted));
    adopted.reset();
    EXPECT_FALSE(static_cast<bool>(adopted));
}

// ============================================================================
// PageCacheSlot & Global string/PRNG/sleep/incomplete_status/test_control
// ============================================================================

TEST(SubsystemsTest, GlobalStringMatchersPrngSleepIncompleteAndTestControl) {
    // stricmp / strnicmp (zero-alloc, slice-safe, embedded-NUL-safe)
    EXPECT_EQ(stricmp("Hello", "hElLo"), 0);
    EXPECT_LT(stricmp("abc", "abd"), 0);
    EXPECT_EQ(strnicmp("SQLite3", "sqlite9", 6), 0);
    EXPECT_NE(strnicmp("SQLite3", "sqlite9", 7), 0);
    EXPECT_EQ(strnicmp("different", "strings", 0), 0);
    std::string_view slice_a = std::string_view("prefixABCtail").substr(6, 3);
    std::string_view slice_b = std::string_view("xxxabcYYY").substr(3, 3);
    EXPECT_EQ(stricmp(slice_a, slice_b), 0);
    std::string_view with_nul("ab\0c", 4);
    std::string_view without_nul("ab", 2);
    EXPECT_GT(stricmp(with_nul, without_nul), 0);
    EXPECT_LT(stricmp(without_nul, with_nul), 0);

    // strglob / strlike
    EXPECT_TRUE(strglob("*.db", "main.db"));
    EXPECT_FALSE(strglob("*.db", "main.DB"));
    EXPECT_TRUE(strlike("%.db", "MAIN.DB"));
    EXPECT_TRUE(strlike("100!%", "100%", '!'));
    EXPECT_FALSE(strlike("100!%", "1000", '!'));

    // randomness / random_bytes
    auto rnd = random_bytes(32);
    ASSERT_EQ(rnd.size(), 32U);
    bool any_nonzero = std::any_of(
        rnd.begin(), rnd.end(), [](std::byte b) { return b != std::byte{0}; });
    EXPECT_TRUE(any_nonzero);

    std::array<std::byte, 16> raw_rnd{};
    randomness(raw_rnd);

    // sleep (normal + overflow/negative clamping via spy VFS)
    EXPECT_GE(sleep(std::chrono::milliseconds{1}),
              std::chrono::milliseconds{0});
    {
        struct SleepSpyVfs : Vfs {
            int last_us = -1;
            std::unique_ptr<VfsFile> open(sqlite3_filename, VfsOpenFlags,
                                          VfsOpenFlags&) override {
                return nullptr;
            }
            int delete_file(std::string_view, bool) override {
                return SQLITE_OK;
            }
            int access(std::string_view, AccessFlag, bool& out) override {
                out = false;
                return SQLITE_OK;
            }
            int full_pathname(std::string_view n, std::string& out) override {
                out.assign(n);
                return SQLITE_OK;
            }
            int sleep(int microseconds) override {
                last_us = microseconds;
                return microseconds;
            }
        };

        auto spy = std::make_unique<SleepSpyVfs>();
        auto* spy_ptr = spy.get();
        VfsRegistration spy_reg("sqlitex_sleep_spy_vfs", std::move(spy),
                                /*make_default=*/true);

        EXPECT_EQ(sleep(std::chrono::milliseconds{-50}),
                  std::chrono::milliseconds{0});
        EXPECT_EQ(spy_ptr->last_us, 0);

        EXPECT_EQ(sleep(std::chrono::hours{1'000'000}),
                  std::chrono::milliseconds{2'147'483});
        EXPECT_EQ(spy_ptr->last_us, 2'147'483'000);
    }

    // incomplete_status
    auto complete_st = incomplete_status("SELECT 1;");
    EXPECT_TRUE(complete_st.is_complete());
    EXPECT_FALSE(complete_st.is_empty());
    EXPECT_FALSE(static_cast<bool>(complete_st));

    auto empty_st = incomplete_status("   -- just a comment\n");
    EXPECT_TRUE(empty_st.is_empty());

    auto unclosed_paren = incomplete_status("SELECT (1 + 2");
    EXPECT_TRUE(static_cast<bool>(unclosed_paren));
    EXPECT_EQ(unclosed_paren.unmatched_parens(), 1);

    auto unclosed_quote = incomplete_status("SELECT 'unterminated");
    EXPECT_TRUE(static_cast<bool>(unclosed_quote));
    EXPECT_EQ(unclosed_quote.unmatched_delimiter(), '\'');

    // opt-in sqlitex::test_control helpers
    EXPECT_GT(test_control::byteorder(), 0);
    EXPECT_TRUE(test_control::is_initialized());
    EXPECT_GT(test_control::pending_byte(), 0U);
    EXPECT_THROW((void)test_control::set_pending_byte(0U), RangeError);

    Database db(":memory:");
    const Database& const_db = db;
    uint64_t orig_opt = test_control::optimizations(const_db);
    constexpr uint64_t test_mask = uint64_t{0x01U} | (uint64_t{1U} << 32);
    test_control::set_optimizations(db, test_mask);
    EXPECT_EQ(test_control::optimizations(const_db) & test_mask, test_mask);
    test_control::set_optimizations(db, orig_opt);

    // PRNG save/seed/restore
    test_control::prng_save();
    test_control::prng_seed(const_db, 12345);
    auto seq1 = random_bytes(16);
    test_control::prng_seed(const_db, 12345);
    auto seq2 = random_bytes(16);
    test_control::prng_restore();
    EXPECT_EQ(seq1, seq2);

    // FP digits test control (SQLite 3.55.0 replacement for DBCONFIG_FP_DIGITS)
    int orig_fp = test_control::fp_digits(const_db);
    EXPECT_GE(orig_fp, 4);
    EXPECT_EQ(test_control::set_fp_digits(db, 6), 6);
    EXPECT_EQ(test_control::fp_digits(const_db), 6);
    EXPECT_EQ(test_control::set_fp_digits(db, orig_fp), orig_fp);
    EXPECT_THROW((void)test_control::set_fp_digits(db, 3), RangeError);
    EXPECT_THROW((void)test_control::set_fp_digits(db, 24), RangeError);

    // Expire prepared statements test control (SQLite 3.55.0)
    db.execute("CREATE TABLE tc_exp(v INT); INSERT INTO tc_exp VALUES (7);");
    {
        auto stmt = db.prepare("SELECT v FROM tc_exp;");
        ASSERT_TRUE(stmt.step());
        EXPECT_EQ(stmt.column_int64(0), 7);
        stmt.reset();
        EXPECT_EQ(stmt.status(StmtStatusOp::Reprepare), 0);
        test_control::expire_stmts(db);
        ASSERT_TRUE(stmt.step());
        EXPECT_EQ(stmt.column_int64(0), 7);
        EXPECT_GE(stmt.status(StmtStatusOp::Reprepare), 1);

        stmt.reset();
        int before = stmt.status(StmtStatusOp::Reprepare);
        test_control::expire_stmts(db, "main");
        ASSERT_TRUE(stmt.step());
        EXPECT_GT(stmt.status(StmtStatusOp::Reprepare), before);
    }
    EXPECT_THROW(test_control::expire_stmts(db, -1), RangeError);
    EXPECT_THROW(test_control::expire_stmts(db, 99), RangeError);
    EXPECT_THROW(test_control::expire_stmts(db, "no_such_schema"), RangeError);

    // Imposter validation
    EXPECT_NO_THROW(
        test_control::imposter(db, "main", test_control::ImposterMode::Off, 0));
    EXPECT_THROW(test_control::imposter(db, "no_such_schema",
                                        test_control::ImposterMode::Off, 0),
                 RangeError);

    // Closed-database guard on all database test-control helpers
    Database closed_db;
    EXPECT_THROW(test_control::set_optimizations(closed_db, 0), MisuseError);
    EXPECT_THROW((void)test_control::optimizations(closed_db), MisuseError);
    EXPECT_THROW(test_control::prng_seed(closed_db, 1), MisuseError);
    EXPECT_THROW(test_control::imposter(closed_db, "main",
                                        test_control::ImposterMode::Off, 0),
                 MisuseError);
    EXPECT_THROW(test_control::expire_stmts(closed_db), MisuseError);
    EXPECT_THROW(test_control::expire_stmts(closed_db, "main"), MisuseError);
    EXPECT_THROW((void)test_control::fp_digits(closed_db), MisuseError);
    EXPECT_THROW((void)test_control::set_fp_digits(closed_db, 6), MisuseError);

    // PageCacheSlot sanity
    PageCacheSlot slot{};
    EXPECT_EQ(slot.buf, nullptr);
    EXPECT_EQ(slot.extra, nullptr);
}

// ============================================================================
// VfsRef + Custom In-Memory Vfs / VfsFile / VfsRegistration End-to-End
// ============================================================================

namespace {

class InMemVfsFile : public VfsFile {
    public:
    explicit InMemVfsFile(std::shared_ptr<std::vector<std::byte>> data)
        : data_(std::move(data)) {
    }

    int close() override {
        return SQLITE_OK;
    }

    int read(std::span<std::byte> buf, int64_t offset) override {
        const auto off = static_cast<std::size_t>(offset);
        if (off >= data_->size()) {
            std::fill(buf.begin(), buf.end(), std::byte{0});
            return static_cast<int>(ExtendedErrorCode::IoErrShortRead);
        }
        const std::size_t avail = data_->size() - off;
        const std::size_t to_copy = std::min(avail, buf.size());
        std::memcpy(buf.data(), data_->data() + off, to_copy);
        if (to_copy < buf.size()) {
            std::fill(buf.begin() + static_cast<std::ptrdiff_t>(to_copy),
                      buf.end(), std::byte{0});
            return static_cast<int>(ExtendedErrorCode::IoErrShortRead);
        }
        return SQLITE_OK;
    }

    int write(std::span<const std::byte> data, int64_t offset) override {
        const auto off = static_cast<std::size_t>(offset);
        if (off + data.size() > data_->size()) {
            data_->resize(off + data.size(), std::byte{0});
        }
        if (!data.empty()) {
            std::memcpy(data_->data() + off, data.data(), data.size());
        }
        return SQLITE_OK;
    }

    int truncate(int64_t size) override {
        data_->resize(static_cast<std::size_t>(size), std::byte{0});
        return SQLITE_OK;
    }

    int sync(SyncFlags) override {
        return SQLITE_OK;
    }

    int file_size(int64_t& out_size) override {
        out_size = static_cast<int64_t>(data_->size());
        return SQLITE_OK;
    }

    int lock(LockLevel level) override {
        lock_ = level;
        return SQLITE_OK;
    }

    int unlock(LockLevel level) override {
        lock_ = level;
        return SQLITE_OK;
    }

    int check_reserved_lock(bool& out_reserved) override {
        out_reserved =
            (static_cast<int>(lock_) >= static_cast<int>(LockLevel::Reserved));
        return SQLITE_OK;
    }

    IoCapFlags device_characteristics() override {
        return IoCapFlag::Atomic | IoCapFlag::SafeAppend |
               IoCapFlag::Sequential;
    }

    private:
    std::shared_ptr<std::vector<std::byte>> data_;
    LockLevel lock_ = LockLevel::None;
};

class InMemVfs : public Vfs {
    public:
    std::unique_ptr<VfsFile> open(sqlite3_filename name, VfsOpenFlags flags,
                                  VfsOpenFlags& out_flags) override {
        out_flags = flags;
        if (!name || name[0] == '\0') {
            return std::make_unique<InMemVfsFile>(
                std::make_shared<std::vector<std::byte>>());
        }
        std::string key(name);
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(key);
        if (it == files_.end()) {
            if (!flags.contains(VfsOpenFlag::Create)) {
                return nullptr;
            }
            it = files_.emplace(key, std::make_shared<std::vector<std::byte>>())
                     .first;
        }
        return std::make_unique<InMemVfsFile>(it->second);
    }

    int delete_file(std::string_view name, bool) override {
        std::lock_guard<std::mutex> lk(mu_);
        return files_.erase(std::string(name)) > 0
                   ? SQLITE_OK
                   : static_cast<int>(ExtendedErrorCode::IoErrDeleteNoEnt);
    }

    int access(std::string_view name, AccessFlag, bool& out_result) override {
        std::lock_guard<std::mutex> lk(mu_);
        out_result = files_.contains(std::string(name));
        return SQLITE_OK;
    }

    int full_pathname(std::string_view name, std::string& out_path) override {
        out_path = std::string(name);
        return SQLITE_OK;
    }

    private:
    std::mutex mu_;
    std::unordered_map<std::string, std::shared_ptr<std::vector<std::byte>>>
        files_;
};

} // namespace

TEST(SubsystemsTest, VfsRefDefaultAndCustomInMemoryVfsEndToEnd) {
    // Inspect default VFS via VfsRef
    VfsRef def = VfsRef::find();
    ASSERT_TRUE(static_cast<bool>(def));
    EXPECT_FALSE(def.name().empty());
    EXPECT_GT(def.max_pathname(), 0);
    EXPECT_GT(def.current_time_int64(), 0);
    std::array<std::byte, 8> rbuf{};
    EXPECT_GE(def.randomness(rbuf), 0);

    // Register a custom C++ in-memory VFS and run real SQLite queries on it
    VfsRegistration reg("sqlitex_mem_vfs", std::make_unique<InMemVfs>());
    ASSERT_TRUE(static_cast<bool>(reg));
    EXPECT_EQ(reg.name(), "sqlitex_mem_vfs");

    VfsRef custom = VfsRef::find("sqlitex_mem_vfs");
    ASSERT_TRUE(static_cast<bool>(custom));
    EXPECT_EQ(custom.name(), "sqlitex_mem_vfs");

    {
        Database db("virtual_file.db", OpenFlag::ReadWrite | OpenFlag::Create,
                    "sqlitex_mem_vfs");
        db.execute(
            "CREATE TABLE notes(id INTEGER PRIMARY KEY, body TEXT);"
            "INSERT INTO notes VALUES (1, 'stored in C++ Vfs'), "
            "(2, 'persists across reopen');");
        EXPECT_EQ(db.file_control_vfs_name(), "sqlitex_mem_vfs");
    }

    // File must exist in the custom VFS and persist across Database
    // close/reopen
    EXPECT_TRUE(custom.access("virtual_file.db", AccessFlag::Exists));
    {
        Database db2("virtual_file.db", OpenFlag::ReadOnly, "sqlitex_mem_vfs");
        EXPECT_EQ(db2.query_value<int64_t>("SELECT COUNT(*) FROM notes;"), 2);
        EXPECT_EQ(db2.query_value<std::string>(
                      "SELECT body FROM notes WHERE id = 1;"),
                  "stored in C++ Vfs");
    }

    EXPECT_EQ(custom.delete_file("virtual_file.db"), SQLITE_OK);
    EXPECT_FALSE(custom.access("virtual_file.db", AccessFlag::Exists));

    reg.unregister();
    EXPECT_FALSE(static_cast<bool>(reg));
    EXPECT_FALSE(static_cast<bool>(VfsRef::find("sqlitex_mem_vfs")));
}

TEST(SubsystemsTest, CustomVfsLifetimePinningAndDlFallback) {
    struct TrackedMemVfs : InMemVfs {
        std::shared_ptr<bool> destroyed;
        explicit TrackedMemVfs(std::shared_ptr<bool> flag)
            : destroyed(std::move(flag)) {
        }
        ~TrackedMemVfs() override {
            *destroyed = true;
        }
    };

    // 1. Explicit unregister() throws BusyError while a Database uses the VFS
    //    and succeeds once the Database closes. Also verify load_extension
    //    fails cleanly instead of crashing on null xDlOpen/xDlError.
    {
        auto destroyed = std::make_shared<bool>(false);
        VfsRegistration reg("sqlitex_pin_vfs_1",
                            std::make_unique<TrackedMemVfs>(destroyed));
        {
            Database db("pin1.db", OpenFlag::ReadWrite | OpenFlag::Create,
                        "sqlitex_pin_vfs_1");
            db.execute("CREATE TABLE t(x INT); INSERT INTO t VALUES (1);");

            EXPECT_THROW(reg.unregister(), BusyError);
            EXPECT_TRUE(static_cast<bool>(reg));
            EXPECT_TRUE(static_cast<bool>(VfsRef::find("sqlitex_pin_vfs_1")));

            // Fix 5: load_extension fails cleanly with a clear error message.
            db.enable_load_extension(true);
            try {
                db.load_extension("nonexistent_extension_xyz");
                FAIL() << "Expected load_extension to throw Error";
            } catch (const Error& e) {
                EXPECT_NE(std::string(e.what()).find("not supported"),
                          std::string::npos);
            }
        }
        EXPECT_NO_THROW(reg.unregister());
        EXPECT_FALSE(static_cast<bool>(reg));
        EXPECT_TRUE(*destroyed);
    }

    // 2. Destroying VfsRegistration while explicit-VFS and URI-selected
    //    Databases remain open unregisters the VFS name for new opens yet
    //    keeps the VFS alive until all existing Databases & files close.
    {
        auto destroyed = std::make_shared<bool>(false);
        std::unique_ptr<Database> db_explicit;
        std::unique_ptr<Database> db_uri;
        {
            VfsRegistration reg("sqlitex_pin_vfs_2",
                                std::make_unique<TrackedMemVfs>(destroyed));
            db_explicit = std::make_unique<Database>(
                "pin2a.db", OpenFlag::ReadWrite | OpenFlag::Create,
                "sqlitex_pin_vfs_2");
            db_explicit->execute(
                "CREATE TABLE t(x INT); INSERT INTO t VALUES (10);");

            db_uri = std::make_unique<Database>(
                "file:pin2b.db?vfs=sqlitex_pin_vfs_2",
                OpenFlag::ReadWrite | OpenFlag::Create | OpenFlag::Uri);
            db_uri->execute(
                "CREATE TABLE u(y TEXT); INSERT INTO u VALUES ('uri');");
        }
        // VfsRegistration has been destroyed, so new lookups fail, but the
        // VFS object itself MUST remain alive while db_explicit/db_uri live.
        EXPECT_FALSE(static_cast<bool>(VfsRef::find("sqlitex_pin_vfs_2")));
        EXPECT_FALSE(*destroyed);

        EXPECT_NO_THROW(db_explicit->execute("INSERT INTO t VALUES (20);"));
        EXPECT_EQ(db_explicit->query_value<int64_t>("SELECT SUM(x) FROM t;"),
                  30);
        EXPECT_EQ(db_uri->query_value<std::string>("SELECT y FROM u;"), "uri");

        db_explicit.reset();
        EXPECT_FALSE(*destroyed);
        db_uri.reset();
        EXPECT_TRUE(*destroyed);
    }
}

TEST(SubsystemsTest, VfsDeleteShimEnforcesSqliteIoErrContract) {
    struct DeleteRcVfs : Vfs {
        std::unique_ptr<VfsFile> open(sqlite3_filename, VfsOpenFlags,
                                      VfsOpenFlags&) override {
            return nullptr;
        }
        int delete_file(std::string_view name, bool) override {
            if (name == "ok") {
                return SQLITE_OK;
            }
            if (name == "noent") {
                return SQLITE_IOERR_DELETE_NOENT;
            }
            if (name == "bad_rc") {
                return SQLITE_PERM;
            }
            if (name == "throw_ioerr") {
                throw Error(ExtendedErrorCode::IoErrDeleteNoEnt, "missing");
            }
            if (name == "throw_perm") {
                throw Error(ErrorCode::Perm, "denied");
            }
            if (name == "throw_oom") {
                throw std::bad_alloc();
            }
            return SQLITE_ERROR;
        }
        int access(std::string_view, AccessFlag, bool& out) override {
            out = false;
            return SQLITE_OK;
        }
        int full_pathname(std::string_view n, std::string& out) override {
            out.assign(n);
            return SQLITE_OK;
        }
    };

    VfsRegistration reg("sqlitex_delete_rc_vfs",
                        std::make_unique<DeleteRcVfs>());
    VfsRef ref = VfsRef::find("sqlitex_delete_rc_vfs");
    ASSERT_TRUE(static_cast<bool>(ref));

    EXPECT_EQ(ref.delete_file("ok"), SQLITE_OK);
    EXPECT_EQ(ref.delete_file("noent"), SQLITE_IOERR_DELETE_NOENT);
    EXPECT_EQ(ref.delete_file("bad_rc"), SQLITE_IOERR_DELETE);
    EXPECT_EQ(ref.delete_file("throw_ioerr"), SQLITE_IOERR_DELETE_NOENT);
    EXPECT_EQ(ref.delete_file("throw_perm"), SQLITE_IOERR_DELETE);
    EXPECT_EQ(ref.delete_file("throw_oom"), SQLITE_IOERR_NOMEM);
}

TEST(SubsystemsTest, ConfigRawClearsCppProviderPointers) {
    struct CountingMutexProvider : MutexProvider {
        std::atomic<int> held_calls{0};
        std::atomic<int> notheld_calls{0};

        void* alloc(MutexType) noexcept override {
            return nullptr;
        }
        void free(void*) noexcept override {
        }
        void enter(void*) noexcept override {
        }
        int try_enter(void*) noexcept override {
            return 0;
        }
        void leave(void*) noexcept override {
        }
        bool held(void*) noexcept override {
            held_calls.fetch_add(1);
            return false;
        }
        bool notheld(void*) noexcept override {
            notheld_calls.fetch_add(1);
            return false;
        }
    };

    struct DummyAllocator : MemoryAllocator {
        void* alloc(int) noexcept override {
            return nullptr;
        }
        void free(void*) noexcept override {
        }
        void* realloc(void*, int) noexcept override {
            return nullptr;
        }
        int size(void*) noexcept override {
            return 0;
        }
        int roundup(int n) noexcept override {
            return n;
        }
    };

    struct DummyPcacheProvider : PageCacheProvider {
        std::unique_ptr<PageCacheInstance> create(int, int, bool) override {
            return nullptr;
        }
    };

    shutdown();

    sqlite3_mutex_methods orig_mutex{};
    sqlite3_mem_methods orig_mem{};
    sqlite3_pcache_methods2 orig_pcache{};
    config_get_mutex_raw(&orig_mutex);
    config_get_allocator_raw(&orig_mem);
    config_get_pcache_raw(&orig_pcache);

    struct RestoreGuard {
        const sqlite3_mutex_methods* mutex;
        const sqlite3_mem_methods* mem;
        const sqlite3_pcache_methods2* pcache;
        ~RestoreGuard() {
            shutdown();
            try {
                config_mutex_raw(mutex);
                config_allocator_raw(mem);
                config_pcache_raw(pcache);
                initialize();
            } catch (...) {
            }
        }
    } guard{&orig_mutex, &orig_mem, &orig_pcache};

    CountingMutexProvider custom_mutex;
    DummyAllocator custom_alloc;
    DummyPcacheProvider custom_pcache;

    // Install C++ providers, then replace with SQLite's original raw tables.
    config_mutex(custom_mutex);
    config_mutex_raw(&orig_mutex);

    config_allocator(custom_alloc);
    config_allocator_raw(&orig_mem);

    config_pcache(custom_pcache);
    config_pcache_raw(&orig_pcache);

    initialize();

    // After config_mutex_raw restored orig_mutex, MutexRef::is_held() /
    // is_not_held() must NOT call the replaced CountingMutexProvider.
    Mutex m(MutexType::Fast);
    m.lock();
    (void)m.is_held();
    (void)m.is_not_held();
    m.unlock();
    EXPECT_EQ(custom_mutex.held_calls.load(), 0);
    EXPECT_EQ(custom_mutex.notheld_calls.load(), 0);

    // Verify normal SQLite allocations & page cache operations succeed.
    Database db(":memory:");
    db.execute("CREATE TABLE t(x INT); INSERT INTO t VALUES (42);");
    EXPECT_EQ(db.query_value<int64_t>("SELECT x FROM t;"), 42);
}

} // namespace
} // namespace sqlitex
