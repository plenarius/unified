-- Test schema for NWNX_PostgresNWN: the game role may only EXECUTE functions in schema api.
DROP SCHEMA IF EXISTS api CASCADE;
DO $$ BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'game_server') THEN
        CREATE ROLE game_server LOGIN;
    END IF;
END $$;
ALTER ROLE game_server PASSWORD 'pa ss''w"rd x';
REVOKE ALL ON SCHEMA public FROM game_server;
CREATE SCHEMA api;
REVOKE ALL ON ALL FUNCTIONS IN SCHEMA api FROM PUBLIC;
ALTER DEFAULT PRIVILEGES IN SCHEMA api REVOKE EXECUTE ON FUNCTIONS FROM PUBLIC;
GRANT USAGE ON SCHEMA api TO game_server;

CREATE FUNCTION api.echo(args jsonb) RETURNS jsonb LANGUAGE sql AS $$ SELECT args $$;

-- The UTF-8 bytes Postgres holds for args->>'s', as hex.
CREATE FUNCTION api.utf8_hex(args jsonb) RETURNS jsonb LANGUAGE sql AS
$$ SELECT to_jsonb(encode(convert_to(args->>'s', 'UTF8'), 'hex')) $$;

CREATE FUNCTION api.fail(args jsonb) RETURNS jsonb LANGUAGE plpgsql AS
$$ BEGIN RAISE EXCEPTION 'refusé: %', args->>'why' USING ERRCODE = 'P0001'; END $$;

CREATE FUNCTION api.sleep_ms(args jsonb) RETURNS jsonb LANGUAGE sql AS
$$ SELECT args FROM pg_sleep((args->>'ms')::int / 1000.0) $$;

CREATE FUNCTION api.lock_wait(args jsonb) RETURNS jsonb LANGUAGE sql AS
$$ SELECT args FROM (SELECT pg_advisory_xact_lock((args->>'key')::bigint)) s $$;

CREATE FUNCTION api.null_result(args jsonb) RETURNS jsonb LANGUAGE sql AS $$ SELECT NULL::jsonb $$;

-- Ends the caller's own connection mid-call, for the in-game fail-closed test (a role may end its own backends).
CREATE FUNCTION api.test_kill_self(args jsonb) RETURNS jsonb LANGUAGE plpgsql AS
$$ BEGIN PERFORM pg_terminate_backend(pg_backend_pid()); PERFORM pg_sleep(1); RETURN NULL; END $$;

GRANT EXECUTE ON ALL FUNCTIONS IN SCHEMA api TO game_server;

-- LISTEN/NOTIFY: the game role notifies through a function, as a real API would.
CREATE FUNCTION api.test_notify(args jsonb) RETURNS jsonb LANGUAGE sql AS
$$ SELECT to_jsonb(true) FROM (SELECT pg_notify(args->>'channel', args->>'payload')) s $$;

-- Objects stored as ObjectToJson by key; the functions own the table, the game role only calls them.
CREATE TABLE api.test_objects (key text PRIMARY KEY, object jsonb NOT NULL);
REVOKE ALL ON api.test_objects FROM PUBLIC;
CREATE FUNCTION api.test_store_object(args jsonb) RETURNS jsonb LANGUAGE sql SECURITY DEFINER SET search_path = api AS $$
    INSERT INTO api.test_objects (key, object) VALUES (args->>'key', args->'object')
    ON CONFLICT (key) DO UPDATE SET object = EXCLUDED.object
    RETURNING jsonb_build_object('stored', key)
$$;
CREATE FUNCTION api.test_load_object(args jsonb) RETURNS jsonb LANGUAGE sql SECURITY DEFINER SET search_path = api AS
$$ SELECT object FROM api.test_objects WHERE key = args->>'key' $$;
-- Rows and objects (bytea). A once-only insert reports whether it inserted by the rows it returns.
CREATE TABLE api.test_once_rows (key text PRIMARY KEY);
REVOKE ALL ON api.test_once_rows FROM PUBLIC;
CREATE FUNCTION api.test_once(args jsonb) RETURNS SETOF text LANGUAGE sql SECURITY DEFINER SET search_path = api AS $$
    INSERT INTO api.test_once_rows (key) VALUES (args->>'key') ON CONFLICT DO NOTHING RETURNING key
$$;
CREATE FUNCTION api.test_types(args jsonb)
    RETURNS TABLE (b boolean, f boolean, i int, big bigint, d float8, n numeric, nan float8, j jsonb, t text, u uuid,
                   nul text, raw bytea)
    LANGUAGE sql AS $$
    SELECT true, false, -7, 9007199254740993, 1.5, 12.25, 'NaN'::float8, '{"a":[1,null]}'::jsonb, 'café'::text,
           '00000000-0000-0000-0000-000000000001'::uuid, NULL::text, '\x00ff41'::bytea
$$;
CREATE FUNCTION api.test_scalar_count(args jsonb) RETURNS int LANGUAGE sql AS $$ SELECT 3 $$;
CREATE FUNCTION api.test_no_rows(args jsonb) RETURNS SETOF int LANGUAGE sql AS $$ SELECT 1 WHERE false $$;
-- Echoes the objects sent, in order, with their sizes and md5s.
CREATE FUNCTION api.test_objects_echo(args jsonb, objects bytea[]) RETURNS TABLE (n int, len int, md5 text, o bytea)
    LANGUAGE sql AS $$
    SELECT ord::int, length(x), md5(x), x FROM unnest(objects) WITH ORDINALITY AS u(x, ord) ORDER BY ord
$$;
CREATE FUNCTION api.test_objects_count(args jsonb, objects bytea[]) RETURNS jsonb LANGUAGE sql AS
$$ SELECT jsonb_build_object('count', cardinality(objects), 'key', args->'key') $$;
-- Objects stored as bytea by key, as NWNX_SQL's object blobs.
CREATE TABLE api.test_blobs (key text PRIMARY KEY, object bytea NOT NULL);
REVOKE ALL ON api.test_blobs FROM PUBLIC;
CREATE FUNCTION api.test_store_blobs(args jsonb, objects bytea[]) RETURNS SETOF text LANGUAGE sql SECURITY DEFINER
    SET search_path = api AS $$
    INSERT INTO api.test_blobs (key, object)
    SELECT (args->>'key') || '/' || ord, x FROM unnest(objects) WITH ORDINALITY AS u(x, ord)
    ON CONFLICT (key) DO UPDATE SET object = EXCLUDED.object
    RETURNING key
$$;
CREATE FUNCTION api.test_load_blobs(args jsonb) RETURNS TABLE (key text, object bytea) LANGUAGE sql SECURITY DEFINER
    SET search_path = api AS $$
    SELECT key, object FROM api.test_blobs WHERE key LIKE (args->>'key') || '/%' ORDER BY key
$$;
CREATE FUNCTION api.test_garbage_blob(args jsonb) RETURNS bytea LANGUAGE sql AS $$ SELECT '\x0102'::bytea $$;
REVOKE ALL ON ALL FUNCTIONS IN SCHEMA api FROM PUBLIC;
GRANT EXECUTE ON ALL FUNCTIONS IN SCHEMA api TO game_server;
