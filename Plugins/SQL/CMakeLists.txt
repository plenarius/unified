add_plugin(SQL "SQL.cpp"
    "TxGuard.cpp"
    "Targets/MySQL.cpp"
    "Targets/PostgreSQL.cpp"
    "Targets/SQLite.cpp")

find_package(MySQL)
if (MYSQL_FOUND)
    add_definitions(-DNWNX_SQL_MYSQL_SUPPORT)
    target_include_directories(SQL PRIVATE "${MYSQL_INCLUDE_DIR}")
    target_link_libraries(SQL ${MYSQL_LIBRARY})
else (MYSQL_FOUND)
    message(WARNING "Not compiling with MYSQL support, not found")
endif (MYSQL_FOUND)

include(Postgres/PgConnect.cmake)
if (PGCONNECT_FOUND)
    add_definitions(-DNWNX_SQL_POSTGRESQL_SUPPORT)
    target_link_libraries(SQL nwnx_pgconnect)
else (PGCONNECT_FOUND)
    message(WARNING "Not compiling with PostgreSQL support, not found")
endif (PGCONNECT_FOUND)

# The code likes to use variable length arrays which technically compile but aren't a
# C++ feature. This will probably need to be refactored for Windows support.
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-vla -Wno-vla-extension")

# Transaction loss on reconnect, against real servers; not built by default. Run: Tests/run.sh (see there).
add_executable(SqlTxHarness EXCLUDE_FROM_ALL
    "Tests/harness.cpp"
    "TxGuard.cpp"
    "Targets/MySQL.cpp"
    "Targets/PostgreSQL.cpp"
    "Targets/SQLite.cpp")
target_include_directories(SqlTxHarness BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Tests/shim" "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(SqlTxHarness sqlite3)
if (MYSQL_FOUND)
    target_include_directories(SqlTxHarness PRIVATE "${MYSQL_INCLUDE_DIR}")
    target_link_libraries(SqlTxHarness ${MYSQL_LIBRARY})
endif()
if (PGCONNECT_FOUND)
    target_link_libraries(SqlTxHarness nwnx_pgconnect)
endif()
set_target_properties(SqlTxHarness PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
