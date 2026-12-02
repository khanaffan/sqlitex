#pragma once

// Internal lifetime coordination between Database and dependent objects
// (Session, ModuleRegistration, Fts5TokenizerInstance) as well as custom VFS
// registrations.  Not installed.

#include "sqlitex/error.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

struct sqlite3_vfs;

namespace sqlitex {

class Database;

namespace detail {

/// Move-stable lifetime control block owned by a Database connection.
///
/// Tracks dependent objects whose teardown must happen before `sqlite3_close`
/// (Session, ModuleRegistration, Fts5TokenizerInstance):
/// - `active_count() > 0` causes `Database::try_close()` / `close_strict()`
///   to fail with `ErrorCode::Busy` instead of leaving dependents dangling.
/// - `notify_closing()` runs registered cleanup callbacks before
///   `Database::close()` / `~Database()` closes `sqlite3*`, preventing UAF if
///   a dependent outlives the Database.
class DbLifetime {
    public:
    using Token = uint64_t;
    using CleanupFn = std::function<void()>;

    /// Register a dependent object with an optional pre-close cleanup callback.
    /// Returns a non-zero token to pass to `unregister()`, or 0 if already
    /// closed (in which case `on_db_closing` is invoked immediately).
    Token register_dependent(CleanupFn on_db_closing = {}) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!closed_) {
                Token const id = next_token_++;
                dependents_.emplace(id, std::move(on_db_closing));
                return id;
            }
        }
        if (on_db_closing) {
            on_db_closing();
        }
        return 0;
    }

    void unregister(Token id) noexcept {
        if (id == 0) {
            return;
        }
        std::lock_guard<std::mutex> lock(mu_);
        dependents_.erase(id);
    }

    [[nodiscard]] std::size_t active_count() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return dependents_.size();
    }

    [[nodiscard]] bool is_closed() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return closed_;
    }

    /// Invoked by Database::close() / ~Database() immediately BEFORE closing
    /// the sqlite3* handle. Runs all registered cleanup callbacks once and
    /// marks the lifetime closed.
    void notify_closing() noexcept {
        std::unordered_map<Token, CleanupFn> pending;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (closed_) {
                return;
            }
            closed_ = true;
            pending.swap(dependents_);
        }
        for (auto& [id, fn] : pending) {
            if (fn) {
                try {
                    fn();
                } catch (...) {
                    // Database::close() / ~Database() is noexcept.
                }
            }
        }
    }

    private:
    mutable std::mutex mu_;
    bool closed_ = false;
    Token next_token_ = 1;
    std::unordered_map<Token, CleanupFn> dependents_;
};

/// Resolved file-backed database identity used to open independent read-only
/// secondary connections (even after the primary connection is closed/moved).
struct SecondaryTarget {
    std::string path;
    std::string vfs_name;
    bool has_posix_id = false;
    uint64_t posix_dev = 0;
    uint64_t posix_ino = 0;
};

/// Internal friend helper to obtain a Database's lifetime block and secondary
/// connection target.
struct DatabaseAccess {
    static std::shared_ptr<DbLifetime> lifetime(const Database& db) noexcept;
    static Expected<SecondaryTarget> resolve_secondary_target(
        const Database& db);
    static Expected<Database> open_secondary_from_target(
        const SecondaryTarget& target, const Database* verify_primary = nullptr,
        bool require_multithread = false);
};

/// Retain a custom sqlitex::VfsRegistration backing `vfs` (if any) so the
/// underlying `sqlite3_vfs` and `Vfs` outlive the Database connection even if
/// `VfsRegistration` is destroyed first. Returns nullptr for non-custom VFSes.
std::shared_ptr<void> retain_vfs(sqlite3_vfs* vfs);

/// Return true if `vfs` is registered in sqlitex's custom VFS registry.
bool is_custom_vfs(sqlite3_vfs* vfs) noexcept;

} // namespace detail
} // namespace sqlitex
