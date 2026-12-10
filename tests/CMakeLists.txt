# ============================================================================
# Sqlitex Test Suite
# ============================================================================

# Collect all test sources
set(TEST_SOURCES
    test_error.cpp
    test_sqlite_global.cpp
    test_value.cpp
    test_database.cpp
    test_database_advanced.cpp
    test_backup_snapshot.cpp
    test_statement.cpp
    test_statement_cache.cpp
    test_statement_value_vtab.cpp
    test_function.cpp
    test_uuid.cpp
    test_virtual_table.cpp
    test_extensions_fts5_rtree.cpp
    test_blobio.cpp
    test_policy.cpp
    test_bcvfs.cpp
    test_cpp23.cpp
    test_subsystems.cpp
)

if(SQLITEX_HAS_SESSION)
    list(APPEND TEST_SOURCES
        test_session.cpp
        test_changeset.cpp
        test_changegroup.cpp
        test_session_rebaser.cpp
    )
endif()

if(SQLITEX_BCVFS)
    list(APPEND TEST_SOURCES
        test_bcvfs_integration.cpp
        test_cloudsqlite_offline.cpp
    )
endif()

if(SQLITEX_BUILD_SHELL)
    list(APPEND TEST_SOURCES
        test_shell.cpp
    )
endif()

# Create the test executable
add_executable(sqlitex_tests ${TEST_SOURCES})

target_link_libraries(sqlitex_tests
    PRIVATE
        sqlitex::sqlitex
        GTest::gtest
        GTest::gtest_main
)

if(SQLITEX_BUILD_SHELL)
    target_link_libraries(sqlitex_tests PRIVATE sqlitex_shell_lib)
    target_compile_definitions(sqlitex_tests
        PRIVATE
            SQLITEX_SHELL_EXECUTABLE="$<TARGET_FILE:sqlitex-shell>"
    )
    add_dependencies(sqlitex_tests sqlitex-shell)
endif()

if(WIN32 AND SQLITEX_BCVFS)
    target_link_libraries(sqlitex_tests PRIVATE ws2_32)
endif()

target_include_directories(sqlitex_tests
    PRIVATE
        ${PROJECT_SOURCE_DIR}/third_party/sqlite3
)

if(WIN32 AND BUILD_SHARED_LIBS)
    add_custom_command(TARGET sqlitex_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:sqlitex_tests>
            $<TARGET_FILE_DIR:sqlitex_tests>
        COMMAND_EXPAND_LISTS
    )
endif()

# Discover and register tests with CTest
include(GoogleTest)
gtest_discover_tests(sqlitex_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES
        LABELS "sqlitex"
        TIMEOUT 60
)
