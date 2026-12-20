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
| `NWNX_POSTGRESNWN_APPLICATION_NAME`   | string | `nwserver`  | Shown in `pg_stat_activity`; the async connection adds `-async`. |
| `NWNX_POSTGRESNWN_ASYNC`              | bool   | `y`         | Opens the second connection `CallAsync` uses. `n`: `CallAsync` fails with `offline`. |
| `NWNX_POSTGRESNWN_ASYNC_TIMEOUT_MS`   | int    | 30000       | `statement_timeout` of the async connection. |
| `NWNX_POSTGRESNWN_ASYNC_QUEUE_MAX`    | int    | 10000       | Async calls waiting at most; more fail at once with `queue full`. |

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

NWScript json holds UTF-8, so text reaches Postgres exactly: the game's cp1252 text arrives as Unicode (0x92 as
U+2019), as a website writes it. Error messages are converted to the game's code page. On the way back the game's own
`JsonGetString()` keeps accented letters but turns the code page's 0x80-0x9F characters (typographic quotes, dashes)
into `?`, whatever the plugin does, unless `NWNX_TWEAKS_FIX_CP1252_FROM_UTF8` is on: then they come back as their
cp1252 bytes, and so does U+0080-U+009F (text an older tool stored one character a byte).

## Failing closed

While the connection is down every call fails at once with `offline`; a thread of the plugin reconnects, so the game
never waits on DNS or a connect, at startup either: the plugin starts offline and its first connection is made by that
thread, normally within moments. If Postgres is down at startup, the plugin still loads and comes online later.

At shutdown both connections stay open until the server has removed its players, so calls from `OnClientLeave`
still land; async calls still queued then are dropped, and no async result is delivered once shutdown begins.

## Async calls

`NWNX_PostgresNWN_CallAsync` sends a call on a second connection, from a thread of the plugin's own, and returns its ID
at once: a long read never holds up the game, the sync calls or other plugins' async work. Results come back in order
on the main thread as `NWNX_ON_POSTGRESNWN_ASYNC_RESULT`, and to the call's script if it named one; both read the
result with `NWNX_PostgresNWN_GetAsyncResult()`, which has the same errors as `Call`. While that connection is down
`CallAsync` fails at once with `offline`; a call queued when it drops gets `offline` or `indeterminate` like a sync one.

## LISTEN/NOTIFY

`NWNX_PostgresNWN_Listen(sChannel)` listens on the sync connection. Once a frame, and only while a channel is
listened to, the plugin reads what that connection received without waiting, and signals each notification. Channels
are listened to again after a reconnect; notifications sent while it was down are lost, as Postgres keeps none.

## Rows

`NWNX_PostgresNWN_CallRows("kit_claim", jArgs)` runs `SELECT * FROM api.kit_claim(jArgs)` and returns every row
as a json array of objects, column name to value. Columns keep their type: `bool` is a json boolean (not `t`/`f`),
integers, floats and `numeric` are numbers, `json`/`jsonb` are json, `bytea` is an object (below), NULL is null, and
anything else is its text.

The row count is how a function reports what it changed. A once-only payout:

```sql
CREATE FUNCTION api.kit_claim(args jsonb) RETURNS SETOF bigint LANGUAGE sql AS $$
    INSERT INTO kit_claims (pc, kit) VALUES (CAST(args->>'pc' AS bigint), args->>'kit')
    ON CONFLICT DO NOTHING RETURNING pc
$$;
```

`JsonGetLength(NWNX_PostgresNWN_CallRows("kit_claim", jArgs))` is 1 when the row was inserted and 0 when it was
there already. `CallRowsAsync` does the same on the async connection.

## Objects

Objects travel as `bytea`, in the binary format NWNX_SQL stores (the object's GFF with its local variables and
effects), so blobs copied from NWNX_SQL tables load as they are. Every call takes `jObjects`, a json array of
`ObjectToString()` values; with it the function gets a second argument of type `bytea[]` holding them, in order, sent
in Postgres's binary format (no escaping):

```sql
CREATE FUNCTION api.bank_deposit(args jsonb, objects bytea[]) RETURNS jsonb ...
```

A `bytea` column in a `CallRows` result holds an index instead: `NWNX_PostgresNWN_GetObject(n, lLoc, oOwner)`
creates that object, an item in `oOwner` (or at `lLoc` if the owner can't take it), anything else at `lLoc`. The
cells stay until the next `CallRows`; during an async rows result they are that result's. Creatures, items,
placeables, waypoints, stores, doors and triggers can be sent; anything else fails with `bad argument` and nothing is
sent.

`NWNX_PostgresNWN_StoreObject(oItem, "store_fn", jKey)` and `NWNX_PostgresNWN_LoadObject("load_fn", jKey, lLoc,
oOwner)` do the same through `ObjectToJson` as `jsonb`, for tables that want to read the object's fields. An object
whose UUID is in use already gets a new one when loaded, and a stackable item loaded into an owner can merge into a
stack there.

## Events

Signalled on the module through NWNX_Events, once per change of state. The first connection counts as one
(`CONNECTION_RESTORED`). A change before the module has loaded is held, and the latest one is signalled once it has.

| Event                                     | Data |
| ----------------------------------------- | ---- |
| `NWNX_ON_POSTGRESNWN_CONNECTION_LOST`     | `REASON` |
| `NWNX_ON_POSTGRESNWN_CONNECTION_RESTORED` | `DOWNTIME_MS` |
| `NWNX_ON_POSTGRESNWN_NOTIFY`              | `CHANNEL`, `PAYLOAD`, `PID` |
| `NWNX_ON_POSTGRESNWN_ASYNC_RESULT`        | `ID`, `FUNCTION`, `ERROR` (empty on success) |

Notifications and async results that arrive before the module has loaded are all kept, in order, and delivered once
it has.

## Tests

`Tests/run.sh` runs the standalone harness against a throwaway `postgres:17` (the fork's CI runs its `ci` part with a
Postgres service). `Tests/game/` holds tests for an in-game test runner with `Tests/docker-compose.pg.yml` added to
its compose files.
