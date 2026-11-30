#pragma once

#include "sqlitex_export.h"

#include "sqlitex/detail/sqlite3_fwd.h"

#include <expected>
#include <stdexcept>
#include <string>
#include <string_view>

namespace sqlitex {

// ============================================================================
// ErrorCode — strongly-typed mapping of SQLite primary result codes
// ============================================================================

enum class ErrorCode {
    Ok = SQLITE_OK,
    Error = SQLITE_ERROR,
    Internal = SQLITE_INTERNAL,
    Perm = SQLITE_PERM,
    Abort = SQLITE_ABORT,
    Busy = SQLITE_BUSY,
    Locked = SQLITE_LOCKED,
    NoMem = SQLITE_NOMEM,
    ReadOnly = SQLITE_READONLY,
    Interrupt = SQLITE_INTERRUPT,
    IoErr = SQLITE_IOERR,
    Corrupt = SQLITE_CORRUPT,
    NotFound = SQLITE_NOTFOUND,
    Full = SQLITE_FULL,
    CantOpen = SQLITE_CANTOPEN,
    Protocol = SQLITE_PROTOCOL,
    Empty = SQLITE_EMPTY,
    Schema = SQLITE_SCHEMA,
    TooBig = SQLITE_TOOBIG,
    Constraint = SQLITE_CONSTRAINT,
    Mismatch = SQLITE_MISMATCH,
    Misuse = SQLITE_MISUSE,
    NoLfs = SQLITE_NOLFS,
    Auth = SQLITE_AUTH,
    Format = SQLITE_FORMAT,
    Range = SQLITE_RANGE,
    NotADb = SQLITE_NOTADB,
    Notice = SQLITE_NOTICE,
    Warning = SQLITE_WARNING,
    Row = SQLITE_ROW,
    Done = SQLITE_DONE,
};

// ============================================================================
// ExtendedErrorCode — strongly-typed SQLite extended result codes
// ============================================================================

enum class ExtendedErrorCode : int {
    Ok = SQLITE_OK,
    Error = SQLITE_ERROR,
    ErrorMissingCollSeq = SQLITE_ERROR | (1 << 8),
    ErrorRetry = SQLITE_ERROR | (2 << 8),
    ErrorSnapshot = SQLITE_ERROR | (3 << 8),
    ErrorReserveSize = SQLITE_ERROR | (4 << 8),
    ErrorKey = SQLITE_ERROR | (5 << 8),
    ErrorUnable = SQLITE_ERROR | (6 << 8),
    IoErrRead = SQLITE_IOERR | (1 << 8),
    IoErrShortRead = SQLITE_IOERR | (2 << 8),
    IoErrWrite = SQLITE_IOERR | (3 << 8),
    IoErrFsync = SQLITE_IOERR | (4 << 8),
    IoErrDirFsync = SQLITE_IOERR | (5 << 8),
    IoErrTruncate = SQLITE_IOERR | (6 << 8),
    IoErrFstat = SQLITE_IOERR | (7 << 8),
    IoErrUnlock = SQLITE_IOERR | (8 << 8),
    IoErrRdLock = SQLITE_IOERR | (9 << 8),
    IoErrDelete = SQLITE_IOERR | (10 << 8),
    IoErrBlocked = SQLITE_IOERR | (11 << 8),
    IoErrNoMem = SQLITE_IOERR | (12 << 8),
    IoErrAccess = SQLITE_IOERR | (13 << 8),
    IoErrCheckReservedLock = SQLITE_IOERR | (14 << 8),
    IoErrLock = SQLITE_IOERR | (15 << 8),
    IoErrClose = SQLITE_IOERR | (16 << 8),
    IoErrDirClose = SQLITE_IOERR | (17 << 8),
    IoErrShmOpen = SQLITE_IOERR | (18 << 8),
    IoErrShmSize = SQLITE_IOERR | (19 << 8),
    IoErrShmLock = SQLITE_IOERR | (20 << 8),
    IoErrShmMap = SQLITE_IOERR | (21 << 8),
    IoErrSeek = SQLITE_IOERR | (22 << 8),
    IoErrDeleteNoEnt = SQLITE_IOERR | (23 << 8),
    IoErrMmap = SQLITE_IOERR | (24 << 8),
    IoErrGetTempPath = SQLITE_IOERR | (25 << 8),
    IoErrConvPath = SQLITE_IOERR | (26 << 8),
    IoErrVNode = SQLITE_IOERR | (27 << 8),
    IoErrAuth = SQLITE_IOERR | (28 << 8),
    IoErrBeginAtomic = SQLITE_IOERR | (29 << 8),
    IoErrCommitAtomic = SQLITE_IOERR | (30 << 8),
    IoErrRollbackAtomic = SQLITE_IOERR | (31 << 8),
    IoErrData = SQLITE_IOERR | (32 << 8),
    IoErrCorruptFs = SQLITE_IOERR | (33 << 8),
    IoErrInPage = SQLITE_IOERR | (34 << 8),
    IoErrBadKey = SQLITE_IOERR | (35 << 8),
    IoErrCodec = SQLITE_IOERR | (36 << 8),
    LockedSharedCache = SQLITE_LOCKED | (1 << 8),
    LockedVTab = SQLITE_LOCKED | (2 << 8),
    BusyRecovery = SQLITE_BUSY | (1 << 8),
    BusySnapshot = SQLITE_BUSY | (2 << 8),
    BusyTimeout = SQLITE_BUSY | (3 << 8),
    CantOpenNoTempDir = SQLITE_CANTOPEN | (1 << 8),
    CantOpenIsDir = SQLITE_CANTOPEN | (2 << 8),
    CantOpenFullPath = SQLITE_CANTOPEN | (3 << 8),
    CantOpenConvPath = SQLITE_CANTOPEN | (4 << 8),
    CantOpenDirtyWal = SQLITE_CANTOPEN | (5 << 8),
    CantOpenSymlink = SQLITE_CANTOPEN | (6 << 8),
    CorruptVTab = SQLITE_CORRUPT | (1 << 8),
    CorruptSequence = SQLITE_CORRUPT | (2 << 8),
    CorruptIndex = SQLITE_CORRUPT | (3 << 8),
    ReadOnlyRecovery = SQLITE_READONLY | (1 << 8),
    ReadOnlyCantLock = SQLITE_READONLY | (2 << 8),
    ReadOnlyRollback = SQLITE_READONLY | (3 << 8),
    ReadOnlyDbMoved = SQLITE_READONLY | (4 << 8),
    ReadOnlyCantInit = SQLITE_READONLY | (5 << 8),
    ReadOnlyDirectory = SQLITE_READONLY | (6 << 8),
    AbortRollback = SQLITE_ABORT | (2 << 8),
    ConstraintCheck = SQLITE_CONSTRAINT | (1 << 8),
    ConstraintCommitHook = SQLITE_CONSTRAINT | (2 << 8),
    ConstraintForeignKey = SQLITE_CONSTRAINT | (3 << 8),
    ConstraintFunction = SQLITE_CONSTRAINT | (4 << 8),
    ConstraintNotNull = SQLITE_CONSTRAINT | (5 << 8),
    ConstraintPrimaryKey = SQLITE_CONSTRAINT | (6 << 8),
    ConstraintTrigger = SQLITE_CONSTRAINT | (7 << 8),
    ConstraintUnique = SQLITE_CONSTRAINT | (8 << 8),
    ConstraintVTab = SQLITE_CONSTRAINT | (9 << 8),
    ConstraintRowId = SQLITE_CONSTRAINT | (10 << 8),
    ConstraintPinned = SQLITE_CONSTRAINT | (11 << 8),
    ConstraintDataType = SQLITE_CONSTRAINT | (12 << 8),
    NoticeRecoverWal = SQLITE_NOTICE | (1 << 8),
    NoticeRecoverRollback = SQLITE_NOTICE | (2 << 8),
    NoticeRbu = SQLITE_NOTICE | (3 << 8),
    WarningAutoIndex = SQLITE_WARNING | (1 << 8),
    AuthUser = SQLITE_AUTH | (1 << 8),
    OkLoadPermanently = SQLITE_OK | (1 << 8),
    OkSymlink = SQLITE_OK | (2 << 8),
};

/// Extract the primary ErrorCode from an ExtendedErrorCode.
[[nodiscard]] constexpr ErrorCode primary_error_code(
    ExtendedErrorCode ec) noexcept {
    return static_cast<ErrorCode>(static_cast<int>(ec) & 0xFF);
}

// ============================================================================
// Error — base exception class for all sqlitex errors
// ============================================================================

class SQLITEX_EXPORT Error : public std::runtime_error {
    public:
    /// Construct from a raw SQLite result code and message.
    Error(int sqlite_rc, std::string msg);

    /// Construct from an ErrorCode and message.
    Error(ErrorCode ec, std::string msg);

    /// Construct from an ExtendedErrorCode and message.
    Error(ExtendedErrorCode ec, std::string msg);

    /// Primary SQLite error code (e.g. SQLITE_BUSY).
    int code() const noexcept {
        return code_;
    }

    /// Extended SQLite error code (e.g. SQLITE_BUSY_SNAPSHOT).
    int extended_code() const noexcept {
        return extended_code_;
    }

    /// Error code as primary enum.
    ErrorCode error_code() const noexcept {
        return ec_;
    }

    /// Extended error code as strongly-typed enum.
    ExtendedErrorCode extended_error_code() const noexcept {
        return static_cast<ExtendedErrorCode>(extended_code_);
    }

    protected:
    int code_ = SQLITE_ERROR;
    int extended_code_ = 0;
    ErrorCode ec_ = ErrorCode::Error;
};

// ============================================================================
// Typed exception subclasses
// ============================================================================

class SQLITEX_EXPORT RuntimeError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT PermissionDenied : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT AbortError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT BusyError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT IoError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT CorruptError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT NotFoundError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT ConstraintError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT MismatchError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT MisuseError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT AuthError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT RangeError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT NotADbError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT InternalError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT ProtocolError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT CantOpenError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT FullError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT SchemaError : public Error {
    public:
    using Error::Error;
};

// ============================================================================
// Changeset-specific errors
// ============================================================================

class SQLITEX_EXPORT ChangesetError : public Error {
    public:
    using Error::Error;
};

class SQLITEX_EXPORT ChangesetApplyError : public Error {
    public:
    using Error::Error;
};

// ============================================================================
// Expected<T> — C++23 non-throwing result alias
// ============================================================================

template <typename T>
using Expected = std::expected<T, Error>;

// ============================================================================
// Error-throwing & Expected utilities
// ============================================================================

/// Construct an Error corresponding to the SQLite result code and message
/// obtained from the given database handle (useful for std::expected paths).
[[nodiscard]] SQLITEX_EXPORT Error make_sqlite_error(int rc, sqlite3* db);

/// Construct an Error from a result code and message.
[[nodiscard]] SQLITEX_EXPORT Error make_sqlite_error(int rc,
                                                     std::string_view message);

/// Throw an exception corresponding to the SQLite result code and message
/// obtained from the given database handle.
[[noreturn]] SQLITEX_EXPORT void throw_sqlite_error(int rc, sqlite3* db);

/// If `rc` is an error (not OK, ROW, or DONE), throw an exception.
/// Uses `db` to obtain the error message.
inline void throw_on_error(int rc, sqlite3* db) {
    if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE) {
        throw_sqlite_error(rc, db);
    }
}

/// If `rc` is an error, throw using a fixed message.
SQLITEX_EXPORT void throw_on_error(int rc, std::string_view message);

/// Map a raw SQLite result code to an ErrorCode enum value.
[[nodiscard]] SQLITEX_EXPORT ErrorCode map_error_code(int sqlite_rc) noexcept;

/// Map a raw SQLite result code to an ExtendedErrorCode enum value.
[[nodiscard]] constexpr ExtendedErrorCode map_extended_error_code(
    int sqlite_rc) noexcept {
    return static_cast<ExtendedErrorCode>(sqlite_rc);
}

} // namespace sqlitex
