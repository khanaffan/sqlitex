#include "sqlitex/uuid.h"

#include "sqlitex/database.h"
#include "sqlitex/error.h"
#include "sqlitex/function.h"
#include "sqlitex/sqlite.h"
#include "sqlitex/value.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

namespace sqlitex {

namespace {

constexpr std::size_t uuid_size = 16;
constexpr std::size_t uuid_text_size = 36;
constexpr uint64_t max_uuid_v7_timestamp = (uint64_t{1} << 48) - 1;

[[noreturn]] void throw_invalid_uuid(std::string message) {
    throw MismatchError(ErrorCode::Mismatch, std::move(message));
}

uint8_t byte_value(std::byte value) noexcept {
    return std::to_integer<uint8_t>(value);
}

std::byte make_byte(uint8_t value) noexcept {
    return static_cast<std::byte>(value);
}

int hex_value(char value) noexcept {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

UuidBytes uuid_from_value(const Value& value, std::string_view function_name) {
    if (value.is_text()) {
        return uuid_from_string(value.get_text());
    }
    if (value.is_blob()) {
        auto const bytes = value.as_bytes();
        if (bytes.size() != uuid_size) {
            throw_invalid_uuid(std::string(function_name) +
                               " requires a 16-byte BLOB");
        }
        UuidBytes uuid{};
        std::copy(bytes.begin(), bytes.end(), uuid.begin());
        return uuid;
    }
    throw_invalid_uuid(std::string(function_name) +
                       " requires UUID TEXT, a 16-byte BLOB, or NULL");
}

} // namespace

UuidBytes uuid_v4() {
    UuidBytes uuid{};
    randomness(uuid);
    uuid[6] =
        make_byte(static_cast<uint8_t>((byte_value(uuid[6]) & 0x0f) | 0x40));
    uuid[8] =
        make_byte(static_cast<uint8_t>((byte_value(uuid[8]) & 0x3f) | 0x80));
    return uuid;
}

UuidBytes uuid_v7() {
    auto const now = std::chrono::system_clock::now().time_since_epoch();
    auto const milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    if (milliseconds < 0 ||
        static_cast<uint64_t>(milliseconds) > max_uuid_v7_timestamp) {
        throw RangeError(ErrorCode::Range,
                         "current time is outside the UUIDv7 timestamp range");
    }

    UuidBytes uuid{};
    randomness(uuid);

    uint64_t timestamp = static_cast<uint64_t>(milliseconds);
    for (int index = 5; index >= 0; --index) {
        uuid[static_cast<std::size_t>(index)] =
            make_byte(static_cast<uint8_t>(timestamp & 0xff));
        timestamp >>= 8;
    }

    uuid[6] =
        make_byte(static_cast<uint8_t>((byte_value(uuid[6]) & 0x0f) | 0x70));
    uuid[8] =
        make_byte(static_cast<uint8_t>((byte_value(uuid[8]) & 0x3f) | 0x80));
    return uuid;
}

std::string uuid_to_string(std::span<const std::byte> bytes) {
    if (bytes.size() != uuid_size) {
        throw_invalid_uuid("UUID binary value must contain exactly 16 bytes");
    }

    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(uuid_text_size);
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) {
            result.push_back('-');
        }
        uint8_t const value = byte_value(bytes[index]);
        result.push_back(hex[value >> 4]);
        result.push_back(hex[value & 0x0f]);
    }
    return result;
}

UuidBytes uuid_from_string(std::string_view text) {
    if (text.size() != uuid_text_size) {
        throw_invalid_uuid(
            "UUID text must use the 36-character canonical format");
    }

    UuidBytes result{};
    std::size_t output = 0;
    for (std::size_t input = 0; input < text.size();) {
        if (input == 8 || input == 13 || input == 18 || input == 23) {
            if (text[input] != '-') {
                throw_invalid_uuid(
                    "UUID text has a misplaced or missing separator");
            }
            ++input;
            continue;
        }

        int const high = hex_value(text[input]);
        int const low = hex_value(text[input + 1]);
        if (high < 0 || low < 0) {
            throw_invalid_uuid("UUID text contains a non-hexadecimal digit");
        }
        result[output++] = make_byte(static_cast<uint8_t>((high << 4) | low));
        input += 2;
    }
    return result;
}

void register_uuid_functions(Database& db) {
    auto const generator_flags = FunctionFlag::Utf8 | FunctionFlag::Innocuous;
    auto const conversion_flags = generator_flags | FunctionFlag::Deterministic;

    db.create_function(
        "uuid", 0,
        [](FunctionContext& ctx, std::span<const Value>) {
            ctx.set_result(uuid_to_string(uuid_v4()));
        },
        generator_flags);
    db.create_function(
        "uuid_v7", 0,
        [](FunctionContext& ctx, std::span<const Value>) {
            ctx.set_result(uuid_to_string(uuid_v7()));
        },
        generator_flags);
    db.create_function(
        "uuid_blob", 1,
        [](FunctionContext& ctx, std::span<const Value> args) {
            if (args[0].is_null()) {
                ctx.set_result();
                return;
            }
            ctx.set_result(uuid_from_value(args[0], "uuid_blob()"));
        },
        conversion_flags);
    db.create_function(
        "uuid_str", 1,
        [](FunctionContext& ctx, std::span<const Value> args) {
            if (args[0].is_null()) {
                ctx.set_result();
                return;
            }
            ctx.set_result(
                uuid_to_string(uuid_from_value(args[0], "uuid_str()")));
        },
        conversion_flags);
}

} // namespace sqlitex
