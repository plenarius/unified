@page postgresnwn Readme
@ingroup postgresnwn

Calls stored functions in a Postgres database from NWScript: `NWNX_PostgresNWN_Call("bank_deposit", jArgs)` runs
`api.bank_deposit` with `jArgs` as jsonb and returns its jsonb result. The plugin knows nothing about what the functions do;
the database's grants decide what the server may call. It runs beside NWNX_SQL, which can stay on another database.

It does nothing unless `NWNX_POSTGRESNWN_HOST` or `NWNX_POSTGRESNWN_CONNINFO` is set (and the plugin isn't skipped):
every call then fails with `offline`. Needs libpq at build time and at run time (the NWNX images have it).

## Environment Variables

| Variable Name                         | Value  | Default     | Notes |
| ------------------------------------- | :----: | ----------- | ----- |
| `NWNX_POSTGRESNWN_CONNINFO`           | string |             | A libpq connection string or URI. If set, the six below are ignored. |
| `NWNX_POSTGRESNWN_HOST`               | string |             | Required unless `CONNINFO` is set. |
| `NWNX_POSTGRESNWN_PORT`               | int    | 5432        | |
| `NWNX_POSTGRESNWN_USERNAME`           | string |             | Unset: libpq's default (`PGUSER`, then the OS user). |
| `NWNX_POSTGRESNWN_PASSWORD`           | string |             | Unset: libpq's default (`PGPASSWORD`, `.pgpass`). Spaces and quotes are fine. Never logged. |
| `NWNX_POSTGRESNWN_DATABASE`           | string |             | Unset: the user's own database. |
| `NWNX_POSTGRESNWN_SSL_MODE`           | string | `disable`   | libpq `sslmode`. |
| `NWNX_POSTGRESNWN_SCHEMA`             | string | `api`       | The schema the functions are in. |
| `NWNX_POSTGRESNWN_CONNECT_TIMEOUT`    | int    | 2           | Seconds for each connection attempt. |
| `NWNX_POSTGRESNWN_TIMEOUT_MS`         | int    | 1500        | Postgres `statement_timeout`. |
| `NWNX_POSTGRESNWN_DEADLINE_SLACK_MS`  | int    | 1000 + TIMEOUT_MS / 2 | How much longer the plugin waits for Postgres's own timeout error before it calls the network hung (`indeterminate`, offline). Covers the network round trip and a pooler's queue; raise it behind a busy pgbouncer. |
| `NWNX_POSTGRESNWN_LOCK_TIMEOUT_MS`    | int    | 500         | Postgres `lock_timeout`, advisory locks included. |
| `NWNX_POSTGRESNWN_RECONNECT_MAX_MS`   | int    | 10000       | Reconnect attempts start 250 ms apart and double up to this. |
| `NWNX_POSTGRESNWN_APPLICATION_NAME`   | string | `nwserver`  | Shown in `pg_stat_activity`. |

The connection always uses `client_encoding=UTF8`, TCP keepalives and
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
| `bad argument: ` + why   | The argument can't be sent (a string that isn't valid UTF-8); nothing was sent. |
| `bad result: not json`   | |

NWScript json holds UTF-8, so text reaches Postgres exactly; error messages are converted to the game's code page.
The game's own `JsonGetString()` turns the code page's 0x80-0x9F characters (typographic quotes, dashes) into `?`
on the way back, whatever the plugin does, unless `NWNX_TWEAKS_FIX_CP1252_FROM_UTF8` is on; accented letters
come back fine.

## Permissions

Postgres lets PUBLIC, so every role, execute a new function. Take that away with the global default, for the role
that will own the functions, before creating any:

```sql
ALTER DEFAULT PRIVILEGES FOR ROLE fn_owner REVOKE EXECUTE ON FUNCTIONS FROM PUBLIC;
REVOKE EXECUTE ON ALL FUNCTIONS IN SCHEMA api FROM PUBLIC;  -- the ones that already exist
GRANT USAGE ON SCHEMA api TO game_server;
GRANT EXECUTE ON FUNCTION api.bank_deposit(jsonb) TO game_server;  -- each function the game may call
```

`ALTER DEFAULT PRIVILEGES IN SCHEMA api REVOKE ... FROM PUBLIC` looks the same but does nothing: a per-schema default
can only add grants to the global one. With it, a function added later (an admin or import function in `api`) is
callable by the game's role. `Tests/schema.sql` checks this with a function it never grants.

## Failing closed

While the connection is down every call fails at once with `offline`; a thread of the plugin reconnects, so the game
never waits on DNS or a connect, at startup either: the plugin starts offline and its first connection is made by that
thread, normally within moments. If Postgres is down at startup, the plugin still loads and comes online later.

## Events

Signalled on the module through NWNX_Events, once per change of state. The first connection counts as one
(`CONNECTION_RESTORED`). A change before the module has loaded is held, and the latest one is signalled once it has.

| Event                                     | Data |
| ----------------------------------------- | ---- |
| `NWNX_ON_POSTGRESNWN_CONNECTION_LOST`     | `REASON` |
| `NWNX_ON_POSTGRESNWN_CONNECTION_RESTORED` | `DOWNTIME_MS` |

## Tests

`Tests/run.sh` runs the standalone harness against a throwaway `postgres:17` (the fork's CI runs its `ci` part with a
Postgres service). `Tests/game/` holds tests for an in-game test runner with `Tests/docker-compose.pg.yml` added to
its compose files.
