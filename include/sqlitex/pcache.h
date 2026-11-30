#pragma once

#include <memory>

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"

namespace sqlitex {

/// Standard-layout mirror of `sqlite3_pcache_page` (verified layout-identical
/// in `src/pcache.cpp`).
struct PageCacheSlot {
    void* buf = nullptr;   ///< Pointer to the page content buffer (`pBuf`)
    void* extra = nullptr; ///< Pointer to extra metadata associated with the
                           ///< page (`pExtra`)
};

/// Abstract C++ interface representing a single SQLite page cache
/// (`sqlite3_pcache`).
class SQLITEX_EXPORT PageCacheInstance {
    public:
    virtual ~PageCacheInstance() = default;

    /// Suggest a new maximum cache size in pages (`xCachesize`).
    virtual void set_cachesize(int n_cachesize) noexcept = 0;

    /// Return the total number of pages currently stored in this cache
    /// (`xPagecount`).
    virtual int page_count() noexcept = 0;

    /// Fetch page `key`. `create_flag` is 0 (lookup only), 1 (allocate if space
    /// available), or 2 (allocate even if cache size exceeded). Return
    /// `nullptr` if not found / cannot allocate.
    virtual PageCacheSlot* fetch(unsigned int key,
                                 int create_flag) noexcept = 0;

    /// Unpin a previously fetched page. If `discard` is true, evict the page
    /// immediately (`xUnpin`).
    virtual void unpin(PageCacheSlot* page, bool discard) noexcept = 0;

    /// Change the key of a page from `old_key` to `new_key` (`xRekey`).
    virtual void rekey(PageCacheSlot* page, unsigned int old_key,
                       unsigned int new_key) noexcept = 0;

    /// Evict all pages with key >= `limit` (`xTruncate`).
    virtual void truncate(unsigned int limit) noexcept = 0;

    /// Optional hint to release unused memory back to the OS (`xShrink`).
    virtual void shrink() noexcept {
    }
};

/// Abstract C++ factory for SQLite's pluggable page cache
/// (`sqlite3_pcache_methods2`). Registered globally before `initialize()` via
/// `config_pcache(PageCacheProvider&)`. The provider instance must outlive
/// SQLite's usage (until `shutdown()`).
class SQLITEX_EXPORT PageCacheProvider {
    public:
    virtual ~PageCacheProvider() = default;

    virtual int init() noexcept {
        return 0;
    }
    virtual void shutdown() noexcept {
    }

    /// Create a new page cache instance for pages of size `page_size` bytes
    /// plus `extra_size` bytes of metadata.
    virtual std::unique_ptr<PageCacheInstance> create(int page_size,
                                                      int extra_size,
                                                      bool purgeable) = 0;
};

/// Install a custom C++ `PageCacheProvider` (`SQLITE_CONFIG_PCACHE2`). Must be
/// called before `initialize()`.
SQLITEX_EXPORT void config_pcache(PageCacheProvider& provider);

/// Install raw `sqlite3_pcache_methods2` (`SQLITE_CONFIG_PCACHE2`). Must be
/// called before `initialize()`.
SQLITEX_EXPORT void config_pcache_raw(const sqlite3_pcache_methods2* methods);

/// Retrieve the active `sqlite3_pcache_methods2` (`SQLITE_CONFIG_GETPCACHE2`).
SQLITEX_EXPORT void config_get_pcache_raw(sqlite3_pcache_methods2* out);

} // namespace sqlitex
