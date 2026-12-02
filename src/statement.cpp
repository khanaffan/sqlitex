#include "sqlitex/statement.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"
#include "sqlitex/value.h"

#include "policy_internal.h"

#include <sqlite3.h>

#if defined(_WIN32) || defined(__RTP__) || defined(_WRS_KERNEL)
struct iovec {
    void* iov_base;
    std::size_t iov_len;
};
#else
#include <sys/uio.h>
#endif

#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

namespace sqlitex {

// ============================================================================
// Construction / Destruction
// ============================================================================

Statement::Statement(sqlite3_stmt* stmt, Database* db) noexcept
    : stmt_(stmt), db_(db) {
}

Statement::~Statement() {
    if (stmt_ != nullptr) {
        sqlite3_finalize(stmt_);
    }
}

Statement::Statement(Statement&& other) noexcept
    : stmt_(std::exchange(other.stmt_, nullptr)),
      db_(std::exchange(other.db_, nullptr)) {
}

Statement& Statement::operator=(Statement&& other) noexcept {
    if (this != &other) {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
        stmt_ = std::exchange(other.stmt_, nullptr);
        db_ = std::exchange(other.db_, nullptr);
    }
    return *this;
}

// ============================================================================
// Binding
// ============================================================================

Statement& Statement::bind(int index, std::nullptr_t /*unused*/) {
    throw_on_error(sqlite3_bind_null(stmt_, index), db_->handle());
    return *this;
}

Statement& Statement::bind(int index, int32_t value) {
    throw_on_error(sqlite3_bind_int(stmt_, index, value), db_->handle());
    return *this;
}

Statement& Statement::bind(int index, int64_t value) {
    throw_on_error(sqlite3_bind_int64(stmt_, index, value), db_->handle());
    return *this;
}

Statement& Statement::bind(int index, double value) {
    throw_on_error(sqlite3_bind_double(stmt_, index, value), db_->handle());
    return *this;
}

Statement& Statement::bind(int index, std::string_view value) {
    // SQLITE_TRANSIENT tells SQLite to make its own copy
    throw_on_error(
        sqlite3_bind_text(stmt_, index, value.data(),
                          static_cast<int>(value.size()), SQLITE_TRANSIENT),
        db_->handle());
    return *this;
}

Statement& Statement::bind(int index, std::span<const std::byte> blob) {
    throw_on_error(
        sqlite3_bind_blob(stmt_, index, blob.data(),
                          static_cast<int>(blob.size()), SQLITE_TRANSIENT),
        db_->handle());
    return *this;
}

Statement& Statement::bind(int index, const Value& value) {
    switch (value.type()) {
    case Value::Type::Null:
        return bind(index, nullptr);
    case Value::Type::Integer:
        return bind(index, value.get_int());
    case Value::Type::Float:
        return bind(index, value.get_double());
    case Value::Type::Text:
        return bind(index, value.get_text());
    case Value::Type::Blob:
        return bind(index, value.as_bytes());
    }
    return *this;
}

Statement& Statement::bind_zeroblob(int index, int size) {
    throw_on_error(sqlite3_bind_zeroblob(stmt_, index, size), db_->handle());
    return *this;
}

Statement& Statement::bind_zeroblob64(int index, uint64_t size) {
    throw_on_error(sqlite3_bind_zeroblob64(stmt_, index,
                                           static_cast<sqlite3_uint64>(size)),
                   db_->handle());
    return *this;
}

Statement& Statement::bind_static(int index, std::string_view value) {
    throw_on_error(
        sqlite3_bind_text(stmt_, index, value.data(),
                          static_cast<int>(value.size()), SQLITE_STATIC),
        db_->handle());
    return *this;
}

Statement& Statement::bind_static(int index, std::span<const std::byte> blob) {
    throw_on_error(
        sqlite3_bind_blob(stmt_, index, blob.data(),
                          static_cast<int>(blob.size()), SQLITE_STATIC),
        db_->handle());
    return *this;
}

namespace {

sqlite3_destructor_type to_sqlite_destructor(CopyMode mode) noexcept {
    return mode == CopyMode::Static ? SQLITE_STATIC : SQLITE_TRANSIENT;
}

void validate_text64_encoding(TextEncoding encoding) {
    switch (encoding) {
    case TextEncoding::Utf8:
    case TextEncoding::Utf16:
    case TextEncoding::Utf16Le:
    case TextEncoding::Utf16Be:
        return;
    case TextEncoding::Utf16Aligned:
    case TextEncoding::Utf8Zt:
    default:
        throw MisuseError(
            ErrorCode::Misuse,
            "Statement::bind_text64(): encoding must be Utf8, Utf16, Utf16Le, "
            "or Utf16Be");
    }
}

} // anonymous namespace

Statement& Statement::bind_blob64(int index, std::span<const std::byte> blob,
                                  CopyMode mode) {
    throw_on_error(sqlite3_bind_blob64(stmt_, index, blob.data(),
                                       static_cast<sqlite3_uint64>(blob.size()),
                                       to_sqlite_destructor(mode)),
                   db_->handle());
    return *this;
}

Statement& Statement::bind_blob64(int index, std::span<const std::byte> blob,
                                  void (*destructor)(void*)) {
    throw_on_error(
        sqlite3_bind_blob64(stmt_, index, blob.data(),
                            static_cast<sqlite3_uint64>(blob.size()),
                            destructor ? destructor : SQLITE_TRANSIENT),
        db_->handle());
    return *this;
}

Statement& Statement::bind_text64(int index, std::string_view text,
                                  TextEncoding encoding, CopyMode mode) {
    validate_text64_encoding(encoding);
    throw_on_error(sqlite3_bind_text64(stmt_, index, text.data(),
                                       static_cast<sqlite3_uint64>(text.size()),
                                       to_sqlite_destructor(mode),
                                       static_cast<unsigned char>(encoding)),
                   db_->handle());
    return *this;
}

Statement& Statement::bind_text64(int index, std::string_view text,
                                  TextEncoding encoding,
                                  void (*destructor)(void*)) {
    validate_text64_encoding(encoding);
    throw_on_error(
        sqlite3_bind_text64(stmt_, index, text.data(),
                            static_cast<sqlite3_uint64>(text.size()),
                            destructor ? destructor : SQLITE_TRANSIENT,
                            static_cast<unsigned char>(encoding)),
        db_->handle());
    return *this;
}

Statement& Statement::bind_pointer(int index, void* ptr, const char* type_name,
                                   void (*destructor)(void*)) {
    throw_on_error(
        sqlite3_bind_pointer(stmt_, index, ptr, type_name, destructor),
        db_->handle());
    return *this;
}

Statement& Statement::bind_value(int index, const ValueRef& val) {
    throw_on_error(sqlite3_bind_value(stmt_, index, val.handle()),
                   db_->handle());
    return *this;
}

Statement& Statement::bind_value(int index, const ProtectedValue& val) {
    throw_on_error(sqlite3_bind_value(stmt_, index, val.handle()),
                   db_->handle());
    return *this;
}

Statement& Statement::bind_carray(int index, void* data, int count,
                                  CArrayType type, CopyMode mode) {
    return bind_carray(index, data, count, type, to_sqlite_destructor(mode));
}

Statement& Statement::bind_carray(int index, void* data, int count,
                                  CArrayType type, void (*destructor)(void*)) {
    throw_on_error(sqlite3_carray_bind(stmt_, index, data, count,
                                       static_cast<int>(type), destructor),
                   db_->handle());
    return *this;
}

Statement& Statement::bind_carray_v2(int index, void* data, int count,
                                     CArrayType type, void (*destructor)(void*),
                                     void* del_arg) {
    throw_on_error(
        sqlite3_carray_bind_v2(stmt_, index, data, count,
                               static_cast<int>(type), destructor, del_arg),
        db_->handle());
    return *this;
}

Statement& Statement::bind_carray(int index, std::span<const int32_t> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Int32, SQLITE_STATIC);
    }
    return bind_carray(index, const_cast<int32_t*>(values.data()),
                       static_cast<int>(values.size()), CArrayType::Int32,
                       SQLITE_TRANSIENT);
}

Statement& Statement::bind_carray(int index, std::span<const int64_t> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Int64, SQLITE_STATIC);
    }
    return bind_carray(index, const_cast<int64_t*>(values.data()),
                       static_cast<int>(values.size()), CArrayType::Int64,
                       SQLITE_TRANSIENT);
}

Statement& Statement::bind_carray(int index, std::span<const double> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Double,
                           SQLITE_STATIC);
    }
    return bind_carray(index, const_cast<double*>(values.data()),
                       static_cast<int>(values.size()), CArrayType::Double,
                       SQLITE_TRANSIENT);
}

Statement& Statement::bind_carray(int index,
                                  std::span<const std::string> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Text, SQLITE_STATIC);
    }
    std::vector<const char*> ptrs;
    ptrs.reserve(values.size());
    for (const auto& s : values) {
        ptrs.push_back(s.c_str());
    }
    return bind_carray(index, ptrs.data(), static_cast<int>(ptrs.size()),
                       CArrayType::Text, SQLITE_TRANSIENT);
}

Statement& Statement::bind_carray(int index,
                                  std::span<const std::string_view> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Text, SQLITE_STATIC);
    }
    std::vector<std::string> storage;
    storage.reserve(values.size());
    std::vector<const char*> ptrs;
    ptrs.reserve(values.size());
    for (auto sv : values) {
        storage.emplace_back(sv);
        ptrs.push_back(storage.back().c_str());
    }
    return bind_carray(index, ptrs.data(), static_cast<int>(ptrs.size()),
                       CArrayType::Text, SQLITE_TRANSIENT);
}

Statement& Statement::bind_carray(
    int index, std::span<const std::span<const std::byte>> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Blob, SQLITE_STATIC);
    }
    static unsigned char kEmptyBlobSentinel = 0;
    std::vector<iovec> iovs;
    iovs.reserve(values.size());
    for (auto blob : values) {
        iovec entry{};
        entry.iov_base =
            blob.empty()
                ? static_cast<void*>(&kEmptyBlobSentinel)
                : const_cast<void*>(static_cast<const void*>(blob.data()));
        entry.iov_len = blob.size();
        iovs.push_back(entry);
    }
    return bind_carray(index, iovs.data(), static_cast<int>(iovs.size()),
                       CArrayType::Blob, SQLITE_TRANSIENT);
}

Statement& Statement::bind_carray(
    int index, std::span<const std::vector<std::byte>> values) {
    if (values.empty()) {
        return bind_carray(index, nullptr, 0, CArrayType::Blob, SQLITE_STATIC);
    }
    static unsigned char kEmptyBlobSentinel = 0;
    std::vector<iovec> iovs;
    iovs.reserve(values.size());
    for (const auto& blob : values) {
        iovec entry{};
        entry.iov_base =
            blob.empty()
                ? static_cast<void*>(&kEmptyBlobSentinel)
                : const_cast<void*>(static_cast<const void*>(blob.data()));
        entry.iov_len = blob.size();
        iovs.push_back(entry);
    }
    return bind_carray(index, iovs.data(), static_cast<int>(iovs.size()),
                       CArrayType::Blob, SQLITE_TRANSIENT);
}

// ============================================================================
// Execution
// ============================================================================

bool Statement::step() {
    // step may reprepare or compile SQL internally, which is authorized.
    detail::AuthSink sink(sqlite3_db_handle(stmt_));
    int const rc = sqlite3_step(stmt_);
    sink.check(rc);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    throw_on_error(rc, db_->handle());
    return false; // unreachable
}

Expected<bool> Statement::try_step() {
    detail::AuthSink sink(sqlite3_db_handle(stmt_));
    int const rc = sqlite3_step(stmt_);
    if (auto auth_err = sink.check_error(rc)) {
        return std::unexpected(std::move(*auth_err));
    }
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc == SQLITE_DONE) {
        return false;
    }
    return std::unexpected(make_sqlite_error(rc, db_->handle()));
}

bool Statement::execute() {
    return step();
}

Expected<bool> Statement::try_execute() {
    return try_step();
}

void Statement::reset() {
    throw_on_error(sqlite3_reset(stmt_), db_->handle());
}

void Statement::clear_bindings() {
    throw_on_error(sqlite3_clear_bindings(stmt_), db_->handle());
}

// ============================================================================
// Column Access
// ============================================================================

int Statement::column_count() const noexcept {
    return sqlite3_column_count(stmt_);
}

int Statement::data_count() const noexcept {
    return sqlite3_data_count(stmt_);
}

Value::Type Statement::column_type(int index) const noexcept {
    switch (sqlite3_column_type(stmt_, index)) {
    case SQLITE_INTEGER:
        return Value::Type::Integer;
    case SQLITE_FLOAT:
        return Value::Type::Float;
    case SQLITE3_TEXT:
        return Value::Type::Text;
    case SQLITE_BLOB:
        return Value::Type::Blob;
    case SQLITE_NULL:
    default:
        return Value::Type::Null;
    }
}

std::string_view Statement::column_name(int index) const noexcept {
    const char* name = sqlite3_column_name(stmt_, index);
    return name ? std::string_view(name) : std::string_view{};
}

std::string_view Statement::column_decltype(int index) const noexcept {
    const char* dt = sqlite3_column_decltype(stmt_, index);
    return dt ? std::string_view(dt) : std::string_view{};
}

std::string_view Statement::column_database_name(int index) const noexcept {
    const char* name = sqlite3_column_database_name(stmt_, index);
    return name ? std::string_view(name) : std::string_view{};
}

std::string_view Statement::column_table_name(int index) const noexcept {
    const char* name = sqlite3_column_table_name(stmt_, index);
    return name ? std::string_view(name) : std::string_view{};
}

std::string_view Statement::column_origin_name(int index) const noexcept {
    const char* name = sqlite3_column_origin_name(stmt_, index);
    return name ? std::string_view(name) : std::string_view{};
}

ValueRef Statement::column_raw_value(int index) const noexcept {
    return ValueRef(sqlite3_column_value(stmt_, index));
}

Value Statement::column_value(int index) const {
    switch (sqlite3_column_type(stmt_, index)) {
    case SQLITE_INTEGER:
        return Value(static_cast<int64_t>(sqlite3_column_int64(stmt_, index)));
    case SQLITE_FLOAT:
        return Value(sqlite3_column_double(stmt_, index));
    case SQLITE_TEXT: {
        const auto* text =
            reinterpret_cast<const char*>(sqlite3_column_text(stmt_, index));
        int const bytes = sqlite3_column_bytes(stmt_, index);
        if (text == nullptr) {
            sqlite3* raw_db = sqlite3_db_handle(stmt_);
            if (raw_db != nullptr && sqlite3_errcode(raw_db) == SQLITE_NOMEM) {
                throw_on_error(SQLITE_NOMEM, raw_db);
            }
            return Value(std::string{});
        }
        return Value(std::string(text, static_cast<std::size_t>(bytes)));
    }
    case SQLITE_BLOB: {
        const auto* data =
            static_cast<const std::byte*>(sqlite3_column_blob(stmt_, index));
        int const bytes = sqlite3_column_bytes(stmt_, index);
        if (data == nullptr) {
            sqlite3* raw_db = sqlite3_db_handle(stmt_);
            if (raw_db != nullptr && sqlite3_errcode(raw_db) == SQLITE_NOMEM) {
                throw_on_error(SQLITE_NOMEM, raw_db);
            }
            return Value(std::vector<std::byte>{});
        }
        return Value(
            std::span<const std::byte>(data, static_cast<std::size_t>(bytes)));
    }
    case SQLITE_NULL:
    default:
        return Value(nullptr);
    }
}

int32_t Statement::column_int(int index) const {
    return sqlite3_column_int(stmt_, index);
}

int64_t Statement::column_int64(int index) const {
    return sqlite3_column_int64(stmt_, index);
}

double Statement::column_double(int index) const {
    return sqlite3_column_double(stmt_, index);
}

std::string_view Statement::column_text(int index) const {
    const auto* text =
        reinterpret_cast<const char*>(sqlite3_column_text(stmt_, index));
    if (text == nullptr) {
        return {};
    }
    return std::string_view(
        text, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, index)));
}

std::span<const std::byte> Statement::column_blob(int index) const {
    const auto* data =
        static_cast<const std::byte*>(sqlite3_column_blob(stmt_, index));
    int const size = sqlite3_column_bytes(stmt_, index);
    if (data == nullptr || size <= 0) {
        return {};
    }
    return {data, static_cast<std::size_t>(size)};
}

int Statement::column_bytes(int index) const noexcept {
    return sqlite3_column_bytes(stmt_, index);
}

bool Statement::column_is_null(int index) const noexcept {
    return sqlite3_column_type(stmt_, index) == SQLITE_NULL;
}

std::optional<int64_t> Statement::column_optional_int64(int index) const {
    if (column_is_null(index))
        return std::nullopt;
    return column_int64(index);
}

std::optional<double> Statement::column_optional_double(int index) const {
    if (column_is_null(index))
        return std::nullopt;
    return column_double(index);
}

std::optional<std::string_view> Statement::column_optional_text(
    int index) const {
    if (column_is_null(index))
        return std::nullopt;
    return column_text(index);
}

std::optional<std::span<const std::byte>> Statement::column_optional_blob(
    int index) const {
    if (column_is_null(index))
        return std::nullopt;
    return column_blob(index);
}

// ============================================================================
// Parameter Metadata
// ============================================================================

int Statement::bind_parameter_count() const noexcept {
    return sqlite3_bind_parameter_count(stmt_);
}

int Statement::bind_parameter_index(std::string_view name) const {
    // sqlite3_bind_parameter_index expects a string that may or may not
    // include the leading ':', '@', or '$'.
    std::string n(name);
    int idx = sqlite3_bind_parameter_index(stmt_, n.c_str());
    if (idx == 0 &&
        (n.empty() || (n[0] != ':' && n[0] != '@' && n[0] != '$'))) {
        // Try with colon prefix
        n = ":" + n;
        idx = sqlite3_bind_parameter_index(stmt_, n.c_str());
    }
    if (idx == 0) {
        throw NotFoundError(
            ErrorCode::NotFound,
            std::string("Unknown bind parameter: ") + std::string(name));
    }
    return idx;
}

std::string_view Statement::bind_parameter_name(int index) const {
    const char* name = sqlite3_bind_parameter_name(stmt_, index);
    return name ? std::string_view(name) : std::string_view{};
}

// ============================================================================
// Statement Metadata
// ============================================================================

bool Statement::is_busy() const noexcept {
    return sqlite3_stmt_busy(stmt_) != 0;
}

bool Statement::is_readonly() const noexcept {
    return sqlite3_stmt_readonly(stmt_) != 0;
}

bool Statement::is_explain() const noexcept {
    return sqlite3_stmt_isexplain(stmt_) != 0;
}

ExplainMode Statement::explain_mode() const noexcept {
    int m = sqlite3_stmt_isexplain(stmt_);
    if (m == 1) {
        return ExplainMode::Explain;
    }
    if (m == 2) {
        return ExplainMode::QueryPlan;
    }
    return ExplainMode::Normal;
}

void Statement::set_explain(ExplainMode mode) {
    int rc = sqlite3_stmt_explain(stmt_, static_cast<int>(mode));
    throw_on_error(rc, db_ ? db_->handle() : nullptr);
}

std::string_view Statement::sql() const noexcept {
    const char* s = sqlite3_sql(stmt_);
    return s ? std::string_view(s) : std::string_view{};
}

std::string Statement::expanded_sql() const {
    char* s = sqlite3_expanded_sql(stmt_);
    if (s == nullptr) {
        return {};
    }
    std::string result(s);
    sqlite3_free(s);
    return result;
}

std::string_view Statement::normalized_sql() const noexcept {
    const char* s = sqlite3_normalized_sql(stmt_);
    return s ? std::string_view(s) : std::string_view{};
}

int Statement::status(StmtStatusOp op, bool reset) noexcept {
    return sqlite3_stmt_status(stmt_, static_cast<int>(op), reset ? 1 : 0);
}

std::vector<ScanStatusEntry> Statement::scanstatus(
    ScanStatusFlags flags) const {
    int const raw_flags = flags.raw();
    std::vector<ScanStatusEntry> entries;
    for (int idx = 0;; ++idx) {
        sqlite3_int64 nloop = 0;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_NLOOP,
                                       raw_flags, &nloop) != 0) {
            break;
        }
        ScanStatusEntry e;
        e.nloop = static_cast<int64_t>(nloop);

        sqlite3_int64 nvisit = 0;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_NVISIT,
                                       raw_flags, &nvisit) == 0) {
            e.nvisit = static_cast<int64_t>(nvisit);
        }
        double est = 0.0;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_EST,
                                       raw_flags, &est) == 0) {
            e.est = est;
        }
        const char* name = nullptr;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_NAME,
                                       raw_flags, &name) == 0 &&
            name != nullptr) {
            e.name = name;
        }
        const char* explain = nullptr;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_EXPLAIN,
                                       raw_flags, &explain) == 0 &&
            explain != nullptr) {
            e.explain = explain;
        }
        int select_id = 0;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_SELECTID,
                                       raw_flags, &select_id) == 0) {
            e.select_id = select_id;
        }
        int parent_id = 0;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_PARENTID,
                                       raw_flags, &parent_id) == 0) {
            e.parent_id = parent_id;
        }
        sqlite3_int64 ncycle = 0;
        if (sqlite3_stmt_scanstatus_v2(stmt_, idx, SQLITE_SCANSTAT_NCYCLE,
                                       raw_flags, &ncycle) == 0) {
            e.ncycle = static_cast<int64_t>(ncycle);
        }

        entries.push_back(std::move(e));
    }
    return entries;
}

void Statement::scanstatus_reset() noexcept {
    sqlite3_stmt_scanstatus_reset(stmt_);
}

} // namespace sqlitex
