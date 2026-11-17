use strict;
use warnings FATAL => 'all';
use pgtde;
use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::Utils;
use Test::More;

my $stdout;

my $keydir = PostgreSQL::Test::Utils::tempdir;

my $primary = PostgreSQL::Test::Cluster->new('primary');
$primary->init(allows_streaming => 1);
$primary->append_conf(
	'postgresql.conf', q{
checkpoint_timeout = 1h
wal_keep_size = 1GB
shared_preload_libraries = 'pg_tde'
});
$primary->start;

# A standby can only read records encrypted with WAL keys it has, and it only
# has the ones in its base backup.
$primary->backup('backup_nokey');
my $replica_nokey = PostgreSQL::Test::Cluster->new('replica_nokey');
$replica_nokey->init_from_backup($primary, 'backup_nokey',
	has_streaming => 1);
$replica_nokey->set_standby_mode();
$replica_nokey->start;

# Create the WAL key before the backup, then turn WAL encryption off again
$primary->safe_psql(
	'postgres', qq(
	CREATE EXTENSION pg_tde;
	SELECT pg_tde_add_global_key_provider_file('file-vault', '$keydir/global.key');
	SELECT pg_tde_create_key_using_global_key_provider('test-global-key', 'file-vault');
	SELECT pg_tde_set_server_key_using_global_key_provider('test-global-key', 'file-vault');
	ALTER SYSTEM SET pg_tde.wal_encrypt = 'on';
));
$primary->restart;
$primary->safe_psql('postgres', "ALTER SYSTEM SET pg_tde.wal_encrypt = 'off';");
$primary->restart;

$primary->backup('backup');
my $replica = PostgreSQL::Test::Cluster->new('replica');
$replica->init_from_backup($primary, 'backup', has_streaming => 1);
$replica->set_standby_mode();
$replica->start;

$primary->safe_psql(
	'postgres', qq(
	SELECT pg_tde_add_database_key_provider_file('file-vault', '$keydir/db.keys');
	SELECT pg_tde_create_key_using_database_key_provider('test-key', 'file-vault');
	SELECT pg_tde_set_key_using_database_key_provider('test-key', 'file-vault');

	CREATE TABLE test_enc (x int PRIMARY KEY) USING tde_heap;
	INSERT INTO test_enc (x) VALUES (1), (2);

	CREATE TABLE test_plain (x int PRIMARY KEY) USING heap;
	INSERT INTO test_plain (x) VALUES (3), (4);
));

$primary->wait_for_catchup('replica');

$stdout =
  $replica->safe_psql('postgres', "SELECT pg_tde_is_encrypted('test_enc');");
is($stdout, 't', 'test_enc is encrypted on the replica');
$stdout = $replica->safe_psql('postgres',
	"SELECT pg_tde_is_encrypted('test_enc_pkey');");
is($stdout, 't', 'test_enc_pkey is encrypted on the replica');
$stdout =
  $replica->safe_psql('postgres', 'SELECT * FROM test_enc ORDER BY x;');
is($stdout, "1\n2", 'can read from test_enc on the replica');

$stdout = $replica->safe_psql('postgres',
	"SELECT pg_tde_is_encrypted('test_plain');");
is($stdout, 'f', 'test_plain is not encrypted on the replica');
$stdout = $replica->safe_psql('postgres',
	"SELECT pg_tde_is_encrypted('test_plain_pkey');");
is($stdout, 'f', 'test_plain_pkey is not encrypted on the replica');
$stdout =
  $replica->safe_psql('postgres', 'SELECT * FROM test_plain ORDER BY x;');
is($stdout, "3\n4", 'can read from test_plain on the replica');

# check primary crash with WAL encryption, the standby keeps it off
$primary->safe_psql(
	'postgres', qq(
	CREATE TABLE test_enc2 (x int PRIMARY KEY) USING tde_heap;
	INSERT INTO test_enc2 (x) VALUES (1), (2);

	ALTER SYSTEM SET pg_tde.wal_encrypt = 'on';
));

$primary->kill9;

PGTDE::poll_start($primary);
$stdout = $primary->safe_psql('postgres', 'SHOW pg_tde.wal_encrypt;');
is($stdout, 'on', 'WAL encryption is on on the primary');

$primary->safe_psql(
	'postgres', qq(
	INSERT INTO test_enc2 (x) SELECT generate_series(3, 1000);
	INSERT INTO test_plain (x) SELECT generate_series(5, 1000);
));
$primary->wait_for_catchup('replica');

$stdout = $replica->safe_psql('postgres', 'SHOW pg_tde.wal_encrypt;');
is($stdout, 'off', 'WAL encryption is off on the replica');
$stdout = $replica->safe_psql('postgres',
	'SELECT count(*), sum(x) FROM test_enc2;');
is($stdout, '1000|500500', 'can read from test_enc2');
$stdout = $replica->safe_psql('postgres',
	'SELECT count(*), sum(x) FROM test_plain;');
is($stdout, '998|500497', 'can read from test_plain');

$replica_nokey->wait_for_log(
	qr/FATAL:  WAL record uses WAL key [0-9a-f]{8} which is not in "pg_tde\/wal_keys"/
);
ok(1, 'replica without the WAL key stops with a clear error');

$replica_nokey->stop('fast', fail_ok => 1);
$replica->stop;
$primary->stop;

done_testing();
