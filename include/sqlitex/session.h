#pragma once

#include "sqlitex_export.h"

#include "sqlitex/error.h"
#include "sqlitex/changeset.h"

#include "sqlitex/detail/session_api.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#ifdef SQLITEX_HAS_SESSION

namespace sqlitex {

class Database;
class Changeset;
class Patchset;

// ============================================================================
// Session — RAII wrapper for sqlite3_session*
// ============================================================================

/// Table filter callbacks: return true to track changes for a table.
using SessionTableFilter = std::function<bool(std::string_view table_name)>;

enum class SessionObjectConfig : int {
    Size = SQLITE_SESSION_OBJCONFIG_SIZE,
    RowId = SQLITE_SESSION_OBJCONFIG_ROWID,
};

enum class SessionConfig : int {
    StreamSize = SQLITE_SESSION_CONFIG_STRMSIZE,
};

/// Records row changes made through one Database connection to one schema.
///
/// SQLite sessions only track tables with an explicitly declared PRIMARY KEY.
/// Virtual tables and rows containing NULL in any PRIMARY KEY column are
/// ignored. Schema changes are not recorded.
///
/// Multiple changes to the same row are coalesced when a changeset or patchset
/// is extracted. For example, inserting and then deleting a row produces no
/// change.
class SQLITEX_EXPORT Session {
    public:
    /// Create a session attached to a database.
    /// @param db      Database connection
    /// @param db_name Database name (typically "main")
    /// @note `db` must outlive this Session.
    explicit Session(Database& db, std::string_view db_name = "main");

    ~Session();

    // Move-only
    Session(Session&& other) noexcept;
    Session& operator=(Session&& other) noexcept;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] sqlite3_session* handle() noexcept;

    // === Control ===

    /// Enable or disable change tracking.
    /// @return Previous enable state (true = was enabled, false = was
    /// disabled).
    bool enable(bool enabled = true);

    /// Query whether change tracking is currently enabled without modifying it.
    [[nodiscard]] bool is_enabled() const noexcept;

    /// Enable or disable recording of indirect changes (trigger-fired).
    /// @return Previous indirect state (true = was enabled, false = was
    /// disabled).
    bool set_indirect(bool indirect = true);

    /// Query whether indirect change recording is enabled without modifying it.
    [[nodiscard]] bool is_indirect() const noexcept;

    // === Table Attachment ===

    /// Attach a table to track. Pass empty to attach all eligible tables,
    /// including eligible tables created later.
    ///
    /// SQLite does not report an error if the named table does not exist or
    /// has no declared PRIMARY KEY; no changes are recorded in either case.
    void attach(std::string_view table_name = {});

    /// Attach all eligible tables for change tracking, including eligible
    /// tables created later. See attach() for SQLite's table restrictions.
    void attach_all();

    /// Set a table filter callback. The callback is invoked the first time
    /// a table is written; return true to track changes for that table.
    /// If the callback throws an exception, the exception is captured on the
    /// session and rethrown by subsequent extraction calls (`changeset()`,
    /// `patchset()`, streaming extraction, `add_diff()`, `diff()`) so silent
    /// data loss cannot occur.
    void set_table_filter(SessionTableFilter filter);

    // === Changeset / Patchset Extraction ===

    /// Extract the accumulated changeset without resetting the session.
    [[nodiscard]] Changeset changeset();

    /// Extract the accumulated patchset without resetting the session.
    /// Patchsets are smaller but provide less conflict information than
    /// changesets.
    [[nodiscard]] Patchset patchset();

    /// Append a diff of a single table against another attached database on
    /// the same connection without extracting the changeset yet. Call
    /// multiple times to accumulate diffs for several tables, then call
    /// changeset() or patchset().
    void add_diff(std::string_view table_name,
                  std::string_view from_db = "main");

    /// Compute a diff of a single table against another attached database
    /// on the same connection, and return the accumulated changeset.
    /// Equivalent to add_diff(table_name, from_db) followed by changeset().
    [[nodiscard]] Changeset diff(std::string_view table_name,
                                 std::string_view from_db = "main");

    // === Streaming Extraction ===

    /// Stream the accumulated changeset via an output callback.
    void changeset_stream(StreamOutputFunc output);

    /// Stream the accumulated patchset via an output callback.
    void patchset_stream(StreamOutputFunc output);

    /// Convenience: stream the changeset to a std::ostream.
    void changeset_to_stream(std::ostream& os);

    /// Convenience: stream the patchset to a std::ostream.
    void patchset_to_stream(std::ostream& os);

    // === Introspection ===

    [[nodiscard]] bool is_empty() const noexcept;
    [[nodiscard]] int64_t memory_used() const noexcept;

    /// Upper bound on changeset size in bytes (requires
    /// SessionObjectConfig::Size enabled before attaching tables).
    [[nodiscard]] int64_t changeset_size() const noexcept;

    // === Object Config ===

    /// Type-safe session object configuration (must be called before attaching
    /// any table). Returns the resulting boolean state.
    bool set_object_config(SessionObjectConfig op, bool enable);

    /// Query a session object configuration option.
    [[nodiscard]] bool get_object_config(SessionObjectConfig op) const;

    /// Raw escape hatch for sqlite3session_object_config().
    void set_object_config(int op, void* arg);

    // === Global Session Config ===

    /// Type-safe wrapper for sqlite3session_config().
    static void config(SessionConfig op, void* arg);

    /// Raw wrapper for sqlite3session_config().
    static void config(int op, void* arg);

    /// Set the global streaming chunk size (bytes) and return the active value.
    static int set_stream_chunk_size(int bytes);

    /// Query the current global streaming chunk size (bytes).
    [[nodiscard]] static int stream_chunk_size();

    private:
    struct Impl;
    std::shared_ptr<Impl> impl_{};

    void ensure_active() const;
    void check_ready_for_extract() const;
};

} // namespace sqlitex

#endif // SQLITEX_HAS_SESSION
