-- Test schema for NWNX_PostgresNWN: the game role may only EXECUTE functions in schema api.
\set ON_ERROR_STOP on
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

GRANT EXECUTE ON ALL FUNCTIONS IN SCHEMA api TO game_server;
