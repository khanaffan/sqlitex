#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"
#include "sqlitex/flags.h"

namespace sqlitex {

/// Device characteristics bitflags returned by
/// `VfsFile::device_characteristics()` (`SQLITE_IOCAP_*`).
enum class IoCapFlag : int {
    None = 0,
    Atomic = SQLITE_IOCAP_ATOMIC,
    Atomic512 = SQLITE_IOCAP_ATOMIC512,
    Atomic1K = SQLITE_IOCAP_ATOMIC1K,
    Atomic2K = SQLITE_IOCAP_ATOMIC2K,
    Atomic4K = SQLITE_IOCAP_ATOMIC4K,
    Atomic8K = SQLITE_IOCAP_ATOMIC8K,
    Atomic16K = SQLITE_IOCAP_ATOMIC16K,
    Atomic32K = SQLITE_IOCAP_ATOMIC32K,
    Atomic64K = SQLITE_IOCAP_ATOMIC64K,
    SafeAppend = SQLITE_IOCAP_SAFE_APPEND,
    Sequential = SQLITE_IOCAP_SEQUENTIAL,
    UndeletableWhenOpen = SQLITE_IOCAP_UNDELETABLE_WHEN_OPEN,
    PowersafeOverwrite = SQLITE_IOCAP_POWERSAFE_OVERWRITE,
    Immutable = SQLITE_IOCAP_IMMUTABLE,
    BatchAtomic = SQLITE_IOCAP_BATCH_ATOMIC,
    SubpageRead = SQLITE_IOCAP_SUBPAGE_READ,
};
template <>
struct EnableBitmaskOperators<IoCapFlag> : std::true_type {};
using IoCapFlags = Flags<IoCapFlag>;

/// File lock level passed to `VfsFile::lock()` / `VfsFile::unlock()`
/// (`SQLITE_LOCK_*`).
enum class LockLevel : int {
    None = SQLITE_LOCK_NONE,
    Shared = SQLITE_LOCK_SHARED,
    Reserved = SQLITE_LOCK_RESERVED,
    Pending = SQLITE_LOCK_PENDING,
    Exclusive = SQLITE_LOCK_EXCLUSIVE,
};

/// File synchronization flags passed to `VfsFile::sync()` (`SQLITE_SYNC_*`).
enum class SyncFlag : int {
    Normal = SQLITE_SYNC_NORMAL,
    Full = SQLITE_SYNC_FULL,
    DataOnly = SQLITE_SYNC_DATAONLY,
};
template <>
struct EnableBitmaskOperators<SyncFlag> : std::true_type {};
using SyncFlags = Flags<SyncFlag>;

/// File access test type passed to `Vfs::access()` (`SQLITE_ACCESS_*`).
enum class AccessFlag : int {
    Exists = SQLITE_ACCESS_EXISTS,
    ReadWrite = SQLITE_ACCESS_READWRITE,
    Read = SQLITE_ACCESS_READ,
};

/// WAL shared-memory lock flags passed to `VfsFile::shm_lock()`
/// (`SQLITE_SHM_*`).
enum class ShmLockFlag : int {
    Unlock = SQLITE_SHM_UNLOCK,
    Lock = SQLITE_SHM_LOCK,
    Shared = SQLITE_SHM_SHARED,
    Exclusive = SQLITE_SHM_EXCLUSIVE,
};
template <>
struct EnableBitmaskOperators<ShmLockFlag> : std::true_type {};
using ShmLockFlags = Flags<ShmLockFlag>;

/// File open flags passed to `Vfs::open()` (`SQLITE_OPEN_*`).
enum class VfsOpenFlag : int {
    None = 0,
    ReadOnly = SQLITE_OPEN_READONLY,
    ReadWrite = SQLITE_OPEN_READWRITE,
    Create = SQLITE_OPEN_CREATE,
    DeleteOnClose = SQLITE_OPEN_DELETEONCLOSE,
    Exclusive = SQLITE_OPEN_EXCLUSIVE,
    AutoProxy = SQLITE_OPEN_AUTOPROXY,
    Uri = SQLITE_OPEN_URI,
    Memory = SQLITE_OPEN_MEMORY,
    MainDb = SQLITE_OPEN_MAIN_DB,
    TempDb = SQLITE_OPEN_TEMP_DB,
    TransientDb = SQLITE_OPEN_TRANSIENT_DB,
    MainJournal = SQLITE_OPEN_MAIN_JOURNAL,
    TempJournal = SQLITE_OPEN_TEMP_JOURNAL,
    Subjournal = SQLITE_OPEN_SUBJOURNAL,
    SuperJournal = SQLITE_OPEN_SUPER_JOURNAL,
    NoMutex = SQLITE_OPEN_NOMUTEX,
    FullMutex = SQLITE_OPEN_FULLMUTEX,
    SharedCache = SQLITE_OPEN_SHAREDCACHE,
    PrivateCache = SQLITE_OPEN_PRIVATECACHE,
    Wal = SQLITE_OPEN_WAL,
    NoFollow = SQLITE_OPEN_NOFOLLOW,
    ExResCode = SQLITE_OPEN_EXRESCODE,
};
template <>
struct EnableBitmaskOperators<VfsOpenFlag> : std::true_type {};
using VfsOpenFlags = Flags<VfsOpenFlag>;

/// Abstract C++ interface for an open file handle in a custom SQLite VFS
/// (`sqlite3_file` / `sqlite3_io_methods`).
///
/// Methods return an SQLite result code (`SQLITE_OK` == 0 on success). Throwing
/// a `sqlitex::Error` is also caught by the C trampoline and translated into
/// its `extended_error_code()`.
class SQLITEX_EXPORT VfsFile {
    public:
    virtual ~VfsFile() = default;

    /// Supported `sqlite3_io_methods` version: 1 (standard I/O), 2 (+ WAL SHM),
    /// or 3 (+ mmap fetch/unfetch).
    [[nodiscard]] virtual int io_version() const noexcept {
        return 1;
    }

    // --- Version 1 methods (required) ---
    virtual int close() = 0;
    virtual int read(std::span<std::byte> buf, int64_t offset) = 0;
    virtual int write(std::span<const std::byte> data, int64_t offset) = 0;
    virtual int truncate(int64_t size) = 0;
    virtual int sync(SyncFlags flags) = 0;
    virtual int file_size(int64_t& out_size) = 0;
    virtual int lock(LockLevel level) = 0;
    virtual int unlock(LockLevel level) = 0;
    virtual int check_reserved_lock(bool& out_reserved) = 0;

    /// Optional file control handler (`xFileControl`). Return `SQLITE_NOTFOUND`
    /// (12) for unhandled ops.
    virtual int file_control(int op, void* arg);

    /// Hardware sector size in bytes (`xSectorSize`). Default is 4096.
    virtual int sector_size() {
        return 4096;
    }

    /// Device capability flags (`xDeviceCharacteristics`).
    virtual IoCapFlags device_characteristics() {
        return IoCapFlag::None;
    }

    // --- Version 2 methods (WAL shared-memory; used when `io_version() >= 2`)
    // ---
    virtual int shm_map(int page, int page_size, bool extend,
                        void volatile** out_ptr);
    virtual int shm_lock(int offset, int n, ShmLockFlags flags);
    virtual void shm_barrier() noexcept {
    }
    virtual int shm_unmap(bool delete_flag);

    // --- Version 3 methods (memory-mapped I/O; used when `io_version() >= 3`)
    // ---
    virtual int fetch(int64_t offset, int amount, void** out_ptr);
    virtual int unfetch(int64_t offset, void* ptr);
};

/// Abstract C++ interface for a custom SQLite Virtual File System
/// (`sqlite3_vfs`).
class SQLITEX_EXPORT Vfs {
    public:
    virtual ~Vfs() = default;

    /// Open a file (`xOpen`). `name` may be `nullptr` for anonymous temporary
    /// files, or a `sqlite3_filename` carrying URI parameters (inspectable with
    /// `uri_parameter(name, ...)`). Return a `std::unique_ptr<VfsFile>` on
    /// success, or `nullptr` (or throw `sqlitex::Error`) on failure.
    virtual std::unique_ptr<VfsFile> open(sqlite3_filename name,
                                          VfsOpenFlags flags,
                                          VfsOpenFlags& out_flags) = 0;

    /// Delete a file (`xDelete`). Must return `SQLITE_OK` (0) on success, or
    /// `SQLITE_IOERR` / an `SQLITE_IOERR_*` extended code (such as
    /// `SQLITE_IOERR_DELETE` or `SQLITE_IOERR_DELETE_NOENT`) on failure; any
    /// other return code or thrown exception is coerced by the VFS shim to an
    /// `SQLITE_IOERR_*` code to satisfy SQLite's `xDelete` contract.
    virtual int delete_file(std::string_view name, bool sync_dir) = 0;

    /// Test file existence or permissions (`xAccess`).
    virtual int access(std::string_view name, AccessFlag flag,
                       bool& out_result) = 0;

    /// Resolve `name` into a canonical full pathname (`xFullPathname`).
    virtual int full_pathname(std::string_view name, std::string& out_path) = 0;

    /// Fill `out` with pseudo-random bytes (`xRandomness`). Default delegates
    /// to the default VFS or returns byte count.
    virtual int randomness(std::span<std::byte> out);

    /// Sleep for at least `microseconds` (`xSleep`). Default sleeps using
    /// `std::this_thread::sleep_for`.
    virtual int sleep(int microseconds);

    /// Return current UTC Julian Day Number multiplied by 86,400,000 ms
    /// (`xCurrentTimeInt64`). Default computes the UTC Julian timestamp from
    /// `std::chrono::system_clock`.
    virtual int current_time_int64(int64_t& out_ms);

    /// Retrieve the most recent OS error message (`xGetLastError`).
    virtual int get_last_error(std::string& out_msg);
};

namespace detail {
struct VfsState;
} // namespace detail

/// Move-only RAII registration for a custom `Vfs` (`sqlite3_vfs_register` /
/// `sqlite3_vfs_unregister`). Unregisters automatically on destruction.
class SQLITEX_EXPORT VfsRegistration {
    public:
    VfsRegistration() noexcept = default;

    /// Register `vfs` under `name`. If `make_default` is true, makes it
    /// SQLite's default VFS.
    VfsRegistration(std::string name, std::unique_ptr<Vfs> vfs,
                    bool make_default = false, int max_pathname = 512);

    ~VfsRegistration() noexcept;

    VfsRegistration(const VfsRegistration&) = delete;
    VfsRegistration& operator=(const VfsRegistration&) = delete;

    VfsRegistration(VfsRegistration&& other) noexcept;
    VfsRegistration& operator=(VfsRegistration&& other) noexcept;

    /// Unregister the VFS before destruction. Throws BusyError without
    /// unregistering if any database connections or open files are still using
    /// this VFS. Safe to call multiple times once unregistered.
    void unregister();

    [[nodiscard]] std::string_view name() const noexcept;
    [[nodiscard]] Vfs* vfs() noexcept;
    [[nodiscard]] const Vfs* vfs() const noexcept;
    [[nodiscard]] sqlite3_vfs* handle() noexcept;
    [[nodiscard]] const sqlite3_vfs* handle() const noexcept;
    [[nodiscard]] explicit operator bool() const noexcept {
        return state_ != nullptr;
    }

    private:
    std::shared_ptr<detail::VfsState> state_;
};

/// Non-owning wrapper for inspecting and invoking any registered `sqlite3_vfs*`
/// (including built-in VFSes like `"unix"`, `"unix-dotfile"`, `"win32"`, or
/// custom VFSes).
class SQLITEX_EXPORT VfsRef {
    public:
    explicit VfsRef(sqlite3_vfs* vfs = nullptr) noexcept : vfs_(vfs) {
    }

    /// Find a registered VFS by name, or the default VFS when `name` is empty.
    [[nodiscard]] static VfsRef find(std::string_view name = {}) noexcept;

    [[nodiscard]] std::string_view name() const noexcept;
    [[nodiscard]] int version() const noexcept;
    [[nodiscard]] int max_pathname() const noexcept;

    /// Invoke `xDelete` on the underlying VFS.
    int delete_file(std::string_view path, bool sync_dir = false) const;

    /// Invoke `xAccess` on the underlying VFS.
    [[nodiscard]] bool access(std::string_view path,
                              AccessFlag flag = AccessFlag::Exists) const;

    /// Invoke `xFullPathname` on the underlying VFS.
    [[nodiscard]] std::string full_pathname(std::string_view path) const;

    /// Invoke `xRandomness` on the underlying VFS.
    int randomness(std::span<std::byte> out) const;

    /// Invoke `xSleep` on the underlying VFS.
    int sleep(int microseconds) const;

    /// Invoke `xCurrentTimeInt64` (falling back to `xCurrentTime`) on the
    /// underlying VFS.
    [[nodiscard]] int64_t current_time_int64() const;

    /// Version 3 syscall override inspection (`xGetSystemCall`,
    /// `xNextSystemCall`).
    [[nodiscard]] sqlite3_syscall_ptr get_system_call(
        std::string_view name) const noexcept;
    [[nodiscard]] const char* next_system_call(
        const char* prev_name = nullptr) const noexcept;
    void set_system_call(std::string_view name, sqlite3_syscall_ptr fn) const;

    [[nodiscard]] sqlite3_vfs* handle() const noexcept {
        return vfs_;
    }
    [[nodiscard]] explicit operator bool() const noexcept {
        return vfs_ != nullptr;
    }

    private:
    sqlite3_vfs* vfs_ = nullptr;
};

} // namespace sqlitex
