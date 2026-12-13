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
-- Functions are executable by PUBLIC when created. Only the global form of this default takes that away: an
-- IN SCHEMA default can add grants but never remove the global one, so it changes nothing.
ALTER DEFAULT PRIVILEGES REVOKE EXECUTE ON FUNCTIONS FROM PUBLIC;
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

-- Created after the grants: the game role may not call it.
CREATE FUNCTION api.not_granted(args jsonb) RETURNS jsonb LANGUAGE sql AS $$ SELECT args $$;
