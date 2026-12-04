use strict;
use warnings FATAL => 'all';
use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::Utils;
use Test::More;

# A WAL record encrypted with a key this server does not have stops recovery
# only when replay gets to it, although records are decrypted ahead of
# replay: a recovery target in front of the record is reached.

my $keydir = PostgreSQL::Test::Utils::tempdir;
my $archive_dir = PostgreSQL::Test::Utils::tempdir;

my $primary = PostgreSQL::Test::Cluster->new('primary');
$primary->init(allows_streaming => 1);
$primary->append_conf(
	'postgresql.conf', qq(
shared_preload_libraries = 'pg_tde'
autovacuum = off
archive_mode = on
archive_command = 'cp %p $archive_dir/%f'
));
$primary->start;

$primary->safe_psql(
	'postgres', qq(
	CREATE EXTENSION pg_tde;
	SELECT pg_tde_add_global_key_provider_file('keyring', '$keydir/global.keys');
	SELECT pg_tde_create_key_using_global_key_provider('server-key', 'keyring');
	SELECT pg_tde_set_server_key_using_global_key_provider('server-key', 'keyring');
));
$primary->append_conf('postgresql.conf', "pg_tde.wal_encrypt = on");
$primary->restart;

$primary->safe_psql('postgres',
	"CREATE TABLE t AS SELECT generate_series(1, 1000) AS v");
$primary->backup('base', backup_options => [ '-X', 'none' ]);

# The restore point, and right behind it WAL written with a key the backup
# does not have. The server is stopped hard, so that no shutdown checkpoint
# of the old key separates the two: read-ahead does not go past one.
$primary->safe_psql('postgres',
	"INSERT INTO t SELECT generate_series(1001, 2000)");
$primary->safe_psql('postgres',
	"SELECT pg_create_restore_point('before_new_key')");
$primary->safe_psql('postgres', "INSERT INTO t VALUES (-1)");
$primary->append_conf('postgresql.conf', "pg_tde.cipher = 'aes_256'");
$primary->stop('immediate');
$primary->start;
$primary->safe_psql('postgres',
	"INSERT INTO t SELECT generate_series(2001, 3000)");
my $walfile = $primary->safe_psql('postgres',
	"SELECT pg_walfile_name(pg_current_wal_lsn())");
$primary->safe_psql('postgres', "SELECT pg_switch_wal()");
$primary->poll_query_until('postgres',
	"SELECT last_archived_wal >= '$walfile' FROM pg_stat_archiver")
  or die "timed out waiting for the archiver";
$primary->stop;

my $restored = PostgreSQL::Test::Cluster->new('restored');
$restored->init_from_backup($primary, 'base');
$restored->append_conf(
	'postgresql.conf', qq(
archive_mode = off
restore_command = 'cp $archive_dir/%f %p'
recovery_target_name = 'before_new_key'
recovery_target_action = 'promote'
));
$restored->set_recovery_mode;
my $ret = $restored->start(fail_ok => 1);
is($ret, 1, 'recovery reaches a target in front of a record with a missing key');
if ($ret)
{
	$restored->poll_query_until('postgres', "SELECT NOT pg_is_in_recovery()")
	  or die "timed out waiting for the end of recovery";
	is($restored->safe_psql('postgres', "SELECT count(*) FROM t"),
		'2000', 'records in front of the target replayed');
	$restored->stop;
}

# Without a target recovery gets to the record and fails there, saying
# which key is missing. No connections during recovery, or pg_ctl could see
# the server up before replay gets to the record.
my $stuck = PostgreSQL::Test::Cluster->new('stuck');
$stuck->init_from_backup($primary, 'base');
$stuck->append_conf(
	'postgresql.conf', qq(
archive_mode = off
hot_standby = off
restore_command = 'cp $archive_dir/%f %p'
));
$stuck->set_recovery_mode;
$ret = $stuck->start(fail_ok => 1);
is($ret, 0, 'recovery fails at the record with the missing key');
ok($stuck->log_contains('FATAL:  could not decrypt WAL record at'),
	'decrypt failure reported');
ok( $stuck->log_contains(
		'DETAIL:  WAL key [0-9a-f]{8} is not in "pg_tde/wal_keys"'),
	'missing key reported');
$stuck->stop if $ret;

done_testing();
