use strict;
use warnings FATAL => 'all';
use Config;
use PostgreSQL::Test::Cluster;
use PostgreSQL::Test::Utils;
use Test::More;

program_help_ok('pg_tde_basebackup');
program_version_ok('pg_tde_basebackup');
program_options_handling_ok('pg_tde_basebackup');

my $tempdir = PostgreSQL::Test::Utils::tempdir;

my $node = PostgreSQL::Test::Cluster->new('main');

# Initialize node without replication settings
$node->init(
	allows_streaming => 1,
	extra => ['--data-checksums'],
	auth_extra => [ '--create-role', 'backupuser' ]);
$node->start;

# -E is accepted for compatibility but does nothing
my $i = 0;
foreach my $args (
	[ '-E', '-X', 'stream' ],
	[ '-E', '-Ft' ],
	[ '-E', '-X', 'fetch' ],
	[ '-E', '-X', 'none' ],
	['--encrypt-wal'])
{
	$i++;
	$node->command_checks_all(
		[
			'pg_tde_basebackup', '-D',
			"$tempdir/backup$i", '--checkpoint',
			'fast', '--no-sync',
			@$args
		],
		0,
		[],
		[qr/warning: -E\/--encrypt-wal is deprecated and has no effect/],
		"@$args");
}

done_testing();
