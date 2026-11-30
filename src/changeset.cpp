#include "sqlitex/changeset.h"
#include "sqlitex/changeset_iterator.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"

#include "policy_internal.h"

#include <sqlite3.h>

#include <cstring>
#include <exception>
#include <string>
#include <utility>

#ifdef SQLITEX_HAS_SESSION

namespace sqlitex {

// ============================================================================
// Changeset — construction / destruction
// ============================================================================

Changeset::Changeset(void* data, int size) noexcept : data_(data), size_(size) {
}

Changeset Changeset::copy_from(std::span<const std::byte> data) {
    int const sz = static_cast<int>(data.size());
    void* buf = sqlite3_malloc64(static_cast<sqlite3_uint64>(data.size()));
    if (!buf && !data.empty()) {
        throw std::bad_alloc();
    }
    if (buf != nullptr && !data.empty()) {
        std::memcpy(buf, data.data(), data.size());
    }
    return {buf, sz};
}

Changeset::Changeset(Changeset&& other) noexcept
    : data_(std::exchange(other.data_, nullptr)),
      size_(std::exchange(other.size_, 0)) {
}

Changeset& Changeset::operator=(Changeset&& other) noexcept {
    if (this != &other) {
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

// ============================================================================
// Changeset — operations
// ============================================================================

ChangesetIterator Changeset::changes(ChangesetStartFlags flags) const {
    sqlite3_changeset_iter* iter = nullptr;

    int rc = sqlite3changeset_start_v2(&iter, size_, data_.get(), flags.raw());
    throw_on_error(rc, "sqlite3changeset_start_v2 failed");

    return ChangesetIterator(iter);
}

Changeset Changeset::concat(const Changeset& other) const {
    void* out = nullptr;
    int n_out = 0;

    int rc = sqlite3changeset_concat(size_, data_.get(), other.size_,
                                     other.data_.get(), &n_out, &out);
    throw_on_error(rc, "sqlite3changeset_concat failed");

    return {out, n_out};
}

Changeset Changeset::invert() const {
    void* out = nullptr;
    int n_out = 0;

    int rc = sqlite3changeset_invert(size_, data_.get(), &n_out, &out);
    throw_on_error(rc, "sqlite3changeset_invert failed");

    return {out, n_out};
}

// ============================================================================
// Changeset — apply helpers (C callback shims)
// ============================================================================

namespace {

using ConflictHandler =
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>;
using TableFilter = std::function<bool(std::string_view)>;
using ChangeFilter = std::function<bool(const ChangesetIterator&)>;

// Combined context for apply_v2: xFilter and xConflict share the same pCtx.
struct ApplyCtxV2 {
    ConflictHandler* conflict{};
    TableFilter* table_filter{};
    std::exception_ptr pending_exc{};
};

int map_action(ChangesetAction action) noexcept {
    switch (action) {
    case ChangesetAction::Omit:
        return SQLITE_CHANGESET_OMIT;
    case ChangesetAction::Replace:
        return SQLITE_CHANGESET_REPLACE;
    case ChangesetAction::Abort:
        return SQLITE_CHANGESET_ABORT;
    }
    return SQLITE_CHANGESET_OMIT;
}

int conflict_shim_v2(void* ctx, int eConflict,
                     sqlite3_changeset_iter* pIter) noexcept {
    auto* ac = static_cast<ApplyCtxV2*>(ctx);
    if (ac->pending_exc) {
        return SQLITE_CHANGESET_ABORT;
    }
    try {
        ChangesetIterator iter = ChangesetIterator::borrow(pIter);
        return map_action(
            (*ac->conflict)(static_cast<ConflictType>(eConflict), iter));
    } catch (...) {
        ac->pending_exc = std::current_exception();
        return SQLITE_CHANGESET_ABORT;
    }
}

int table_filter_shim_v2(void* ctx, const char* tbl_name) noexcept {
    auto* ac = static_cast<ApplyCtxV2*>(ctx);
    if (ac->pending_exc) {
        return 0;
    }
    if (!ac->table_filter || !(*ac->table_filter)) {
        return 1;
    }
    try {
        return (*ac->table_filter)(std::string_view(tbl_name ? tbl_name : ""))
                   ? 1
                   : 0;
    } catch (...) {
        if (!ac->pending_exc) {
            ac->pending_exc = std::current_exception();
        }
        return 0;
    }
}

// Combined context for apply_v3: per-change xFilter and xConflict share pCtx.
struct ApplyCtxV3 {
    ConflictHandler* conflict{};
    ChangeFilter* change_filter{};
    std::exception_ptr pending_exc{};
};

int change_filter_shim_v3(void* ctx, sqlite3_changeset_iter* pIter) noexcept {
    auto* ac = static_cast<ApplyCtxV3*>(ctx);
    if (ac->pending_exc) {
        return 0;
    }
    if (!ac->change_filter || !(*ac->change_filter)) {
        return 1;
    }
    try {
        ChangesetIterator iter = ChangesetIterator::borrow(pIter);
        return (*ac->change_filter)(iter) ? 1 : 0;
    } catch (...) {
        if (!ac->pending_exc) {
            ac->pending_exc = std::current_exception();
        }
        return 0;
    }
}

int conflict_shim_v3(void* ctx, int eConflict,
                     sqlite3_changeset_iter* pIter) noexcept {
    auto* ac = static_cast<ApplyCtxV3*>(ctx);
    if (ac->pending_exc) {
        return SQLITE_CHANGESET_ABORT;
    }
    try {
        ChangesetIterator iter = ChangesetIterator::borrow(pIter);
        return map_action(
            (*ac->conflict)(static_cast<ConflictType>(eConflict), iter));
    } catch (...) {
        ac->pending_exc = std::current_exception();
        return SQLITE_CHANGESET_ABORT;
    }
}

// ============================================================================
// Streaming apply helpers
// ============================================================================

// Context for streaming apply_v2: wraps input callback, conflict handler,
// and optional table filter.
struct ApplyStrmCtxV2 {
    StreamInputFunc* input{};
    ConflictHandler* conflict{};
    TableFilter* table_filter{};
    std::exception_ptr pending_exc{};
};

int strm_input_shim_v2(void* ctx, void* data, int* pn) noexcept {
    auto* ac = static_cast<ApplyStrmCtxV2*>(ctx);
    if (ac->pending_exc) {
        return SQLITE_ABORT;
    }
    return detail::stream_input_shim(ac->input, data, pn);
}

int strm_table_filter_shim(void* ctx, const char* tbl_name) noexcept {
    auto* ac = static_cast<ApplyStrmCtxV2*>(ctx);
    if (ac->pending_exc) {
        return 0;
    }
    if (!ac->table_filter || !(*ac->table_filter)) {
        return 1;
    }
    try {
        return (*ac->table_filter)(std::string_view(tbl_name ? tbl_name : ""))
                   ? 1
                   : 0;
    } catch (...) {
        if (!ac->pending_exc) {
            ac->pending_exc = std::current_exception();
        }
        return 0;
    }
}

int strm_conflict_shim(void* ctx, int eConflict,
                       sqlite3_changeset_iter* pIter) noexcept {
    auto* ac = static_cast<ApplyStrmCtxV2*>(ctx);
    if (ac->pending_exc) {
        return SQLITE_CHANGESET_ABORT;
    }
    try {
        ChangesetIterator iter = ChangesetIterator::borrow(pIter);
        return map_action(
            (*ac->conflict)(static_cast<ConflictType>(eConflict), iter));
    } catch (...) {
        ac->pending_exc = std::current_exception();
        return SQLITE_CHANGESET_ABORT;
    }
}

struct ApplyStrmCtxV3 {
    StreamInputFunc* input{};
    ConflictHandler* conflict{};
    ChangeFilter* change_filter{};
    std::exception_ptr pending_exc{};
};

int strm_input_shim_v3(void* ctx, void* data, int* pn) noexcept {
    auto* ac = static_cast<ApplyStrmCtxV3*>(ctx);
    if (ac->pending_exc) {
        return SQLITE_ABORT;
    }
    return detail::stream_input_shim(ac->input, data, pn);
}

int strm_change_filter_shim_v3(void* ctx,
                               sqlite3_changeset_iter* pIter) noexcept {
    auto* ac = static_cast<ApplyStrmCtxV3*>(ctx);
    if (ac->pending_exc) {
        return 0;
    }
    if (!ac->change_filter || !(*ac->change_filter)) {
        return 1;
    }
    try {
        ChangesetIterator iter = ChangesetIterator::borrow(pIter);
        return (*ac->change_filter)(iter) ? 1 : 0;
    } catch (...) {
        if (!ac->pending_exc) {
            ac->pending_exc = std::current_exception();
        }
        return 0;
    }
}

int strm_conflict_shim_v3(void* ctx, int eConflict,
                          sqlite3_changeset_iter* pIter) noexcept {
    auto* ac = static_cast<ApplyStrmCtxV3*>(ctx);
    if (ac->pending_exc) {
        return SQLITE_CHANGESET_ABORT;
    }
    try {
        ChangesetIterator iter = ChangesetIterator::borrow(pIter);
        return map_action(
            (*ac->conflict)(static_cast<ConflictType>(eConflict), iter));
    } catch (...) {
        ac->pending_exc = std::current_exception();
        return SQLITE_CHANGESET_ABORT;
    }
}

/// Wrapper-controlled savepoint used whenever a filter callback is installed
/// and `ApplyFlag::NoSavepoint` is NOT set. SQLite's `xFilter` can only return
/// 0 (skip) rather than abort, so without an outer savepoint a throwing filter
/// would leave earlier tables/changes committed.
class ApplySavepointGuard {
    public:
    ApplySavepointGuard(sqlite3* db, bool enabled) : db_(db) {
        if (enabled && db_ != nullptr) {
            int const rc =
                sqlite3_exec(db_, "SAVEPOINT \"__sqlitex_changeset_apply\"",
                             nullptr, nullptr, nullptr);
            if (rc == SQLITE_OK) {
                active_ = true;
            } else {
                start_rc_ = rc;
            }
        }
    }

    ~ApplySavepointGuard() {
        rollback();
    }

    ApplySavepointGuard(const ApplySavepointGuard&) = delete;
    ApplySavepointGuard& operator=(const ApplySavepointGuard&) = delete;

    [[nodiscard]] int start_rc() const noexcept {
        return start_rc_;
    }

    int release() noexcept {
        if (!active_) {
            return SQLITE_OK;
        }
        active_ = false;
        return sqlite3_exec(db_, "RELEASE \"__sqlitex_changeset_apply\"",
                            nullptr, nullptr, nullptr);
    }

    void rollback() noexcept {
        if (!active_) {
            return;
        }
        active_ = false;
        (void)sqlite3_exec(db_,
                           "ROLLBACK TO \"__sqlitex_changeset_apply\";"
                           "RELEASE \"__sqlitex_changeset_apply\";",
                           nullptr, nullptr, nullptr);
    }

    private:
    sqlite3* db_ = nullptr;
    bool active_ = false;
    int start_rc_ = SQLITE_OK;
};

struct RebaseGuard {
    void* ptr = nullptr;
    ~RebaseGuard() {
        if (ptr != nullptr) {
            sqlite3_free(ptr);
        }
    }
};

void copy_rebase_buffer(std::vector<std::byte>* out, void* data, int n) {
    if (out == nullptr) {
        return;
    }
    if (data != nullptr && n > 0) {
        const auto* bytes = static_cast<const std::byte*>(data);
        out->assign(bytes, bytes + n);
    } else {
        out->clear();
    }
}

std::string format_apply_error(const char* op_name, int rc, Database& db) {
    auto db_msg = db.errmsg();
    if (!db_msg.empty() && db_msg != "not an error") {
        return std::string(op_name) + ": " + std::string(db_msg);
    }
    const char* errstr = sqlite3_errstr(rc);
    return std::string(op_name) + ": " + (errstr ? errstr : "unknown error");
}

void apply_v2_impl(Database& db, const void* data, int size,
                   ConflictHandler conflict_handler, ApplyFlags flags,
                   std::vector<std::byte>* rebase_out, TableFilter table_filter,
                   const char* op_name) {
    TableFilter tf = table_filter ? std::move(table_filter) : nullptr;
    ApplyCtxV2 ctx{&conflict_handler, tf ? &tf : nullptr, {}};
    RebaseGuard rebase{};
    int n_rebase = 0;

    detail::AuthSink sink(db.handle(), true);
    ApplySavepointGuard sp(db.handle(),
                           tf && !flags.contains(ApplyFlag::NoSavepoint));
    if (sp.start_rc() != SQLITE_OK) {
        sink.check(sp.start_rc());
        throw ChangesetApplyError(
            map_extended_error_code(sp.start_rc()),
            format_apply_error(op_name, sp.start_rc(), db));
    }

    int rc = sqlite3changeset_apply_v2(
        db.handle(), size, const_cast<void*>(data),
        tf ? table_filter_shim_v2 : nullptr, conflict_shim_v2, &ctx,
        rebase_out ? &rebase.ptr : nullptr, rebase_out ? &n_rebase : nullptr,
        flags.raw());

    if (ctx.pending_exc) {
        sp.rollback();
        std::rethrow_exception(ctx.pending_exc);
    }
    if (rc != SQLITE_OK) {
        sp.rollback();
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    rc = sp.release();
    if (rc != SQLITE_OK) {
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    copy_rebase_buffer(rebase_out, rebase.ptr, n_rebase);
}

void apply_v3_impl(Database& db, const void* data, int size,
                   ConflictHandler conflict_handler,
                   ChangeFilter per_change_filter, ApplyFlags flags,
                   std::vector<std::byte>* rebase_out, const char* op_name) {
    ChangeFilter cf =
        per_change_filter ? std::move(per_change_filter) : nullptr;
    ApplyCtxV3 ctx{&conflict_handler, cf ? &cf : nullptr, {}};
    RebaseGuard rebase{};
    int n_rebase = 0;

    detail::AuthSink sink(db.handle(), true);
    ApplySavepointGuard sp(db.handle(),
                           cf && !flags.contains(ApplyFlag::NoSavepoint));
    if (sp.start_rc() != SQLITE_OK) {
        sink.check(sp.start_rc());
        throw ChangesetApplyError(
            map_extended_error_code(sp.start_rc()),
            format_apply_error(op_name, sp.start_rc(), db));
    }

    int rc = sqlite3changeset_apply_v3(
        db.handle(), size, const_cast<void*>(data),
        cf ? change_filter_shim_v3 : nullptr, conflict_shim_v3, &ctx,
        rebase_out ? &rebase.ptr : nullptr, rebase_out ? &n_rebase : nullptr,
        flags.raw());

    if (ctx.pending_exc) {
        sp.rollback();
        std::rethrow_exception(ctx.pending_exc);
    }
    if (rc != SQLITE_OK) {
        sp.rollback();
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    rc = sp.release();
    if (rc != SQLITE_OK) {
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    copy_rebase_buffer(rebase_out, rebase.ptr, n_rebase);
}

void apply_v2_stream_impl(Database& db, StreamInputFunc input,
                          ConflictHandler conflict_handler, ApplyFlags flags,
                          std::vector<std::byte>* rebase_out,
                          TableFilter table_filter, const char* op_name) {
    TableFilter tf = table_filter ? std::move(table_filter) : nullptr;
    ApplyStrmCtxV2 ctx{&input, &conflict_handler, tf ? &tf : nullptr, {}};
    RebaseGuard rebase{};
    int n_rebase = 0;

    detail::AuthSink sink(db.handle(), true);
    ApplySavepointGuard sp(db.handle(),
                           tf && !flags.contains(ApplyFlag::NoSavepoint));
    if (sp.start_rc() != SQLITE_OK) {
        sink.check(sp.start_rc());
        throw ChangesetApplyError(
            map_extended_error_code(sp.start_rc()),
            format_apply_error(op_name, sp.start_rc(), db));
    }

    int rc = sqlite3changeset_apply_v2_strm(
        db.handle(), strm_input_shim_v2, &ctx,
        tf ? strm_table_filter_shim : nullptr, strm_conflict_shim, &ctx,
        rebase_out ? &rebase.ptr : nullptr, rebase_out ? &n_rebase : nullptr,
        flags.raw());

    if (ctx.pending_exc) {
        sp.rollback();
        std::rethrow_exception(ctx.pending_exc);
    }
    if (rc != SQLITE_OK) {
        sp.rollback();
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    rc = sp.release();
    if (rc != SQLITE_OK) {
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    copy_rebase_buffer(rebase_out, rebase.ptr, n_rebase);
}

void apply_v3_stream_impl(Database& db, StreamInputFunc input,
                          ConflictHandler conflict_handler,
                          ChangeFilter per_change_filter, ApplyFlags flags,
                          std::vector<std::byte>* rebase_out,
                          const char* op_name) {
    ChangeFilter cf =
        per_change_filter ? std::move(per_change_filter) : nullptr;
    ApplyStrmCtxV3 ctx{&input, &conflict_handler, cf ? &cf : nullptr, {}};
    RebaseGuard rebase{};
    int n_rebase = 0;

    detail::AuthSink sink(db.handle(), true);
    ApplySavepointGuard sp(db.handle(),
                           cf && !flags.contains(ApplyFlag::NoSavepoint));
    if (sp.start_rc() != SQLITE_OK) {
        sink.check(sp.start_rc());
        throw ChangesetApplyError(
            map_extended_error_code(sp.start_rc()),
            format_apply_error(op_name, sp.start_rc(), db));
    }

    int rc = sqlite3changeset_apply_v3_strm(
        db.handle(), strm_input_shim_v3, &ctx,
        cf ? strm_change_filter_shim_v3 : nullptr, strm_conflict_shim_v3, &ctx,
        rebase_out ? &rebase.ptr : nullptr, rebase_out ? &n_rebase : nullptr,
        flags.raw());

    if (ctx.pending_exc) {
        sp.rollback();
        std::rethrow_exception(ctx.pending_exc);
    }
    if (rc != SQLITE_OK) {
        sp.rollback();
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    rc = sp.release();
    if (rc != SQLITE_OK) {
        sink.check(rc);
        throw ChangesetApplyError(map_extended_error_code(rc),
                                  format_apply_error(op_name, rc, db));
    }
    copy_rebase_buffer(rebase_out, rebase.ptr, n_rebase);
}

} // anonymous namespace

// ============================================================================
// Changeset — apply
// ============================================================================

void Changeset::apply(
    Database& db,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(std::string_view)> table_filter) const {
    apply_v2_impl(db, data_.get(), size_, std::move(conflict_handler), {},
                  nullptr, std::move(table_filter), "changeset apply failed");
}

void Changeset::apply_v2(
    Database& db,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    ApplyFlags flags, std::vector<std::byte>* rebase_out,
    std::function<bool(std::string_view)> table_filter) const {
    apply_v2_impl(db, data_.get(), size_, std::move(conflict_handler), flags,
                  rebase_out, std::move(table_filter),
                  "changeset apply_v2 failed");
}

void Changeset::apply_v3(
    Database& db,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(const ChangesetIterator&)> per_change_filter,
    ApplyFlags flags, std::vector<std::byte>* rebase_out) const {
    apply_v3_impl(db, data_.get(), size_, std::move(conflict_handler),
                  std::move(per_change_filter), flags, rebase_out,
                  "changeset apply_v3 failed");
}

// ============================================================================
// Changeset — streaming apply
// ============================================================================

void Changeset::apply_stream(
    Database& db, StreamInputFunc input,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(std::string_view)> table_filter) {
    apply_v2_stream_impl(db, std::move(input), std::move(conflict_handler), {},
                         nullptr, std::move(table_filter),
                         "changeset apply_stream failed");
}

void Changeset::apply_v2_stream(
    Database& db, StreamInputFunc input,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    ApplyFlags flags, std::vector<std::byte>* rebase_out,
    std::function<bool(std::string_view)> table_filter) {
    apply_v2_stream_impl(db, std::move(input), std::move(conflict_handler),
                         flags, rebase_out, std::move(table_filter),
                         "changeset apply_v2_stream failed");
}

void Changeset::apply_v3_stream(
    Database& db, StreamInputFunc input,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(const ChangesetIterator&)> per_change_filter,
    ApplyFlags flags, std::vector<std::byte>* rebase_out) {
    apply_v3_stream_impl(db, std::move(input), std::move(conflict_handler),
                         std::move(per_change_filter), flags, rebase_out,
                         "changeset apply_v3_stream failed");
}

// ============================================================================
// Changeset — streaming concat / invert
// ============================================================================

void Changeset::concat_stream(StreamInputFunc input_a, StreamInputFunc input_b,
                              StreamOutputFunc output) {
    void* ctx_a = static_cast<void*>(&input_a);
    void* ctx_b = static_cast<void*>(&input_b);
    void* ctx_out = static_cast<void*>(&output);

    int rc = sqlite3changeset_concat_strm(detail::stream_input_shim, ctx_a,
                                          detail::stream_input_shim, ctx_b,
                                          detail::stream_output_shim, ctx_out);
    throw_on_error(rc, "sqlite3changeset_concat_strm failed");
}

void Changeset::invert_stream(StreamInputFunc input, StreamOutputFunc output) {
    void* ctx_in = static_cast<void*>(&input);
    void* ctx_out = static_cast<void*>(&output);

    int rc = sqlite3changeset_invert_strm(detail::stream_input_shim, ctx_in,
                                          detail::stream_output_shim, ctx_out);
    throw_on_error(rc, "sqlite3changeset_invert_strm failed");
}

// ============================================================================
// Patchset
// ============================================================================

Patchset::Patchset(void* data, int size) noexcept : data_(data), size_(size) {
}

Patchset Patchset::copy_from(std::span<const std::byte> data) {
    int const sz = static_cast<int>(data.size());
    void* buf = sqlite3_malloc64(static_cast<sqlite3_uint64>(data.size()));
    if (!buf && !data.empty()) {
        throw std::bad_alloc();
    }
    if (buf != nullptr && !data.empty()) {
        std::memcpy(buf, data.data(), data.size());
    }
    return {buf, sz};
}

Patchset::Patchset(Patchset&& other) noexcept
    : data_(std::exchange(other.data_, nullptr)),
      size_(std::exchange(other.size_, 0)) {
}

Patchset& Patchset::operator=(Patchset&& other) noexcept {
    if (this != &other) {
        data_ = std::exchange(other.data_, nullptr);
        size_ = std::exchange(other.size_, 0);
    }
    return *this;
}

ChangesetIterator Patchset::changes(ChangesetStartFlags flags) const {
    sqlite3_changeset_iter* iter = nullptr;

    int rc = sqlite3changeset_start_v2(&iter, size_, data_.get(), flags.raw());
    throw_on_error(rc, "sqlite3changeset_start_v2 failed");

    return ChangesetIterator(iter);
}

Patchset Patchset::concat(const Patchset& other) const {
    void* out = nullptr;
    int n_out = 0;

    int const rc = sqlite3changeset_concat(size_, data_.get(), other.size_,
                                           other.data_.get(), &n_out, &out);
    throw_on_error(rc, "sqlite3changeset_concat failed");

    return {out, n_out};
}

void Patchset::apply(
    Database& db,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(std::string_view)> table_filter) const {
    apply_v2_impl(db, data_.get(), size_, std::move(conflict_handler), {},
                  nullptr, std::move(table_filter), "patchset apply failed");
}

void Patchset::apply_v2(
    Database& db,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    ApplyFlags flags, std::vector<std::byte>* rebase_out,
    std::function<bool(std::string_view)> table_filter) const {
    apply_v2_impl(db, data_.get(), size_, std::move(conflict_handler), flags,
                  rebase_out, std::move(table_filter),
                  "patchset apply_v2 failed");
}

void Patchset::apply_v3(
    Database& db,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(const ChangesetIterator&)> per_change_filter,
    ApplyFlags flags, std::vector<std::byte>* rebase_out) const {
    apply_v3_impl(db, data_.get(), size_, std::move(conflict_handler),
                  std::move(per_change_filter), flags, rebase_out,
                  "patchset apply_v3 failed");
}

void Patchset::apply_stream(
    Database& db, StreamInputFunc input,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(std::string_view)> table_filter) {
    apply_v2_stream_impl(db, std::move(input), std::move(conflict_handler), {},
                         nullptr, std::move(table_filter),
                         "patchset apply_stream failed");
}

void Patchset::apply_v2_stream(
    Database& db, StreamInputFunc input,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    ApplyFlags flags, std::vector<std::byte>* rebase_out,
    std::function<bool(std::string_view)> table_filter) {
    apply_v2_stream_impl(db, std::move(input), std::move(conflict_handler),
                         flags, rebase_out, std::move(table_filter),
                         "patchset apply_v2_stream failed");
}

void Patchset::apply_v3_stream(
    Database& db, StreamInputFunc input,
    std::function<ChangesetAction(ConflictType, const ChangesetIterator&)>
        conflict_handler,
    std::function<bool(const ChangesetIterator&)> per_change_filter,
    ApplyFlags flags, std::vector<std::byte>* rebase_out) {
    apply_v3_stream_impl(db, std::move(input), std::move(conflict_handler),
                         std::move(per_change_filter), flags, rebase_out,
                         "patchset apply_v3_stream failed");
}

} // namespace sqlitex

#endif // SQLITEX_HAS_SESSION
