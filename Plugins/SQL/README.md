@page sql Readme
@ingroup sql

General data access, storage and manipulation of persistent data in a database.

## Migration
@ref sql_migrate "Migration from Legacy NWNX"

## Environment Variables

### NWNX_SQL_TYPE

Controls the target database type used at runtime.

Possible values (case insensitive):

* ``MYSQL``
* ``POSTGRESQL``
* ``SQLITE``

__Example__

```
export NWNX_SQL_TYPE=POSTGRESQL
```

### NWNX_SQL_HOST

Host name where the database resides.  Typically ``localhost`` but can be any valid host name or IP address.

Not used if using SQLite.

__Example__

```
export NWNX_SQL_HOST=localhost
```

### NWNX_SQL_PORT

The port for the database connection. If left unset it will use the default port.

Only used by MySQL.

__Example__

```
export NWNX_SQL_PORT=3307
```

### NWNX_SQL_USERNAME

Database username used for the connection.

Not used if using SQLite.

__Example__

```
export NWNX_SQL_USERNAME=nwn_db
```

### NWNX_SQL_PASSWORD

Password for the database connection.

Not used if using SQLite.

__Example__

```
export NWNX_SQL_PASSWORD=lathander_rulez
```

### NWNX_SQL_DATABASE

The database to connect to.

The filename of the database when using SQLite, it is stored in the UserDirectory/database folder.

__Example__

```
export NWNX_SQL_DATABASE=mymodulename
```

### NWNX_SQL_CONNINFO

PostgreSQL only: a libpq connection string or URI (`host=db port=5432 user=nwn dbname=nwn` or
`postgresql://nwn@db/nwn`). If set, `NWNX_SQL_HOST`, `PORT`, `USERNAME`, `PASSWORD`, `DATABASE` and `SSL_MODE` are
ignored. With PostgreSQL, an unset `NWNX_SQL_USERNAME` or `NWNX_SQL_PASSWORD` falls back to libpq's defaults
(`PGUSER`, `PGPASSWORD`, `.pgpass`).

__Example__

```
export NWNX_SQL_CONNINFO="postgresql://nwn@db.example.com/nwn?sslmode=require"
```

### NWNX_SQL_CONNECT_TIMEOUT

PostgreSQL only: seconds to wait for a connection before giving up (default 2; `0` waits as long as the OS does, as
before). The connection also uses TCP keepalives, so a dead server is noticed between queries.

__Example__

```
export NWNX_SQL_CONNECT_TIMEOUT=5
```

### NWNX_SQL_LOG_SLOW_MS

Logs a warning, `Slow SQL query`, for each query that takes at least this many milliseconds, so slow queries show even when the per-query INFO lines are off (it needs `NWNX_SQL_LOG_LEVEL` 4 or higher). Unset or `0`: off.

__Example__

```
export NWNX_SQL_LOG_SLOW_MS=50
```

### NWNX_SQL_LOG_QUERY_TEXT

With `NWNX_CORE_LOG_FORMAT=json`, each query is one record with `query_id`, `query`, `rows` or `results`, `ms`, `db` and, on failure, `err`. Set this to `false` to leave the query text out of those records. Text lines always include it. Default: `true`.

### NWNX_SQL_QUERY_METRICS

Export query execution metrics.

The Metrics_InfluxDB plugin and a visualizer like Grafana are required to view these metrics.

__Example__

```
export NWNX_SQL_QUERY_METRICS=true
```

### NWNX_SQL_QUERY_METRICS_ID_AS_FIELD

Send the query ID as a field instead of a tag in the `SQLQueries` measurement. Each query is then pushed as its own point in a single series.

With the ID as a tag (the default), every query creates a new InfluxDB series, so a long running server can reach InfluxDB's `max-values-per-tag` limit (default 100000) and its query metrics stop being written.

__Example__

```
export NWNX_SQL_QUERY_METRICS_ID_AS_FIELD=true
```

### NWNX_SQL_USE_UTF8

Convert all strings going between the database and game to/from UTF8

This takes into account the core locale as well.

__Example__

```
export NWNX_SQL_USE_UTF8=true
```

### NWNX_SQL_CHARACTER_SET

Set the connection's character set to be used.

Only supported on mysql and pgsql. For sqlite this can be achieved with a query.

__Examples (MySQL)__

```
export NWNX_SQL_CHARACTER_SET=utf8
export NWNX_SQL_CHARACTER_SET=cp1251
```

__Examples (PostgreSQL)__

```
export NWNX_SQL_CHARACTER_SET=WIN1252
```

(see https://www.postgresql.org/docs/current/multibyte.html for list)

## Transactions and reconnects

A dropped connection takes its open transaction with it: the server rolls it back. When the plugin reconnects with a
transaction open, it refuses every statement until the script sends `ROLLBACK` (which succeeds) or `COMMIT` (which
fails), so the rest of the transaction can't commit piece by piece. `NWNX_SQL_GetTransactionLost()` tells a script
its transaction is gone. A script that ends without either is let go at the end of the server frame.

Tests against real servers: `Plugins/SQL/Tests/run.sh` (build the `SqlTxHarness` target first).
