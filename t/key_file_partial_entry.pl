use strict;
use warnings FATAL => 'all';
use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::Utils;
use Test::More;

my $keydir = PostgreSQL::Test::Utils::tempdir;

my $node = PostgreSQL::Test::Cluster->new('main');
$node->init;
$node->append_conf('postgresql.conf', "shared_preload_libraries = 'pg_tde'");
$node->start;

$node->safe_psql('postgres', 'CREATE EXTENSION pg_tde');

# WAL key file with a server key, but without any WAL keys yet
$node->safe_psql(
	'postgres', qq(
	SELECT pg_tde_add_global_key_provider_file('global-provider', '$keydir/global.keys');
	SELECT pg_tde_create_key_using_global_key_provider('server-key', 'global-provider');
	SELECT pg_tde_set_server_key_using_global_key_provider('server-key', 'global-provider');
));

my $wal_key_file = $node->data_dir . '/pg_tde/wal_keys';
my $wal_header_size = -s $wal_key_file;

$node->stop;

# Simulate a failed write of the first WAL key
append_to_file($wal_key_file, 'x');

$node->append_conf('postgresql.conf', 'pg_tde.wal_encrypt = on');
ok($node->start(fail_ok => 1),
	'server starts with an incomplete first WAL key entry');

my $wal_entry_size = (-s $wal_key_file) - $wal_header_size;
cmp_ok($wal_entry_size, '>', 1,
	'incomplete WAL key entry is overwritten by the next key');

$node->restart;
is( -s $wal_key_file,
	$wal_header_size + 2 * $wal_entry_size,
	'WAL key file is aligned again');

$node->stop;

done_testing();
