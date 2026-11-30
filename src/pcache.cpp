#include <sqlitex/error.h>
#include <sqlitex/pcache.h>

#include <atomic>
#include <cstddef>
#include <sqlite3.h>
#include <type_traits>

namespace sqlitex {

static_assert(std::is_standard_layout_v<PageCacheSlot>);
static_assert(sizeof(PageCacheSlot) == sizeof(sqlite3_pcache_page));
static_assert(offsetof(PageCacheSlot, buf) ==
              offsetof(sqlite3_pcache_page, pBuf));
static_assert(offsetof(PageCacheSlot, extra) ==
              offsetof(sqlite3_pcache_page, pExtra));

namespace {

std::atomic<PageCacheProvider*> g_pcache_provider{nullptr};

int pcache_init_shim(void* arg) noexcept {
    auto* provider = static_cast<PageCacheProvider*>(arg);
    return provider ? provider->init() : SQLITE_OK;
}

void pcache_shutdown_shim(void* arg) noexcept {
    auto* provider = static_cast<PageCacheProvider*>(arg);
    if (provider) {
        provider->shutdown();
    }
}

sqlite3_pcache* pcache_create_dispatch(int page_size, int extra_size,
                                       int purgeable) noexcept {
    auto* provider = g_pcache_provider.load(std::memory_order_acquire);
    if (!provider) {
        return nullptr;
    }
    try {
        auto inst = provider->create(page_size, extra_size, purgeable != 0);
        return reinterpret_cast<sqlite3_pcache*>(inst.release());
    } catch (...) {
        return nullptr;
    }
}

void pcache_cachesize_shim(sqlite3_pcache* cache, int n_cachesize) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    if (inst) {
        inst->set_cachesize(n_cachesize);
    }
}

int pcache_pagecount_shim(sqlite3_pcache* cache) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    return inst ? inst->page_count() : 0;
}

sqlite3_pcache_page* pcache_fetch_shim(sqlite3_pcache* cache, unsigned key,
                                       int create_flag) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    if (!inst) {
        return nullptr;
    }
    return reinterpret_cast<sqlite3_pcache_page*>(
        inst->fetch(key, create_flag));
}

void pcache_unpin_shim(sqlite3_pcache* cache, sqlite3_pcache_page* page,
                       int discard) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    if (inst) {
        inst->unpin(reinterpret_cast<PageCacheSlot*>(page), discard != 0);
    }
}

void pcache_rekey_shim(sqlite3_pcache* cache, sqlite3_pcache_page* page,
                       unsigned old_key, unsigned new_key) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    if (inst) {
        inst->rekey(reinterpret_cast<PageCacheSlot*>(page), old_key, new_key);
    }
}

void pcache_truncate_shim(sqlite3_pcache* cache, unsigned limit) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    if (inst) {
        inst->truncate(limit);
    }
}

void pcache_destroy_shim(sqlite3_pcache* cache) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    delete inst;
}

void pcache_shrink_shim(sqlite3_pcache* cache) noexcept {
    auto* inst = reinterpret_cast<PageCacheInstance*>(cache);
    if (inst) {
        inst->shrink();
    }
}

} // namespace

void config_pcache(PageCacheProvider& provider) {
    sqlite3_pcache_methods2 methods = {
        1,                      // iVersion
        &provider,              // pArg
        pcache_init_shim,       // xInit
        pcache_shutdown_shim,   // xShutdown
        pcache_create_dispatch, // xCreate
        pcache_cachesize_shim,  // xCachesize
        pcache_pagecount_shim,  // xPagecount
        pcache_fetch_shim,      // xFetch
        pcache_unpin_shim,      // xUnpin
        pcache_rekey_shim,      // xRekey
        pcache_truncate_shim,   // xTruncate
        pcache_destroy_shim,    // xDestroy
        pcache_shrink_shim,     // xShrink
    };
    PageCacheProvider* prev =
        g_pcache_provider.exchange(&provider, std::memory_order_acq_rel);
    int rc = sqlite3_config(SQLITE_CONFIG_PCACHE2, &methods);
    if (rc != SQLITE_OK) {
        g_pcache_provider.store(prev, std::memory_order_release);
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_PCACHE2)");
    }
}

void config_pcache_raw(const sqlite3_pcache_methods2* methods) {
    if (!methods) {
        throw MisuseError(ErrorCode::Misuse,
                          "config_pcache_raw: methods must not be null");
    }
    int rc = sqlite3_config(SQLITE_CONFIG_PCACHE2, methods);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_PCACHE2)");
    }
    if (methods->xCreate != pcache_create_dispatch) {
        g_pcache_provider.store(nullptr, std::memory_order_release);
    }
}

void config_get_pcache_raw(sqlite3_pcache_methods2* out) {
    if (!out) {
        throw MisuseError(ErrorCode::Misuse,
                          "config_get_pcache_raw: out must not be null");
    }
    int rc = sqlite3_config(SQLITE_CONFIG_GETPCACHE2, out);
    if (rc != SQLITE_OK) {
        throw_on_error(rc, "sqlite3_config(SQLITE_CONFIG_GETPCACHE2)");
    }
}

} // namespace sqlitex
