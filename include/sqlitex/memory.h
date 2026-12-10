#pragma once

#include <cstddef>
#include <cstdint>

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"

namespace sqlitex {

/// Allocate `bytes` bytes using SQLite's memory allocator (`sqlite3_malloc64`).
/// Returns `nullptr` on allocation failure or when `bytes == 0`.
[[nodiscard]] SQLITEX_EXPORT void* sqlite_malloc(uint64_t bytes) noexcept;

/// Resize a buffer previously allocated by SQLite (`sqlite3_realloc64`).
[[nodiscard]] SQLITEX_EXPORT void* sqlite_realloc(void* ptr,
                                                  uint64_t bytes) noexcept;

/// Free a buffer previously allocated by SQLite (`sqlite3_free`).
SQLITEX_EXPORT void sqlite_free(void* ptr) noexcept;

/// Return the size in bytes of a SQLite-allocated buffer (`sqlite3_msize`), or
/// 0 if `ptr` is null.
[[nodiscard]] SQLITEX_EXPORT uint64_t sqlite_msize(void* ptr) noexcept;

/// Move-only RAII buffer allocated via SQLite's memory allocator
/// (`sqlite3_malloc64` / `sqlite3_free`).
class SQLITEX_EXPORT SqliteBuffer {
    public:
    SqliteBuffer() noexcept = default;

    /// Allocate `bytes` bytes via `sqlite3_malloc64`. Throws
    /// `Error(ErrorCode::NoMem)` if `bytes > 0` fails.
    explicit SqliteBuffer(uint64_t bytes);

    /// Take ownership of an existing SQLite-allocated pointer.
    static SqliteBuffer adopt(void* ptr) noexcept;

    ~SqliteBuffer() noexcept;

    SqliteBuffer(const SqliteBuffer&) = delete;
    SqliteBuffer& operator=(const SqliteBuffer&) = delete;

    SqliteBuffer(SqliteBuffer&& other) noexcept;
    SqliteBuffer& operator=(SqliteBuffer&& other) noexcept;

    /// Resize the allocation via `sqlite3_realloc64`. Throws on allocation
    /// failure while keeping the old buffer intact.
    void resize(uint64_t bytes);

    /// Free the current allocation and reset to null.
    void reset() noexcept;

    /// Release ownership of the raw pointer without freeing it.
    [[nodiscard]] void* release() noexcept;

    [[nodiscard]] void* data() noexcept {
        return ptr_;
    }
    [[nodiscard]] const void* data() const noexcept {
        return ptr_;
    }
    [[nodiscard]] std::byte* bytes() noexcept {
        return static_cast<std::byte*>(ptr_);
    }
    [[nodiscard]] const std::byte* bytes() const noexcept {
        return static_cast<const std::byte*>(ptr_);
    }

    /// Allocated size reported by `sqlite3_msize()`. Note: may be >= requested
    /// size due to allocator rounding.
    [[nodiscard]] uint64_t allocated_size() const noexcept;

    [[nodiscard]] explicit operator bool() const noexcept {
        return ptr_ != nullptr;
    }

    private:
    explicit SqliteBuffer(void* ptr, int) noexcept : ptr_(ptr) {
    }
    void* ptr_ = nullptr;
};

/// C++ interface for a custom SQLite memory allocator (`sqlite3_mem_methods`).
/// Registered globally before `initialize()` via
/// `config_allocator(MemoryAllocator&)`. The allocator instance must outlive
/// SQLite's usage (until `shutdown()`).
class SQLITEX_EXPORT MemoryAllocator {
    public:
    virtual ~MemoryAllocator() = default;

    /// Allocate at least `bytes` bytes, or return `nullptr` on failure or when
    /// `bytes == 0`. Note: when `SQLITE_CONFIG_MEMSTATUS` is disabled, SQLite
    /// may bypass `roundup()` and pass the raw size directly, so `alloc()` must
    /// itself reject requests that are too large.
    virtual void* alloc(int bytes) noexcept = 0;
    virtual void free(void* ptr) noexcept = 0;
    /// Resize `ptr` to at least `bytes` bytes. If `bytes == 0` (which can occur
    /// when `roundup()` signals overflow by returning `0`), must return
    /// `nullptr` and leave `ptr` unchanged.
    virtual void* realloc(void* ptr, int bytes) noexcept = 0;
    virtual int size(void* ptr) noexcept = 0;
    /// Return the rounded-up allocation size (>= `bytes`), or `0` to cause the
    /// allocation to fail (SQLite passes the return value directly to `alloc()`
    /// or `realloc()`).
    virtual int roundup(int bytes) noexcept = 0;
    virtual int init() noexcept {
        return 0;
    }
    virtual void shutdown() noexcept {
    }
};

/// Install a custom C++ `MemoryAllocator` (`SQLITE_CONFIG_MALLOC`). Must be
/// called before `initialize()`.
SQLITEX_EXPORT void config_allocator(MemoryAllocator& allocator);

/// Install raw `sqlite3_mem_methods` (`SQLITE_CONFIG_MALLOC`). Must be called
/// before `initialize()`.
SQLITEX_EXPORT void config_allocator_raw(const sqlite3_mem_methods* methods);

/// Retrieve the active `sqlite3_mem_methods` (`SQLITE_CONFIG_GETMALLOC`).
SQLITEX_EXPORT void config_get_allocator_raw(sqlite3_mem_methods* out);

/// Configure a fixed static memory buffer for SQLite's memsys5 heap
/// (`SQLITE_CONFIG_HEAP`). Must be called before `initialize()`. Pass `nullptr`
/// to disable.
SQLITEX_EXPORT void config_heap(void* buffer, int total_bytes, int min_alloc);

/// Configure a pre-allocated static page-cache buffer
/// (`SQLITE_CONFIG_PAGECACHE`). Must be called before `initialize()`.
SQLITEX_EXPORT void config_pagecache_buffer(void* buffer, int page_size,
                                            int page_count);

} // namespace sqlitex
