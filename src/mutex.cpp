#include <sqlitex/error.h>
#include <sqlitex/mutex.h>

#include <atomic>
#include <sqlite3.h>
#include <utility>

namespace sqlitex {

namespace {

std::atomic<MutexProvider*> g_mutex_provider{nullptr};

int mutex_init_shim() noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    return p ? p->init() : SQLITE_OK;
}

int mutex_end_shim() noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    return p ? p->end() : SQLITE_OK;
}

sqlite3_mutex* mutex_alloc_shim(int type) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    return p ? static_cast<sqlite3_mutex*>(
                   p->alloc(static_cast<MutexType>(type)))
             : nullptr;
}

void mutex_free_shim(sqlite3_mutex* m) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    if (p) {
        p->free(m);
    }
}

void mutex_enter_shim(sqlite3_mutex* m) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    if (p) {
        p->enter(m);
    }
}

int mutex_try_shim(sqlite3_mutex* m) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    return p ? p->try_enter(m) : SQLITE_OK;
}

void mutex_leave_shim(sqlite3_mutex* m) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    if (p) {
        p->leave(m);
    }
}

int mutex_held_shim(sqlite3_mutex* m) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    return p ? (p->held(m) ? 1 : 0) : 1;
}

int mutex_notheld_shim(sqlite3_mutex* m) noexcept {
    auto* p = g_mutex_provider.load(std::memory_order_acquire);
    return p ? (p->notheld(m) ? 1 : 0) : 1;
}

} // namespace

void MutexRef::lock() noexcept {
    if (mutex_) {
        sqlite3_mutex_enter(mutex_);
    }
}

bool MutexRef::try_lock() noexcept {
    if (!mutex_) {
        return true;
    }
    return sqlite3_mutex_try(mutex_) == SQLITE_OK;
}

void MutexRef::unlock() noexcept {
    if (mutex_) {
        sqlite3_mutex_leave(mutex_);
    }
}

bool MutexRef::is_held() const noexcept {
    if (!mutex_) {
        return true;
    }
    if (auto* p = g_mutex_provider.load(std::memory_order_acquire)) {
        return p->held(mutex_);
    }
#ifdef SQLITE_DEBUG
    return sqlite3_mutex_held(mutex_) != 0;
#else
    return true;
#endif
}

bool MutexRef::is_not_held() const noexcept {
    if (!mutex_) {
        return true;
    }
    if (auto* p = g_mutex_provider.load(std::memory_order_acquire)) {
        return p->notheld(mutex_);
    }
#ifdef SQLITE_DEBUG
    return sqlite3_mutex_notheld(mutex_) != 0;
#else
    return true;
#endif
}

MutexRef MutexRef::static_mutex(MutexType type) noexcept {
    return MutexRef(sqlite3_mutex_alloc(static_cast<int>(type)));
}

MutexLock::MutexLock(MutexRef mutex) noexcept : mutex_(mutex.handle()) {
    if (mutex_) {
        sqlite3_mutex_enter(mutex_);
        locked_ = true;
    }
}

MutexLock::~MutexLock() noexcept {
    unlock();
}

MutexLock::MutexLock(MutexLock&& other) noexcept
    : mutex_(std::exchange(other.mutex_, nullptr)),
      locked_(std::exchange(other.locked_, false)) {
}

MutexLock& MutexLock::operator=(MutexLock&& other) noexcept {
    if (this != &other) {
        unlock();
        mutex_ = std::exchange(other.mutex_, nullptr);
        locked_ = std::exchange(other.locked_, false);
    }
    return *this;
}

void MutexLock::unlock() noexcept {
    if (locked_ && mutex_) {
        sqlite3_mutex_leave(mutex_);
        locked_ = false;
    }
}

Mutex::Mutex(MutexType type)
    : mutex_(sqlite3_mutex_alloc(static_cast<int>(type))),
      owned_(type == MutexType::Fast || type == MutexType::Recursive) {
}

Mutex::~Mutex() noexcept {
    if (owned_ && mutex_) {
        sqlite3_mutex_free(mutex_);
    }
}

Mutex::Mutex(Mutex&& other) noexcept
    : mutex_(std::exchange(other.mutex_, nullptr)),
      owned_(std::exchange(other.owned_, false)) {
}

Mutex& Mutex::operator=(Mutex&& other) noexcept {
    if (this != &other) {
        if (owned_ && mutex_) {
            sqlite3_mutex_free(mutex_);
        }
        mutex_ = std::exchange(other.mutex_, nullptr);
        owned_ = std::exchange(other.owned_, false);
    }
    return *this;
}

void Mutex::lock() noexcept {
    ref().lock();
}

bool Mutex::try_lock() noexcept {
    return ref().try_lock();
}

void Mutex::unlock() noexcept {
    ref().unlock();
}

bool Mutex::is_held() const noexcept {
    return ref().is_held();
}

bool Mutex::is_not_held() const noexcept {
    return ref().is_not_held();
}

void config_mutex(MutexProvider& provider) {
    static const sqlite3_mutex_methods kMethods = {
        mutex_init_shim,  mutex_end_shim,   mutex_alloc_shim,
        mutex_free_shim,  mutex_enter_shim, mutex_try_shim,
        mutex_leave_shim, mutex_held_shim,  mutex_notheld_shim,
    };
    MutexProvider* prev =
        g_mutex_provider.exchange(&provider, std::memory_order_acq_rel);
    int rc = sqlite3_config(SQLITE_CONFIG_MUTEX, &kMethods);
    if (rc != SQLITE_OK) {
        g_mutex_provider.store(prev, std::memory_order_release);
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_MUTEX)");
    }
}

void config_mutex_raw(const sqlite3_mutex_methods* methods) {
    if (!methods) {
        throw MisuseError(ErrorCode::Misuse,
                          "config_mutex_raw: methods must not be null");
    }
    int rc = sqlite3_config(SQLITE_CONFIG_MUTEX, methods);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_MUTEX)");
    }
    if (methods->xMutexAlloc != mutex_alloc_shim) {
        g_mutex_provider.store(nullptr, std::memory_order_release);
    }
}

void config_get_mutex_raw(sqlite3_mutex_methods* out) {
    if (!out) {
        throw MisuseError(ErrorCode::Misuse,
                          "config_get_mutex_raw: out must not be null");
    }
    int rc = sqlite3_config(SQLITE_CONFIG_GETMUTEX, out);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_GETMUTEX)");
    }
}

} // namespace sqlitex
