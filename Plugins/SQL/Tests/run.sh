#!/usr/bin/env bash
# Runs SqlTxHarness against throwaway MariaDB and Postgres servers (Docker), and SQLite.
#   Plugins/SQL/Tests/run.sh [BUILD_DIR]     BUILD_DIR defaults to ./build; build the harness first, in nwnxee/builder:
#   cmake --build build --target SqlTxHarness
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
BUILD=$(cd "${1:-$ROOT/build}" && pwd)
NAME=sqltx-$$
NET=$NAME-net
IMAGE=${SQLTX_RUNNER_IMAGE:-nwnxee/builder:latest}
MARIADB=${SQLTX_MARIADB:-mariadb:10.11}

cleanup() { docker rm -f "$NAME-my" "$NAME-pg" > /dev/null 2>&1 || true; docker network rm "$NET" > /dev/null 2>&1 || true; }
trap cleanup EXIT

docker network create "$NET" > /dev/null
docker run -d --name "$NAME-my" --network "$NET" -e MARIADB_ROOT_PASSWORD=test -e MARIADB_DATABASE=tx "$MARIADB" > /dev/null
docker run -d --name "$NAME-pg" --network "$NET" -e POSTGRES_PASSWORD=test -e POSTGRES_DB=tx postgres:17 > /dev/null
for _ in $(seq 120); do
    docker exec "$NAME-my" mariadb -uroot -ptest -e 'SELECT 1' tx > /dev/null 2>&1 && \
        docker exec "$NAME-pg" pg_isready -h 127.0.0.1 -U postgres -d tx > /dev/null 2>&1 && break
    sleep 1
done


rc=0
docker run --rm --network "$NET" -v "$BUILD:/build:ro" -e NWNX_SQL_HOST="$NAME-my" -e NWNX_SQL_USERNAME=root \
    -e NWNX_SQL_PASSWORD=test -e NWNX_SQL_DATABASE=tx "$IMAGE" /build/Plugins/SQL/SqlTxHarness mysql || rc=1
docker run --rm --network "$NET" -v "$BUILD:/build:ro" -e NWNX_SQL_HOST="$NAME-pg" -e NWNX_SQL_USERNAME=postgres \
    -e NWNX_SQL_PASSWORD=test -e NWNX_SQL_DATABASE=tx "$IMAGE" /build/Plugins/SQL/SqlTxHarness postgres || rc=1
docker run --rm -v "$BUILD:/build:ro" -e SQLTX_USERDIR=/tmp -e NWNX_SQL_DATABASE=tx "$IMAGE" \
    sh -c 'mkdir -p /tmp/database && /build/Plugins/SQL/SqlTxHarness sqlite' || rc=1
exit $rc
