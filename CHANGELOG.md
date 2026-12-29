## [Unreleased]

### Added

- Add pg_tde_relation_cipher() function for checking which cipher a relation is encrypted with ([PG-2290](https://perconadev.atlassian.net/browse/PG-2290))

### Changed

- The file key provider no longer treats principal key names as if they were case insensitive

### Fixed

- File key provider now reports file access errors instead of a missing key or a corrupted file
- Key creation now errors out on corrupted data files instead of silently creating an unusable key
- Hardened pg_tde_change_key_provider against long JSON input
- Fix bugs where subtransactions and nested statements could result in plaintext tables marked tde_heap ([PG-2946](https://perconadev.atlassian.net/browse/PG-2946))
- Fix pg_tde_basebackup writing unreadable WAL at the start of a segment when encrypting streamed WAL ([PG-2963](https://perconadev.atlassian.net/browse/PG-2963))
- Fix ALTER INDEX and ALTER SEQUENCE, e.g. SET TABLESPACE or SET UNLOGGED, rewriting indexes and sequences of encrypted tables unencrypted ([PG-2961](https://perconadev.atlassian.net/browse/PG-2961))
- Fix ATTACH PARTITION creating unencrypted indexes on encrypted partitions ([PG-2962](https://perconadev.atlassian.net/browse/PG-2962))
- Fix crash in pg_tde_key_info(), pg_tde_server_key_info() and pg_tde_default_key_info() when the key provider of the key is missing ([PG-3004](https://perconadev.atlassian.net/browse/PG-3004))
- Escape key names in Vault request URLs and reject key names with empty, "." or ".." segments, so a key name always refers to a path inside the configured mount. Users using such URLs have to use pg_tde_change_key_provider to repair their configuration. ([PG-2948](https://perconadev.atlassian.net/browse/PG-2948))
- Do not silently truncate long Vault request URLs ([PG-2947](https://perconadev.atlassian.net/browse/PG-2947))
- Fix deadlock where setting or deleting the default key, changing a key provider or deleting a global key provider hung, along with all new connections to encrypted databases, if it had to write out a dirty page of an encrypted table ([PG-3008](https://perconadev.atlassian.net/browse/PG-3008))
- Fix pg_tde_archive_decrypt producing random trailing bytes instead of zeros for unreceived WAL segment tails on a promoted standby ([#692](https://github.com/percona/pg_tde/issues/692))

## 2.3.0

### Added

- Support for PostgreSQL 19 ([PG-2536](https://perconadev.atlassian.net/browse/PG-2536), [PG-2813](https://perconadev.atlassian.net/browse/PG-2813))
- Make pg_tde_waldump recognise and print proper data for the pg_tde custom resource manager ([PG-2754](https://perconadev.atlassian.net/browse/PG-2754))

### Fixed

- Key creation now fails if checking the key provider for an existing key fails, instead of storing the key anyway

## 2.2.2

### Fixed

- Make WAL archive tools work with pg_wal dir as symlink ([PG-2609](https://perconadev.atlassian.net/browse/PG-2609))
- ...
