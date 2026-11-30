#include <sqlitex/error.h>
#include <sqlitex/memory.h>

#include <atomic>
#include <sqlite3.h>
#include <utility>

namespace sqlitex {

namespace {

std::atomic<MemoryAllocator*> g_allocator{nullptr};

void* mem_malloc_shim(int bytes) noexcept {
    auto* a = g_allocator.load(std::memory_order_acquire);
    return a ? a->alloc(bytes) : nullptr;
}

void mem_free_shim(void* ptr) noexcept {
    auto* a = g_allocator.load(std::memory_order_acquire);
    if (a) {
        a->free(ptr);
    }
}

void* mem_realloc_shim(void* ptr, int bytes) noexcept {
    auto* a = g_allocator.load(std::memory_order_acquire);
    return a ? a->realloc(ptr, bytes) : nullptr;
}

int mem_size_shim(void* ptr) noexcept {
    auto* a = g_allocator.load(std::memory_order_acquire);
    return a ? a->size(ptr) : 0;
}

int mem_roundup_shim(int bytes) noexcept {
    auto* a = g_allocator.load(std::memory_order_acquire);
    return a ? a->roundup(bytes) : bytes;
}

int mem_init_shim(void* app_data) noexcept {
    auto* a = static_cast<MemoryAllocator*>(app_data);
    return a ? a->init() : SQLITE_OK;
}

void mem_shutdown_shim(void* app_data) noexcept {
    auto* a = static_cast<MemoryAllocator*>(app_data);
    if (a) {
        a->shutdown();
    }
}

} // namespace

void* sqlite_malloc(uint64_t bytes) noexcept {
    return sqlite3_malloc64(static_cast<sqlite3_uint64>(bytes));
}

void* sqlite_realloc(void* ptr, uint64_t bytes) noexcept {
    return sqlite3_realloc64(ptr, static_cast<sqlite3_uint64>(bytes));
}

void sqlite_free(void* ptr) noexcept {
    sqlite3_free(ptr);
}

uint64_t sqlite_msize(void* ptr) noexcept {
    return static_cast<uint64_t>(sqlite3_msize(ptr));
}

SqliteBuffer::SqliteBuffer(uint64_t bytes) {
    if (bytes > 0) {
        ptr_ = sqlite3_malloc64(static_cast<sqlite3_uint64>(bytes));
        if (!ptr_) {
            throw Error(ErrorCode::NoMem, "sqlite3_malloc64 failed");
        }
    }
}

SqliteBuffer SqliteBuffer::adopt(void* ptr) noexcept {
    return SqliteBuffer(ptr, 0);
}

SqliteBuffer::~SqliteBuffer() noexcept {
    reset();
}

SqliteBuffer::SqliteBuffer(SqliteBuffer&& other) noexcept
    : ptr_(std::exchange(other.ptr_, nullptr)) {
}

SqliteBuffer& SqliteBuffer::operator=(SqliteBuffer&& other) noexcept {
    if (this != &other) {
        reset();
        ptr_ = std::exchange(other.ptr_, nullptr);
    }
    return *this;
}

void SqliteBuffer::resize(uint64_t bytes) {
    if (bytes == 0) {
        reset();
        return;
    }
    void* resized = sqlite3_realloc64(ptr_, static_cast<sqlite3_uint64>(bytes));
    if (!resized) {
        throw Error(ErrorCode::NoMem, "sqlite3_realloc64 failed");
    }
    ptr_ = resized;
}

void SqliteBuffer::reset() noexcept {
    if (ptr_) {
        sqlite3_free(ptr_);
        ptr_ = nullptr;
    }
}

void* SqliteBuffer::release() noexcept {
    return std::exchange(ptr_, nullptr);
}

uint64_t SqliteBuffer::allocated_size() const noexcept {
    return ptr_ ? static_cast<uint64_t>(sqlite3_msize(ptr_)) : 0;
}

void config_allocator(MemoryAllocator& allocator) {
    sqlite3_mem_methods methods = {
        mem_malloc_shim,  mem_free_shim, mem_realloc_shim,  mem_size_shim,
        mem_roundup_shim, mem_init_shim, mem_shutdown_shim, &allocator,
    };
    MemoryAllocator* prev =
        g_allocator.exchange(&allocator, std::memory_order_acq_rel);
    int rc = sqlite3_config(SQLITE_CONFIG_MALLOC, &methods);
    if (rc != SQLITE_OK) {
        g_allocator.store(prev, std::memory_order_release);
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_MALLOC)");
    }
}

void config_allocator_raw(const sqlite3_mem_methods* methods) {
    if (!methods) {
        throw MisuseError(ErrorCode::Misuse,
                          "config_allocator_raw: methods must not be null");
    }
    int rc = sqlite3_config(SQLITE_CONFIG_MALLOC, methods);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_MALLOC)");
    }
    if (methods->xMalloc != mem_malloc_shim) {
        g_allocator.store(nullptr, std::memory_order_release);
    }
}

void config_get_allocator_raw(sqlite3_mem_methods* out) {
    if (!out) {
        throw MisuseError(ErrorCode::Misuse,
                          "config_get_allocator_raw: out must not be null");
    }
    int rc = sqlite3_config(SQLITE_CONFIG_GETMALLOC, out);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_GETMALLOC)");
    }
}

void config_heap(void* buffer, int total_bytes, int min_alloc) {
    int rc = sqlite3_config(SQLITE_CONFIG_HEAP, buffer, total_bytes, min_alloc);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_HEAP)");
    }
}

void config_pagecache_buffer(void* buffer, int page_size, int page_count) {
    int rc =
        sqlite3_config(SQLITE_CONFIG_PAGECACHE, buffer, page_size, page_count);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_PAGECACHE)");
    }
}

} // namespace sqlitex
