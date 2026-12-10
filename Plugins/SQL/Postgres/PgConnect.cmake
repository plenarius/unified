# nwnx_pgconnect: the Postgres connection code NWNX_SQL and NWNX_PostgresNWN share.
# Included by both; whichever is configured first defines it. Sets PGCONNECT_FOUND.
include_guard(GLOBAL)

find_package(PostgreSQL)
if (POSTGRESQL_FOUND)
    set(PGCONNECT_FOUND TRUE CACHE INTERNAL "")
    add_library(nwnx_pgconnect STATIC "${CMAKE_CURRENT_LIST_DIR}/PgConnect.cpp")
    set_target_properties(nwnx_pgconnect PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(nwnx_pgconnect PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${POSTGRESQL_INCLUDE_DIR}")
    target_link_libraries(nwnx_pgconnect PUBLIC ${POSTGRESQL_LIBRARY})
else()
    set(PGCONNECT_FOUND FALSE CACHE INTERNAL "")
endif()
