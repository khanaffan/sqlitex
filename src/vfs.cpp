#include <sqlitex/error.h>
#include <sqlitex/vfs.h>

#include "db_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <sqlite3.h>
#include <thread>
#include <unordered_map>
#include <utility>

namespace sqlitex {

namespace detail {

struct VfsState : std::enable_shared_from_this<VfsState> {
    std::string name;
    std::unique_ptr<Vfs> vfs;
    sqlite3_vfs raw{};
    bool registered = false;
    std::atomic<std::size_t> active_users{0};
};

} // namespace detail

namespace {

std::atomic<std::size_t> g_custom_vfs_count{0};
std::mutex g_custom_vfs_mutex;
std::unordered_map<const sqlite3_vfs*, std::weak_ptr<detail::VfsState>>
    g_custom_vfs_registry;

void register_in_registry(const sqlite3_vfs* raw,
                          const std::shared_ptr<detail::VfsState>& st) {
    std::lock_guard<std::mutex> lock(g_custom_vfs_mutex);
    g_custom_vfs_registry[raw] = st;
    g_custom_vfs_count.fetch_add(1, std::memory_order_release);
}

void unregister_from_registry(const sqlite3_vfs* raw) noexcept {
    std::lock_guard<std::mutex> lock(g_custom_vfs_mutex);
    if (g_custom_vfs_registry.erase(raw) > 0) {
        g_custom_vfs_count.fetch_sub(1, std::memory_order_release);
    }
}

detail::VfsState* state_from_raw(sqlite3_vfs* raw_vfs) noexcept {
    return raw_vfs ? static_cast<detail::VfsState*>(raw_vfs->pAppData)
                   : nullptr;
}

Vfs* vfs_from_raw(sqlite3_vfs* raw_vfs) noexcept {
    auto* st = state_from_raw(raw_vfs);
    return st ? st->vfs.get() : nullptr;
}

struct VfsFileAdapter {
    sqlite3_file base;
    VfsFile* impl;
    const char* vfs_name;
    std::shared_ptr<detail::VfsState>* state_keepalive;
};

int translate_exception(int fallback_rc) noexcept {
    try {
        throw;
    } catch (const Error& e) {
        return static_cast<int>(e.extended_error_code());
    } catch (const std::bad_alloc&) {
        return SQLITE_NOMEM;
    } catch (...) {
        return fallback_rc;
    }
}

int io_close_shim(sqlite3_file* f) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    std::unique_ptr<VfsFile> owned(adapter->impl);
    adapter->impl = nullptr;
    std::unique_ptr<std::shared_ptr<detail::VfsState>> pin(
        adapter->state_keepalive);
    adapter->state_keepalive = nullptr;

    int rc = SQLITE_OK;
    if (owned) {
        try {
            rc = owned->close();
        } catch (...) {
            rc = translate_exception(SQLITE_IOERR_CLOSE);
        }
        // Destroy VfsFile while the owning Vfs State is still pinned.
        owned.reset();
    }
    if (pin && *pin) {
        (*pin)->active_users.fetch_sub(1, std::memory_order_acq_rel);
        pin.reset();
    }
    return rc;
}

int io_read_shim(sqlite3_file* f, void* buf, int amt,
                 sqlite3_int64 offset) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_READ;
    }
    try {
        return adapter->impl->read(
            std::span<std::byte>(static_cast<std::byte*>(buf),
                                 static_cast<std::size_t>(amt)),
            static_cast<int64_t>(offset));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_READ);
    }
}

int io_write_shim(sqlite3_file* f, const void* buf, int amt,
                  sqlite3_int64 offset) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_WRITE;
    }
    try {
        return adapter->impl->write(
            std::span<const std::byte>(static_cast<const std::byte*>(buf),
                                       static_cast<std::size_t>(amt)),
            static_cast<int64_t>(offset));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_WRITE);
    }
}

int io_truncate_shim(sqlite3_file* f, sqlite3_int64 size) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_TRUNCATE;
    }
    try {
        return adapter->impl->truncate(static_cast<int64_t>(size));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_TRUNCATE);
    }
}

int io_sync_shim(sqlite3_file* f, int flags) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_FSYNC;
    }
    try {
        return adapter->impl->sync(SyncFlags::from_raw(flags));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_FSYNC);
    }
}

int io_file_size_shim(sqlite3_file* f, sqlite3_int64* out_size) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl || !out_size) {
        return SQLITE_IOERR_FSTAT;
    }
    try {
        int64_t sz = 0;
        int rc = adapter->impl->file_size(sz);
        if (rc == SQLITE_OK) {
            *out_size = static_cast<sqlite3_int64>(sz);
        }
        return rc;
    } catch (...) {
        return translate_exception(SQLITE_IOERR_FSTAT);
    }
}

int io_lock_shim(sqlite3_file* f, int level) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_LOCK;
    }
    try {
        return adapter->impl->lock(static_cast<LockLevel>(level));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_LOCK);
    }
}

int io_unlock_shim(sqlite3_file* f, int level) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_UNLOCK;
    }
    try {
        return adapter->impl->unlock(static_cast<LockLevel>(level));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_UNLOCK);
    }
}

int io_check_reserved_lock_shim(sqlite3_file* f, int* out_res) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl || !out_res) {
        return SQLITE_IOERR_CHECKRESERVEDLOCK;
    }
    try {
        bool reserved = false;
        int rc = adapter->impl->check_reserved_lock(reserved);
        if (rc == SQLITE_OK) {
            *out_res = reserved ? 1 : 0;
        }
        return rc;
    } catch (...) {
        return translate_exception(SQLITE_IOERR_CHECKRESERVEDLOCK);
    }
}

int io_file_control_shim(sqlite3_file* f, int op, void* arg) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_NOTFOUND;
    }
    try {
        int rc = adapter->impl->file_control(op, arg);
        if (rc == SQLITE_NOTFOUND && op == SQLITE_FCNTL_VFSNAME &&
            arg != nullptr && adapter->vfs_name != nullptr) {
            *static_cast<char**>(arg) =
                sqlite3_mprintf("%s", adapter->vfs_name);
            return SQLITE_OK;
        }
        return rc;
    } catch (...) {
        return translate_exception(SQLITE_ERROR);
    }
}

int io_sector_size_shim(sqlite3_file* f) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return 4096;
    }
    try {
        return adapter->impl->sector_size();
    } catch (...) {
        return 4096;
    }
}

int io_device_characteristics_shim(sqlite3_file* f) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return 0;
    }
    try {
        return adapter->impl->device_characteristics().raw();
    } catch (...) {
        return 0;
    }
}

int io_shm_map_shim(sqlite3_file* f, int page, int page_size, int extend,
                    void volatile** pp) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_SHMMAP;
    }
    try {
        return adapter->impl->shm_map(page, page_size, extend != 0, pp);
    } catch (...) {
        return translate_exception(SQLITE_IOERR_SHMMAP);
    }
}

int io_shm_lock_shim(sqlite3_file* f, int offset, int n, int flags) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_IOERR_SHMLOCK;
    }
    try {
        return adapter->impl->shm_lock(offset, n,
                                       ShmLockFlags::from_raw(flags));
    } catch (...) {
        return translate_exception(SQLITE_IOERR_SHMLOCK);
    }
}

void io_shm_barrier_shim(sqlite3_file* f) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (adapter->impl) {
        adapter->impl->shm_barrier();
    }
}

int io_shm_unmap_shim(sqlite3_file* f, int delete_flag) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_OK;
    }
    try {
        return adapter->impl->shm_unmap(delete_flag != 0);
    } catch (...) {
        return translate_exception(SQLITE_IOERR_SHMOPEN);
    }
}

int io_fetch_shim(sqlite3_file* f, sqlite3_int64 offset, int amt,
                  void** pp) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        if (pp) {
            *pp = nullptr;
        }
        return SQLITE_OK;
    }
    try {
        return adapter->impl->fetch(static_cast<int64_t>(offset), amt, pp);
    } catch (...) {
        return translate_exception(SQLITE_IOERR_MMAP);
    }
}

int io_unfetch_shim(sqlite3_file* f, sqlite3_int64 offset, void* p) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(f);
    if (!adapter->impl) {
        return SQLITE_OK;
    }
    try {
        return adapter->impl->unfetch(static_cast<int64_t>(offset), p);
    } catch (...) {
        return translate_exception(SQLITE_IOERR_MMAP);
    }
}

const sqlite3_io_methods kIoMethodsV1 = {
    1,
    io_close_shim,
    io_read_shim,
    io_write_shim,
    io_truncate_shim,
    io_sync_shim,
    io_file_size_shim,
    io_lock_shim,
    io_unlock_shim,
    io_check_reserved_lock_shim,
    io_file_control_shim,
    io_sector_size_shim,
    io_device_characteristics_shim,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

const sqlite3_io_methods kIoMethodsV2 = {
    2,
    io_close_shim,
    io_read_shim,
    io_write_shim,
    io_truncate_shim,
    io_sync_shim,
    io_file_size_shim,
    io_lock_shim,
    io_unlock_shim,
    io_check_reserved_lock_shim,
    io_file_control_shim,
    io_sector_size_shim,
    io_device_characteristics_shim,
    io_shm_map_shim,
    io_shm_lock_shim,
    io_shm_barrier_shim,
    io_shm_unmap_shim,
    nullptr,
    nullptr,
};

const sqlite3_io_methods kIoMethodsV3 = {
    3,
    io_close_shim,
    io_read_shim,
    io_write_shim,
    io_truncate_shim,
    io_sync_shim,
    io_file_size_shim,
    io_lock_shim,
    io_unlock_shim,
    io_check_reserved_lock_shim,
    io_file_control_shim,
    io_sector_size_shim,
    io_device_characteristics_shim,
    io_shm_map_shim,
    io_shm_lock_shim,
    io_shm_barrier_shim,
    io_shm_unmap_shim,
    io_fetch_shim,
    io_unfetch_shim,
};

int vfs_open_shim(sqlite3_vfs* raw_vfs, sqlite3_filename name,
                  sqlite3_file* out_file, int flags, int* out_flags) noexcept {
    auto* adapter = reinterpret_cast<VfsFileAdapter*>(out_file);
    adapter->base.pMethods = nullptr;
    adapter->impl = nullptr;
    adapter->vfs_name = raw_vfs ? raw_vfs->zName : nullptr;
    adapter->state_keepalive = nullptr;

    auto* st = state_from_raw(raw_vfs);
    if (!st || !st->vfs) {
        return SQLITE_CANTOPEN;
    }
    try {
        auto keepalive = st->shared_from_this();
        VfsOpenFlags returned_flags = VfsOpenFlags::from_raw(flags);
        auto file =
            st->vfs->open(name, VfsOpenFlags::from_raw(flags), returned_flags);
        if (!file) {
            return SQLITE_CANTOPEN;
        }
        auto pin = std::make_unique<std::shared_ptr<detail::VfsState>>(
            std::move(keepalive));
        int ver = file->io_version();
        if (ver >= 3) {
            adapter->base.pMethods = &kIoMethodsV3;
        } else if (ver == 2) {
            adapter->base.pMethods = &kIoMethodsV2;
        } else {
            adapter->base.pMethods = &kIoMethodsV1;
        }
        st->active_users.fetch_add(1, std::memory_order_acq_rel);
        adapter->state_keepalive = pin.release();
        adapter->impl = file.release();
        if (out_flags) {
            *out_flags = returned_flags.raw();
        }
        return SQLITE_OK;
    } catch (...) {
        return translate_exception(SQLITE_CANTOPEN);
    }
}

int vfs_delete_shim(sqlite3_vfs* raw_vfs, const char* name,
                    int sync_dir) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs) {
        return SQLITE_IOERR_DELETE;
    }
    try {
        return vfs->delete_file(
            name ? std::string_view(name) : std::string_view{}, sync_dir != 0);
    } catch (...) {
        return translate_exception(SQLITE_IOERR_DELETE);
    }
}

int vfs_access_shim(sqlite3_vfs* raw_vfs, const char* name, int flags,
                    int* out_res) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs || !out_res) {
        return SQLITE_IOERR_ACCESS;
    }
    try {
        bool result = false;
        int rc = vfs->access(name ? std::string_view(name) : std::string_view{},
                             static_cast<AccessFlag>(flags), result);
        if (rc == SQLITE_OK) {
            *out_res = result ? 1 : 0;
        }
        return rc;
    } catch (...) {
        return translate_exception(SQLITE_IOERR_ACCESS);
    }
}

int vfs_full_pathname_shim(sqlite3_vfs* raw_vfs, const char* name, int n_out,
                           char* out_buf) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs || !out_buf || n_out <= 0) {
        return SQLITE_CANTOPEN;
    }
    try {
        std::string resolved;
        int rc = vfs->full_pathname(
            name ? std::string_view(name) : std::string_view{}, resolved);
        if (rc != SQLITE_OK) {
            return rc;
        }
        if (resolved.size() >= static_cast<std::size_t>(n_out)) {
            return SQLITE_CANTOPEN;
        }
        std::memcpy(out_buf, resolved.data(), resolved.size());
        out_buf[resolved.size()] = '\0';
        return SQLITE_OK;
    } catch (...) {
        return translate_exception(SQLITE_CANTOPEN);
    }
}

void* vfs_dl_open_shim(sqlite3_vfs* /*vfs*/, const char* /*path*/) noexcept {
    return nullptr;
}

void vfs_dl_error_shim(sqlite3_vfs* /*vfs*/, int n_byte,
                       char* err_msg) noexcept {
    if (err_msg == nullptr || n_byte <= 0) {
        return;
    }
    constexpr std::string_view kMsg =
        "dynamic extension loading is not supported by this VFS";
    std::size_t const to_copy =
        std::min(kMsg.size(), static_cast<std::size_t>(n_byte - 1));
    std::memcpy(err_msg, kMsg.data(), to_copy);
    err_msg[to_copy] = '\0';
}

void (*vfs_dl_sym_shim(sqlite3_vfs* /*vfs*/, void* /*handle*/,
                       const char* /*symbol*/) noexcept)(void) {
    return nullptr;
}

void vfs_dl_close_shim(sqlite3_vfs* /*vfs*/, void* /*handle*/) noexcept {
}

int vfs_randomness_shim(sqlite3_vfs* raw_vfs, int n_byte,
                        char* out_buf) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs || n_byte <= 0 || !out_buf) {
        return 0;
    }
    try {
        return vfs->randomness(
            std::span<std::byte>(reinterpret_cast<std::byte*>(out_buf),
                                 static_cast<std::size_t>(n_byte)));
    } catch (...) {
        return 0;
    }
}

int vfs_sleep_shim(sqlite3_vfs* raw_vfs, int microseconds) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs) {
        return 0;
    }
    try {
        return vfs->sleep(microseconds);
    } catch (...) {
        return 0;
    }
}

int vfs_current_time_int64_shim(sqlite3_vfs* raw_vfs,
                                sqlite3_int64* out_ms) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs || !out_ms) {
        return SQLITE_ERROR;
    }
    try {
        int64_t ms = 0;
        int rc = vfs->current_time_int64(ms);
        if (rc == SQLITE_OK) {
            *out_ms = static_cast<sqlite3_int64>(ms);
        }
        return rc;
    } catch (...) {
        return translate_exception(SQLITE_ERROR);
    }
}

int vfs_current_time_shim(sqlite3_vfs* raw_vfs, double* out_jd) noexcept {
    sqlite3_int64 ms = 0;
    int rc = vfs_current_time_int64_shim(raw_vfs, &ms);
    if (rc == SQLITE_OK && out_jd) {
        *out_jd = static_cast<double>(ms) / 86400000.0;
    }
    return rc;
}

int vfs_get_last_error_shim(sqlite3_vfs* raw_vfs, int n_buf,
                            char* buf) noexcept {
    auto* vfs = vfs_from_raw(raw_vfs);
    if (!vfs) {
        return 0;
    }
    try {
        std::string msg;
        int rc = vfs->get_last_error(msg);
        if (buf && n_buf > 0) {
            std::size_t to_copy =
                std::min(msg.size(), static_cast<std::size_t>(n_buf - 1));
            std::memcpy(buf, msg.data(), to_copy);
            buf[to_copy] = '\0';
        }
        return rc;
    } catch (...) {
        return 0;
    }
}

} // namespace

int VfsFile::file_control(int /*op*/, void* /*arg*/) {
    return SQLITE_NOTFOUND;
}

int VfsFile::shm_map(int /*page*/, int /*page_size*/, bool /*extend*/,
                     void volatile** out_ptr) {
    if (out_ptr) {
        *out_ptr = nullptr;
    }
    return SQLITE_IOERR_SHMMAP;
}

int VfsFile::shm_lock(int /*offset*/, int /*n*/, ShmLockFlags /*flags*/) {
    return SQLITE_IOERR_SHMLOCK;
}

int VfsFile::shm_unmap(bool /*delete_flag*/) {
    return SQLITE_OK;
}

int VfsFile::fetch(int64_t /*offset*/, int /*amount*/, void** out_ptr) {
    if (out_ptr) {
        *out_ptr = nullptr;
    }
    return SQLITE_OK;
}

int VfsFile::unfetch(int64_t /*offset*/, void* /*ptr*/) {
    return SQLITE_OK;
}

int Vfs::randomness(std::span<std::byte> out) {
    std::random_device rd;
    for (auto& b : out) {
        b = static_cast<std::byte>(rd() & 0xFF);
    }
    return static_cast<int>(out.size());
}

int Vfs::sleep(int microseconds) {
    if (microseconds > 0) {
        std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    }
    return microseconds;
}

int Vfs::current_time_int64(int64_t& out_ms) {
    constexpr int64_t kUnixEpochJulianMs =
        210866760000000LL; // 2440587.5 * 86400000
    auto now = std::chrono::system_clock::now();
    auto unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       now.time_since_epoch())
                       .count();
    out_ms = kUnixEpochJulianMs + unix_ms;
    return SQLITE_OK;
}

int Vfs::get_last_error(std::string& out_msg) {
    out_msg.clear();
    return 0;
}

namespace detail {

std::shared_ptr<void> retain_vfs(sqlite3_vfs* raw_vfs) {
    if (raw_vfs == nullptr ||
        g_custom_vfs_count.load(std::memory_order_acquire) == 0) {
        return {};
    }
    std::shared_ptr<detail::VfsState> st;
    {
        std::lock_guard<std::mutex> lock(g_custom_vfs_mutex);
        auto it = g_custom_vfs_registry.find(raw_vfs);
        if (it != g_custom_vfs_registry.end()) {
            st = it->second.lock();
        }
    }
    if (!st) {
        return {};
    }
    struct VfsLease {
        std::shared_ptr<detail::VfsState> state;
        explicit VfsLease(std::shared_ptr<detail::VfsState> s) noexcept
            : state(std::move(s)) {
            state->active_users.fetch_add(1, std::memory_order_acq_rel);
        }
        ~VfsLease() {
            state->active_users.fetch_sub(1, std::memory_order_acq_rel);
        }
    };
    return std::make_shared<VfsLease>(std::move(st));
}

bool is_custom_vfs(sqlite3_vfs* raw_vfs) noexcept {
    if (raw_vfs == nullptr ||
        g_custom_vfs_count.load(std::memory_order_acquire) == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_custom_vfs_mutex);
    auto it = g_custom_vfs_registry.find(raw_vfs);
    return it != g_custom_vfs_registry.end() && !it->second.expired();
}

} // namespace detail

VfsRegistration::VfsRegistration(std::string name, std::unique_ptr<Vfs> vfs,
                                 bool make_default, int max_pathname) {
    if (name.empty()) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRegistration: name must not be empty");
    }
    if (!vfs) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRegistration: vfs must not be null");
    }
    auto st = std::make_shared<detail::VfsState>();
    st->name = std::move(name);
    st->vfs = std::move(vfs);

    st->raw.iVersion = 2;
    st->raw.szOsFile = static_cast<int>(sizeof(VfsFileAdapter));
    st->raw.mxPathname = max_pathname;
    st->raw.pNext = nullptr;
    st->raw.zName = st->name.c_str();
    st->raw.pAppData = st.get();
    st->raw.xOpen = vfs_open_shim;
    st->raw.xDelete = vfs_delete_shim;
    st->raw.xAccess = vfs_access_shim;
    st->raw.xFullPathname = vfs_full_pathname_shim;
    st->raw.xDlOpen = vfs_dl_open_shim;
    st->raw.xDlError = vfs_dl_error_shim;
    st->raw.xDlSym = vfs_dl_sym_shim;
    st->raw.xDlClose = vfs_dl_close_shim;
    st->raw.xRandomness = vfs_randomness_shim;
    st->raw.xSleep = vfs_sleep_shim;
    st->raw.xCurrentTime = vfs_current_time_shim;
    st->raw.xGetLastError = vfs_get_last_error_shim;
    st->raw.xCurrentTimeInt64 = vfs_current_time_int64_shim;
    st->raw.xSetSystemCall = nullptr;
    st->raw.xGetSystemCall = nullptr;
    st->raw.xNextSystemCall = nullptr;

    int rc = sqlite3_vfs_register(&st->raw, make_default ? 1 : 0);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_vfs_register");
    }
    st->registered = true;
    register_in_registry(&st->raw, st);
    state_ = std::move(st);
}

VfsRegistration::~VfsRegistration() noexcept {
    if (state_ && state_->registered) {
        unregister_from_registry(&state_->raw);
        sqlite3_vfs_unregister(&state_->raw);
        state_->registered = false;
    }
}

VfsRegistration::VfsRegistration(VfsRegistration&&) noexcept = default;
VfsRegistration& VfsRegistration::operator=(VfsRegistration&& other) noexcept {
    if (this != &other) {
        if (state_ && state_->registered) {
            unregister_from_registry(&state_->raw);
            sqlite3_vfs_unregister(&state_->raw);
            state_->registered = false;
        }
        state_ = std::move(other.state_);
    }
    return *this;
}

void VfsRegistration::unregister() {
    if (!state_) {
        return;
    }
    if (state_->active_users.load(std::memory_order_acquire) > 0) {
        throw BusyError(
            ErrorCode::Busy,
            "VfsRegistration::unregister(): cannot unregister VFS while "
            "database connections or open files are still using it");
    }
    auto st = std::move(state_);
    if (st->registered) {
        unregister_from_registry(&st->raw);
        int rc = sqlite3_vfs_unregister(&st->raw);
        st->registered = false;
        if (rc != SQLITE_OK) {
            throw_on_error(rc, "sqlite3_vfs_unregister");
        }
    }
}

std::string_view VfsRegistration::name() const noexcept {
    return state_ ? std::string_view(state_->name) : std::string_view{};
}

Vfs* VfsRegistration::vfs() noexcept {
    return state_ ? state_->vfs.get() : nullptr;
}

const Vfs* VfsRegistration::vfs() const noexcept {
    return state_ ? state_->vfs.get() : nullptr;
}

sqlite3_vfs* VfsRegistration::handle() noexcept {
    return state_ ? &state_->raw : nullptr;
}

const sqlite3_vfs* VfsRegistration::handle() const noexcept {
    return state_ ? &state_->raw : nullptr;
}

VfsRef VfsRef::find(std::string_view name) noexcept {
    if (name.empty()) {
        return VfsRef(sqlite3_vfs_find(nullptr));
    }
    std::string nul_terminated(name);
    return VfsRef(sqlite3_vfs_find(nul_terminated.c_str()));
}

std::string_view VfsRef::name() const noexcept {
    return (vfs_ && vfs_->zName) ? std::string_view(vfs_->zName)
                                 : std::string_view{};
}

int VfsRef::version() const noexcept {
    return vfs_ ? vfs_->iVersion : 0;
}

int VfsRef::max_pathname() const noexcept {
    return vfs_ ? vfs_->mxPathname : 0;
}

int VfsRef::delete_file(std::string_view path, bool sync_dir) const {
    if (!vfs_ || !vfs_->xDelete) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRef: null VFS or missing xDelete");
    }
    std::string nul_terminated(path);
    return vfs_->xDelete(vfs_, nul_terminated.c_str(), sync_dir ? 1 : 0);
}

bool VfsRef::access(std::string_view path, AccessFlag flag) const {
    if (!vfs_ || !vfs_->xAccess) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRef: null VFS or missing xAccess");
    }
    std::string nul_terminated(path);
    int res = 0;
    int rc = vfs_->xAccess(vfs_, nul_terminated.c_str(), static_cast<int>(flag),
                           &res);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_vfs::xAccess");
    }
    return res != 0;
}

std::string VfsRef::full_pathname(std::string_view path) const {
    if (!vfs_ || !vfs_->xFullPathname) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRef: null VFS or missing xFullPathname");
    }
    std::string nul_terminated(path);
    int buf_size = std::max(vfs_->mxPathname + 1, 512);
    std::string out(static_cast<std::size_t>(buf_size), '\0');
    int rc =
        vfs_->xFullPathname(vfs_, nul_terminated.c_str(), buf_size, out.data());
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_vfs::xFullPathname");
    }
    out.resize(std::strlen(out.c_str()));
    return out;
}

int VfsRef::randomness(std::span<std::byte> out) const {
    if (!vfs_ || !vfs_->xRandomness) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRef: null VFS or missing xRandomness");
    }
    return vfs_->xRandomness(vfs_, static_cast<int>(out.size()),
                             reinterpret_cast<char*>(out.data()));
}

int VfsRef::sleep(int microseconds) const {
    if (!vfs_ || !vfs_->xSleep) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRef: null VFS or missing xSleep");
    }
    return vfs_->xSleep(vfs_, microseconds);
}

int64_t VfsRef::current_time_int64() const {
    if (!vfs_) {
        throw MisuseError(ErrorCode::Misuse, "VfsRef: null VFS");
    }
    if (vfs_->iVersion >= 2 && vfs_->xCurrentTimeInt64) {
        sqlite3_int64 ms = 0;
        int rc = vfs_->xCurrentTimeInt64(vfs_, &ms);
        if (rc != SQLITE_OK) {
            throw_on_error(rc, "sqlite3_vfs::xCurrentTimeInt64");
        }
        return static_cast<int64_t>(ms);
    }
    if (vfs_->xCurrentTime) {
        double jd = 0.0;
        int rc = vfs_->xCurrentTime(vfs_, &jd);
        if (rc != SQLITE_OK) {
            throw_on_error(rc, "sqlite3_vfs::xCurrentTime");
        }
        return static_cast<int64_t>(jd * 86400000.0);
    }
    throw MisuseError(ErrorCode::Misuse, "VfsRef: missing xCurrentTime");
}

sqlite3_syscall_ptr VfsRef::get_system_call(
    std::string_view name) const noexcept {
    if (!vfs_ || vfs_->iVersion < 3 || !vfs_->xGetSystemCall) {
        return nullptr;
    }
    std::string nul_terminated(name);
    return vfs_->xGetSystemCall(vfs_, nul_terminated.c_str());
}

const char* VfsRef::next_system_call(const char* prev_name) const noexcept {
    if (!vfs_ || vfs_->iVersion < 3 || !vfs_->xNextSystemCall) {
        return nullptr;
    }
    return vfs_->xNextSystemCall(vfs_, prev_name);
}

void VfsRef::set_system_call(std::string_view name,
                             sqlite3_syscall_ptr fn) const {
    if (!vfs_ || vfs_->iVersion < 3 || !vfs_->xSetSystemCall) {
        throw MisuseError(ErrorCode::Misuse,
                          "VfsRef: VFS does not support xSetSystemCall "
                          "(requires iVersion >= 3)");
    }
    std::string nul_terminated(name);
    int rc = vfs_->xSetSystemCall(
        vfs_, name.empty() ? nullptr : nul_terminated.c_str(), fn);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_vfs::xSetSystemCall");
    }
}

} // namespace sqlitex
