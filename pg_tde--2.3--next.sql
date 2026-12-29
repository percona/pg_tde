-- complain if script is sourced in psql, rather than via CREATE EXTENSION
\echo Use "ALTER EXTENSION pg_tde UPDATE TO 'next'" to load this file. \quit

CREATE FUNCTION pg_tde_relation_cipher(relation regclass)
RETURNS text
STRICT
LANGUAGE c
AS 'MODULE_PATHNAME';
