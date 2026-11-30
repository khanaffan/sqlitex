#include "sqlitex/virtual_table.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"
#include "sqlitex/function.h"

#include "db_internal.h"

#include <sqlite3.h>

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace sqlitex {

// ============================================================================
// IndexInfo implementation
// ============================================================================

void IndexInfo::set_idx_str(const char* str) {
    if (info_->needToFreeIdxStr && info_->idxStr != nullptr) {
        sqlite3_free(info_->idxStr);
    }
    if (str == nullptr) {
        info_->idxStr = nullptr;
        info_->needToFreeIdxStr = 0;
        return;
    }
    info_->idxStr = sqlite3_mprintf("%s", str);
    info_->needToFreeIdxStr = 1;
}

void IndexInfo::set_idx_str(std::string_view str) {
    if (info_->needToFreeIdxStr && info_->idxStr != nullptr) {
        sqlite3_free(info_->idxStr);
    }
    info_->idxStr = sqlite3_mprintf("%.*s", static_cast<int>(str.size()),
                                    str.empty() ? "" : str.data());
    info_->needToFreeIdxStr = 1;
}

int IndexInfo::num_constraints() const noexcept {
    return info_->nConstraint;
}

IndexInfo::Constraint IndexInfo::constraint(int i) const noexcept {
    auto& c = info_->aConstraint[i];
    return {c.iColumn, static_cast<Op>(c.op), c.usable != 0};
}

int IndexInfo::num_order_by() const noexcept {
    return info_->nOrderBy;
}

IndexInfo::OrderBy IndexInfo::order_by(int i) const noexcept {
    auto& o = info_->aOrderBy[i];
    return {o.iColumn, o.desc != 0};
}

bool IndexInfo::col_used(int column) const noexcept {
    if (column < 0) {
        return false;
    }
    int const bit = column >= 63 ? 63 : column;
    return (info_->colUsed & (static_cast<sqlite3_uint64>(1) << bit)) != 0;
}

uint64_t IndexInfo::col_used_mask() const noexcept {
    return static_cast<uint64_t>(info_->colUsed);
}

void IndexInfo::set_omit(int constraint_index, bool omit) {
    info_->aConstraintUsage[constraint_index].omit = omit ? 1 : 0;
}

void IndexInfo::set_argv_index(int constraint_index, int argv_index) {
    info_->aConstraintUsage[constraint_index].argvIndex = argv_index + 1;
}

void IndexInfo::set_idx_num(int num) noexcept {
    info_->idxNum = num;
}

void IndexInfo::set_order_by_consumed(bool consumed) {
    info_->orderByConsumed = consumed ? 1 : 0;
}

void IndexInfo::set_estimated_cost(double cost) {
    info_->estimatedCost = cost;
}

void IndexInfo::set_estimated_rows(int64_t rows) {
    info_->estimatedRows = rows;
}

void IndexInfo::set_idx_flags(IndexScanFlags flags) noexcept {
    info_->idxFlags = flags.raw();
}

std::string_view IndexInfo::collation(int constraint_index) const noexcept {
    const char* name = sqlite3_vtab_collation(info_, constraint_index);
    return name ? std::string_view(name) : std::string_view{};
}

DistinctMode IndexInfo::distinct() const noexcept {
    return static_cast<DistinctMode>(sqlite3_vtab_distinct(info_));
}

bool IndexInfo::set_in(int constraint_index, int handle_mode) noexcept {
    return sqlite3_vtab_in(info_, constraint_index, handle_mode) != 0;
}

std::optional<Value> IndexInfo::rhs_value(int constraint_index) const {
    sqlite3_value* val = nullptr;
    int rc = sqlite3_vtab_rhs_value(info_, constraint_index, &val);
    if (rc == SQLITE_OK && val != nullptr) {
        return Value::from_sqlite3_value(val);
    }
    return std::nullopt;
}

std::optional<ValueRef> IndexInfo::rhs_value_ref(
    int constraint_index) const noexcept {
    sqlite3_value* val = nullptr;
    int rc = sqlite3_vtab_rhs_value(info_, constraint_index, &val);
    if (rc == SQLITE_OK && val != nullptr) {
        return ValueRef(val);
    }
    return std::nullopt;
}

// ============================================================================
// VtabInIterator & Cursor::filter_raw & VirtualTable static helpers
// ============================================================================

VtabInIterator::VtabInIterator(sqlite3_value* in_list) noexcept
    : in_list_(in_list), done_(in_list == nullptr) {
}

bool VtabInIterator::next() {
    if (done_) {
        return false;
    }
    int rc = 0;
    if (!started_) {
        started_ = true;
        rc = sqlite3_vtab_in_first(in_list_, &current_);
    } else {
        rc = sqlite3_vtab_in_next(in_list_, &current_);
    }
    if (rc == SQLITE_OK) {
        return true;
    }
    done_ = true;
    current_ = nullptr;
    if (rc != SQLITE_DONE) {
        throw_sqlite_error(rc, nullptr);
    }
    return false;
}

std::vector<Value> VtabInIterator::collect(sqlite3_value* in_list) {
    std::vector<Value> out;
    VtabInIterator it(in_list);
    while (it.next()) {
        out.push_back(it.current_value());
    }
    return out;
}

int Cursor::filter_raw(int idx_num, const char* idx_str,
                       std::span<const ValueRef> argv) {
    std::vector<Value> owned;
    owned.reserve(argv.size());
    for (const auto& ref : argv) {
        owned.push_back(ref.to_value());
    }
    return filter(idx_num, idx_str, owned);
}

int Cursor::column_raw(FunctionContext& ctx, int i) {
    ctx.set_result(column(i));
    return SQLITE_OK;
}

int VirtualTable::update_raw(std::span<const ValueRef> argv, int64_t* p_rowid) {
    std::vector<Value> owned;
    owned.reserve(argv.size());
    for (const auto& ref : argv) {
        owned.push_back(ref.handle() ? ref.to_value() : Value{});
    }
    return update(owned, p_rowid);
}

void VirtualTable::set_error_message(std::string_view msg) {
    if (raw_vtab_ != nullptr) {
        sqlite3_free(raw_vtab_->zErrMsg);
        raw_vtab_->zErrMsg =
            sqlite3_mprintf("%.*s", static_cast<int>(msg.size()),
                            msg.empty() ? "" : msg.data());
    } else {
        pending_error_msg_.assign(msg);
    }
}

int VirtualTable::declare_vtab(sqlite3* db, std::string_view schema) {
    std::string schema_str(schema);
    return sqlite3_declare_vtab(db, schema_str.c_str());
}

int VirtualTable::vtab_config(sqlite3* db, VtabConfig op, int val) {
    if (op == VtabConfig::ConstraintSupport) {
        return sqlite3_vtab_config(db, static_cast<int>(op), val);
    }
    return sqlite3_vtab_config(db, static_cast<int>(op));
}

ConflictResolution VirtualTable::vtab_on_conflict(sqlite3* db) noexcept {
    return static_cast<ConflictResolution>(sqlite3_vtab_on_conflict(db));
}

// ============================================================================
// ModuleRegistration
// ============================================================================

namespace {

struct ModuleRegState {
    sqlite3* db = nullptr;
    std::string name;
    std::shared_ptr<void> module_ctx;
    std::shared_ptr<detail::DbLifetime> lifetime;
    detail::DbLifetime::Token dep_token = 0;

    void detach_on_db_close() noexcept {
        db = nullptr;
    }

    void unregister_now() noexcept {
        if (lifetime && dep_token != 0) {
            lifetime->unregister(dep_token);
            dep_token = 0;
        }
        if (db != nullptr && !name.empty()) {
            sqlite3_create_module_v2(db, name.c_str(), nullptr, nullptr,
                                     nullptr);
            db = nullptr;
        }
        module_ctx.reset();
    }

    ~ModuleRegState() {
        unregister_now();
    }
};

} // anonymous namespace

ModuleRegistration::ModuleRegistration(std::shared_ptr<void> state) noexcept
    : state_(std::move(state)) {
}

ModuleRegistration::~ModuleRegistration() {
    if (auto s = std::static_pointer_cast<ModuleRegState>(state_)) {
        s->unregister_now();
    }
}

ModuleRegistration::ModuleRegistration(ModuleRegistration&& other) noexcept
    : state_(std::move(other.state_)) {
}

ModuleRegistration& ModuleRegistration::operator=(
    ModuleRegistration&& other) noexcept {
    if (this != &other) {
        if (auto s = std::static_pointer_cast<ModuleRegState>(state_)) {
            s->unregister_now();
        }
        state_ = std::move(other.state_);
    }
    return *this;
}

ModuleRegistration::operator bool() const noexcept {
    auto s = std::static_pointer_cast<ModuleRegState>(state_);
    return s != nullptr && s->db != nullptr;
}

// ============================================================================
// Internal: embedding structs and C shim trampolines
// ============================================================================

namespace detail {

struct VTabAccess {
    static void set_raw(VirtualTable& vt, sqlite3_vtab* raw) noexcept {
        vt.raw_vtab_ = raw;
    }
    static std::string take_pending_error(VirtualTable& vt) noexcept {
        return std::exchange(vt.pending_error_msg_, {});
    }
};

using VtabScalarFunc =
    std::function<void(FunctionContext&, std::span<const ValueRef>)>;

/// VTab embedding: sqlite3_vtab must be the first member (per SQLite ABI).
struct VTabImpl {
    sqlite3_vtab base{};
    std::unique_ptr<VirtualTable> impl{};
    std::map<std::pair<int, std::string>, std::unique_ptr<VtabScalarFunc>>
        owned_overloads{};
};

/// Cursor embedding: sqlite3_vtab_cursor must be the first member.
struct CursorImpl {
    sqlite3_vtab_cursor base{};
    std::unique_ptr<Cursor> impl{};
};

/// Module context stored as pAux / user_data.
struct ModuleCtx {
    sqlite3_module module;
    std::function<std::unique_ptr<VirtualTable>()> factory;
};

// Helpers for extracting C++ objects from C structs.
// Since sqlite3_vtab is the first member of VTabImpl (and similarly
// sqlite3_vtab_cursor for CursorImpl), the pointer values are identical.
// We use reinterpret_cast because there is no inheritance relationship.
static inline VTabImpl* from_vtab(sqlite3_vtab* v) {
    return reinterpret_cast<VTabImpl*>(v);
}
static inline CursorImpl* from_cursor(sqlite3_vtab_cursor* c) {
    return reinterpret_cast<CursorImpl*>(c);
}
static inline ModuleCtx* from_aux(void* p) {
    // pAux is a shared_ptr<ModuleCtx>* — dereference to get the ModuleCtx*
    auto* sp = static_cast<std::shared_ptr<ModuleCtx>*>(p);
    return sp->get();
}

static inline void set_vtab_err(sqlite3_vtab* vtab, const char* msg) noexcept {
    if (vtab != nullptr && msg != nullptr) {
        sqlite3_free(vtab->zErrMsg);
        vtab->zErrMsg = sqlite3_mprintf("%s", msg);
    }
}

} // namespace detail
} // namespace sqlitex

// ============================================================================
// C trampolines for sqlite3_module
// These are plain static functions with internal linkage at file scope,
// outside any C++ namespace.  Placing extern "C" inside a namespace is
// non-conforming per [dcl.link]/4; since SQLite uses function pointers
// (not name lookup), extern "C" linkage is not required.
// ============================================================================

static void vtab_overload_scalar_shim(sqlite3_context* ctx, int argc,
                                      sqlite3_value** argv) {
    auto* fn =
        static_cast<sqlitex::detail::VtabScalarFunc*>(sqlite3_user_data(ctx));
    try {
        sqlitex::FunctionContext fctx(ctx);
        std::vector<sqlitex::ValueRef> args;
        args.reserve(argc > 0 ? static_cast<std::size_t>(argc) : 0);
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
        (*fn)(fctx, args);
    } catch (const sqlitex::Error& e) {
        sqlite3_result_error(ctx, e.what(), -1);
        sqlite3_result_error_code(ctx, e.extended_code());
    } catch (const std::exception& e) {
        sqlite3_result_error(ctx, e.what(), -1);
    } catch (...) {
        sqlite3_result_error(ctx, "unknown C++ exception in vtab function", -1);
    }
}

static int xCreate_shim(sqlite3* db, void* pAux, int argc,
                        const char* const* argv, sqlite3_vtab** pp_vtab,
                        char** pzErr) {
    try {
        auto* mod = sqlitex::detail::from_aux(pAux);
        auto impl = mod->factory();
        if (!impl) {
            if (pzErr != nullptr) {
                *pzErr = sqlite3_mprintf("factory returned null");
            }
            return SQLITE_ERROR;
        }

        std::vector<std::string_view> arg_views;
        arg_views.reserve(argc > 0 ? static_cast<std::size_t>(argc) : 0);
        for (int i = 0; i < argc; ++i) {
            arg_views.emplace_back(argv[i] ? argv[i] : "");
        }

        int rc = impl->create(db, arg_views);
        if (rc != SQLITE_OK) {
            auto err = sqlitex::detail::VTabAccess::take_pending_error(*impl);
            if (!err.empty() && pzErr != nullptr) {
                *pzErr = sqlite3_mprintf("%s", err.c_str());
            }
            return rc;
        }

        auto vtab = std::make_unique<sqlitex::detail::VTabImpl>();
        sqlitex::detail::VTabAccess::set_raw(*impl, &vtab->base);
        vtab->impl = std::move(impl);
        *pp_vtab = &vtab->base;
        vtab.release(); // ownership → SQLite (freed in xDisconnect/xDestroy)
        return SQLITE_OK;
    } catch (const sqlitex::Error& e) {
        if (pzErr != nullptr) {
            *pzErr = sqlite3_mprintf("%s", e.what());
        }
        return e.extended_code();
    } catch (const std::exception& e) {
        if (pzErr != nullptr) {
            *pzErr = sqlite3_mprintf("%s", e.what());
        }
        return SQLITE_ERROR;
    } catch (...) {
        if (pzErr != nullptr) {
            *pzErr = sqlite3_mprintf("unknown C++ exception in xCreate");
        }
        return SQLITE_ERROR;
    }
}

static int xConnect_shim(sqlite3* db, void* pAux, int argc,
                         const char* const* argv, sqlite3_vtab** pp_vtab,
                         char** pzErr) {
    try {
        auto* mod = sqlitex::detail::from_aux(pAux);
        auto impl = mod->factory();
        if (!impl) {
            if (pzErr != nullptr) {
                *pzErr = sqlite3_mprintf("factory returned null");
            }
            return SQLITE_ERROR;
        }

        std::vector<std::string_view> arg_views;
        arg_views.reserve(argc > 0 ? static_cast<std::size_t>(argc) : 0);
        for (int i = 0; i < argc; ++i) {
            arg_views.emplace_back(argv[i] ? argv[i] : "");
        }

        int rc = impl->connect(db, arg_views);
        if (rc != SQLITE_OK) {
            auto err = sqlitex::detail::VTabAccess::take_pending_error(*impl);
            if (!err.empty() && pzErr != nullptr) {
                *pzErr = sqlite3_mprintf("%s", err.c_str());
            }
            return rc;
        }

        auto vtab = std::make_unique<sqlitex::detail::VTabImpl>();
        sqlitex::detail::VTabAccess::set_raw(*impl, &vtab->base);
        vtab->impl = std::move(impl);
        *pp_vtab = &vtab->base;
        vtab.release();
        return SQLITE_OK;
    } catch (const sqlitex::Error& e) {
        if (pzErr != nullptr) {
            *pzErr = sqlite3_mprintf("%s", e.what());
        }
        return e.extended_code();
    } catch (const std::exception& e) {
        if (pzErr != nullptr) {
            *pzErr = sqlite3_mprintf("%s", e.what());
        }
        return SQLITE_ERROR;
    } catch (...) {
        if (pzErr != nullptr) {
            *pzErr = sqlite3_mprintf("unknown C++ exception in xConnect");
        }
        return SQLITE_ERROR;
    }
}

static int xBestIndex_shim(sqlite3_vtab* vtab, sqlite3_index_info* idx) {
    try {
        sqlitex::IndexInfo info(idx);
        return sqlitex::detail::from_vtab(vtab)->impl->best_index(info);
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(vtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xDisconnect_shim(sqlite3_vtab* vtab) {
    try {
        auto* v = sqlitex::detail::from_vtab(vtab);
        int rc = v->impl->disconnect();
        sqlitex::detail::VTabAccess::set_raw(*v->impl, nullptr);
        v->impl.reset();
        delete v; // allocated in xCreate_shim / xConnect_shim
        return rc;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xDestroy_shim(sqlite3_vtab* vtab) {
    try {
        auto* v = sqlitex::detail::from_vtab(vtab);
        int rc = v->impl->destroy();
        // Per SQLite's sqlite3VtabCallDestroy(), xDestroy is called INSTEAD of
        // xDisconnect; SQLite clears pVtab only when xDestroy returns
        // SQLITE_OK. Free VTabImpl when rc == SQLITE_OK so it never leaks; on
        // error SQLite retains pVtab and invokes xDisconnect later.
        if (rc == SQLITE_OK) {
            sqlitex::detail::VTabAccess::set_raw(*v->impl, nullptr);
            v->impl.reset();
            delete v;
        }
        return rc;
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(vtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xOpen_shim(sqlite3_vtab* vtab, sqlite3_vtab_cursor** pp_cursor) {
    try {
        auto cursor = std::make_unique<sqlitex::detail::CursorImpl>();
        int rc = sqlitex::detail::from_vtab(vtab)->impl->open(cursor->impl);
        if (rc != SQLITE_OK) {
            return rc;
        }
        if (!cursor->impl) {
            return SQLITE_ERROR;
        }
        *pp_cursor = &cursor->base;
        cursor.release(); // ownership → SQLite (freed in xClose_shim)
        return SQLITE_OK;
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(vtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xClose_shim(sqlite3_vtab_cursor* cur) {
    try {
        auto* c = sqlitex::detail::from_cursor(cur);
        c->impl.reset();
        delete c;
        return SQLITE_OK;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xFilter_shim(sqlite3_vtab_cursor* cur, int idx_num,
                        const char* idx_str, int argc, sqlite3_value** argv) {
    try {
        std::vector<sqlitex::ValueRef> args;
        args.reserve(argc > 0 ? static_cast<std::size_t>(argc) : 0);
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
        return sqlitex::detail::from_cursor(cur)->impl->filter_raw(
            idx_num, idx_str, args);
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(cur->pVtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xNext_shim(sqlite3_vtab_cursor* cur) {
    try {
        return sqlitex::detail::from_cursor(cur)->impl->next();
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(cur->pVtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xEof_shim(sqlite3_vtab_cursor* cur) {
    try {
        return sqlitex::detail::from_cursor(cur)->impl->eof() ? 1 : 0;
    } catch (...) {
        return 1; // error → act as if end-of-data
    }
}

static int xColumn_shim(sqlite3_vtab_cursor* cur, sqlite3_context* ctx,
                        int col) {
    try {
        sqlitex::FunctionContext fctx(ctx);
        return sqlitex::detail::from_cursor(cur)->impl->column_raw(fctx, col);
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(cur->pVtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xRowid_shim(sqlite3_vtab_cursor* cur, sqlite3_int64* p_rowid) {
    try {
        *p_rowid = sqlitex::detail::from_cursor(cur)->impl->rowid();
        return SQLITE_OK;
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(cur->pVtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(cur->pVtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xUpdate_shim(sqlite3_vtab* vtab, int argc, sqlite3_value** argv,
                        sqlite3_int64* p_rowid) {
    try {
        std::vector<sqlitex::ValueRef> args;
        args.reserve(argc > 0 ? static_cast<std::size_t>(argc) : 0);
        for (int i = 0; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }
        return sqlitex::detail::from_vtab(vtab)->impl->update_raw(
            args, reinterpret_cast<int64_t*>(p_rowid));
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        sqlitex::detail::set_vtab_err(vtab, "unknown C++ exception");
        return SQLITE_ERROR;
    }
}

static int xBegin_shim(sqlite3_vtab* vtab) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->begin_txn();
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xSync_shim(sqlite3_vtab* vtab) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->sync();
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xCommit_shim(sqlite3_vtab* vtab) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->commit_txn();
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xRollback_shim(sqlite3_vtab* vtab) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->rollback_txn();
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xFindFunction_shim(sqlite3_vtab* vtab, int n_arg, const char* z_name,
                              void (**px_func)(sqlite3_context*, int,
                                               sqlite3_value**),
                              void** pp_arg) {
    try {
        auto* v = sqlitex::detail::from_vtab(vtab);
        if (auto res = v->impl->find_function_cpp(
                n_arg, z_name ? std::string_view(z_name) : std::string_view{});
            res && res->func) {
            std::string key_name;
            if (z_name != nullptr) {
                key_name.assign(z_name);
                for (char& ch : key_name) {
                    if (ch >= 'A' && ch <= 'Z') {
                        ch = static_cast<char>(ch - 'A' + 'a');
                    }
                }
            }
            auto& slot =
                v->owned_overloads[std::make_pair(n_arg, std::move(key_name))];
            if (!slot) {
                slot = std::make_unique<sqlitex::detail::VtabScalarFunc>(
                    std::move(res->func));
            } else {
                *slot = std::move(res->func);
            }
            *px_func = &vtab_overload_scalar_shim;
            *pp_arg = slot.get();
            return res->priority;
        }
        return v->impl->find_function(n_arg, z_name, px_func, pp_arg);
    } catch (...) {
        return 0;
    }
}

static int xRename_shim(sqlite3_vtab* vtab, const char* z_new) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->rename(
            z_new ? std::string_view(z_new) : std::string_view{});
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xSavepoint_shim(sqlite3_vtab* vtab, int savepoint) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->savepoint(
            sqlitex::SavepointOp::Begin, savepoint);
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xRelease_shim(sqlite3_vtab* vtab, int savepoint) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->savepoint(
            sqlitex::SavepointOp::Release, savepoint);
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xRollbackTo_shim(sqlite3_vtab* vtab, int savepoint) {
    try {
        return sqlitex::detail::from_vtab(vtab)->impl->savepoint(
            sqlitex::SavepointOp::Rollback, savepoint);
    } catch (const sqlitex::Error& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return e.extended_code();
    } catch (const std::exception& e) {
        sqlitex::detail::set_vtab_err(vtab, e.what());
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

static int xIntegrity_shim(sqlite3_vtab* vtab, const char* z_schema,
                           const char* z_tabname, int flags, char** pz_err) {
    try {
        std::optional<std::string> err_out;
        int rc = sqlitex::detail::from_vtab(vtab)->impl->integrity(
            z_schema ? std::string_view(z_schema) : std::string_view{},
            z_tabname ? std::string_view(z_tabname) : std::string_view{}, flags,
            err_out);
        if (rc == SQLITE_OK && err_out.has_value() && pz_err != nullptr) {
            *pz_err = sqlite3_mprintf("%.*s", static_cast<int>(err_out->size()),
                                      err_out->empty() ? "" : err_out->data());
        }
        return rc;
    } catch (const sqlitex::Error& e) {
        if (pz_err != nullptr) {
            *pz_err = sqlite3_mprintf("%s", e.what());
        }
        return e.extended_code();
    } catch (const std::exception& e) {
        if (pz_err != nullptr) {
            *pz_err = sqlite3_mprintf("%s", e.what());
        }
        return SQLITE_ERROR;
    } catch (...) {
        return SQLITE_ERROR;
    }
}

namespace sqlitex {
namespace detail {

/// Build the sqlite3_module struct with all C shim pointers.
/// Must be kept alive for the lifetime of the module registration.
static sqlite3_module make_module(const ModuleOptions& options) {
    sqlite3_module m = {};
    m.iVersion = options.support_integrity ? 4 : 3;
    m.xCreate = options.eponymous_only ? nullptr : xCreate_shim;
    m.xConnect = xConnect_shim;
    m.xBestIndex = xBestIndex_shim;
    m.xDisconnect = xDisconnect_shim;
    m.xDestroy = options.eponymous_only ? nullptr : xDestroy_shim;
    m.xOpen = xOpen_shim;
    m.xClose = xClose_shim;
    m.xFilter = xFilter_shim;
    m.xNext = xNext_shim;
    m.xEof = xEof_shim;
    m.xColumn = xColumn_shim;
    m.xRowid = xRowid_shim;
    if (!options.read_only) {
        m.xUpdate = xUpdate_shim;
        m.xBegin = xBegin_shim;
        m.xSync = xSync_shim;
        m.xCommit = xCommit_shim;
        m.xRollback = xRollback_shim;
        m.xRename = xRename_shim;
        // xSavepoint / xRelease / xRollbackTo require iVersion >= 2.
        m.xSavepoint = xSavepoint_shim;
        m.xRelease = xRelease_shim;
        m.xRollbackTo = xRollbackTo_shim;
    }
    m.xFindFunction = xFindFunction_shim;
    m.xShadowName = options.shadow_name;
    if (options.support_integrity) {
        m.xIntegrity = xIntegrity_shim;
    }
    return m;
}

} // namespace detail

// ============================================================================
// Database::create_module (implemented here to access detail::ModuleCtx)
// ============================================================================

ModuleRegistration create_module_impl(
    Database& db, std::string_view name,
    std::function<std::unique_ptr<VirtualTable>()> factory,
    ModuleOptions options) {
    sqlite3* raw_db = db.handle();
    auto mod_ctx = std::make_shared<detail::ModuleCtx>();
    mod_ctx->module = detail::make_module(options);
    mod_ctx->factory = std::move(factory);

    // Pass a copy of the shared_ptr to SQLite as pClientData.
    // The xDestroy callback deletes this copy when the module is unregistered.
    auto* client_data = new std::shared_ptr<detail::ModuleCtx>(mod_ctx);

    std::string name_str(name);
    int rc = sqlite3_create_module_v2(
        raw_db, name_str.c_str(), &mod_ctx->module, client_data, [](void* p) {
            delete static_cast<std::shared_ptr<detail::ModuleCtx>*>(p);
        });
    throw_on_error(rc, raw_db);

    auto state = std::make_shared<ModuleRegState>();
    state->db = raw_db;
    state->name = std::move(name_str);
    state->module_ctx = std::move(mod_ctx);
    state->lifetime = detail::DatabaseAccess::lifetime(db);
    if (state->lifetime) {
        std::weak_ptr<ModuleRegState> weak = state;
        state->dep_token = state->lifetime->register_dependent([weak]() {
            if (auto locked = weak.lock()) {
                locked->detach_on_db_close();
            }
        });
    }

    return ModuleRegistration(std::move(state));
}

} // namespace sqlitex
