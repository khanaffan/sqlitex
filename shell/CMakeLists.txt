# ============================================================================
# sqlitex-shell: Standalone cross-platform C++23 CLI shell
# ============================================================================

add_library(sqlitex_shell_lib STATIC
    shell_config.cpp
    formatter.cpp
    engine.cpp
    line_editor.cpp
)

target_include_directories(sqlitex_shell_lib
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(sqlitex_shell_lib
    PUBLIC
        sqlitex::sqlitex
)

target_compile_definitions(sqlitex_shell_lib
    PRIVATE
        SQLITEX_VERSION_STRING="${PROJECT_VERSION}"
)

if(MSVC)
    target_compile_options(sqlitex_shell_lib PRIVATE /W4 /utf-8)
    target_compile_definitions(sqlitex_shell_lib PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(sqlitex_shell_lib PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(sqlitex-shell
    main.cpp
)

target_link_libraries(sqlitex-shell
    PRIVATE
        sqlitex_shell_lib
)

if(MSVC)
    target_compile_options(sqlitex-shell PRIVATE /W4 /utf-8)
    target_compile_definitions(sqlitex-shell PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(sqlitex-shell PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
    target_link_libraries(sqlitex-shell PRIVATE shell32)
endif()

# Ensure shared library discovery for build-tree and installed binaries
if(WIN32 AND BUILD_SHARED_LIBS)
    add_custom_command(TARGET sqlitex-shell POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_RUNTIME_DLLS:sqlitex-shell>
            $<TARGET_FILE_DIR:sqlitex-shell>
        COMMAND_EXPAND_LISTS
    )
elseif(BUILD_SHARED_LIBS)
    if(APPLE)
        set_target_properties(sqlitex-shell PROPERTIES
            INSTALL_RPATH "@loader_path/../${CMAKE_INSTALL_LIBDIR}"
        )
    elseif(UNIX)
        set_target_properties(sqlitex-shell PROPERTIES
            INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}"
        )
    endif()
endif()

if(SQLITEX_INSTALL)
    install(TARGETS sqlitex-shell
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()
