use strict;
use warnings FATAL => 'all';
use pgtde;
use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::Utils;
use Test::More;

my $marker = 'record-crypt-canary-7f3a9c2e';
my $keydir = PostgreSQL::Test::Utils::tempdir;

my $node = PostgreSQL::Test::Cluster->new('main');
$node->init;
$node->append_conf('postgresql.conf', "shared_preload_libraries = 'pg_tde'");
$node->append_conf('postgresql.conf', "autovacuum = off");
$node->append_conf('postgresql.conf', "checkpoint_timeout = 1h");
$node->append_conf('postgresql.conf', "max_prepared_transactions = 2");
$node->start;

$node->safe_psql(
	'postgres', qq(
	CREATE EXTENSION pg_tde;
	SELECT pg_tde_add_global_key_provider_file('keyring', '$keydir/global.keys');
	SELECT pg_tde_create_key_using_global_key_provider('server-key', 'keyring');
	SELECT pg_tde_set_server_key_using_global_key_provider('server-key', 'keyring');
	ALTER SYSTEM SET pg_tde.wal_encrypt = on;
));
$node->restart;

my $data_dir = $node->data_dir;

# Older versions must not take this directory: the key file says so

open(my $keys_fh, '<:raw', "$data_dir/pg_tde/wal_keys")
  or die "open(wal_keys) failed: $!";
read($keys_fh, my $keys_magic, 4);
close($keys_fh);
is($keys_magic, "WEK\x03", 'WAL key file has the version of record keys');

sub wal_segments
{
	return grep { /\/[0-9A-F]{24}$/ } glob("$data_dir/pg_wal/*");
}

sub wal_strings
{
	return join('', map { scalar `strings $_` } wal_segments());
}

# Record bodies are ciphertext, page headers stay plaintext

my $start_lsn =
  $node->safe_psql('postgres', 'SELECT pg_current_wal_insert_lsn();');
$node->safe_psql(
	'postgres', qq(
	CREATE TABLE t (v text) USING heap;
	INSERT INTO t VALUES ('$marker');
));
# some records of another backend
$node->safe_psql('postgres',
	"SELECT pg_logical_emit_message(true, 'x', 'y') FROM generate_series(1, 20)"
);
my $end_lsn =
  $node->safe_psql('postgres', 'SELECT pg_current_wal_insert_lsn();');
$node->safe_psql('postgres', 'SELECT pg_switch_wal();');
$node->stop('immediate');

unlike(wal_strings(), qr/$marker/, 'marker is not in WAL');

my $checked = 0;
foreach my $seg (wal_segments())
{
	open(my $fh, '<:raw', $seg) or die "open($seg) failed: $!";
	read($fh, my $head, 16);
	close($fh);

	# preallocated, never written
	next if $head eq "\0" x 16;

	# XLOG_PAGE_MAGIC of PG 18, little endian
	is(substr($head, 0, 2), "\x18\xd1", "page header of $seg is plaintext");
	$checked++;
}
cmp_ok($checked, '>', 0, 'checked at least one segment');

# pg_tde_waldump decrypts with the keys and shows opaque records without

my @waldump = (
	'pg_tde_waldump', '-p', "$data_dir/pg_wal", '-s', $start_lsn, '-e',
	$end_lsn);

my ($stdout, $stderr) = run_command([ @waldump, '-k', "$data_dir/pg_tde" ]);
my @heap = grep { /^rmgr: Heap / } split(/\n/, $stdout);
cmp_ok(scalar @heap, '>', 0, 'waldump with keys shows heap records');
my %keys;
foreach my $line (@heap)
{
	like($line, qr/ enc: key [0-9a-f]{8}\b/, 'record shows its WAL key');
	$keys{$1} = 1 if $line =~ / enc: key ([0-9a-f]{8})\b/;
}
is(scalar keys %keys, 1, 'one WAL key');

($stdout, $stderr) = run_command([@waldump]);
@heap = grep { /^rmgr: Heap / } split(/\n/, $stdout);
cmp_ok(scalar @heap, '>', 0, 'waldump without keys shows record headers');
foreach my $line (@heap)
{
	like(
		$line,
		qr/desc: ENCRYPTED \(\d+ body bytes, cannot decrypt\)/,
		'record body is opaque without keys');
}

# Every record has its own IV, and the backends of one server start take
# them from one sequence

my %ivs;
my %iv_bases;
my $iv_count = 0;
foreach my $line (split(/\n/, $stdout))
{
	next unless $line =~ /lsn: ([0-9A-F]+)\/([0-9A-F]+),.* desc: ENCRYPTED /;
	my ($hi, $lo) = (hex($1), hex($2));
	my $seg_off = $lo % (16 * 1024 * 1024);

	# header and prefix on one page: 24 + cipher (1) + key id (4) + iv (12)
	next if ($seg_off % 8192) + 24 + 17 > 8192;

	my $seg = sprintf("%s/pg_wal/%08X%08X%08X",
		$data_dir, 1, $hi, $lo / (16 * 1024 * 1024));
	open(my $fh, '<:raw', $seg) or die "open($seg) failed: $!";
	seek($fh, $seg_off + 24 + 5, 0);
	read($fh, my $iv, 12);
	close($fh);

	$ivs{$iv} = 1;
	$iv_bases{ substr($iv, 0, 4) } = 1;
	$iv_count++;
}
cmp_ok($iv_count, '>', 10, 'looked at the IVs of some records');
is(scalar keys %ivs, $iv_count, 'no IV is used twice');
is(scalar keys %iv_bases, 1, 'all IVs come from the sequence of this start');

$node->start;
is( $node->safe_psql(
		'postgres', "SELECT count(*) FROM t WHERE v = '$marker';"),
	'1',
	'row is there after crash recovery');

# No new WAL key per restart

my $size = -s "$data_dir/pg_tde/wal_keys";
$node->restart;
$node->restart;
is(-s "$data_dir/pg_tde/wal_keys", $size, 'restart does not add a WAL key');

# Record larger than the encryption buffer, encrypted while it is copied to
# the WAL buffers

$node->safe_psql(
	'postgres', qq(
	SELECT pg_logical_emit_message(true, 'x', repeat('$marker', 20000));
	INSERT INTO t VALUES ('after');
));
$node->stop('immediate');

unlike(wal_strings(), qr/$marker/, 'marker of long record is not in WAL');

$node->start;
is($node->safe_psql('postgres', 'SELECT count(*) FROM t;'),
	'2', 'rows are there after replaying long record');

# A prepared transaction written with an older WAL key is read back from
# WAL by the checkpoint after a crash, when the write key is another one

$node->safe_psql(
	'postgres', qq(
	BEGIN;
	INSERT INTO t VALUES ('prepared');
	PREPARE TRANSACTION 'old_key';
	ALTER SYSTEM SET pg_tde.cipher = 'aes_256';
));
$node->stop('immediate');
$node->start;
$node->safe_psql('postgres', "CHECKPOINT; COMMIT PREPARED 'old_key';");
is($node->safe_psql('postgres', "SELECT count(*) FROM t WHERE v = 'prepared';"),
	'1', 'prepared transaction of the old WAL key committed');

# WAL encryption off writes plaintext records

$node->safe_psql('postgres', 'ALTER SYSTEM SET pg_tde.wal_encrypt = off;');
$node->restart;
$node->safe_psql(
	'postgres', qq(
	INSERT INTO t VALUES ('plain-$marker');
	SELECT pg_switch_wal();
));
$node->stop;

like(wal_strings(), qr/plain-$marker/,
	'marker is in WAL with encryption off');

done_testing();
