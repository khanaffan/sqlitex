#pragma once

#include "sqlitex_export.h"

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

namespace sqlitex {

class Database;

/// A UUID in RFC 9562 network byte order.
using UuidBytes = std::array<std::byte, 16>;

/// Generate a random UUIDv4 using SQLite's PRNG.
[[nodiscard]] SQLITEX_EXPORT UuidBytes uuid_v4();

/// Generate a time-ordered UUIDv7 using the current Unix timestamp in
/// milliseconds and random bits from SQLite's PRNG.
///
/// UUIDs generated within the same millisecond are not guaranteed to be
/// strictly ordered, and generation does not compensate for clock rollback.
[[nodiscard]] SQLITEX_EXPORT UuidBytes uuid_v7();

/// Format exactly 16 UUID bytes as lowercase canonical text.
/// Throws MismatchError if `bytes` is not exactly 16 bytes.
[[nodiscard]] SQLITEX_EXPORT std::string uuid_to_string(
    std::span<const std::byte> bytes);

/// Parse canonical UUID text (xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx).
/// Hexadecimal digits are case-insensitive. Throws MismatchError for invalid
/// input.
[[nodiscard]] SQLITEX_EXPORT UuidBytes uuid_from_string(std::string_view text);

/// Register connection-local SQL functions:
/// `uuid()`, `uuid_v7()`, `uuid_blob(x)`, and `uuid_str(x)`.
///
/// The conversion functions accept canonical UUID text or a 16-byte BLOB.
/// NULL is propagated; all other invalid values produce an SQL error.
SQLITEX_EXPORT void register_uuid_functions(Database& db);

} // namespace sqlitex
