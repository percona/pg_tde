-- complain if script is sourced in psql, rather than via CREATE EXTENSION
\echo Use "CREATE EXTENSION pg_tde" to load this file. \quit

-- Key Provider Management
CREATE FUNCTION pg_tde_add_database_key_provider(type text, name text, options json)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_add_database_key_provider(text, text, json) FROM PUBLIC;

CREATE FUNCTION pg_tde_add_database_key_provider_file(provider_name text, file_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_add_database_key_provider('file', provider_name,
                json_object('path' VALUE file_path));
END;

CREATE FUNCTION pg_tde_add_database_key_provider_vault_v2(provider_name text,
                                                          vault_url text,
                                                          vault_mount_path text,
                                                          vault_token_path text,
                                                          vault_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_add_database_key_provider('vault-v2', provider_name,
                            json_object('url' VALUE vault_url,
                            'mountPath' VALUE vault_mount_path,
                            'tokenPath' VALUE vault_token_path,
                            'caPath' VALUE vault_ca_path));
END;

CREATE FUNCTION pg_tde_add_database_key_provider_kmip(provider_name text,
                                                      kmip_host text,
                                                      kmip_port int,
                                                      kmip_cert_path text,
                                                      kmip_key_path text,
                                                      kmip_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_add_database_key_provider('kmip', provider_name,
                            json_object('host' VALUE kmip_host,
                            'port' VALUE kmip_port,
                            'certPath' VALUE kmip_cert_path,
                            'keyPath' VALUE kmip_key_path,
                            'caPath' VALUE kmip_ca_path));
END;

CREATE FUNCTION pg_tde_list_all_database_key_providers(OUT id int,
                                                       OUT name text,
                                                       OUT type text,
                                                       OUT options json)
RETURNS SETOF record
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_list_all_database_key_providers() FROM PUBLIC;

CREATE FUNCTION pg_tde_list_all_global_key_providers(OUT id int,
                                                     OUT name text,
                                                     OUT type text,
                                                     OUT options json)
RETURNS SETOF record
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_list_all_global_key_providers() FROM PUBLIC;

-- Global Tablespace Key Provider Management
CREATE FUNCTION pg_tde_add_global_key_provider(type text, name text, options json)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_add_global_key_provider(text, text, json) FROM PUBLIC;

CREATE FUNCTION pg_tde_add_global_key_provider_file(provider_name text, file_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_add_global_key_provider('file', provider_name,
                json_object('path' VALUE file_path));
END;

CREATE FUNCTION pg_tde_add_global_key_provider_vault_v2(provider_name text,
                                                        vault_url text,
                                                        vault_mount_path text,
                                                        vault_token_path text,
                                                        vault_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_add_global_key_provider('vault-v2', provider_name,
                            json_object('url' VALUE vault_url,
                            'mountPath' VALUE vault_mount_path,
                            'tokenPath' VALUE vault_token_path,
                            'caPath' VALUE vault_ca_path));
END;

CREATE FUNCTION pg_tde_add_global_key_provider_kmip(provider_name text,
                                                    kmip_host text,
                                                    kmip_port int,
                                                    kmip_cert_path text,
                                                    kmip_key_path text,
                                                    kmip_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_add_global_key_provider('kmip', provider_name,
                            json_object('host' VALUE kmip_host,
                            'port' VALUE kmip_port,
                            'certPath' VALUE kmip_cert_path,
                            'keyPath' VALUE kmip_key_path,
                            'caPath' VALUE kmip_ca_path));
END;

-- Key Provider Management
CREATE FUNCTION pg_tde_change_database_key_provider(type text, name text, options json)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_change_database_key_provider(text, text, json) FROM PUBLIC;

CREATE FUNCTION pg_tde_change_database_key_provider_file(provider_name text, file_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_change_database_key_provider('file', provider_name,
                json_object('path' VALUE file_path));
END;

CREATE FUNCTION pg_tde_change_database_key_provider_vault_v2(provider_name text,
                                                             vault_url text,
                                                             vault_mount_path text,
                                                             vault_token_path text,
                                                             vault_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_change_database_key_provider('vault-v2', provider_name,
                            json_object('url' VALUE vault_url,
                            'mountPath' VALUE vault_mount_path,
                            'tokenPath' VALUE vault_token_path,
                            'caPath' VALUE vault_ca_path));
END;

CREATE FUNCTION pg_tde_change_database_key_provider_kmip(provider_name text,
                                                         kmip_host text,
                                                         kmip_port int,
                                                         kmip_cert_path text,
                                                         kmip_key_path text,
                                                         kmip_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_change_database_key_provider('kmip', provider_name,
                            json_object('host' VALUE kmip_host,
                            'port' VALUE kmip_port,
                            'caPath' VALUE kmip_ca_path,
                            'certPath' VALUE kmip_cert_path,
                            'keyPath' VALUE kmip_key_path));
END;

-- Global Tablespace Key Provider Management
CREATE FUNCTION pg_tde_change_global_key_provider(type text, name text, options json)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_change_global_key_provider(text, text, json) FROM PUBLIC;

CREATE FUNCTION pg_tde_change_global_key_provider_file(provider_name text, file_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_change_global_key_provider('file', provider_name,
                json_object('path' VALUE file_path));
END;

CREATE FUNCTION pg_tde_change_global_key_provider_vault_v2(provider_name text,
                                                           vault_url text,
                                                           vault_mount_path text,
                                                           vault_token_path text,
                                                           vault_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_change_global_key_provider('vault-v2', provider_name,
                            json_object('url' VALUE vault_url,
                            'mountPath' VALUE vault_mount_path,
                            'tokenPath' VALUE vault_token_path,
                            'caPath' VALUE vault_ca_path));
END;

CREATE FUNCTION pg_tde_change_global_key_provider_kmip(provider_name text,
                                                       kmip_host text,
                                                       kmip_port int,
                                                       kmip_cert_path text,
                                                       kmip_key_path text,
                                                       kmip_ca_path text)
RETURNS void
LANGUAGE sql
BEGIN ATOMIC
    SELECT pg_tde_change_global_key_provider('kmip', provider_name,
                            json_object('host' VALUE kmip_host,
                            'port' VALUE kmip_port,
                            'certPath' VALUE kmip_cert_path,
                            'keyPath' VALUE kmip_key_path,
                            'caPath' VALUE kmip_ca_path));
END;

CREATE FUNCTION pg_tde_is_encrypted(relation regclass)
RETURNS boolean
STRICT
LANGUAGE c
AS 'MODULE_PATHNAME';

CREATE FUNCTION pg_tde_create_key_using_database_key_provider(key_name text, provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_create_key_using_database_key_provider(text, text) FROM PUBLIC;

CREATE FUNCTION pg_tde_create_key_using_global_key_provider(key_name text, provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_create_key_using_global_key_provider(text, text) FROM PUBLIC;

CREATE FUNCTION pg_tde_set_key_using_database_key_provider(key_name text, provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_set_key_using_database_key_provider(text, text) FROM PUBLIC;

CREATE FUNCTION pg_tde_set_key_using_global_key_provider(key_name text, provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_set_key_using_global_key_provider(text, text) FROM PUBLIC;

CREATE FUNCTION pg_tde_set_server_key_using_global_key_provider(key_name text, provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_set_server_key_using_global_key_provider(text, text) FROM PUBLIC;

CREATE FUNCTION pg_tde_set_default_key_using_global_key_provider(key_name text, provider_name text)
RETURNS void
AS 'MODULE_PATHNAME'
LANGUAGE c;
REVOKE ALL ON FUNCTION pg_tde_set_default_key_using_global_key_provider(text, text) FROM PUBLIC;

CREATE FUNCTION pg_tde_verify_key()
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_verify_key() FROM PUBLIC;

CREATE FUNCTION pg_tde_verify_server_key()
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_verify_server_key() FROM PUBLIC;

CREATE FUNCTION pg_tde_verify_default_key()
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_verify_default_key() FROM PUBLIC;

CREATE FUNCTION pg_tde_delete_key()
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_delete_key() FROM PUBLIC;

CREATE FUNCTION pg_tde_delete_default_key()
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_delete_default_key() FROM PUBLIC;

CREATE FUNCTION pg_tde_key_info()
RETURNS TABLE ( key_name text,
                provider_name text,
                provider_id int,
                key_creation_time timestamptz)
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_key_info() FROM PUBLIC;

CREATE FUNCTION pg_tde_server_key_info()
RETURNS TABLE ( key_name text,
                provider_name text,
                provider_id int,
                key_creation_time timestamptz)
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_server_key_info() FROM PUBLIC;

CREATE FUNCTION pg_tde_default_key_info()
RETURNS TABLE ( key_name text,
                provider_name text,
                provider_id int,
                key_creation_time timestamptz)
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_default_key_info() FROM PUBLIC;

CREATE FUNCTION pg_tde_delete_global_key_provider(provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_delete_global_key_provider(text) FROM PUBLIC;

CREATE FUNCTION pg_tde_delete_database_key_provider(provider_name text)
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_delete_database_key_provider(text) FROM PUBLIC;

CREATE FUNCTION pg_tde_version() RETURNS text LANGUAGE c AS 'MODULE_PATHNAME';

-- Table access method
CREATE FUNCTION pg_tdeam_handler(internal)
RETURNS table_am_handler
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tdeam_handler(internal) FROM PUBLIC;

CREATE ACCESS METHOD tde_heap TYPE TABLE HANDLER pg_tdeam_handler;
COMMENT ON ACCESS METHOD tde_heap IS 'tde_heap table access method';

CREATE FUNCTION pg_tde_ddl_command_start_capture()
RETURNS event_trigger
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_ddl_command_start_capture() FROM PUBLIC;

CREATE FUNCTION pg_tde_ddl_command_end_capture()
RETURNS event_trigger
LANGUAGE c
AS 'MODULE_PATHNAME';
REVOKE ALL ON FUNCTION pg_tde_ddl_command_end_capture() FROM PUBLIC;

CREATE EVENT TRIGGER pg_tde_ddl_start
ON ddl_command_start
EXECUTE FUNCTION pg_tde_ddl_command_start_capture();
ALTER EVENT TRIGGER pg_tde_ddl_start ENABLE ALWAYS;

CREATE EVENT TRIGGER pg_tde_ddl_end
ON ddl_command_end
EXECUTE FUNCTION pg_tde_ddl_command_end_capture();
ALTER EVENT TRIGGER pg_tde_ddl_end ENABLE ALWAYS;

-- Per database extension initialization
CREATE FUNCTION pg_tde_extension_initialize()
RETURNS void
LANGUAGE c
AS 'MODULE_PATHNAME';
SELECT pg_tde_extension_initialize();
DROP FUNCTION pg_tde_extension_initialize();
