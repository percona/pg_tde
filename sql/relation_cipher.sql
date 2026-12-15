\! rm -f '/tmp/pg_tde_test_keyring.per'

CREATE EXTENSION pg_tde;

SELECT pg_tde_add_database_key_provider_file('file-vault','/tmp/pg_tde_test_keyring.per');
SELECT pg_tde_create_key_using_database_key_provider('test-db-key','file-vault');
SELECT pg_tde_set_key_using_database_key_provider('test-db-key','file-vault');

SHOW pg_tde.cipher;

CREATE TABLE test_enc_128 (
  id SERIAL,
  t TEXT,
  PRIMARY KEY (id)
) USING tde_heap;

CREATE TABLE test_plain (
  id SERIAL,
  PRIMARY KEY (id)
) USING heap;

CREATE TABLE test_part (
  id SERIAL,
  PRIMARY KEY (id)
) PARTITION BY RANGE (id);

CREATE VIEW test_view AS SELECT * FROM test_enc_128;

SELECT relname, pg_tde_relation_cipher(relname) FROM (VALUES ('test_enc_128'), ('test_enc_128_pkey'), ('test_enc_128_id_seq'), ('test_plain'), ('test_plain_pkey'), ('test_plain_id_seq'), ('test_part'), ('test_view')) AS r (relname) ORDER BY relname;

SELECT pg_tde_relation_cipher(reltoastrelid) FROM pg_class WHERE oid = 'test_enc_128'::regclass;

SET pg_tde.cipher = 'aes_256';

CREATE TABLE test_enc_256 (
  id SERIAL,
  t TEXT,
  PRIMARY KEY (id)
) USING tde_heap;

CREATE TEMP TABLE test_temp_enc (
  id SERIAL,
  PRIMARY KEY (id)
) USING tde_heap;

CREATE TEMP TABLE test_temp_plain (
  id SERIAL,
  PRIMARY KEY (id)
) USING heap;

-- Changing the cipher does not affect existing relations
SELECT relname, pg_tde_relation_cipher(relname) FROM (VALUES ('test_enc_128'), ('test_enc_128_pkey'), ('test_enc_128_id_seq'), ('test_enc_256'), ('test_enc_256_pkey'), ('test_enc_256_id_seq'), ('test_temp_enc'), ('test_temp_plain')) AS r (relname) ORDER BY relname;

SELECT pg_tde_relation_cipher(reltoastrelid) FROM pg_class WHERE oid = 'test_enc_256'::regclass;

-- Relations which do not exist are not an error
SELECT pg_tde_relation_cipher(0::regclass);

-- Rewriting a relation encrypts it with the current cipher
-- TODO: That probably should not be like that, as rewriting a relation should not change its encryption cipher.
VACUUM FULL test_enc_128;

SELECT relname, pg_tde_relation_cipher(relname) FROM (VALUES ('test_enc_128'), ('test_enc_128_pkey'), ('test_enc_128_id_seq')) AS r (relname) ORDER BY relname;

SELECT pg_tde_relation_cipher(reltoastrelid) FROM pg_class WHERE oid = 'test_enc_128'::regclass;

SELECT relname, pg_tde_relation_cipher(oid) FROM pg_class WHERE relnamespace = 'public'::regnamespace AND pg_tde_is_encrypted(oid) ORDER BY relname;

SELECT pg_tde_relation_cipher(NULL);

RESET pg_tde.cipher;

DROP VIEW test_view;
DROP TABLE test_temp_plain;
DROP TABLE test_temp_enc;
DROP TABLE test_part;
DROP TABLE test_plain;
DROP TABLE test_enc_256;
DROP TABLE test_enc_128;

DROP EXTENSION pg_tde;
