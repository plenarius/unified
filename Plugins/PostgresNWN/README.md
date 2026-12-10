@page postgresnwn Readme
@ingroup postgresnwn

Calls stored functions in a Postgres database from NWScript: `NWNX_PostgresNWN_Call("bank_deposit", jArgs)` runs
`api.bank_deposit` with `jArgs` as jsonb and returns its jsonb result. The plugin knows nothing about what the functions do;
the database's grants decide what the server may call. It runs beside NWNX_SQL, which can stay on another database.

Off unless enabled (`NWNX_POSTGRESNWN_SKIP=n`). Needs libpq at build time and at run time (the NWNX images have it).

## Environment Variables

| Variable Name                         | Value  | Default     | Notes |
| ------------------------------------- | :----: | ----------- | ----- |
| `NWNX_POSTGRESNWN_CONNINFO`           | string |             | A libpq connection string or URI. If set, the six below are ignored. |
| `NWNX_POSTGRESNWN_HOST`               | string | `localhost` | |
| `NWNX_POSTGRESNWN_PORT`               | int    | 5432        | |
| `NWNX_POSTGRESNWN_USERNAME`           | string |             | Unset: libpq's default (`PGUSER`, then the OS user). |
| `NWNX_POSTGRESNWN_PASSWORD`           | string |             | Unset: libpq's default (`PGPASSWORD`, `.pgpass`). Spaces and quotes are fine. Never logged. |
| `NWNX_POSTGRESNWN_DATABASE`           | string |             | Unset: the user's own database. |
| `NWNX_POSTGRESNWN_SSL_MODE`           | string | `disable`   | libpq `sslmode`. |
| `NWNX_POSTGRESNWN_SCHEMA`             | string | `api`       | The schema the functions are in. |
| `NWNX_POSTGRESNWN_TIMEOUT_MS`         | int    | 1500        | Postgres `statement_timeout`; the plugin gives up 250 ms later if the network hangs. |
| `NWNX_POSTGRESNWN_LOCK_TIMEOUT_MS`    | int    | 500         | Postgres `lock_timeout`, advisory locks included. |
| `NWNX_POSTGRESNWN_RECONNECT_MAX_MS`   | int    | 10000       | Reconnect attempts start 250 ms apart and double up to this. |
| `NWNX_POSTGRESNWN_APPLICATION_NAME`   | string | `nwserver`  | Shown in `pg_stat_activity`. |

The connection always uses `client_encoding=UTF8`, a 2 s connect timeout, TCP keepalives and
`idle_in_transaction_session_timeout=5s`.

## Calls

A call waits for its result on the main thread, so keep functions short. On failure `Call` returns a json null and
`JsonGetError()` says why:

| Error                    | Meaning |
| ------------------------ | ------- |
| `offline`                | Not connected; nothing was sent. |
| `bad function name`      | The name isn't `[a-z_][a-z0-9_]*`; nothing was sent. |
| `timeout`                | Statement or lock timeout; nothing was committed. The connection stays. |
| `indeterminate: ` + why  | The connection was lost during the call: it may or may not have committed. Give functions that change data an operation id they can be asked about later. |
| SQLSTATE `: ` message    | The function raised an error (`42883`: no such function, or no EXECUTE grant). Nothing was committed. |
| `bad result: not json`   | |

NWScript json holds UTF-8, so text reaches Postgres exactly; error messages are converted to the game's code page.
The game's own `JsonGetString()` turns the code page's 0x80-0x9F characters (typographic quotes, dashes) into `?`
on the way back, whatever the plugin does; accented letters come back fine.

## Failing closed

While the connection is down every call fails at once with `offline`; a thread of the plugin reconnects, so the game
never waits on DNS or a connect. If Postgres is down at startup, the plugin still loads and comes online later.

## Events

Signalled on the module through NWNX_Events, once per change of state:

| Event                                     | Data |
| ----------------------------------------- | ---- |
| `NWNX_ON_POSTGRESNWN_CONNECTION_LOST`     | `REASON` |
| `NWNX_ON_POSTGRESNWN_CONNECTION_RESTORED` | `DOWNTIME_MS` |

## Tests

`Tests/run.sh` runs the standalone harness against a throwaway `postgres:17` (the fork's CI runs its `ci` part with a
Postgres service). `Tests/game/` holds in-game tests for a test runner with `Tests/docker-compose.pg.yml` added to its
compose files.
