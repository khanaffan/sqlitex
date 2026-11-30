#pragma once

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"

namespace sqlitex {

/// SQLite mutex type (`SQLITE_MUTEX_*`).
enum class MutexType : int {
    Fast = SQLITE_MUTEX_FAST,
    Recursive = SQLITE_MUTEX_RECURSIVE,
    StaticMain = SQLITE_MUTEX_STATIC_MAIN,
    StaticMem = SQLITE_MUTEX_STATIC_MEM,
    StaticOpen = SQLITE_MUTEX_STATIC_OPEN,
    StaticPrng = SQLITE_MUTEX_STATIC_PRNG,
    StaticLru = SQLITE_MUTEX_STATIC_LRU,
    StaticPmem = SQLITE_MUTEX_STATIC_PMEM,
    StaticApp1 = SQLITE_MUTEX_STATIC_APP1,
    StaticApp2 = SQLITE_MUTEX_STATIC_APP2,
    StaticApp3 = SQLITE_MUTEX_STATIC_APP3,
    StaticVfs1 = SQLITE_MUTEX_STATIC_VFS1,
    StaticVfs2 = SQLITE_MUTEX_STATIC_VFS2,
    StaticVfs3 = SQLITE_MUTEX_STATIC_VFS3,
};

/// Non-owning wrapper around a `sqlite3_mutex*` (for example from
/// `Database::mutex()` or a static SQLite mutex). Satisfies C++ `Lockable`, so
/// it works with `std::lock_guard` and `std::unique_lock`.
class SQLITEX_EXPORT MutexRef {
    public:
    explicit MutexRef(sqlite3_mutex* m = nullptr) noexcept : mutex_(m) {
    }

    /// Acquire the mutex (`sqlite3_mutex_enter`). No-op if handle is null.
    void lock() noexcept;

    /// Attempt to acquire the mutex without blocking (`sqlite3_mutex_try`).
    /// Returns `true` if acquired (or if handle is null).
    [[nodiscard]] bool try_lock() noexcept;

    /// Release the mutex (`sqlite3_mutex_leave`). No-op if handle is null.
    void unlock() noexcept;

    /// Debug assertion helper (`sqlite3_mutex_held`). Queries a custom
    /// `MutexProvider` or SQLite's `sqlite3_mutex_held()` when built with
    /// `SQLITE_DEBUG`; returns `true` otherwise.
    [[nodiscard]] bool is_held() const noexcept;

    /// Debug assertion helper (`sqlite3_mutex_notheld`). Queries a custom
    /// `MutexProvider` or SQLite's `sqlite3_mutex_notheld()` when built with
    /// `SQLITE_DEBUG`; returns `true` otherwise.
    [[nodiscard]] bool is_not_held() const noexcept;

    /// Retrieve one of SQLite's built-in static mutexes (`MutexType::Static*`).
    [[nodiscard]] static MutexRef static_mutex(MutexType type) noexcept;

    [[nodiscard]] sqlite3_mutex* handle() const noexcept {
        return mutex_;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return mutex_ != nullptr;
    }

    private:
    sqlite3_mutex* mutex_ = nullptr;
};

/// Move-only RAII lock guard for a `sqlite3_mutex*` (safe to return by value,
/// e.g., `Database::lock()`).
class SQLITEX_EXPORT MutexLock {
    public:
    MutexLock() noexcept = default;
    explicit MutexLock(MutexRef mutex) noexcept;
    ~MutexLock() noexcept;

    MutexLock(const MutexLock&) = delete;
    MutexLock& operator=(const MutexLock&) = delete;

    MutexLock(MutexLock&& other) noexcept;
    MutexLock& operator=(MutexLock&& other) noexcept;

    /// Explicitly unlock before destruction.
    void unlock() noexcept;

    [[nodiscard]] bool owns_lock() const noexcept {
        return locked_;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return locked_;
    }

    private:
    sqlite3_mutex* mutex_ = nullptr;
    bool locked_ = false;
};

/// Owning RAII wrapper for a dynamically allocated SQLite mutex
/// (`MutexType::Fast` or `MutexType::Recursive`). Satisfies C++ `Lockable`
/// (`std::lock_guard`, `std::unique_lock`).
class SQLITEX_EXPORT Mutex {
    public:
    /// Allocate a dynamic mutex (`Fast` or `Recursive`) or wrap a static mutex.
    /// Static mutexes are never freed on destruction.
    explicit Mutex(MutexType type = MutexType::Fast);
    ~Mutex() noexcept;

    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;

    Mutex(Mutex&& other) noexcept;
    Mutex& operator=(Mutex&& other) noexcept;

    void lock() noexcept;
    [[nodiscard]] bool try_lock() noexcept;
    void unlock() noexcept;

    [[nodiscard]] bool is_held() const noexcept;
    [[nodiscard]] bool is_not_held() const noexcept;

    [[nodiscard]] MutexRef ref() const noexcept {
        return MutexRef(mutex_);
    }
    [[nodiscard]] sqlite3_mutex* handle() const noexcept {
        return mutex_;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return mutex_ != nullptr;
    }

    private:
    sqlite3_mutex* mutex_ = nullptr;
    bool owned_ = false;
};

/// C++ interface for a custom SQLite mutex subsystem (`sqlite3_mutex_methods`).
/// Registered globally before `initialize()` via
/// `config_mutex(MutexProvider&)`. The provider object must outlive SQLite's
/// usage (until `shutdown()`).
class SQLITEX_EXPORT MutexProvider {
    public:
    virtual ~MutexProvider() = default;

    virtual int init() noexcept {
        return 0;
    }
    virtual int end() noexcept {
        return 0;
    }
    virtual void* alloc(MutexType type) noexcept = 0;
    virtual void free(void* mutex) noexcept = 0;
    virtual void enter(void* mutex) noexcept = 0;
    virtual int try_enter(void* mutex) noexcept = 0;
    virtual void leave(void* mutex) noexcept = 0;
    virtual bool held(void* mutex) noexcept {
        (void)mutex;
        return true;
    }
    virtual bool notheld(void* mutex) noexcept {
        (void)mutex;
        return true;
    }
};

/// Install a custom C++ `MutexProvider` (`SQLITE_CONFIG_MUTEX`). Must be called
/// before `initialize()`.
SQLITEX_EXPORT void config_mutex(MutexProvider& provider);

/// Install raw `sqlite3_mutex_methods` (`SQLITE_CONFIG_MUTEX`). Must be called
/// before `initialize()`.
SQLITEX_EXPORT void config_mutex_raw(const sqlite3_mutex_methods* methods);

/// Retrieve the active `sqlite3_mutex_methods` (`SQLITE_CONFIG_GETMUTEX`).
SQLITEX_EXPORT void config_get_mutex_raw(sqlite3_mutex_methods* out);

} // namespace sqlitex
