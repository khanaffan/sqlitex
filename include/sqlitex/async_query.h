#pragma once

#include "sqlitex_export.h"

#include "sqlitex/concepts.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"
#include "sqlitex/value.h"

#include <chrono>
#include <cstddef>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace sqlitex {

// ============================================================================
// AsyncErrorCode & AsyncQueryError
// ============================================================================

enum class AsyncErrorCode {
    Cancelled,
    DeadlineExceeded,
    QueueFull,
    RowTooLarge,
    InvalidRequest,
    PageInFlight,
    PoolShutdown,
    SqliteError,
};

struct AsyncQueryError {
    AsyncErrorCode code = AsyncErrorCode::SqliteError;
    std::string message;
    std::optional<ErrorCode> sqlite_code;
    std::optional<ExtendedErrorCode> sqlite_extended_code;
};

// ============================================================================
// QueryPage — owned page of results (valid after reader/pool destruction)
// ============================================================================

struct QueryPage {
    std::vector<std::string> columns;
    std::vector<std::vector<Value>> rows;
    bool has_more = false;
};

using AsyncPageResult = std::expected<QueryPage, AsyncQueryError>;

class AsyncQueryReader;
using AsyncSubmitResult = std::expected<AsyncQueryReader, AsyncQueryError>;

// ============================================================================
// AsyncReadPoolOptions
// ============================================================================

struct AsyncReadPoolOptions {
    /// Number of worker threads executing SQLite steps (>= 1).
    std::size_t worker_count = 2;

    /// Maximum number of lazily-opened secondary read-only connections
    /// (>= worker_count). Each active paged cursor retains one connection slot
    /// between pages to preserve its SQLite read snapshot without tying up a
    /// worker thread.
    std::size_t max_connections = 8;

    /// Maximum number of queued queries waiting for a connection slot (>= 1).
    std::size_t max_queue_size = 64;

    /// Default maximum rows per page (>= 1).
    std::size_t default_page_rows = 100;

    /// Default maximum accounted bytes per page (>= 1). Accounted bytes equal
    /// `sizeof(Value)` per column plus text/blob byte length.
    std::size_t default_page_bytes = 1024 * 1024;

    /// Default end-to-end deadline from submission, including queue wait,
    /// execution, and idle time between pages (> 0).
    std::chrono::milliseconds default_timeout{30000};

    /// Per-connection StatementCache capacity (0 disables caching).
    std::size_t statement_cache_capacity = 16;

    /// VM opcode interval for the cooperative sqlite3_progress_handler (>= 1).
    int progress_handler_ops = 1000;
};

// ============================================================================
// AsyncQueryBinding & AsyncQuery — owned SQL + bindings + per-query options
// ============================================================================

struct AsyncQueryBinding {
    std::variant<int, std::string> target;
    Value value;
};

namespace detail {

template <typename T>
Value bindable_to_value(T&& v) {
    using Raw = std::remove_cvref_t<T>;
    if constexpr (std::same_as<Raw, Value>) {
        return std::forward<T>(v);
    } else if constexpr (std::same_as<Raw, std::nullptr_t> ||
                         std::same_as<Raw, std::nullopt_t>) {
        return Value(nullptr);
    } else if constexpr (std::same_as<Raw, const char*> ||
                         std::same_as<Raw, char*>) {
        if (v == nullptr) {
            return Value(nullptr);
        }
        return Value(std::string_view(v));
    } else if constexpr (std::same_as<Raw, bool>) {
        return Value(static_cast<bool>(v));
    } else if constexpr (SqlInteger<Raw> || SqlFloat<Raw>) {
        return Value(v);
    } else if constexpr (std::convertible_to<T, std::string_view>) {
        return Value(std::string_view(v));
    } else if constexpr (ConstByteRange<Raw>) {
        return Value(to_const_bytes(v));
    } else {
        // std::optional<U>
        if (!v.has_value()) {
            return Value(nullptr);
        }
        return bindable_to_value(*std::forward<T>(v));
    }
}

struct AsyncPoolState;
struct AsyncQueryState;

} // namespace detail

class SQLITEX_EXPORT AsyncQuery {
    public:
    explicit AsyncQuery(std::string sql) : sql_(std::move(sql)) {
    }

    AsyncQuery& bind(int index, Value value) {
        bindings_.push_back(AsyncQueryBinding{index, std::move(value)});
        return *this;
    }

    template <Bindable T>
        requires(!std::same_as<std::remove_cvref_t<T>, Value>)
    AsyncQuery& bind(int index, T&& value) {
        return bind(index, detail::bindable_to_value(std::forward<T>(value)));
    }

    AsyncQuery& bind(std::string_view name, Value value) {
        bindings_.push_back(
            AsyncQueryBinding{std::string(name), std::move(value)});
        return *this;
    }

    template <Bindable T>
        requires(!std::same_as<std::remove_cvref_t<T>, Value>)
    AsyncQuery& bind(std::string_view name, T&& value) {
        return bind(name, detail::bindable_to_value(std::forward<T>(value)));
    }

    AsyncQuery& page_rows(std::size_t rows) noexcept {
        page_rows_ = rows;
        return *this;
    }

    AsyncQuery& page_bytes(std::size_t bytes) noexcept {
        page_bytes_ = bytes;
        return *this;
    }

    AsyncQuery& timeout(std::chrono::milliseconds timeout) noexcept {
        timeout_ = timeout;
        return *this;
    }

    AsyncQuery& stop_token(std::stop_token token) noexcept {
        stop_token_ = std::move(token);
        return *this;
    }

    [[nodiscard]] const std::string& sql() const noexcept {
        return sql_;
    }

    [[nodiscard]] const std::vector<AsyncQueryBinding>& bindings()
        const noexcept {
        return bindings_;
    }

    [[nodiscard]] std::optional<std::size_t> page_rows_override()
        const noexcept {
        return page_rows_;
    }

    [[nodiscard]] std::optional<std::size_t> page_bytes_override()
        const noexcept {
        return page_bytes_;
    }

    [[nodiscard]] std::optional<std::chrono::milliseconds> timeout_override()
        const noexcept {
        return timeout_;
    }

    [[nodiscard]] const std::stop_token& get_stop_token() const noexcept {
        return stop_token_;
    }

    private:
    std::string sql_;
    std::vector<AsyncQueryBinding> bindings_;
    std::optional<std::size_t> page_rows_;
    std::optional<std::size_t> page_bytes_;
    std::optional<std::chrono::milliseconds> timeout_;
    std::stop_token stop_token_;
};

// ============================================================================
// AsyncQueryReader — move-only handle to a paged async read cursor
// ============================================================================

class SQLITEX_EXPORT AsyncQueryReader {
    public:
    AsyncQueryReader() noexcept = default;
    ~AsyncQueryReader();

    AsyncQueryReader(AsyncQueryReader&& other) noexcept;
    AsyncQueryReader& operator=(AsyncQueryReader&& other) noexcept;
    AsyncQueryReader(const AsyncQueryReader&) = delete;
    AsyncQueryReader& operator=(const AsyncQueryReader&) = delete;

    explicit operator bool() const noexcept {
        return query_ != nullptr;
    }

    /// Request the next page of results. At most one page request may be in
    /// flight at a time; concurrent calls return an immediately-ready future
    /// containing `AsyncErrorCode::PageInFlight`.
    /// Callers must keep the reader alive until the returned future completes
    /// (destroying the reader cancels the query immediately).
    [[nodiscard]] std::future<AsyncPageResult> next_page();

    /// Cooperatively cancel the query (idempotent and thread-safe).
    void cancel() noexcept;

    /// True once the query has reached EOF or a terminal error/cancellation.
    [[nodiscard]] bool is_done() const noexcept;

    private:
    friend class AsyncReadPool;

    AsyncQueryReader(std::weak_ptr<detail::AsyncPoolState> pool,
                     std::shared_ptr<detail::AsyncQueryState> query) noexcept;

    std::weak_ptr<detail::AsyncPoolState> pool_;
    std::shared_ptr<detail::AsyncQueryState> query_;
};

// ============================================================================
// AsyncReadPool — bounded read-only async query pool
// ============================================================================

class SQLITEX_EXPORT AsyncReadPool {
    public:
    AsyncReadPool() noexcept = default;
    ~AsyncReadPool();

    AsyncReadPool(AsyncReadPool&& other) noexcept;
    AsyncReadPool& operator=(AsyncReadPool&& other) noexcept;
    AsyncReadPool(const AsyncReadPool&) = delete;
    AsyncReadPool& operator=(const AsyncReadPool&) = delete;

    /// Create an independent read-only async query pool targeting the same
    /// file-backed database as `primary`. The pool owns its secondary
    /// connections and may outlive `primary`.
    [[nodiscard]] static AsyncReadPool open(const Database& primary,
                                            AsyncReadPoolOptions options = {});

    /// Non-throwing counterpart of open().
    [[nodiscard]] static Expected<AsyncReadPool> try_open(
        const Database& primary, AsyncReadPoolOptions options = {});

    /// Submit a parameterized read-only query. Immediately schedules page 1
    /// (bounded to 1 page). Throws sqlitex::Error on rejection.
    [[nodiscard]] AsyncQueryReader submit(AsyncQuery query);

    /// Non-throwing submit returning std::expected<AsyncQueryReader,
    /// AsyncQueryError>.
    [[nodiscard]] AsyncSubmitResult try_submit(AsyncQuery query);

    /// Cancel all queued, running, and parked queries, wake all waiters,
    /// fulfill pending futures with `PoolShutdown`, and join background
    /// threads. Idempotent.
    void close() noexcept;

    explicit operator bool() const noexcept {
        return state_ != nullptr;
    }

    private:
    explicit AsyncReadPool(
        std::shared_ptr<detail::AsyncPoolState> state) noexcept;

    std::shared_ptr<detail::AsyncPoolState> state_;
};

} // namespace sqlitex
