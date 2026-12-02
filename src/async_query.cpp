#include "sqlitex/async_query.h"

#include "sqlitex/statement.h"
#include "sqlitex/statement_cache.h"

#include "db_internal.h"

#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sqlitex {

namespace {

using SteadyClock = std::chrono::steady_clock;
using TimePoint = SteadyClock::time_point;

std::future<AsyncPageResult> make_ready_future(AsyncPageResult result) {
    std::promise<AsyncPageResult> p;
    auto f = p.get_future();
    p.set_value(std::move(result));
    return f;
}

AsyncQueryError make_async_error(
    AsyncErrorCode code, std::string message,
    std::optional<ErrorCode> sqlite_code = std::nullopt,
    std::optional<ExtendedErrorCode> sqlite_ext = std::nullopt) {
    AsyncQueryError err;
    err.code = code;
    err.message = std::move(message);
    err.sqlite_code = sqlite_code;
    err.sqlite_extended_code = sqlite_ext;
    return err;
}

AsyncQueryError make_sqlite_async_error(
    int rc, sqlite3* db, AsyncErrorCode code = AsyncErrorCode::SqliteError) {
    int ext = rc;
    if (db != nullptr && (rc & ~0xFF) == 0) {
        int const db_ext = sqlite3_extended_errcode(db);
        if ((db_ext & 0xFF) == (rc & 0xFF)) {
            ext = db_ext;
        }
    }
    std::string msg = (db != nullptr && sqlite3_errmsg(db) != nullptr)
                          ? std::string(sqlite3_errmsg(db))
                          : std::string(sqlite3_errstr(rc));
    return make_async_error(code, std::move(msg),
                            static_cast<ErrorCode>(rc & 0xFF),
                            static_cast<ExtendedErrorCode>(ext));
}

Error to_sqlitex_error(const AsyncQueryError& err) {
    if (err.sqlite_extended_code.has_value()) {
        return Error(*err.sqlite_extended_code, err.message);
    }
    if (err.sqlite_code.has_value()) {
        return Error(*err.sqlite_code, err.message);
    }
    switch (err.code) {
    case AsyncErrorCode::Cancelled:
    case AsyncErrorCode::DeadlineExceeded:
    case AsyncErrorCode::PoolShutdown:
        return Error(ErrorCode::Interrupt, err.message);
    case AsyncErrorCode::QueueFull:
        return Error(ErrorCode::Busy, err.message);
    case AsyncErrorCode::RowTooLarge:
        return Error(ErrorCode::TooBig, err.message);
    case AsyncErrorCode::InvalidRequest:
    case AsyncErrorCode::PageInFlight:
        return Error(ErrorCode::Misuse, err.message);
    case AsyncErrorCode::SqliteError:
    default:
        return Error(ErrorCode::Error, err.message);
    }
}

bool validate_options(const AsyncReadPoolOptions& opts, std::string& reason) {
    if (opts.worker_count == 0) {
        reason = "AsyncReadPoolOptions::worker_count must be >= 1";
        return false;
    }
    if (opts.max_connections < opts.worker_count) {
        reason =
            "AsyncReadPoolOptions::max_connections must be >= worker_count";
        return false;
    }
    if (opts.max_queue_size == 0) {
        reason = "AsyncReadPoolOptions::max_queue_size must be >= 1";
        return false;
    }
    if (opts.default_page_rows == 0) {
        reason = "AsyncReadPoolOptions::default_page_rows must be >= 1";
        return false;
    }
    if (opts.default_page_bytes == 0) {
        reason = "AsyncReadPoolOptions::default_page_bytes must be >= 1";
        return false;
    }
    if (opts.default_timeout <= std::chrono::milliseconds::zero()) {
        reason = "AsyncReadPoolOptions::default_timeout must be > 0";
        return false;
    }
    if (opts.progress_handler_ops <= 0) {
        reason = "AsyncReadPoolOptions::progress_handler_ops must be >= 1";
        return false;
    }
    return true;
}

/// Bind an owned Value to `stmt` at 1-based `index` using 64-bit-safe SQLite
/// APIs to avoid INT_MAX truncation.
int bind_value_safe(sqlite3_stmt* stmt, int index, const Value& val) noexcept {
    switch (val.type()) {
    case Value::Type::Null:
        return sqlite3_bind_null(stmt, index);
    case Value::Type::Integer:
        return sqlite3_bind_int64(stmt, index, val.get_int());
    case Value::Type::Float:
        return sqlite3_bind_double(stmt, index, val.get_double());
    case Value::Type::Text: {
        std::string_view const sv = val.get_text();
        static constexpr char kEmpty = '\0';
        const char* ptr = sv.empty() ? &kEmpty : sv.data();
        return sqlite3_bind_text64(stmt, index, ptr,
                                   static_cast<sqlite3_uint64>(sv.size()),
                                   SQLITE_TRANSIENT, SQLITE_UTF8);
    }
    case Value::Type::Blob: {
        const auto& blob = val.get_blob();
        static constexpr std::byte kEmpty{0};
        const void* ptr = blob.empty() ? static_cast<const void*>(&kEmpty)
                                       : static_cast<const void*>(blob.data());
        return sqlite3_bind_blob64(stmt, index, ptr,
                                   static_cast<sqlite3_uint64>(blob.size()),
                                   SQLITE_TRANSIENT);
    }
    }
    return SQLITE_MISUSE;
}

/// Compute accounted bytes for the current row BEFORE copying any payload.
/// Each column contributes `sizeof(Value)` plus payload byte length for
/// TEXT/BLOB columns so INTEGER/NULL rows are never accounted as 0 bytes.
std::optional<std::size_t> measure_row_bytes(sqlite3_stmt* stmt,
                                             int ncols) noexcept {
    std::size_t total = 0;
    for (int i = 0; i < ncols; ++i) {
        std::size_t cell = sizeof(Value);
        int const col_type = sqlite3_column_type(stmt, i);
        if (col_type == SQLITE_TEXT || col_type == SQLITE_BLOB) {
            int const bytes = sqlite3_column_bytes(stmt, i);
            if (bytes < 0) {
                return std::nullopt;
            }
            if (static_cast<std::size_t>(bytes) >
                std::numeric_limits<std::size_t>::max() - cell) {
                return std::nullopt;
            }
            cell += static_cast<std::size_t>(bytes);
        }
        if (cell > std::numeric_limits<std::size_t>::max() - total) {
            return std::nullopt;
        }
        total += cell;
    }
    return total;
}

/// Extract the current row safely (guarding nullptr empty text and checking
/// SQLITE_NOMEM).
std::expected<std::vector<Value>, AsyncQueryError> extract_row_safe(
    sqlite3_stmt* stmt, sqlite3* db, int ncols) {
    std::vector<Value> row;
    row.reserve(static_cast<std::size_t>(ncols));
    for (int i = 0; i < ncols; ++i) {
        switch (sqlite3_column_type(stmt, i)) {
        case SQLITE_INTEGER:
            row.emplace_back(
                static_cast<int64_t>(sqlite3_column_int64(stmt, i)));
            break;
        case SQLITE_FLOAT:
            row.emplace_back(sqlite3_column_double(stmt, i));
            break;
        case SQLITE_TEXT: {
            const auto* text =
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, i));
            int const bytes = sqlite3_column_bytes(stmt, i);
            if (text == nullptr) {
                if (db != nullptr && sqlite3_errcode(db) == SQLITE_NOMEM) {
                    return std::unexpected(
                        make_sqlite_async_error(SQLITE_NOMEM, db));
                }
                row.emplace_back(std::string{});
            } else {
                row.emplace_back(
                    std::string(text, static_cast<std::size_t>(bytes)));
            }
            break;
        }
        case SQLITE_BLOB: {
            const auto* data =
                static_cast<const std::byte*>(sqlite3_column_blob(stmt, i));
            int const bytes = sqlite3_column_bytes(stmt, i);
            if (data == nullptr) {
                if (db != nullptr && sqlite3_errcode(db) == SQLITE_NOMEM) {
                    return std::unexpected(
                        make_sqlite_async_error(SQLITE_NOMEM, db));
                }
                row.emplace_back(std::vector<std::byte>{});
            } else {
                row.emplace_back(std::span<const std::byte>(
                    data, static_cast<std::size_t>(bytes)));
            }
            break;
        }
        case SQLITE_NULL:
        default:
            row.emplace_back(nullptr);
            break;
        }
    }
    return row;
}

} // namespace

namespace detail {

struct PooledConnection;

enum class QueryPhase {
    Queued,
    Running,
    Parked,
    NextPageQueued,
    CleanupQueued,
    Done,
};

struct AsyncQueryState {
    uint64_t id = 0;
    std::string sql;
    std::vector<AsyncQueryBinding> bindings;
    std::size_t page_rows = 100;
    std::size_t page_bytes = 1024 * 1024;
    TimePoint deadline{};

    // Lock-free cooperative cancellation flags checked by progress_handler
    // and busy_handler.
    std::atomic<bool> cancel_requested{false};
    std::atomic<bool> deadline_exceeded{false};
    std::atomic<bool> done{false};

    // Dedicated CV/mutex to wake busy_handler waits immediately on cancel,
    // deadline, or pool shutdown.
    std::mutex busy_mu;
    std::condition_variable busy_cv;

    // Protected by AsyncPoolState::mu.
    QueryPhase phase = QueryPhase::Queued;
    std::unique_ptr<PooledConnection> conn;

    // Cursor state owned exclusively by the worker executing this query.
    CachedStatement cached_stmt;
    Statement raw_stmt;
    std::vector<std::string> columns;
    bool prepared = false;
    bool has_pending_row = false;

    // Eager page-1 buffer and active next_page() promise. Protected by
    // AsyncPoolState::mu.
    std::optional<AsyncPageResult> buffered_page;
    std::optional<std::promise<AsyncPageResult>> pending_promise;
    std::optional<AsyncQueryError> terminal_error;
    bool eof_reached = false;

    struct StopCallback {
        std::weak_ptr<AsyncPoolState> pool;
        std::weak_ptr<AsyncQueryState> query;
        void operator()() const noexcept;
    };
    std::optional<std::stop_callback<StopCallback>> stop_cb;

    sqlite3_stmt* stmt_handle() noexcept {
        if (cached_stmt) {
            return cached_stmt->handle();
        }
        return raw_stmt.handle();
    }

    void reset_cursor() noexcept {
        has_pending_row = false;
        prepared = false;
        cached_stmt = CachedStatement{};
        raw_stmt = Statement{};
    }
};

struct PooledConnection {
    Database db;
    std::atomic<bool>* pool_shutting_down = nullptr;
    AsyncQueryState* active_query = nullptr;

    static int progress_handler_shim(void* ctx) noexcept {
        auto* self = static_cast<PooledConnection*>(ctx);
        if (self == nullptr) {
            return 0;
        }
        if (self->pool_shutting_down != nullptr &&
            self->pool_shutting_down->load(std::memory_order_relaxed)) {
            return 1;
        }
        AsyncQueryState* q = self->active_query;
        if (q == nullptr) {
            return 0;
        }
        return (q->cancel_requested.load(std::memory_order_relaxed) ||
                q->deadline_exceeded.load(std::memory_order_relaxed))
                   ? 1
                   : 0;
    }

    static int busy_handler_shim(void* ctx, int count) noexcept {
        auto* self = static_cast<PooledConnection*>(ctx);
        if (self == nullptr) {
            return 0;
        }
        AsyncQueryState* q = self->active_query;
        if (q == nullptr) {
            return 0;
        }
        auto should_stop = [&]() noexcept {
            if (self->pool_shutting_down != nullptr &&
                self->pool_shutting_down->load(std::memory_order_acquire)) {
                return true;
            }
            if (q->cancel_requested.load(std::memory_order_acquire) ||
                q->deadline_exceeded.load(std::memory_order_acquire)) {
                return true;
            }
            return SteadyClock::now() >= q->deadline;
        };
        if (should_stop()) {
            return 0;
        }

        static constexpr int kBackoffMs[] = {1, 2, 5, 10, 15, 25};
        int const idx = std::min(count, 5);
        auto const now = SteadyClock::now();
        auto const wake = std::min(
            now + std::chrono::milliseconds(kBackoffMs[idx]), q->deadline);
        if (wake <= now) {
            return 0;
        }

        std::unique_lock<std::mutex> lk(q->busy_mu);
        q->busy_cv.wait_until(lk, wake, should_stop);
        return should_stop() ? 0 : 1;
    }
};

struct DeadlineEntry {
    TimePoint deadline;
    std::weak_ptr<AsyncQueryState> query;

    bool operator>(const DeadlineEntry& other) const noexcept {
        return deadline > other.deadline;
    }
};

struct AsyncPoolState : std::enable_shared_from_this<AsyncPoolState> {
    SecondaryTarget target;
    AsyncReadPoolOptions options;

    std::atomic<bool> shutting_down_atomic{false};

    std::mutex mu;
    std::condition_variable worker_cv;
    std::condition_variable watchdog_cv;
    bool shutting_down = false;
    uint64_t next_query_id = 1;

    // Connection pool tracking (protected by mu).
    std::size_t total_connections = 0;
    std::vector<std::unique_ptr<PooledConnection>> free_connections;

    // Prioritized work queues (protected by mu):
    // 1. cleanup_queue: finalize cancelled/expired parked cursors
    // 2. next_page_queue: continue parked cursors
    // 3. new_queue: FIFO newly submitted queries waiting for a connection slot
    std::deque<std::shared_ptr<AsyncQueryState>> cleanup_queue;
    std::deque<std::shared_ptr<AsyncQueryState>> next_page_queue;
    std::deque<std::shared_ptr<AsyncQueryState>> new_queue;
    std::size_t active_queued_count = 0;

    // Active parked & running queries for shutdown wakeup (protected by mu).
    std::unordered_set<std::shared_ptr<AsyncQueryState>> live_queries;

    // Min-heap of deadlines serviced by watchdog thread (protected by mu).
    std::priority_queue<DeadlineEntry, std::vector<DeadlineEntry>,
                        std::greater<DeadlineEntry>>
        deadlines;

    std::vector<std::thread> workers;
    std::thread watchdog;

    Expected<std::unique_ptr<PooledConnection>> open_configured_connection(
        const Database* verify_primary) {
        auto db_res = DatabaseAccess::open_secondary_from_target(
            target, verify_primary, /*require_multithread=*/true);
        if (!db_res) {
            return std::unexpected(std::move(db_res.error()));
        }

        auto conn = std::make_unique<PooledConnection>();
        conn->db = std::move(*db_res);
        conn->pool_shutting_down = &shutting_down_atomic;

        try {
            conn->db.set_statement_cache_capacity(
                options.statement_cache_capacity);
            conn->db.execute("PRAGMA query_only = ON");
            conn->db.set_authorizer([](const AuthorizerRequest& r) {
                switch (r.action) {
                case AuthorizerAction::Select:
                case AuthorizerAction::Read:
                case AuthorizerAction::Function:
                case AuthorizerAction::Recursive:
                    return AuthorizerResult::Allow;
                default:
                    return AuthorizerResult::Deny;
                }
            });
        } catch (const Error& e) {
            return std::unexpected(e);
        }

        // Custom busy handler clears db->setlkTimeout = 0 and wakes promptly on
        // cancel/deadline/shutdown.
        sqlite3_busy_handler(conn->db.handle(),
                             &PooledConnection::busy_handler_shim, conn.get());
        sqlite3_progress_handler(
            conn->db.handle(), options.progress_handler_ops,
            &PooledConnection::progress_handler_shim, conn.get());
        return conn;
    }

    void start_threads() {
        watchdog = std::thread([this] { watchdog_loop(); });
        workers.reserve(options.worker_count);
        for (std::size_t i = 0; i < options.worker_count; ++i) {
            workers.emplace_back([this] { worker_loop(); });
        }
    }

    void shutdown() noexcept {
        std::vector<std::promise<AsyncPageResult>> to_fulfill;
        std::vector<std::shared_ptr<AsyncQueryState>> to_wake;

        {
            std::lock_guard<std::mutex> lk(mu);
            if (shutting_down) {
                return;
            }
            shutting_down = true;
            shutting_down_atomic.store(true, std::memory_order_release);

            auto shutdown_err =
                make_async_error(AsyncErrorCode::PoolShutdown,
                                 "AsyncReadPool has been shut down");

            // Drain queued queries immediately.
            while (!new_queue.empty()) {
                auto q = std::move(new_queue.front());
                new_queue.pop_front();
                if (q->phase == QueryPhase::Queued) {
                    if (active_queued_count > 0) {
                        --active_queued_count;
                    }
                    q->phase = QueryPhase::Done;
                    q->done.store(true, std::memory_order_release);
                    q->terminal_error = shutdown_err;
                    q->buffered_page.reset();
                    if (q->pending_promise.has_value()) {
                        to_fulfill.push_back(std::move(*q->pending_promise));
                        q->pending_promise.reset();
                    }
                    live_queries.erase(q);
                }
            }

            // Transition parked cursors to CleanupQueued so workers finalize
            // them cleanly, and collect running queries to wake busy_cv.
            for (const auto& q : live_queries) {
                if (q->phase == QueryPhase::Parked) {
                    q->phase = QueryPhase::CleanupQueued;
                    q->done.store(true, std::memory_order_release);
                    q->terminal_error = shutdown_err;
                    q->buffered_page.reset();
                    cleanup_queue.push_back(q);
                } else if (q->phase == QueryPhase::Running ||
                           q->phase == QueryPhase::NextPageQueued) {
                    to_wake.push_back(q);
                }
            }

            worker_cv.notify_all();
            watchdog_cv.notify_all();
        }

        for (auto& q : to_wake) {
            std::lock_guard<std::mutex> blk(q->busy_mu);
            q->busy_cv.notify_all();
        }

        auto shutdown_err = make_async_error(
            AsyncErrorCode::PoolShutdown, "AsyncReadPool has been shut down");
        for (auto& p : to_fulfill) {
            p.set_value(std::unexpected(shutdown_err));
        }

        if (watchdog.joinable()) {
            watchdog.join();
        }
        for (auto& w : workers) {
            if (w.joinable()) {
                w.join();
            }
        }
        workers.clear();

        // Workers have exited; close all pooled connections cleanly.
        {
            std::lock_guard<std::mutex> lk(mu);
            free_connections.clear();
            live_queries.clear();
            total_connections = 0;
        }
    }

    void cancel_query(const std::shared_ptr<AsyncQueryState>& q,
                      AsyncErrorCode reason_code, std::string reason_msg) {
        std::optional<std::promise<AsyncPageResult>> to_fulfill;
        bool need_busy_wake = false;

        {
            std::lock_guard<std::mutex> lk(mu);
            if (q->phase == QueryPhase::Done ||
                q->phase == QueryPhase::CleanupQueued) {
                return;
            }
            if (reason_code == AsyncErrorCode::DeadlineExceeded) {
                q->deadline_exceeded.store(true, std::memory_order_release);
            } else {
                q->cancel_requested.store(true, std::memory_order_release);
            }

            if (q->phase == QueryPhase::Queued) {
                if (active_queued_count > 0) {
                    --active_queued_count;
                }
                q->phase = QueryPhase::Done;
                q->done.store(true, std::memory_order_release);
                q->terminal_error =
                    make_async_error(reason_code, std::move(reason_msg));
                q->buffered_page.reset();
                if (q->pending_promise.has_value()) {
                    to_fulfill = std::move(q->pending_promise);
                    q->pending_promise.reset();
                }
                live_queries.erase(q);
            } else if (q->phase == QueryPhase::Parked) {
                q->phase = QueryPhase::CleanupQueued;
                q->done.store(true, std::memory_order_release);
                q->terminal_error =
                    make_async_error(reason_code, std::move(reason_msg));
                q->buffered_page.reset();
                cleanup_queue.push_back(q);
                worker_cv.notify_one();
            } else if (q->phase == QueryPhase::Running ||
                       q->phase == QueryPhase::NextPageQueued) {
                need_busy_wake = true;
            }
        }

        if (need_busy_wake) {
            std::lock_guard<std::mutex> blk(q->busy_mu);
            q->busy_cv.notify_all();
        }
        if (to_fulfill.has_value()) {
            to_fulfill->set_value(std::unexpected(*q->terminal_error));
        }
    }

    void watchdog_loop() {
        std::unique_lock<std::mutex> lk(mu);
        while (!shutting_down) {
            // Discard expired weak_ptrs or already-done entries.
            while (!deadlines.empty()) {
                auto q = deadlines.top().query.lock();
                if (!q || q->phase == QueryPhase::Done ||
                    q->phase == QueryPhase::CleanupQueued) {
                    deadlines.pop();
                    continue;
                }
                break;
            }

            if (deadlines.empty()) {
                watchdog_cv.wait(
                    lk, [this] { return shutting_down || !deadlines.empty(); });
                continue;
            }

            auto const next_tp = deadlines.top().deadline;
            auto const now = SteadyClock::now();
            if (now < next_tp) {
                watchdog_cv.wait_until(lk, next_tp);
                continue;
            }

            auto q = deadlines.top().query.lock();
            deadlines.pop();
            if (!q || q->phase == QueryPhase::Done ||
                q->phase == QueryPhase::CleanupQueued) {
                continue;
            }

            lk.unlock();
            cancel_query(q, AsyncErrorCode::DeadlineExceeded,
                         "Async query exceeded its deadline");
            lk.lock();
        }
    }

    void worker_loop() {
        while (true) {
            std::shared_ptr<AsyncQueryState> job;
            bool is_cleanup = false;
            bool is_new = false;
            bool need_lazy_open = false;

            {
                std::unique_lock<std::mutex> lk(mu);
                worker_cv.wait(lk, [this] {
                    if (!cleanup_queue.empty()) {
                        return true;
                    }
                    if (!next_page_queue.empty()) {
                        return true;
                    }
                    if (shutting_down) {
                        return true;
                    }
                    if (!new_queue.empty() &&
                        (!free_connections.empty() ||
                         total_connections < options.max_connections)) {
                        return true;
                    }
                    return false;
                });

                if (!cleanup_queue.empty()) {
                    job = std::move(cleanup_queue.front());
                    cleanup_queue.pop_front();
                    is_cleanup = true;
                } else if (!next_page_queue.empty()) {
                    job = std::move(next_page_queue.front());
                    next_page_queue.pop_front();
                    job->phase = QueryPhase::Running;
                } else if (!shutting_down && !new_queue.empty() &&
                           (!free_connections.empty() ||
                            total_connections < options.max_connections)) {
                    while (!new_queue.empty()) {
                        auto candidate = std::move(new_queue.front());
                        new_queue.pop_front();
                        if (candidate->phase != QueryPhase::Queued) {
                            continue;
                        }
                        if (active_queued_count > 0) {
                            --active_queued_count;
                        }
                        job = std::move(candidate);
                        job->phase = QueryPhase::Running;
                        is_new = true;
                        if (!free_connections.empty()) {
                            job->conn = std::move(free_connections.back());
                            free_connections.pop_back();
                        } else {
                            // Reserve slot before unlocking to open lazily.
                            ++total_connections;
                            need_lazy_open = true;
                        }
                        break;
                    }
                    if (!job) {
                        continue;
                    }
                } else if (shutting_down) {
                    return;
                } else {
                    continue;
                }
            }

            if (is_cleanup) {
                execute_cleanup(job);
            } else {
                execute_page(job, is_new, need_lazy_open);
            }
        }
    }

    void execute_cleanup(const std::shared_ptr<AsyncQueryState>& q) {
        q->reset_cursor();
        std::unique_ptr<PooledConnection> released;
        {
            std::lock_guard<std::mutex> lk(mu);
            released = std::move(q->conn);
            if (released) {
                released->active_query = nullptr;
                free_connections.push_back(std::move(released));
            }
            q->phase = QueryPhase::Done;
            q->done.store(true, std::memory_order_release);
            live_queries.erase(q);
            worker_cv.notify_one();
        }
    }

    AsyncQueryError classify_abort_error(
        const std::shared_ptr<AsyncQueryState>& q) const {
        if (shutting_down_atomic.load(std::memory_order_acquire)) {
            return make_async_error(AsyncErrorCode::PoolShutdown,
                                    "AsyncReadPool has been shut down");
        }
        if (q->cancel_requested.load(std::memory_order_acquire)) {
            return make_async_error(AsyncErrorCode::Cancelled,
                                    "Async query was cancelled");
        }
        if (q->deadline_exceeded.load(std::memory_order_acquire) ||
            SteadyClock::now() >= q->deadline) {
            return make_async_error(AsyncErrorCode::DeadlineExceeded,
                                    "Async query exceeded its deadline");
        }
        return make_async_error(AsyncErrorCode::Cancelled,
                                "Async query was interrupted");
    }

    bool is_aborted(const std::shared_ptr<AsyncQueryState>& q) const noexcept {
        return shutting_down_atomic.load(std::memory_order_acquire) ||
               q->cancel_requested.load(std::memory_order_acquire) ||
               q->deadline_exceeded.load(std::memory_order_acquire) ||
               SteadyClock::now() >= q->deadline;
    }

    std::optional<AsyncQueryError> prepare_and_bind(
        const std::shared_ptr<AsyncQueryState>& q) {
        if (q->sql.find('\0') != std::string::npos) {
            return make_async_error(
                AsyncErrorCode::InvalidRequest,
                "Async query SQL must not contain embedded NUL bytes");
        }

        Database& db = q->conn->db;
        sqlite3* raw_db = db.handle();

        // Fast path: try statement cache when enabled.
        bool used_cache = false;
        if (options.statement_cache_capacity > 0) {
            auto cached = db.try_prepare_cached(q->sql);
            if (cached) {
                if (static_cast<bool>(*cached)) {
                    q->cached_stmt = std::move(*cached);
                    used_cache = true;
                }
            } else {
                ErrorCode const ec = cached.error().error_code();
                if (ec == ErrorCode::Interrupt || is_aborted(q)) {
                    return classify_abort_error(q);
                }
                if (ec == ErrorCode::Auth || ec == ErrorCode::ReadOnly) {
                    return make_async_error(
                        AsyncErrorCode::InvalidRequest, cached.error().what(),
                        ec, cached.error().extended_error_code());
                }
                if (ec == ErrorCode::Misuse) {
                    return make_async_error(
                        AsyncErrorCode::InvalidRequest, cached.error().what(),
                        ec, cached.error().extended_error_code());
                }
                return make_async_error(AsyncErrorCode::SqliteError,
                                        cached.error().what(), ec,
                                        cached.error().extended_error_code());
            }
        }

        // Uncached or leading-semicolon path: looped sqlite3_prepare_v3 to
        // enforce strictly one executable statement.
        if (!used_cache) {
            const char* cursor = q->sql.c_str();
            const char* const end = cursor + q->sql.size();
            sqlite3_stmt* found_stmt = nullptr;

            while (cursor < end) {
                sqlite3_stmt* next_stmt = nullptr;
                const char* tail = nullptr;
                int const rem = static_cast<int>(end - cursor);
                int const rc = sqlite3_prepare_v3(raw_db, cursor, rem, 0,
                                                  &next_stmt, &tail);
                if (rc != SQLITE_OK) {
                    if (found_stmt != nullptr) {
                        sqlite3_finalize(found_stmt);
                    }
                    if (rc == SQLITE_INTERRUPT || is_aborted(q)) {
                        return classify_abort_error(q);
                    }
                    if ((rc & 0xFF) == SQLITE_AUTH ||
                        (rc & 0xFF) == SQLITE_READONLY) {
                        return make_sqlite_async_error(
                            rc, raw_db, AsyncErrorCode::InvalidRequest);
                    }
                    return make_sqlite_async_error(rc, raw_db);
                }
                if (next_stmt != nullptr) {
                    if (found_stmt != nullptr) {
                        sqlite3_finalize(next_stmt);
                        sqlite3_finalize(found_stmt);
                        return make_async_error(
                            AsyncErrorCode::InvalidRequest,
                            "Async query must contain exactly one SQL "
                            "statement");
                    }
                    found_stmt = next_stmt;
                }
                if (tail == nullptr || tail <= cursor) {
                    break;
                }
                cursor = tail;
            }

            if (found_stmt == nullptr) {
                return make_async_error(
                    AsyncErrorCode::InvalidRequest,
                    "Async query SQL must contain an executable statement");
            }
            q->raw_stmt = Statement(found_stmt, &db);
        }

        sqlite3_stmt* stmt = q->stmt_handle();
        if (sqlite3_stmt_readonly(stmt) == 0) {
            return make_async_error(
                AsyncErrorCode::InvalidRequest,
                "Async query must be a read-only SQL statement");
        }
        int const ncols = sqlite3_column_count(stmt);
        if (ncols <= 0) {
            return make_async_error(
                AsyncErrorCode::InvalidRequest,
                "Async query must be a result-producing SELECT statement");
        }

        // Bind owned parameters.
        int const param_count = sqlite3_bind_parameter_count(stmt);
        for (const auto& b : q->bindings) {
            int idx = 0;
            if (const auto* pos = std::get_if<int>(&b.target)) {
                idx = *pos;
                if (idx < 1 || idx > param_count) {
                    return make_async_error(
                        AsyncErrorCode::InvalidRequest,
                        "Bind parameter index out of range: " +
                            std::to_string(idx));
                }
            } else {
                const auto& name = std::get<std::string>(b.target);
                idx = sqlite3_bind_parameter_index(stmt, name.c_str());
                if (idx <= 0) {
                    return make_async_error(
                        AsyncErrorCode::InvalidRequest,
                        "Unknown bind parameter name: " + name);
                }
            }
            int const brc = bind_value_safe(stmt, idx, b.value);
            if (brc != SQLITE_OK) {
                return make_sqlite_async_error(brc, raw_db);
            }
        }

        // Capture owned column names once.
        q->columns.clear();
        q->columns.reserve(static_cast<std::size_t>(ncols));
        for (int i = 0; i < ncols; ++i) {
            const char* cname = sqlite3_column_name(stmt, i);
            q->columns.emplace_back(cname != nullptr ? cname : "");
        }

        q->prepared = true;
        return std::nullopt;
    }

    void execute_page(const std::shared_ptr<AsyncQueryState>& q, bool is_new,
                      bool need_lazy_open) {
        bool open_failed = false;
        std::optional<AsyncPageResult> page_result;
        bool keep_parked = false;

        if (is_new && need_lazy_open) {
            auto conn_res = open_configured_connection(nullptr);
            if (!conn_res) {
                open_failed = true;
                page_result = std::unexpected(make_async_error(
                    AsyncErrorCode::SqliteError, conn_res.error().what(),
                    conn_res.error().error_code(),
                    conn_res.error().extended_error_code()));
            } else {
                q->conn = std::move(*conn_res);
            }
        }

        if (!open_failed) {
            q->conn->active_query = q.get();

            if (is_aborted(q)) {
                page_result = std::unexpected(classify_abort_error(q));
            } else {
                if (!q->prepared) {
                    if (auto err = prepare_and_bind(q)) {
                        page_result = std::unexpected(std::move(*err));
                    }
                }

                if (!page_result.has_value()) {
                    sqlite3_stmt* stmt = q->stmt_handle();
                    sqlite3* raw_db = q->conn->db.handle();
                    int const ncols = sqlite3_column_count(stmt);

                    QueryPage page;
                    page.columns = q->columns;
                    std::size_t page_bytes_used = 0;
                    bool eof = false;

                    while (page.rows.size() < q->page_rows) {
                        if (is_aborted(q)) {
                            page_result =
                                std::unexpected(classify_abort_error(q));
                            break;
                        }

                        if (!q->has_pending_row) {
                            int const rc = sqlite3_step(stmt);
                            if (rc == SQLITE_DONE) {
                                eof = true;
                                break;
                            }
                            if (rc != SQLITE_ROW) {
                                if (rc == SQLITE_INTERRUPT || is_aborted(q)) {
                                    page_result = std::unexpected(
                                        classify_abort_error(q));
                                } else {
                                    page_result = std::unexpected(
                                        make_sqlite_async_error(rc, raw_db));
                                }
                                break;
                            }
                            q->has_pending_row = true;
                        }

                        // Measure row bytes BEFORE allocating any Value.
                        auto row_bytes = measure_row_bytes(stmt, ncols);
                        if (!row_bytes.has_value() ||
                            *row_bytes > q->page_bytes) {
                            page_result = std::unexpected(make_async_error(
                                AsyncErrorCode::RowTooLarge,
                                "Single result row exceeds page_bytes limit"));
                            break;
                        }

                        if (!page.rows.empty() &&
                            page_bytes_used + *row_bytes > q->page_bytes) {
                            // Keep already-stepped row inside sqlite3_stmt for
                            // the next page (zero extra C++ row copy).
                            break;
                        }

                        auto row_res = extract_row_safe(stmt, raw_db, ncols);
                        if (!row_res) {
                            page_result =
                                std::unexpected(std::move(row_res.error()));
                            break;
                        }

                        page.rows.push_back(std::move(*row_res));
                        page_bytes_used += *row_bytes;
                        q->has_pending_row = false;
                    }

                    // If we hit page_rows without EOF and without a pending
                    // overflow row, peek 1 step ahead so exact-boundary EOF
                    // reports has_more = false and releases the connection
                    // immediately without a spurious trailing empty page.
                    if (!page_result.has_value() && !eof &&
                        !q->has_pending_row) {
                        if (is_aborted(q)) {
                            page_result =
                                std::unexpected(classify_abort_error(q));
                        } else {
                            int const rc = sqlite3_step(stmt);
                            if (rc == SQLITE_ROW) {
                                q->has_pending_row = true;
                            } else if (rc == SQLITE_DONE) {
                                eof = true;
                            } else if (rc == SQLITE_INTERRUPT ||
                                       is_aborted(q)) {
                                page_result =
                                    std::unexpected(classify_abort_error(q));
                            } else {
                                page_result = std::unexpected(
                                    make_sqlite_async_error(rc, raw_db));
                            }
                        }
                    }

                    if (!page_result.has_value()) {
                        page.has_more = !eof && q->has_pending_row;
                        keep_parked = page.has_more && !is_aborted(q);
                        if (page.has_more && !keep_parked) {
                            page_result =
                                std::unexpected(classify_abort_error(q));
                        } else {
                            page_result = std::move(page);
                        }
                    }
                }
            }

            q->conn->active_query = nullptr;
        }

        // If terminal (EOF, error, cancel, deadline, or shutdown), finalize
        // cursor on this worker thread BEFORE reacquiring pool->mu.
        if (!keep_parked) {
            q->reset_cursor();
        }

        std::optional<std::promise<AsyncPageResult>> promise_to_fulfill;
        {
            std::unique_lock<std::mutex> lk(mu);
            if (open_failed) {
                if (total_connections > 0) {
                    --total_connections;
                }
            }

            // Re-check abort under lock in case cancel/shutdown arrived just
            // as the page completed.
            if (keep_parked &&
                (shutting_down ||
                 q->cancel_requested.load(std::memory_order_acquire) ||
                 q->deadline_exceeded.load(std::memory_order_acquire))) {
                keep_parked = false;
                // Need cursor reset on worker thread before returning conn.
                lk.unlock();
                q->reset_cursor();
                lk.lock();
                if (!page_result.has_value() || page_result->has_value()) {
                    page_result = std::unexpected(classify_abort_error(q));
                }
            }

            if (keep_parked) {
                q->phase = QueryPhase::Parked;
            } else {
                if (q->conn) {
                    free_connections.push_back(std::move(q->conn));
                    worker_cv.notify_one();
                }
                q->phase = QueryPhase::Done;
                q->done.store(true, std::memory_order_release);
                if (page_result.has_value() && !page_result->has_value()) {
                    q->terminal_error = page_result->error();
                } else {
                    q->eof_reached = true;
                }
                live_queries.erase(q);
            }

            if (q->pending_promise.has_value()) {
                promise_to_fulfill = std::move(q->pending_promise);
                q->pending_promise.reset();
            } else {
                // Eager page 1 finished before caller invoked next_page().
                q->buffered_page = std::move(page_result);
            }
        }

        if (promise_to_fulfill.has_value()) {
            promise_to_fulfill->set_value(std::move(*page_result));
        }
    }
};

void AsyncQueryState::StopCallback::operator()() const noexcept {
    auto p = pool.lock();
    auto q = query.lock();
    if (p && q) {
        p->cancel_query(q, AsyncErrorCode::Cancelled,
                        "Async query cancelled via stop_token");
    }
}

} // namespace detail

// ============================================================================
// AsyncQueryReader
// ============================================================================

AsyncQueryReader::AsyncQueryReader(
    std::weak_ptr<detail::AsyncPoolState> pool,
    std::shared_ptr<detail::AsyncQueryState> query) noexcept
    : pool_(std::move(pool)), query_(std::move(query)) {
}

AsyncQueryReader::~AsyncQueryReader() {
    cancel();
}

AsyncQueryReader::AsyncQueryReader(AsyncQueryReader&& other) noexcept
    : pool_(std::move(other.pool_)), query_(std::move(other.query_)) {
    other.pool_.reset();
    other.query_.reset();
}

AsyncQueryReader& AsyncQueryReader::operator=(
    AsyncQueryReader&& other) noexcept {
    if (this != &other) {
        cancel();
        pool_ = std::move(other.pool_);
        query_ = std::move(other.query_);
        other.pool_.reset();
        other.query_.reset();
    }
    return *this;
}

void AsyncQueryReader::cancel() noexcept {
    if (!query_) {
        return;
    }
    if (auto p = pool_.lock()) {
        p->cancel_query(query_, AsyncErrorCode::Cancelled,
                        "Async query was cancelled");
    } else {
        query_->cancel_requested.store(true, std::memory_order_release);
    }
}

bool AsyncQueryReader::is_done() const noexcept {
    if (!query_) {
        return true;
    }
    return query_->done.load(std::memory_order_acquire);
}

std::future<AsyncPageResult> AsyncQueryReader::next_page() {
    if (!query_) {
        return make_ready_future(std::unexpected(
            make_async_error(AsyncErrorCode::InvalidRequest,
                             "AsyncQueryReader::next_page() called on "
                             "empty/moved-from reader")));
    }

    auto p = pool_.lock();
    if (!p) {
        // Pool was destroyed; return buffered page if already completed, else
        // terminal error or PoolShutdown.
        if (query_->buffered_page.has_value()) {
            auto res = std::move(*query_->buffered_page);
            query_->buffered_page.reset();
            return make_ready_future(std::move(res));
        }
        if (query_->terminal_error.has_value()) {
            return make_ready_future(std::unexpected(*query_->terminal_error));
        }
        if (query_->eof_reached) {
            return make_ready_future(QueryPage{query_->columns, {}, false});
        }
        return make_ready_future(std::unexpected(make_async_error(
            AsyncErrorCode::PoolShutdown, "AsyncReadPool has been destroyed")));
    }

    std::unique_lock<std::mutex> lk(p->mu);

    if (query_->pending_promise.has_value()) {
        return make_ready_future(std::unexpected(make_async_error(
            AsyncErrorCode::PageInFlight,
            "AsyncQueryReader::next_page() called while another page request "
            "is already in flight")));
    }

    if (query_->buffered_page.has_value()) {
        auto res = std::move(*query_->buffered_page);
        query_->buffered_page.reset();
        return make_ready_future(std::move(res));
    }

    if (query_->phase == detail::QueryPhase::Done) {
        if (query_->terminal_error.has_value()) {
            return make_ready_future(std::unexpected(*query_->terminal_error));
        }
        return make_ready_future(QueryPage{query_->columns, {}, false});
    }

    if (query_->phase == detail::QueryPhase::CleanupQueued) {
        if (query_->terminal_error.has_value()) {
            return make_ready_future(std::unexpected(*query_->terminal_error));
        }
        return make_ready_future(std::unexpected(make_async_error(
            AsyncErrorCode::Cancelled, "Async query was cancelled")));
    }

    if (query_->phase == detail::QueryPhase::Queued ||
        query_->phase == detail::QueryPhase::Running ||
        query_->phase == detail::QueryPhase::NextPageQueued) {
        std::promise<AsyncPageResult> prom;
        auto fut = prom.get_future();
        query_->pending_promise = std::move(prom);
        return fut;
    }

    // Phase == Parked: check shutdown/cancel/deadline before scheduling.
    if (p->shutting_down) {
        query_->phase = detail::QueryPhase::CleanupQueued;
        query_->done.store(true, std::memory_order_release);
        query_->terminal_error = make_async_error(
            AsyncErrorCode::PoolShutdown, "AsyncReadPool has been shut down");
        p->cleanup_queue.push_back(query_);
        p->worker_cv.notify_one();
        return make_ready_future(std::unexpected(*query_->terminal_error));
    }
    if (query_->cancel_requested.load(std::memory_order_acquire)) {
        query_->phase = detail::QueryPhase::CleanupQueued;
        query_->done.store(true, std::memory_order_release);
        query_->terminal_error = make_async_error(AsyncErrorCode::Cancelled,
                                                  "Async query was cancelled");
        p->cleanup_queue.push_back(query_);
        p->worker_cv.notify_one();
        return make_ready_future(std::unexpected(*query_->terminal_error));
    }
    if (query_->deadline_exceeded.load(std::memory_order_acquire) ||
        SteadyClock::now() >= query_->deadline) {
        query_->deadline_exceeded.store(true, std::memory_order_release);
        query_->phase = detail::QueryPhase::CleanupQueued;
        query_->done.store(true, std::memory_order_release);
        query_->terminal_error =
            make_async_error(AsyncErrorCode::DeadlineExceeded,
                             "Async query exceeded its deadline");
        p->cleanup_queue.push_back(query_);
        p->worker_cv.notify_one();
        return make_ready_future(std::unexpected(*query_->terminal_error));
    }

    std::promise<AsyncPageResult> prom;
    auto fut = prom.get_future();
    query_->pending_promise = std::move(prom);
    query_->phase = detail::QueryPhase::NextPageQueued;
    p->next_page_queue.push_back(query_);
    p->worker_cv.notify_one();
    return fut;
}

// ============================================================================
// AsyncReadPool
// ============================================================================

AsyncReadPool::AsyncReadPool(
    std::shared_ptr<detail::AsyncPoolState> state) noexcept
    : state_(std::move(state)) {
}

AsyncReadPool::~AsyncReadPool() {
    close();
}

AsyncReadPool::AsyncReadPool(AsyncReadPool&& other) noexcept
    : state_(std::move(other.state_)) {
}

AsyncReadPool& AsyncReadPool::operator=(AsyncReadPool&& other) noexcept {
    if (this != &other) {
        close();
        state_ = std::move(other.state_);
    }
    return *this;
}

void AsyncReadPool::close() noexcept {
    if (state_) {
        state_->shutdown();
        state_.reset();
    }
}

AsyncReadPool AsyncReadPool::open(const Database& primary,
                                  AsyncReadPoolOptions options) {
    auto res = try_open(primary, options);
    if (!res) {
        throw_on_error(res.error().extended_code(), res.error().what());
    }
    return std::move(*res);
}

Expected<AsyncReadPool> AsyncReadPool::try_open(const Database& primary,
                                                AsyncReadPoolOptions options) {
    std::string reason;
    if (!validate_options(options, reason)) {
        return std::unexpected(Error(ErrorCode::Misuse, std::move(reason)));
    }

    auto target_res = detail::DatabaseAccess::resolve_secondary_target(primary);
    if (!target_res) {
        return std::unexpected(std::move(target_res.error()));
    }

    auto state = std::make_shared<detail::AsyncPoolState>();
    state->target = std::move(*target_res);
    state->options = options;

    // Eagerly open 1 secondary connection to verify file identity, read
    // permissions, PRAGMA query_only, and non-SingleThread runtime mode.
    auto first_conn = state->open_configured_connection(&primary);
    if (!first_conn) {
        return std::unexpected(std::move(first_conn.error()));
    }
    state->free_connections.push_back(std::move(*first_conn));
    state->total_connections = 1;

    state->start_threads();
    return AsyncReadPool(std::move(state));
}

AsyncQueryReader AsyncReadPool::submit(AsyncQuery query) {
    auto res = try_submit(std::move(query));
    if (!res) {
        Error const err = to_sqlitex_error(res.error());
        throw_on_error(err.extended_code(), err.what());
    }
    return std::move(*res);
}

AsyncSubmitResult AsyncReadPool::try_submit(AsyncQuery query) {
    if (!state_) {
        return std::unexpected(make_async_error(AsyncErrorCode::PoolShutdown,
                                                "AsyncReadPool is closed"));
    }

    if (query.sql().empty()) {
        return std::unexpected(
            make_async_error(AsyncErrorCode::InvalidRequest,
                             "AsyncQuery SQL must not be empty"));
    }
    if (query.sql().find('\0') != std::string::npos) {
        return std::unexpected(make_async_error(
            AsyncErrorCode::InvalidRequest,
            "AsyncQuery SQL must not contain embedded NUL bytes"));
    }

    std::size_t const page_rows =
        query.page_rows_override().value_or(state_->options.default_page_rows);
    std::size_t const page_bytes = query.page_bytes_override().value_or(
        state_->options.default_page_bytes);
    auto const timeout =
        query.timeout_override().value_or(state_->options.default_timeout);

    if (page_rows == 0) {
        return std::unexpected(
            make_async_error(AsyncErrorCode::InvalidRequest,
                             "AsyncQuery page_rows must be >= 1"));
    }
    if (page_bytes == 0) {
        return std::unexpected(
            make_async_error(AsyncErrorCode::InvalidRequest,
                             "AsyncQuery page_bytes must be >= 1"));
    }
    if (timeout <= std::chrono::milliseconds::zero()) {
        return std::unexpected(make_async_error(
            AsyncErrorCode::InvalidRequest, "AsyncQuery timeout must be > 0"));
    }

    auto q = std::make_shared<detail::AsyncQueryState>();
    q->sql = query.sql();
    q->bindings = query.bindings();
    q->page_rows = page_rows;
    q->page_bytes = page_bytes;
    q->deadline = SteadyClock::now() + timeout;

    std::stop_token token = query.get_stop_token();
    if (token.stop_requested()) {
        return std::unexpected(
            make_async_error(AsyncErrorCode::Cancelled,
                             "AsyncQuery stop_token is already cancelled"));
    }

    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->shutting_down) {
            return std::unexpected(
                make_async_error(AsyncErrorCode::PoolShutdown,
                                 "AsyncReadPool has been shut down"));
        }
        if (state_->active_queued_count >= state_->options.max_queue_size) {
            return std::unexpected(
                make_async_error(AsyncErrorCode::QueueFull,
                                 "AsyncReadPool pending query queue is full"));
        }

        q->id = state_->next_query_id++;
        q->phase = detail::QueryPhase::Queued;
        ++state_->active_queued_count;
        state_->new_queue.push_back(q);
        state_->live_queries.insert(q);
        state_->deadlines.push(detail::DeadlineEntry{q->deadline, q});

        state_->worker_cv.notify_one();
        state_->watchdog_cv.notify_one();
    }

    if (token.stop_possible()) {
        q->stop_cb.emplace(token,
                           detail::AsyncQueryState::StopCallback{state_, q});
    }

    return AsyncQueryReader(state_, std::move(q));
}

} // namespace sqlitex
