#include "postgres_fe.h"

#include "access/xlog_internal.h"
#include "access/xlog_smgr.h"
#include "access/xlogreader.h"
#include "access/xlogrecord.h"
#include "catalog/pg_control.h"
#include "common/logging.h"
#include "common/percentrepl.h"

#include "pg_tde_fe.h"
#include "access/pg_tde_xlog_smgr.h"
#include "pg_tde.h"
#include "pg_tde_fe_archive_common.h"

#include <signal.h>

#define TMPFS_DIRECTORY "/dev/shm"

typedef struct ArchiveDecryptReadPrivate
{
	int			segfd;
	TimeLineID	tli;
	XLogSegNo	segno;
	int			walsegsz;
	const char *segpath;
} ArchiveDecryptReadPrivate;

static bool
is_partial_segment(const char *filename)
{
	return strspn(filename, "0123456789ABCDEF") == XLOG_FNAME_LEN &&
		strcmp(filename + XLOG_FNAME_LEN, ".partial") == 0;
}

static bool
is_segment(const char *filename)
{
	return strspn(filename, "0123456789ABCDEF") == XLOG_FNAME_LEN &&
		(filename[XLOG_FNAME_LEN] == '\0' || strcmp(filename + XLOG_FNAME_LEN, ".partial") == 0);
}

static int
ArchiveDecryptPageRead(XLogReaderState *state, XLogRecPtr targetPagePtr,
					   int reqLen, XLogRecPtr targetPtr, char *readBuff)
{
	ArchiveDecryptReadPrivate *private = state->private_data;
	off_t		offset;
	ssize_t		r;

	if (!XLByteInSeg(targetPagePtr, private->segno, private->walsegsz))
		return -1;

	offset = XLogSegmentOffset(targetPagePtr, private->walsegsz);
	r = xlog_smgr->seg_read(private->segfd, readBuff, XLOG_BLCKSZ, offset,
							private->tli, private->segno, private->walsegsz);
	if (r < 0)
		pg_fatal("could not read file \"%s\": %m", private->segpath);
	else if (r != XLOG_BLCKSZ)
		pg_fatal("could not read file \"%s\": read %zd of %d",
				 private->segpath, r, XLOG_BLCKSZ);

	state->seg.ws_tli = private->tli;
	return XLOG_BLCKSZ;
}

/*
 * Find the byte offset within the segment where valid WAL data ends.
 *
 * On a standby, WAL segment files are pre-initialized with unencrypted zeros
 * by XLogFileInit(), and only received bytes are encrypted and written by the
 * WAL receiver (or pg_tde_basebackup).  If a standby is promoted before
 * receiving the trailing zero padding after an XLOG_SWITCH record (or is
 * promoted mid-segment, archiving a .partial file), the unreceived tail on
 * disk contains unencrypted zeros rather than encrypted zeros.  Decrypting
 * past the end of valid WAL records would turn those unencrypted zeros into
 * random keystream bytes, causing archive checksum mismatches against the
 * primary's archived segment.
 */
static off_t
find_segment_valid_end(int segfd, const char *segpath, const char *segname,
					   TimeLineID tli, XLogSegNo segno, int walsegsz)
{
	ArchiveDecryptReadPrivate private;
	XLogReaderState *xlogreader;
	XLogRecPtr	seg_start_lsn;
	XLogRecPtr	seg_end_lsn;
	XLogRecPtr	valid_end_lsn;
	XLogRecPtr	tmpRecPtr;
	bool		is_partial = is_partial_segment(segname);

	private.segfd = segfd;
	private.tli = tli;
	private.segno = segno;
	private.walsegsz = walsegsz;
	private.segpath = segpath;

	XLogSegNoOffsetToRecPtr(segno, 0, walsegsz, seg_start_lsn);
	XLogSegNoOffsetToRecPtr(segno + 1, 0, walsegsz, seg_end_lsn);
	valid_end_lsn = seg_start_lsn;

	xlogreader = XLogReaderAllocate(walsegsz, NULL,
									XL_ROUTINE(.page_read = ArchiveDecryptPageRead),
									&private);
	if (xlogreader == NULL)
		pg_fatal("out of memory while allocating a WAL reading processor");

	/*
	 * Advance past any continuation record from the previous segment before
	 * reading complete records in this segment.
	 */
	tmpRecPtr = seg_start_lsn;
	while (tmpRecPtr < seg_end_lsn)
	{
		PGAlignedXLogBlock pageBuf;
		XLogPageHeader header;
		uint32		pageHeaderSize;
		uint32		pageSpace;

		if (ArchiveDecryptPageRead(xlogreader, tmpRecPtr, XLOG_BLCKSZ,
								   tmpRecPtr, pageBuf.data) < 0)
			goto done;

		if (!XLogReaderValidatePageHeader(xlogreader, tmpRecPtr, pageBuf.data))
			goto done;

		header = (XLogPageHeader) pageBuf.data;
		pageHeaderSize = XLogPageHeaderSize(header);
		pageSpace = XLOG_BLCKSZ - pageHeaderSize;

		if (header->xlp_info & XLP_FIRST_IS_CONTRECORD)
		{
			if (header->xlp_rem_len >= pageSpace ||
				MAXALIGN(header->xlp_rem_len) >= pageSpace)
			{
				tmpRecPtr += XLOG_BLCKSZ;
				valid_end_lsn = tmpRecPtr;
			}
			else
			{
				tmpRecPtr += pageHeaderSize + MAXALIGN(header->xlp_rem_len);
				valid_end_lsn = tmpRecPtr;
				break;
			}
		}
		else
		{
			tmpRecPtr += pageHeaderSize;
			if (tmpRecPtr > valid_end_lsn)
				valid_end_lsn = tmpRecPtr;
			break;
		}
	}

	if (tmpRecPtr < seg_end_lsn)
	{
		XLogReaderResetError(xlogreader);
		XLogBeginRead(xlogreader, tmpRecPtr);

		for (;;)
		{
			char	   *errormsg;
			XLogRecord *record;

			record = XLogReadRecord(xlogreader, &errormsg);
			if (record == NULL)
			{
				/*
				 * If a valid record started in a complete segment and
				 * continues into the next segment, ArchiveDecryptPageRead()
				 * stops at seg_end_lsn and XLogReader sets missingContrecPtr
				 * to seg_end_lsn.  All bytes up to the end of this segment
				 * belong to that spanning record.
				 */
				if (!is_partial &&
					!XLogRecPtrIsInvalid(xlogreader->abortedRecPtr) &&
					xlogreader->missingContrecPtr >= seg_end_lsn)
					valid_end_lsn = seg_end_lsn;
				break;
			}

			if (record->xl_rmid == RM_XLOG_ID &&
				(record->xl_info & ~XLR_INFO_MASK) == XLOG_SWITCH)
			{
				/*
				 * XLogReader sets EndRecPtr of an XLOG_SWITCH record to the
				 * end of the segment, while on disk the record ends right
				 * after its XLogRecord header and the remainder of the
				 * segment is zero padding.
				 */
				XLogRecPtr	switch_end = xlogreader->ReadRecPtr + SizeOfXLogRecord;

				if (xlogreader->ReadRecPtr / XLOG_BLCKSZ !=
					(switch_end - 1) / XLOG_BLCKSZ)
					switch_end += SizeOfXLogShortPHD;

				valid_end_lsn = Min(MAXALIGN64(switch_end), seg_end_lsn);
				break;
			}

			valid_end_lsn = Min(xlogreader->EndRecPtr, seg_end_lsn);
			if (valid_end_lsn >= seg_end_lsn)
				break;
		}
	}

done:
	XLogReaderFree(xlogreader);
	return (off_t) (valid_end_lsn - seg_start_lsn);
}

static void
write_decrypted_segment(const char *segpath, const char *segname, const char *tmppath)
{
	int			segfd;
	int			tmpfd;
	off_t		fsize;
	off_t		valid_end;
	int			walsegsz = 0;
	int			r;
	int			w;
	TimeLineID	tli;
	XLogSegNo	segno;
	PGAlignedXLogBlock buf;
	off_t		pos = 0;

	segfd = open(segpath, O_RDONLY | PG_BINARY, 0);
	if (segfd < 0)
		pg_fatal("could not open file \"%s\": %m", segpath);

	tmpfd = open(tmppath, O_CREAT | O_WRONLY | PG_BINARY, 0666);
	if (tmpfd < 0)
		pg_fatal("could not open file \"%s\": %m", tmppath);

	/*
	 * WalSegSz extracted from the first page header but it might be
	 * encrypted. But we need to know the segment size to decrypt it (it's
	 * required for encryption offset calculations). So we get the segment
	 * size from the file's actual size. XLogLongPageHeaderData->xlp_seg_size
	 * there is "just as a cross-check" anyway.
	 */
	fsize = lseek(segfd, 0, SEEK_END);
	XLogFromFileName(segname, &tli, &segno, fsize);

	r = xlog_smgr->seg_read(segfd, buf.data, XLOG_BLCKSZ, pos, tli, segno, fsize);

	if (r == XLOG_BLCKSZ)
	{
		XLogLongPageHeader longhdr = (XLogLongPageHeader) buf.data;

		walsegsz = longhdr->xlp_seg_size;

		if (walsegsz != fsize)
			pg_fatal("mismatch of segment size in WAL file \"%s\" (header: %d bytes, file size: %lld bytes)",
					 segname, walsegsz, (long long int) fsize);

		if (!IsValidWalSegSize(walsegsz))
		{
			pg_log_error(ngettext("invalid WAL segment size in WAL file \"%s\" (%d byte)",
								  "invalid WAL segment size in WAL file \"%s\" (%d bytes)",
								  walsegsz),
						 segname, walsegsz);
			pg_log_error_detail("The WAL segment size must be a power of two between 1 MB and 1 GB.");
			exit(1);
		}
	}
	else if (r < 0)
		pg_fatal("could not read file \"%s\": %m",
				 segpath);
	else
		pg_fatal("could not read file \"%s\": read %d of %d",
				 segpath, r, XLOG_BLCKSZ);

	valid_end = find_segment_valid_end(segfd, segpath, segname, tli, segno, walsegsz);

	while (pos < valid_end)
	{
		size_t		to_read = Min((off_t) XLOG_BLCKSZ, valid_end - pos);

		r = xlog_smgr->seg_read(segfd, buf.data, to_read, pos, tli, segno, fsize);

		if (r < 0)
			pg_fatal("could not read file \"%s\": %m", segpath);
		else if ((size_t) r != to_read)
			pg_fatal("could not read file \"%s\": read %d of %zu",
					 segpath, r, to_read);

		pos += r;

		w = write(tmpfd, buf.data, r);

		if (w < 0)
			pg_fatal("could not write file \"%s\": %m", tmppath);
		else if (w != r)
			pg_fatal("could not write file \"%s\": wrote %d of %d",
					 tmppath, w, r);
	}

	if (pos < fsize)
	{
		memset(buf.data, 0, XLOG_BLCKSZ);

		while (pos < fsize)
		{
			size_t		to_zero = Min((off_t) XLOG_BLCKSZ, fsize - pos);

			w = write(tmpfd, buf.data, to_zero);

			if (w < 0)
				pg_fatal("could not write file \"%s\": %m", tmppath);
			else if ((size_t) w != to_zero)
				pg_fatal("could not write file \"%s\": wrote %d of %zu",
						 tmppath, w, to_zero);

			pos += w;
		}
	}

	close(tmpfd);
	close(segfd);
}

static void
usage(const char *progname)
{
	printf(_("%s wraps an archive command to give the command unencrypted WAL.\n\n"), progname);
	printf(_("Usage:\n"));
	printf(_("  %s [OPTION]\n"), progname);
	printf(_("  %s DEST-NAME SOURCE-PATH ARCHIVE-COMMAND\n"), progname);
	printf(_("\nOptions:\n"));
	printf(_("  -V, --version   output version information, then exit\n"));
	printf(_("  -?, --help      show this help, then exit\n"));
	printf(_("  DEST-NAME       name of the WAL file to send to archive\n"));
	printf(_("  SOURCE-PATH     path of the source WAL segment to decrypt\n"));
	printf(_("  ARCHIVE-COMMAND archive command to wrap, %%p will be replaced with the\n"
			 "                  absolute path of the decrypted WAL segment, %%f with the name\n"));
	printf(_("\n"));
	printf(_("Note that any %%f or %%p parameter in ARCHIVE-COMMAND will have to be escaped\n"
			 "as %%%%f or %%%%p respectively if used as archive_command in postgresql.conf.\n"
			 "e.g.\n"
			 "  archive_command='%s %%f %%p \"cp %%%%p /mnt/server/archivedir/%%%%f\"'\n"
			 "or\n"
			 "  archive_command='%s %%f %%p \"pgbackrest --stanza=your_stanza archive-push %%%%p\"'\n"
			 "\n"), progname, progname);
}

static char tmpdir[MAXPGPATH] = TMPFS_DIRECTORY "/pg_tde_archiveXXXXXX";
static char tmppath[MAXPGPATH];

static void
cleanup_tmpdir(void)
{
	if (unlink(tmppath) < 0 && errno != ENOENT)
		pg_log_warning("could not remove file \"%s\": %m", tmppath);
	if (rmdir(tmpdir) < 0 && errno != ENOENT)
		pg_log_warning("could not remove directory \"%s\": %m", tmpdir);
}

/* Clean up temporary files and dirs on SIGINT/SIGTERM */
static void
trapsig(int signum)
{
	cleanup_tmpdir();
	signal(signum, SIG_DFL);
	kill(getpid(), signum);
}

int
main(int argc, char *argv[])
{
	const char *progname;
	char	   *targetname;
	char	   *sourcepath;
	char	   *command;
	char	   *sep;
	char	   *sourcename;
	bool		issegment;
	int			rc;

	pg_logging_init(argv[0]);
	progname = get_progname(argv[0]);

	if (argc > 1)
	{
		if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-?") == 0)
		{
			usage(progname);
			exit(0);
		}
		if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)
		{
			puts("pg_tde_archive_decrypt (PostgreSQL) " PG_VERSION);
			exit(0);
		}
	}

	if (argc != 4)
	{
		pg_log_error("wrong number of arguments, 3 expected");
		pg_log_error_detail("Try \"%s --help\" for more information.", progname);
		exit(1);
	}

	targetname = argv[1];
	sourcepath = argv[2];
	command = argv[3];

	sep = strrchr(sourcepath, '/');

	if (sep != NULL)
		sourcename = sep + 1;
	else
		sourcename = sourcepath;

	issegment = is_segment(targetname);

	if (issegment)
	{
		if (mkdtemp(tmpdir) == NULL)
			pg_fatal("could not create temporary directory \"%s\": %m", tmpdir);

		snprintf(tmppath, sizeof(tmppath), "%s/%s", tmpdir, sourcename);

		/* There is a mostly harmless race condition with creating the dir */
		signal(SIGTERM, trapsig);
		signal(SIGINT, trapsig);
		atexit(cleanup_tmpdir);

		command = replace_percent_placeholders(command,
											   "ARCHIVE-COMMAND", "fp",
											   targetname, tmppath);

		{
			char		tdedir[MAXPGPATH];

			derive_tde_dir_from_segment_path(sourcepath, sep, tdedir, sizeof(tdedir));

			pg_tde_fe_init(tdedir);
			TDEXLogSmgrInit();
		}

		write_decrypted_segment(sourcepath, targetname, tmppath);
	}
	else
		command = replace_percent_placeholders(command,
											   "ARCHIVE-COMMAND", "fp",
											   targetname, sourcepath);
	rc = system(command);

	if (rc != 0)
	{
		if (rc == -1)
			pg_fatal("ARCHIVE-COMMAND \"%s\" failed: %m", command);
		else if (WIFEXITED(rc))
			pg_fatal("ARCHIVE-COMMAND \"%s\" failed with exit code %d",
					 command, WEXITSTATUS(rc));
		else if (WIFSIGNALED(rc))
			pg_fatal("ARCHIVE-COMMAND \"%s\" was terminated by signal %d: %s",
					 command, WTERMSIG(rc), pg_strsignal(WTERMSIG(rc)));
		else
			pg_fatal("ARCHIVE-COMMAND \"%s\" exited with unrecognized status %d",
					 command, rc);
	}

	free(command);

	return 0;
}
