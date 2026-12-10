#pragma once

#include "sqlitex/backup.h"
#include "sqlitex/bcvfs.h"
#include "sqlitex/database.h"
#include "sqlitex/error.h"
#include "sqlitex/sqlite.h"
#include "sqlitex/value.h"

#include <format>
#include <string_view>

namespace sqlitex {

[[nodiscard]] constexpr std::string_view to_string_view(
    ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok:
        return "Ok";
    case ErrorCode::Error:
        return "Error";
    case ErrorCode::Internal:
        return "Internal";
    case ErrorCode::Perm:
        return "Perm";
    case ErrorCode::Abort:
        return "Abort";
    case ErrorCode::Busy:
        return "Busy";
    case ErrorCode::Locked:
        return "Locked";
    case ErrorCode::NoMem:
        return "NoMem";
    case ErrorCode::ReadOnly:
        return "ReadOnly";
    case ErrorCode::Interrupt:
        return "Interrupt";
    case ErrorCode::IoErr:
        return "IoErr";
    case ErrorCode::Corrupt:
        return "Corrupt";
    case ErrorCode::NotFound:
        return "NotFound";
    case ErrorCode::Full:
        return "Full";
    case ErrorCode::CantOpen:
        return "CantOpen";
    case ErrorCode::Protocol:
        return "Protocol";
    case ErrorCode::Empty:
        return "Empty";
    case ErrorCode::Schema:
        return "Schema";
    case ErrorCode::TooBig:
        return "TooBig";
    case ErrorCode::Constraint:
        return "Constraint";
    case ErrorCode::Mismatch:
        return "Mismatch";
    case ErrorCode::Misuse:
        return "Misuse";
    case ErrorCode::NoLfs:
        return "NoLfs";
    case ErrorCode::Auth:
        return "Auth";
    case ErrorCode::Format:
        return "Format";
    case ErrorCode::Range:
        return "Range";
    case ErrorCode::NotADb:
        return "NotADb";
    case ErrorCode::Notice:
        return "Notice";
    case ErrorCode::Warning:
        return "Warning";
    case ErrorCode::Row:
        return "Row";
    case ErrorCode::Done:
        return "Done";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    Value::Type type) noexcept {
    switch (type) {
    case Value::Type::Integer:
        return "INTEGER";
    case Value::Type::Float:
        return "FLOAT";
    case Value::Type::Text:
        return "TEXT";
    case Value::Type::Blob:
        return "BLOB";
    case Value::Type::Null:
        return "NULL";
    }
    return "UNKNOWN";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    ChangeOperation op) noexcept {
    switch (op) {
    case ChangeOperation::Insert:
        return "INSERT";
    case ChangeOperation::Delete:
        return "DELETE";
    case ChangeOperation::Update:
        return "UPDATE";
    }
    return "UNKNOWN";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    TxnState state) noexcept {
    switch (state) {
    case TxnState::NoSuchSchema:
        return "NoSuchSchema";
    case TxnState::None:
        return "None";
    case TxnState::Read:
        return "Read";
    case TxnState::Write:
        return "Write";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    ThreadingMode mode) noexcept {
    switch (mode) {
    case ThreadingMode::SingleThread:
        return "SingleThread";
    case ThreadingMode::Serialized:
        return "Serialized";
    case ThreadingMode::MultiThread:
        return "MultiThread";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    TextEncoding encoding) noexcept {
    switch (encoding) {
    case TextEncoding::Utf8:
        return "UTF-8";
    case TextEncoding::Utf16Le:
        return "UTF-16LE";
    case TextEncoding::Utf16Be:
        return "UTF-16BE";
    case TextEncoding::Utf16:
        return "UTF-16";
    case TextEncoding::Utf16Aligned:
        return "UTF-16-ALIGNED";
    case TextEncoding::Utf8Zt:
        return "UTF-8-ZT";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    ExtendedErrorCode code) noexcept {
    switch (code) {
    case ExtendedErrorCode::Ok:
        return "Ok";
    case ExtendedErrorCode::Error:
        return "Error";
    case ExtendedErrorCode::ErrorMissingCollSeq:
        return "ErrorMissingCollSeq";
    case ExtendedErrorCode::ErrorRetry:
        return "ErrorRetry";
    case ExtendedErrorCode::ErrorSnapshot:
        return "ErrorSnapshot";
    case ExtendedErrorCode::ErrorReserveSize:
        return "ErrorReserveSize";
    case ExtendedErrorCode::ErrorKey:
        return "ErrorKey";
    case ExtendedErrorCode::ErrorUnable:
        return "ErrorUnable";
    case ExtendedErrorCode::IoErrRead:
        return "IoErrRead";
    case ExtendedErrorCode::IoErrShortRead:
        return "IoErrShortRead";
    case ExtendedErrorCode::IoErrWrite:
        return "IoErrWrite";
    case ExtendedErrorCode::IoErrFsync:
        return "IoErrFsync";
    case ExtendedErrorCode::IoErrDirFsync:
        return "IoErrDirFsync";
    case ExtendedErrorCode::IoErrTruncate:
        return "IoErrTruncate";
    case ExtendedErrorCode::IoErrFstat:
        return "IoErrFstat";
    case ExtendedErrorCode::IoErrUnlock:
        return "IoErrUnlock";
    case ExtendedErrorCode::IoErrRdLock:
        return "IoErrRdLock";
    case ExtendedErrorCode::IoErrDelete:
        return "IoErrDelete";
    case ExtendedErrorCode::IoErrBlocked:
        return "IoErrBlocked";
    case ExtendedErrorCode::IoErrNoMem:
        return "IoErrNoMem";
    case ExtendedErrorCode::IoErrAccess:
        return "IoErrAccess";
    case ExtendedErrorCode::IoErrCheckReservedLock:
        return "IoErrCheckReservedLock";
    case ExtendedErrorCode::IoErrLock:
        return "IoErrLock";
    case ExtendedErrorCode::IoErrClose:
        return "IoErrClose";
    case ExtendedErrorCode::IoErrDirClose:
        return "IoErrDirClose";
    case ExtendedErrorCode::IoErrShmOpen:
        return "IoErrShmOpen";
    case ExtendedErrorCode::IoErrShmSize:
        return "IoErrShmSize";
    case ExtendedErrorCode::IoErrShmLock:
        return "IoErrShmLock";
    case ExtendedErrorCode::IoErrShmMap:
        return "IoErrShmMap";
    case ExtendedErrorCode::IoErrSeek:
        return "IoErrSeek";
    case ExtendedErrorCode::IoErrDeleteNoEnt:
        return "IoErrDeleteNoEnt";
    case ExtendedErrorCode::IoErrMmap:
        return "IoErrMmap";
    case ExtendedErrorCode::IoErrGetTempPath:
        return "IoErrGetTempPath";
    case ExtendedErrorCode::IoErrConvPath:
        return "IoErrConvPath";
    case ExtendedErrorCode::IoErrVNode:
        return "IoErrVNode";
    case ExtendedErrorCode::IoErrAuth:
        return "IoErrAuth";
    case ExtendedErrorCode::IoErrBeginAtomic:
        return "IoErrBeginAtomic";
    case ExtendedErrorCode::IoErrCommitAtomic:
        return "IoErrCommitAtomic";
    case ExtendedErrorCode::IoErrRollbackAtomic:
        return "IoErrRollbackAtomic";
    case ExtendedErrorCode::IoErrData:
        return "IoErrData";
    case ExtendedErrorCode::IoErrCorruptFs:
        return "IoErrCorruptFs";
    case ExtendedErrorCode::IoErrInPage:
        return "IoErrInPage";
    case ExtendedErrorCode::IoErrBadKey:
        return "IoErrBadKey";
    case ExtendedErrorCode::IoErrCodec:
        return "IoErrCodec";
    case ExtendedErrorCode::LockedSharedCache:
        return "LockedSharedCache";
    case ExtendedErrorCode::LockedVTab:
        return "LockedVTab";
    case ExtendedErrorCode::BusyRecovery:
        return "BusyRecovery";
    case ExtendedErrorCode::BusySnapshot:
        return "BusySnapshot";
    case ExtendedErrorCode::BusyTimeout:
        return "BusyTimeout";
    case ExtendedErrorCode::CantOpenNoTempDir:
        return "CantOpenNoTempDir";
    case ExtendedErrorCode::CantOpenIsDir:
        return "CantOpenIsDir";
    case ExtendedErrorCode::CantOpenFullPath:
        return "CantOpenFullPath";
    case ExtendedErrorCode::CantOpenConvPath:
        return "CantOpenConvPath";
    case ExtendedErrorCode::CantOpenDirtyWal:
        return "CantOpenDirtyWal";
    case ExtendedErrorCode::CantOpenSymlink:
        return "CantOpenSymlink";
    case ExtendedErrorCode::CorruptVTab:
        return "CorruptVTab";
    case ExtendedErrorCode::CorruptSequence:
        return "CorruptSequence";
    case ExtendedErrorCode::CorruptIndex:
        return "CorruptIndex";
    case ExtendedErrorCode::ReadOnlyRecovery:
        return "ReadOnlyRecovery";
    case ExtendedErrorCode::ReadOnlyCantLock:
        return "ReadOnlyCantLock";
    case ExtendedErrorCode::ReadOnlyRollback:
        return "ReadOnlyRollback";
    case ExtendedErrorCode::ReadOnlyDbMoved:
        return "ReadOnlyDbMoved";
    case ExtendedErrorCode::ReadOnlyCantInit:
        return "ReadOnlyCantInit";
    case ExtendedErrorCode::ReadOnlyDirectory:
        return "ReadOnlyDirectory";
    case ExtendedErrorCode::AbortRollback:
        return "AbortRollback";
    case ExtendedErrorCode::ConstraintCheck:
        return "ConstraintCheck";
    case ExtendedErrorCode::ConstraintCommitHook:
        return "ConstraintCommitHook";
    case ExtendedErrorCode::ConstraintForeignKey:
        return "ConstraintForeignKey";
    case ExtendedErrorCode::ConstraintFunction:
        return "ConstraintFunction";
    case ExtendedErrorCode::ConstraintNotNull:
        return "ConstraintNotNull";
    case ExtendedErrorCode::ConstraintPrimaryKey:
        return "ConstraintPrimaryKey";
    case ExtendedErrorCode::ConstraintTrigger:
        return "ConstraintTrigger";
    case ExtendedErrorCode::ConstraintUnique:
        return "ConstraintUnique";
    case ExtendedErrorCode::ConstraintVTab:
        return "ConstraintVTab";
    case ExtendedErrorCode::ConstraintRowId:
        return "ConstraintRowId";
    case ExtendedErrorCode::ConstraintPinned:
        return "ConstraintPinned";
    case ExtendedErrorCode::ConstraintDataType:
        return "ConstraintDataType";
    case ExtendedErrorCode::NoticeRecoverWal:
        return "NoticeRecoverWal";
    case ExtendedErrorCode::NoticeRecoverRollback:
        return "NoticeRecoverRollback";
    case ExtendedErrorCode::NoticeRbu:
        return "NoticeRbu";
    case ExtendedErrorCode::WarningAutoIndex:
        return "WarningAutoIndex";
    case ExtendedErrorCode::AuthUser:
        return "AuthUser";
    case ExtendedErrorCode::OkLoadPermanently:
        return "OkLoadPermanently";
    case ExtendedErrorCode::OkSymlink:
        return "OkSymlink";
    }
    return to_string_view(primary_error_code(code));
}

[[nodiscard]] constexpr std::string_view to_string_view(
    BackupStepResult result) noexcept {
    switch (result) {
    case BackupStepResult::More:
        return "More";
    case BackupStepResult::Done:
        return "Done";
    case BackupStepResult::Busy:
        return "Busy";
    case BackupStepResult::Locked:
        return "Locked";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    DbReadOnlyState state) noexcept {
    switch (state) {
    case DbReadOnlyState::NoSuchSchema:
        return "NoSuchSchema";
    case DbReadOnlyState::ReadWrite:
        return "ReadWrite";
    case DbReadOnlyState::ReadOnly:
        return "ReadOnly";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(DbConfig op) noexcept {
    switch (op) {
    case DbConfig::EnableFKey:
        return "EnableFKey";
    case DbConfig::EnableTrigger:
        return "EnableTrigger";
    case DbConfig::EnableFts3Tokenizer:
        return "EnableFts3Tokenizer";
    case DbConfig::EnableLoadExtension:
        return "EnableLoadExtension";
    case DbConfig::NoCkptOnClose:
        return "NoCkptOnClose";
    case DbConfig::EnableQpsg:
        return "EnableQpsg";
    case DbConfig::TriggerEqp:
        return "TriggerEqp";
    case DbConfig::ResetDatabase:
        return "ResetDatabase";
    case DbConfig::Defensive:
        return "Defensive";
    case DbConfig::WritableSchema:
        return "WritableSchema";
    case DbConfig::LegacyAlterTable:
        return "LegacyAlterTable";
    case DbConfig::DqsDdl:
        return "DqsDdl";
    case DbConfig::DqsDml:
        return "DqsDml";
    case DbConfig::EnableView:
        return "EnableView";
    case DbConfig::LegacyFileFormat:
        return "LegacyFileFormat";
    case DbConfig::TrustedSchema:
        return "TrustedSchema";
    case DbConfig::StmtScanStatus:
        return "StmtScanStatus";
    case DbConfig::ReverseScanOrder:
        return "ReverseScanOrder";
    case DbConfig::EnableAttachCreate:
        return "EnableAttachCreate";
    case DbConfig::EnableAttachWrite:
        return "EnableAttachWrite";
    case DbConfig::EnableComments:
        return "EnableComments";
    case DbConfig::VdbeTrace:
        return "VdbeTrace";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::string_view to_string_view(
    LimitCategory cat) noexcept {
    switch (cat) {
    case LimitCategory::Length:
        return "Length";
    case LimitCategory::SqlLength:
        return "SqlLength";
    case LimitCategory::Column:
        return "Column";
    case LimitCategory::ExprDepth:
        return "ExprDepth";
    case LimitCategory::CompoundSelect:
        return "CompoundSelect";
    case LimitCategory::VdbeOp:
        return "VdbeOp";
    case LimitCategory::FunctionArg:
        return "FunctionArg";
    case LimitCategory::Attached:
        return "Attached";
    case LimitCategory::LikePatternLength:
        return "LikePatternLength";
    case LimitCategory::VariableNumber:
        return "VariableNumber";
    case LimitCategory::TriggerDepth:
        return "TriggerDepth";
    case LimitCategory::WorkerThreads:
        return "WorkerThreads";
    case LimitCategory::Schema:
        return "Schema";
    case LimitCategory::TriggerSteps:
        return "TriggerSteps";
    case LimitCategory::ParserDepth:
        return "ParserDepth";
    case LimitCategory::Ctes:
        return "Ctes";
    }
    return "Unknown";
}

} // namespace sqlitex

template <>
struct std::formatter<sqlitex::ErrorCode> : std::formatter<std::string_view> {
    auto format(sqlitex::ErrorCode code, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(code), ctx);
    }
};

template <>
struct std::formatter<sqlitex::ExtendedErrorCode>
    : std::formatter<std::string_view> {
    auto format(sqlitex::ExtendedErrorCode code,
                std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(code), ctx);
    }
};

template <>
struct std::formatter<sqlitex::TextEncoding>
    : std::formatter<std::string_view> {
    auto format(sqlitex::TextEncoding enc, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(enc), ctx);
    }
};

template <>
struct std::formatter<sqlitex::Value::Type> : std::formatter<std::string_view> {
    auto format(sqlitex::Value::Type type, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(type), ctx);
    }
};

template <>
struct std::formatter<sqlitex::ChangeOperation>
    : std::formatter<std::string_view> {
    auto format(sqlitex::ChangeOperation op, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(op), ctx);
    }
};

template <>
struct std::formatter<sqlitex::TxnState> : std::formatter<std::string_view> {
    auto format(sqlitex::TxnState state, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(state), ctx);
    }
};

template <>
struct std::formatter<sqlitex::ThreadingMode>
    : std::formatter<std::string_view> {
    auto format(sqlitex::ThreadingMode mode, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(mode), ctx);
    }
};

template <>
struct std::formatter<sqlitex::BackupStepResult>
    : std::formatter<std::string_view> {
    auto format(sqlitex::BackupStepResult result,
                std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(result), ctx);
    }
};

template <>
struct std::formatter<sqlitex::DbReadOnlyState>
    : std::formatter<std::string_view> {
    auto format(sqlitex::DbReadOnlyState state,
                std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(state), ctx);
    }
};

template <>
struct std::formatter<sqlitex::DbConfig> : std::formatter<std::string_view> {
    auto format(sqlitex::DbConfig op, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(op), ctx);
    }
};

template <>
struct std::formatter<sqlitex::LimitCategory>
    : std::formatter<std::string_view> {
    auto format(sqlitex::LimitCategory cat, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(cat), ctx);
    }
};

template <>
struct std::formatter<sqlitex::BcvfsStorage>
    : std::formatter<std::string_view> {
    auto format(sqlitex::BcvfsStorage storage, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(
            sqlitex::to_string_view(storage), ctx);
    }
};

template <>
struct std::formatter<sqlitex::Value> {
    constexpr auto parse(std::format_parse_context& ctx) {
        auto it = ctx.begin();
        if (it != ctx.end() && *it != '}') {
            throw std::format_error("invalid format args for sqlitex::Value");
        }
        return it;
    }

    auto format(const sqlitex::Value& value, std::format_context& ctx) const {
        switch (value.type()) {
        case sqlitex::Value::Type::Null:
            return std::format_to(ctx.out(), "NULL");
        case sqlitex::Value::Type::Integer:
            return std::format_to(ctx.out(), "{}", value.get_int());
        case sqlitex::Value::Type::Float:
            return std::format_to(ctx.out(), "{}", value.get_double());
        case sqlitex::Value::Type::Text:
            return std::format_to(ctx.out(), "{}", value.get_text());
        case sqlitex::Value::Type::Blob:
            return std::format_to(ctx.out(), "<blob {} bytes>",
                                  value.as_bytes().size());
        }
        return std::format_to(ctx.out(), "NULL");
    }
};
