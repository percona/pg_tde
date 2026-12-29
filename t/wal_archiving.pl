use strict;
use warnings FATAL => 'all';
use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::RecursiveCopy;
use PostgreSQL::Test::Utils;
use Test::More;

# Test CLI tools directly

# Wal archiving uses linux specific tmpfs mount point for temporary files.
if ($^O ne 'linux')
{
	plan skip_all => 'tde wal_archiving works only on Linux';
	exit 0;
}

my $keydir = PostgreSQL::Test::Utils::tempdir;

command_like(
	[ 'pg_tde_archive_decrypt', '--help' ],
	qr/wraps an archive command to give the command unencrypted WAL/,
	'pg_tde_archive_decrypt displays help');

command_like(
	[ 'pg_tde_restore_encrypt', '--help' ],
	qr/wraps a restore command to encrypt its returned WAL/,
	'pg_tde_restore_encrypt displays help');

command_like(
	[ 'pg_tde_archive_decrypt', '--version' ],
	qr/pg_tde_archive_decrypt \(PostgreSQL\) /,
	'pg_tde_archive_decrypt displays version');

command_like(
	[ 'pg_tde_restore_encrypt', '--version' ],
	qr/pg_tde_restore_encrypt \(PostgreSQL\) /,
	'pg_tde_restore_encrypt displays version');

command_fails_like(
	[ 'pg_tde_archive_decrypt', 'a', 'b' ],
	qr/error: wrong number of arguments, 3 expected/,
	'pg_tde_archive_decrypt checks for number of arguments');

command_fails_like(
	[ 'pg_tde_restore_encrypt', 'a', 'b' ],
	qr/error: wrong number of arguments, 3 expected/,
	'pg_tde_restore_encrypt checks for number of arguments');

command_fails_like(
	[ 'pg_tde_archive_decrypt', 'file', 'pg_wal/file', 'false %q' ],
	qr/error: invalid value for parameter "ARCHIVE-COMMAND": "false %q"\n.*?detail: String contains unexpected placeholder "%q"/,
	'pg_tde_archive_decrypt gives error if command not found');

command_fails_like(
	[ 'pg_tde_restore_encrypt', 'file', 'pg_wal/file', 'false %q' ],
	qr/error: invalid value for parameter "RESTORE-COMMAND": "false %q"\n.*?detail: String contains unexpected placeholder "%q"/,
	'pg_tde_restore_encrypt gives error if command not found');

command_fails_like(
	[ 'pg_tde_archive_decrypt', 'file', 'pg_wal/file', 'unknown_command_42' ],
	qr/error: ARCHIVE-COMMAND "unknown_command_42" failed with exit code 127/,
	'pg_tde_archive_decrypt gives error if command not found');

command_fails_like(
	[ 'pg_tde_restore_encrypt', 'file', 'pg_wal/file', 'unknown_command_42' ],
	qr/error: RESTORE-COMMAND "unknown_command_42" failed with exit code 127/,
	'pg_tde_restore_encrypt gives error if command not found');

command_fails_like(
	[ 'pg_tde_archive_decrypt', 'file', 'pg_wal/file', 'false' ],
	qr/error: ARCHIVE-COMMAND "false" failed with exit code 1/,
	'pg_tde_archive_decrypt prints return code of failed command');

command_fails_like(
	[ 'pg_tde_restore_encrypt', 'file', 'pg_wal/file', 'false' ],
	qr/error: RESTORE-COMMAND "false" failed with exit code 1/,
	'pg_tde_restore_encrypt prints return code of failed command');

command_fails_like(
	[ 'pg_tde_archive_decrypt', 'file', 'pg_wal/file', 'kill $$; sleep' ],
	qr/error: ARCHIVE-COMMAND "kill \$\$; sleep" was terminated by signal 15: Terminated/,
	'pg_tde_archive_decrypt prints which signal killed the command');

command_fails_like(
	[ 'pg_tde_restore_encrypt', 'file', 'pg_wal/file', 'kill $$; sleep' ],
	qr/error: RESTORE-COMMAND "kill \$\$; sleep" was terminated by signal 15: Terminated/,
	'pg_tde_restore_encrypt prints which signal killed the command');

# Test archive_command

my $primary = PostgreSQL::Test::Cluster->new('primary');
my $archive_dir = $primary->archive_dir;
$primary->init(allows_streaming => 1);
$primary->append_conf('postgresql.conf',
	"shared_preload_libraries = 'pg_tde'");
$primary->append_conf('postgresql.conf', "wal_level = 'replica'");
$primary->append_conf('postgresql.conf', "autovacuum = off");
$primary->append_conf('postgresql.conf', "checkpoint_timeout = 1h");
$primary->append_conf('postgresql.conf', "archive_mode = on");
$primary->append_conf('postgresql.conf',
	"archive_command = 'pg_tde_archive_decrypt %f %p \"cp %%p $archive_dir/%%f\"'"
);
$primary->start;

$primary->safe_psql('postgres', "CREATE EXTENSION pg_tde;");

$primary->safe_psql('postgres',
	"SELECT pg_tde_add_global_key_provider_file('keyring', '$keydir/global.keys');"
);
$primary->safe_psql('postgres',
	"SELECT pg_tde_create_key_using_global_key_provider('server-key', 'keyring');"
);
$primary->safe_psql('postgres',
	"SELECT pg_tde_set_server_key_using_global_key_provider('server-key', 'keyring');"
);

# This is a quite ugly dance to make sure we have a replica starting in a stats
# with encrypted WAL and without. We do this by taking a base backup while
# encryption is disabled and one where it is enabled.
#
# We also generate some plaintext WAL and some ecrnypted WAL.

$primary->backup('plain_wal', backup_options => [ '-X', 'none' ]);

$primary->append_conf('postgresql.conf', "pg_tde.wal_encrypt = on");

$primary->restart;

$primary->backup('enc_wal', backup_options => [ '-X', 'none' ]);

$primary->append_conf('postgresql.conf', "pg_tde.wal_encrypt = off");

$primary->restart;

$primary->append_conf('postgresql.conf', "pg_tde.wal_encrypt = on");

$primary->safe_psql('postgres',
	"CREATE TABLE t1 AS SELECT 'foobar_plain' AS x");

$primary->restart;

$primary->safe_psql('postgres',
	"CREATE TABLE t2 AS SELECT 'foobar_enc' AS x");

my $data_dir = $primary->data_dir;

like(
	`strings $data_dir/pg_wal/0000000100000000000000??`,
	qr/foobar_plain/,
	'should find foobar_plain in WAL');
unlike(
	`strings $data_dir/pg_wal/0000000100000000000000??`,
	qr/foobar_enc/,
	'should not find foobar_enc in WAL since it is encrypted');

$primary->stop;

like(
	`strings $archive_dir/0000000100000000000000??`,
	qr/foobar_plain/,
	'should find foobar_plain in archive');
like(
	`strings $archive_dir/0000000100000000000000??`,
	qr/foobar_enc/,
	'should find foobar_enc in archive');

# Test restore_command with encrypted WAL

my $replica_enc = PostgreSQL::Test::Cluster->new('replica_enc');
$replica_enc->init_from_backup($primary, 'enc_wal');
$replica_enc->append_conf('postgresql.conf',
	"restore_command = 'pg_tde_restore_encrypt %f %p \"cp $archive_dir/%%f %%p\"'"
);
$replica_enc->set_standby_mode;
$replica_enc->start;

$replica_enc->wait_for_log("waiting for WAL to become available");

$data_dir = $replica_enc->data_dir;

unlike(
	`strings $data_dir/pg_wal/0000000100000000000000??`,
	qr/foobar_plain/,
	'should not find foobar_plain in WAL since it is encrypted');
unlike(
	`strings $data_dir/pg_wal/0000000100000000000000??`,
	qr/foobar_enc/,
	'should not find foobar_enc in WAL since it is encrypted');

$replica_enc->promote;

my $result = $replica_enc->safe_psql('postgres',
	'SELECT * FROM t1 UNION ALL SELECT * FROM t2');

is($result, "foobar_plain\nfoobar_enc", 'b');

$replica_enc->stop;

# Test restore_command with plain WAL

my $replica_plain = PostgreSQL::Test::Cluster->new('replica_plain');
$replica_plain->init_from_backup($primary, 'plain_wal');
$replica_plain->append_conf('postgresql.conf',
	"restore_command = 'pg_tde_restore_encrypt %f %p \"cp $archive_dir/%%f %%p\"'"
);
$replica_plain->set_standby_mode;
$replica_plain->start;

$replica_plain->wait_for_log("waiting for WAL to become available");

$data_dir = $replica_plain->data_dir;

like(
	`strings $data_dir/pg_wal/0000000100000000000000??`,
	qr/foobar_plain/,
	'should find foobar_plain in WAL since it is not encrypted');
like(
	`strings $data_dir/pg_wal/0000000100000000000000??`,
	qr/foobar_enc/,
	'should find foobar_enc in WAL since it is not encrypted');

$replica_plain->promote;

$result = $replica_plain->safe_psql('postgres',
	'SELECT * FROM t1 UNION ALL SELECT * FROM t2');

is($result, "foobar_plain\nfoobar_enc", 'b');

$replica_plain->stop;

# Test that archiving a partially received WAL segment on a promoted standby
# produces identical plaintext to the primary (no garbage in unreceived tail).

my $promo_archive_dir = PostgreSQL::Test::Utils::tempdir;
$primary->append_conf('postgresql.conf',
	"archive_command = 'pg_tde_archive_decrypt %f %p \"cp %%p $promo_archive_dir/%%f\"'"
);
$primary->start;

my $stream_backup_dir = $primary->backup_dir . '/stream_enc';
mkdir $stream_backup_dir or die "mkdir($stream_backup_dir) failed: $!";
PostgreSQL::Test::RecursiveCopy::copypath($primary->data_dir . '/pg_tde',
	$stream_backup_dir . '/pg_tde');

command_ok(
	[
		'pg_tde_basebackup', '-D', $stream_backup_dir, '-h',
		$primary->host, '-p', $primary->port, '--no-sync',
		'-E', '-X', 'stream'
	],
	'pg_tde_basebackup with encrypted streaming WAL');

opendir(my $dh, "$stream_backup_dir/pg_wal")
  or die "opendir($stream_backup_dir/pg_wal) failed: $!";
my ($backup_seg) = sort grep { /^[0-9A-F]{24}$/ } readdir($dh);
closedir($dh);
ok(defined $backup_seg, "found streamed backup WAL segment $backup_seg");

$primary->poll_query_until('postgres',
	"SELECT last_archived_wal >= '$backup_seg' FROM pg_stat_archiver")
  or die "Timed out waiting for primary to archive $backup_seg";

my $standby_promo = PostgreSQL::Test::Cluster->new('standby_promo');
$standby_promo->init_from_backup(
	$primary, 'stream_enc',
	has_streaming => 1,
	standby => 1);
$standby_promo->append_conf('postgresql.conf', "archive_mode = on");
$standby_promo->append_conf('postgresql.conf',
	"archive_command = 'pg_tde_archive_decrypt %f %p \"if test -f $promo_archive_dir/%%f; then cmp -s %%p $promo_archive_dir/%%f && touch $promo_archive_dir/%%f.verified; else cp %%p $promo_archive_dir/%%f; fi\"'"
);
$standby_promo->start;

$primary->safe_psql('postgres',
	"INSERT INTO t2 VALUES ('before_mid_seg_promote')");
$primary->wait_for_catchup($standby_promo);

my $partial_seg = $primary->safe_psql('postgres',
	"SELECT pg_walfile_name(pg_current_wal_lsn())");

# Stop primary with immediate mode so it does not write a shutdown checkpoint
# or archive $partial_seg, leaving $standby_promo mid-segment with unencrypted
# trailing zeros on disk.
$primary->stop('immediate');

$standby_promo->promote;

# Trigger checkpoints and WAL switches so the promoted standby archives both
# $backup_seg (already archived by primary, verified with cmp -s) and
# $partial_seg.partial.
$standby_promo->safe_psql('postgres', 'CHECKPOINT');
$standby_promo->safe_psql('postgres', 'SELECT pg_switch_wal()');
$standby_promo->safe_psql('postgres', 'CHECKPOINT');

my $archived_ok = 0;
for (1 .. 100)
{
	if (   -f "$promo_archive_dir/$backup_seg.verified"
		&& -f "$promo_archive_dir/$partial_seg.partial")
	{
		$archived_ok = 1;
		last;
	}
	select(undef, undef, undef, 0.1);
}
ok($archived_ok,
	'promoted standby archived partially received XLOG_SWITCH and .partial segments matching primary checksum'
);

is( $standby_promo->safe_psql(
		'postgres', 'SELECT failed_count FROM pg_stat_archiver'),
	'0',
	'promoted standby had zero archive failures');

open(my $pfh, '<:raw', "$promo_archive_dir/$partial_seg.partial")
  or die "open($promo_archive_dir/$partial_seg.partial) failed: $!";
seek($pfh, -4096, 2) or die "seek failed: $!";
read($pfh, my $partial_tail, 4096) == 4096 or die "read failed: $!";
close($pfh);
is( $partial_tail,
	"\0" x 4096,
	'unreceived tail of decrypted .partial segment is zero-filled');

$standby_promo->stop;

done_testing();
