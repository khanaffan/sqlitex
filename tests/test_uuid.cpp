#include <sqlitex/sqlitex.h>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sqlitex {
namespace {

TEST(UuidTest, ParsesAndFormatsCanonicalText) {
    auto const uuid = uuid_from_string("A0EEBC99-9C0B-4EF8-BB6D-6BB9BD380A11");

    EXPECT_EQ(uuid_to_string(uuid), "a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11");
    EXPECT_EQ(uuid[0], std::byte{0xa0});
    EXPECT_EQ(uuid[3], std::byte{0x99});
    EXPECT_EQ(uuid[4], std::byte{0x9c});
    EXPECT_EQ(uuid[15], std::byte{0x11});
}

TEST(UuidTest, PreservesNilMaxAndOtherVersions) {
    EXPECT_EQ(uuid_to_string(
                  uuid_from_string("00000000-0000-0000-0000-000000000000")),
              "00000000-0000-0000-0000-000000000000");
    EXPECT_EQ(uuid_to_string(
                  uuid_from_string("ffffffff-ffff-ffff-ffff-ffffffffffff")),
              "ffffffff-ffff-ffff-ffff-ffffffffffff");
    EXPECT_EQ(uuid_to_string(
                  uuid_from_string("6ba7b810-9dad-11d1-80b4-00c04fd430c8")),
              "6ba7b810-9dad-11d1-80b4-00c04fd430c8");
}

TEST(UuidTest, RejectsInvalidRepresentations) {
    EXPECT_THROW((void)uuid_from_string("a0eebc999c0b4ef8bb6d6bb9bd380a11"),
                 MismatchError);
    EXPECT_THROW(
        (void)uuid_from_string("{a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11}"),
        MismatchError);
    EXPECT_THROW((void)uuid_from_string("a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a1z"),
                 MismatchError);
    EXPECT_THROW((void)uuid_from_string(
                     std::string("a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11\0", 37)),
                 MismatchError);

    std::array<std::byte, 15> short_uuid{};
    EXPECT_THROW((void)uuid_to_string(short_uuid), MismatchError);
}

TEST(UuidTest, GeneratesRfcVersionAndVariantBits) {
    auto const v4 = uuid_v4();
    EXPECT_EQ(std::to_integer<uint8_t>(v4[6]) >> 4, 4);
    EXPECT_EQ(std::to_integer<uint8_t>(v4[8]) >> 6, 2);

    auto const before = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    auto const v7 = uuid_v7();
    auto const after = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();

    EXPECT_EQ(std::to_integer<uint8_t>(v7[6]) >> 4, 7);
    EXPECT_EQ(std::to_integer<uint8_t>(v7[8]) >> 6, 2);

    uint64_t timestamp = 0;
    for (std::size_t index = 0; index < 6; ++index) {
        timestamp = (timestamp << 8) | std::to_integer<uint8_t>(v7[index]);
    }
    EXPECT_GE(timestamp, static_cast<uint64_t>(before));
    EXPECT_LE(timestamp, static_cast<uint64_t>(after));
}

TEST(UuidTest, Version7TextSortsByTimestamp) {
    auto const earlier =
        uuid_from_string("01890f3d-5b00-7000-8000-000000000000");
    auto const later = uuid_from_string("01890f3d-5b01-7000-8000-000000000000");

    EXPECT_LT(uuid_to_string(earlier), uuid_to_string(later));
    EXPECT_LT(earlier, later);
}

TEST(UuidSqlTest, GeneratesAndConvertsTextAndBlobValues) {
    Database db(":memory:");
    register_uuid_functions(db);

    auto const v4 = db.query_value<std::string>("SELECT uuid()");
    auto const v7 = db.query_value<std::string>("SELECT uuid_v7()");
    ASSERT_TRUE(v4.has_value());
    ASSERT_TRUE(v7.has_value());
    EXPECT_EQ(v4->size(), 36u);
    EXPECT_EQ((*v4)[14], '4');
    EXPECT_EQ((*v7)[14], '7');

    auto rows = db.query(
        "SELECT uuid_blob('A0EEBC99-9C0B-4EF8-BB6D-6BB9BD380A11'), "
        "uuid_str(uuid_blob('A0EEBC99-9C0B-4EF8-BB6D-6BB9BD380A11'))");
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_TRUE(rows[0][0].is_blob());
    EXPECT_EQ(rows[0][0].as_bytes().size(), 16u);
    EXPECT_EQ(rows[0][1].get_text(), "a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11");

    rows = db.query("SELECT uuid_blob(NULL), uuid_str(NULL)");
    EXPECT_TRUE(rows[0][0].is_null());
    EXPECT_TRUE(rows[0][1].is_null());
}

TEST(UuidSqlTest, RejectsInvalidTypesAndLengths) {
    Database db(":memory:");
    register_uuid_functions(db);

    EXPECT_THROW(db.execute("SELECT uuid_blob('not-a-uuid')"), RuntimeError);
    EXPECT_THROW(db.execute("SELECT uuid_blob(42)"), RuntimeError);
    EXPECT_THROW(db.execute("SELECT uuid_str(1.5)"), RuntimeError);
    EXPECT_THROW(db.execute("SELECT uuid_str(x'0011')"), RuntimeError);
}

TEST(UuidSqlTest, RegistrationIsConnectionLocal) {
    Database registered(":memory:");
    Database unregistered(":memory:");
    register_uuid_functions(registered);

    EXPECT_NO_THROW(registered.execute("SELECT uuid()"));
    EXPECT_THROW(unregistered.execute("SELECT uuid()"), RuntimeError);
}

TEST(UuidSqlTest, RegistersSafeSchemaFunctionFlags) {
    Database db(":memory:");
    register_uuid_functions(db);

    auto const rows = db.query(R"(
        SELECT name, flags
        FROM pragma_function_list
        WHERE name IN ('uuid', 'uuid_v7', 'uuid_blob', 'uuid_str')
        ORDER BY name
    )");
    ASSERT_EQ(rows.size(), 4u);
    for (auto const& row : rows) {
        auto const name = row[0].get_text();
        auto const flags = row[1].as_int64();
        EXPECT_NE(flags & SQLITE_INNOCUOUS, 0);
        if (name == "uuid_blob" || name == "uuid_str") {
            EXPECT_NE(flags & SQLITE_DETERMINISTIC, 0);
        } else {
            EXPECT_EQ(flags & SQLITE_DETERMINISTIC, 0);
        }
    }
}

TEST(UuidSqlTest, SupportsTextAndBinaryPrimaryKeyDefaults) {
    Database db(":memory:");
    register_uuid_functions(db);
    db.db_config(DbConfig::TrustedSchema, false);

    db.execute(R"(
        CREATE TABLE text_ids (
            id TEXT NOT NULL PRIMARY KEY DEFAULT (uuid())
                CHECK (typeof(id) = 'text' AND length(id) = 36),
            value TEXT NOT NULL
        );
        CREATE TABLE blob_ids (
            id BLOB NOT NULL PRIMARY KEY DEFAULT (uuid_blob(uuid_v7()))
                CHECK (typeof(id) = 'blob' AND length(id) = 16),
            value TEXT NOT NULL
        )
    )");

    auto const text_id = db.query_value<std::string>(
        "INSERT INTO text_ids(value) VALUES ('text') RETURNING id");
    auto const blob_id = db.query_value<std::vector<std::byte>>(
        "INSERT INTO blob_ids(value) VALUES ('blob') RETURNING id");
    ASSERT_TRUE(text_id.has_value());
    ASSERT_TRUE(blob_id.has_value());
    EXPECT_EQ(text_id->size(), 36u);
    EXPECT_EQ(blob_id->size(), 16u);
    EXPECT_EQ(uuid_to_string(*blob_id)[14], '7');

    EXPECT_THROW(
        db.execute("INSERT INTO text_ids(id, value) VALUES(NULL, 'x')"),
        ConstraintError);
    EXPECT_THROW(
        db.execute("INSERT INTO blob_ids(id, value) VALUES(x'00', 'x')"),
        ConstraintError);
    EXPECT_THROW(db.execute("INSERT INTO text_ids(id, value) "
                            "SELECT id, 'duplicate' FROM text_ids LIMIT 1"),
                 ConstraintError);
}

} // namespace
} // namespace sqlitex
