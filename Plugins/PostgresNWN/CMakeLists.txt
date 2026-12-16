include(${CMAKE_CURRENT_SOURCE_DIR}/../SQL/Postgres/PgConnect.cmake)
if (NOT PGCONNECT_FOUND)
    message(WARNING "PostgresNWN: libpq not found, not building it")
    return()
endif()

add_plugin(PostgresNWN
    "PostgresNWN.cpp"
    "Api.cpp"
    "Session.cpp"
    "AsyncRunner.cpp")
target_link_libraries(PostgresNWN nwnx_pgconnect)

# Standalone tests against a real Postgres, not built by default: `cmake --build <dir> --target PostgresNWNHarness`.
# Run: Plugins/PostgresNWN/Tests/run.sh (see there).
find_package(Threads)
add_executable(PostgresNWNHarness EXCLUDE_FROM_ALL
    "Tests/harness.cpp"
    "Api.cpp"
    "Session.cpp"
    "AsyncRunner.cpp")
target_include_directories(PostgresNWNHarness PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/NWNXLib")
target_link_libraries(PostgresNWNHarness nwnx_pgconnect Threads::Threads)
set_target_properties(PostgresNWNHarness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
