#include "sqlitex/session.h"
#include "sqlitex/changeset.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"

#include "db_internal.h"
#include "policy_internal.h"

#include <sqlite3.h>

#include <cstring>
#include <exception>
#include <string>
#include <utility>

#ifdef SQLITEX_HAS_SESSION

namespace sqlitex {

struct Session::Impl {
    sqlite3_session* session = nullptr;
    sqlite3* db_handle = nullptr;
    SessionTableFilter filter_cb{};
    std::exception_ptr filter_exc{};
    std::shared_ptr<detail::DbLifetime> lifetime{};
    detail::DbLifetime::Token dep_token = 0;

    static int table_filter_shim(void* ctx, const char* tbl_name) noexcept {
        auto* impl = static_cast<Impl*>(ctx);
        if (!impl || !impl->filter_cb || impl->filter_exc) {
            return 0;
        }
        try {
            return impl->filter_cb(std::string_view(tbl_name ? tbl_name : ""))
                       ? 1
                       : 0;
        } catch (...) {
            impl->filter_exc = std::current_exception();
            return 0;
        }
    }

    void delete_session() noexcept {
        if (session != nullptr) {
            sqlite3session_delete(session);
            session = nullptr;
        }
        db_handle = nullptr;
    }

    ~Impl() {
        if (lifetime && dep_token != 0) {
            lifetime->unregister(dep_token);
            dep_token = 0;
        }
        delete_session();
    }
};

// ============================================================================
// Construction / Destruction
// ============================================================================

Session::Session(Database& db, std::string_view db_name) {
    if (!db) {
        throw MisuseError(ErrorCode::Misuse,
                          "Session: cannot attach to closed database");
    }
    std::string name(db_name);
    sqlite3_session* s = nullptr;

    int rc = sqlite3session_create(db.handle(), name.c_str(), &s);
    throw_on_error(rc, db.handle());

    auto impl = std::make_shared<Impl>();
    impl->session = s;
    impl->db_handle = db.handle();
    impl->lifetime = detail::DatabaseAccess::lifetime(db);
    if (impl->lifetime) {
        std::weak_ptr<Impl> weak = impl;
        impl->dep_token = impl->lifetime->register_dependent([weak]() {
            if (auto locked = weak.lock()) {
                locked->delete_session();
            }
        });
    }
    impl_ = std::move(impl);
}

Session::~Session() {
    if (impl_) {
        if (impl_->lifetime && impl_->dep_token != 0) {
            impl_->lifetime->unregister(impl_->dep_token);
            impl_->dep_token = 0;
        }
        impl_->delete_session();
        impl_.reset();
    }
}

Session::Session(Session&& other) noexcept : impl_(std::move(other.impl_)) {
}

Session& Session::operator=(Session&& other) noexcept {
    if (this != &other) {
        if (impl_) {
            if (impl_->lifetime && impl_->dep_token != 0) {
                impl_->lifetime->unregister(impl_->dep_token);
                impl_->dep_token = 0;
            }
            impl_->delete_session();
        }
        impl_ = std::move(other.impl_);
    }
    return *this;
}

Session::operator bool() const noexcept {
    return impl_ != nullptr && impl_->session != nullptr;
}

sqlite3_session* Session::handle() noexcept {
    return impl_ ? impl_->session : nullptr;
}

void Session::ensure_active() const {
    if (!impl_ || impl_->session == nullptr || impl_->db_handle == nullptr) {
        throw MisuseError(ErrorCode::Misuse,
                          "Session: operation on closed or detached session");
    }
}

void Session::check_ready_for_extract() const {
    ensure_active();
    if (impl_->filter_exc) {
        std::rethrow_exception(impl_->filter_exc);
    }
}

// ============================================================================
// Control
// ============================================================================

bool Session::enable(bool enabled) {
    ensure_active();
    // Query the current state without modifying it (negative argument), then
    // apply the requested state. sqlite3session_enable() returns the state
    // *after* the call, so a positive argument cannot report the prior state.
    int const prev = sqlite3session_enable(impl_->session, -1);
    sqlite3session_enable(impl_->session, enabled ? 1 : 0);
    return prev != 0;
}

bool Session::is_enabled() const noexcept {
    return impl_ != nullptr && impl_->session != nullptr &&
           sqlite3session_enable(impl_->session, -1) != 0;
}

bool Session::set_indirect(bool indirect) {
    ensure_active();
    int const prev = sqlite3session_indirect(impl_->session, -1);
    sqlite3session_indirect(impl_->session, indirect ? 1 : 0);
    return prev != 0;
}

bool Session::is_indirect() const noexcept {
    return impl_ != nullptr && impl_->session != nullptr &&
           sqlite3session_indirect(impl_->session, -1) != 0;
}

// ============================================================================
// Table Attachment
// ============================================================================

void Session::attach(std::string_view table_name) {
    ensure_active();
    std::string tbl(table_name);
    const char* tbl_ptr = tbl.empty() ? nullptr : tbl.c_str();
    detail::AuthSink sink(impl_->db_handle, true);
    int const rc = sqlite3session_attach(impl_->session, tbl_ptr);
    sink.check(rc);
    throw_on_error(rc, impl_->db_handle);
}

void Session::attach_all() {
    ensure_active();
    detail::AuthSink sink(impl_->db_handle, true);
    int const rc = sqlite3session_attach(impl_->session, nullptr);
    sink.check(rc);
    throw_on_error(rc, impl_->db_handle);
}

void Session::set_table_filter(SessionTableFilter filter) {
    ensure_active();
    if (!filter) {
        sqlite3session_table_filter(impl_->session, nullptr, nullptr);
        impl_->filter_cb = nullptr;
        return;
    }
    impl_->filter_cb = std::move(filter);
    sqlite3session_table_filter(impl_->session, &Impl::table_filter_shim,
                                static_cast<void*>(impl_.get()));
}

// ============================================================================
// Changeset / Patchset Extraction
// ============================================================================

Changeset Session::changeset() {
    check_ready_for_extract();
    void* data = nullptr;
    int n = 0;

    detail::AuthSink sink(impl_->db_handle, true);
    int const rc = sqlite3session_changeset(impl_->session, &n, &data);
    sink.check(rc);
    throw_on_error(rc, impl_->db_handle);

    return {data, n};
}

Patchset Session::patchset() {
    check_ready_for_extract();
    void* data = nullptr;
    int n = 0;

    detail::AuthSink sink(impl_->db_handle, true);
    int const rc = sqlite3session_patchset(impl_->session, &n, &data);
    sink.check(rc);
    throw_on_error(rc, impl_->db_handle);

    return {data, n};
}

void Session::add_diff(std::string_view table_name, std::string_view from_db) {
    check_ready_for_extract();
    std::string tbl(table_name);
    std::string from(from_db);
    char* err_msg = nullptr;

    detail::AuthSink sink(impl_->db_handle, true);
    int rc = sqlite3session_diff(impl_->session, from.c_str(), tbl.c_str(),
                                 &err_msg);
    if (rc != SQLITE_OK) {
        std::string msg(err_msg ? err_msg : "diff failed");
        if (err_msg != nullptr) {
            sqlite3_free(err_msg);
        }
        sink.check(rc, msg.c_str());
        throw_on_error(rc, msg.c_str());
    }
}

Changeset Session::diff(std::string_view table_name, std::string_view from_db) {
    add_diff(table_name, from_db);
    return changeset();
}

// ============================================================================
// Streaming Extraction
// ============================================================================

void Session::changeset_stream(StreamOutputFunc output) {
    check_ready_for_extract();
    void* ctx = static_cast<void*>(&output);
    detail::AuthSink sink(impl_->db_handle, true);
    int const rc = sqlite3session_changeset_strm(
        impl_->session, detail::stream_output_shim, ctx);
    sink.check(rc);
    throw_on_error(rc, impl_->db_handle);
}

void Session::patchset_stream(StreamOutputFunc output) {
    check_ready_for_extract();
    void* ctx = static_cast<void*>(&output);
    detail::AuthSink sink(impl_->db_handle, true);
    int const rc = sqlite3session_patchset_strm(
        impl_->session, detail::stream_output_shim, ctx);
    sink.check(rc);
    throw_on_error(rc, impl_->db_handle);
}

void Session::changeset_to_stream(std::ostream& os) {
    changeset_stream(make_stream_output(os));
}

void Session::patchset_to_stream(std::ostream& os) {
    patchset_stream(make_stream_output(os));
}

// ============================================================================
// Introspection
// ============================================================================

bool Session::is_empty() const noexcept {
    return impl_ == nullptr || impl_->session == nullptr ||
           sqlite3session_isempty(impl_->session) != 0;
}

int64_t Session::memory_used() const noexcept {
    return (impl_ != nullptr && impl_->session != nullptr)
               ? sqlite3session_memory_used(impl_->session)
               : 0;
}

int64_t Session::changeset_size() const noexcept {
    return (impl_ != nullptr && impl_->session != nullptr)
               ? sqlite3session_changeset_size(impl_->session)
               : 0;
}

bool Session::set_object_config(SessionObjectConfig op, bool enable) {
    ensure_active();
    int val = enable ? 1 : 0;
    throw_on_error(sqlite3session_object_config(impl_->session,
                                                static_cast<int>(op), &val),
                   impl_->db_handle);
    return val != 0;
}

bool Session::get_object_config(SessionObjectConfig op) const {
    ensure_active();
    int val = -1;
    throw_on_error(sqlite3session_object_config(impl_->session,
                                                static_cast<int>(op), &val),
                   impl_->db_handle);
    return val != 0;
}

void Session::set_object_config(int op, void* arg) {
    ensure_active();
    throw_on_error(sqlite3session_object_config(impl_->session, op, arg),
                   impl_->db_handle);
}

void Session::config(SessionConfig op, void* arg) {
    config(static_cast<int>(op), arg);
}

void Session::config(int op, void* arg) {
    throw_on_error(sqlite3session_config(op, arg),
                   "sqlite3session_config failed");
}

int Session::set_stream_chunk_size(int bytes) {
    int sz = bytes;
    throw_on_error(sqlite3session_config(SQLITE_SESSION_CONFIG_STRMSIZE, &sz),
                   "sqlite3session_config(STRMSIZE) failed");
    return sz;
}

int Session::stream_chunk_size() {
    int sz = 0;
    throw_on_error(sqlite3session_config(SQLITE_SESSION_CONFIG_STRMSIZE, &sz),
                   "sqlite3session_config(STRMSIZE) failed");
    return sz;
}

} // namespace sqlitex

#endif // SQLITEX_HAS_SESSION
