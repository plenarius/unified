#!/usr/bin/env bash
# Runs the PostgresNWN harness against a throwaway postgres:17 (Docker), then the outage check (a Postgres restart).
#   Plugins/PostgresNWN/Tests/run.sh [BUILD_DIR]     BUILD_DIR defaults to ./build; the harness target must be built:
#   cmake --build build --target PostgresNWNHarness  (in nwnxee/builder, which has libpq)
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
BUILD=$(cd "${1:-$ROOT/build}" && pwd)
NAME=pgnwn-test-$$
NET=$NAME-net
IMAGE=${PGNWN_RUNNER_IMAGE:-nwnxee/builder:latest}

cleanup() { docker rm -f "$NAME" > /dev/null 2>&1 || true; docker network rm "$NET" > /dev/null 2>&1 || true; }
trap cleanup EXIT

docker network create "$NET" > /dev/null
docker run -d --name "$NAME" --network "$NET" -e POSTGRES_PASSWORD=admin -e POSTGRES_INITDB_ARGS=--encoding=UTF8 \
    -v "$HERE/schema.sql:/docker-entrypoint-initdb.d/schema.sql:ro" postgres:17 > /dev/null
for _ in $(seq 120); do
    docker exec "$NAME" pg_isready -h 127.0.0.1 -U postgres > /dev/null 2>&1 && \
        docker exec "$NAME" psql -h 127.0.0.1 -U postgres -tAc "SELECT 1 FROM pg_proc WHERE proname = 'null_result'" 2>/dev/null | grep -q 1 && break
    sleep 1
done

harness() {
    docker run --rm --network "$NET" -v "$BUILD:/build:ro" -e PGNWN_HOST="$NAME" \
        -e PGNWN_ADMIN="host=$NAME user=postgres password=admin" "$IMAGE" /build/Plugins/PostgresNWN/PostgresNWNHarness "$@"
}

rc=0
echo "== ci"
harness ci || rc=1

echo "== outage (Postgres restarts 3 s in)"
( sleep 3; docker restart -t 2 "$NAME" > /dev/null ) &
harness outage 15 || rc=1
wait
exit $rc
