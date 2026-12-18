#include "postgres.h"

#include <openssl/err.h>
#include <openssl/rand.h>
#include <unistd.h>

#include "access/xloginsert.h"
#ifdef FRONTEND
#include "common/file_utils.h"
#else
#include "storage/fd.h"
#endif

#include "access/pg_tde_tdemap.h"
#include "access/pg_tde_xlog.h"
#include "catalog/tde_global_space.h"
#include "catalog/tde_principal_key.h"
#include "common/file_perm.h"
#include "common/pg_tde_utils.h"
#include "encryption/enc_aes.h"
#include "encryption/enc_tde.h"
#include "pg_tde.h"

#ifdef FRONTEND
#include "pg_tde_fe.h"
#else
#include "miscadmin.h"
#endif

/* A useful macro when debugging key encryption/decryption */
#ifdef DEBUG
#define ELOG_KEY(_msg, _key)												\
{																			\
	int i;																	\
	char buf[1024];															\
	for (i = 0; i < sizeof(_key.key); i++)					\
		sprintf(buf+i, "%02X", _key.key[i]);				\
	buf[i] = '\0';															\
	elog(INFO, "[%s] INTERNAL KEY => %s", _msg, buf);						\
}
#endif

#define PG_TDE_PRINCIPAL_KEY_FILE	"pkey_info"
#define PG_TDE_KEY_FILE_SUFFIX		"_key"
#define PG_TDE_KEY_FILENAME			"%u_%u" PG_TDE_KEY_FILE_SUFFIX

#define PG_TDE_DB_DIR_ROTATE_SUFFIX	".rotate"
#define PG_TDE_DB_DIR_OLD_SUFFIX	".old"
#define PG_TDE_DB_DIR_DELETE_SUFFIX	".rm"
#define PG_TDE_DB_DIR_MIGRATE_SUFFIX	".migrate"

/* Principal key file on disk */
typedef struct TDEFileHeader
{
	int32		file_version;
	TDESignedPrincipalKeyInfo signed_key_info;
} TDEFileHeader;

/* SMGR key on disk */
typedef struct TDESmgrKeyEntry
{
	int32		file_version;
	uint32		cipher;			/* Cipher type. We support only AES_128 and
								 * AES_256 for now. */

	/*
	 * IV and tag used when encrypting the key itself
	 *
	 * TODO: should we extend MAP_ENTRY_IV_SIZE to 192(?) bit and add an
	 * iv_size filed?
	 */
	unsigned char entry_iv[MAP_ENTRY_IV_SIZE];
	unsigned char aead_tag[MAP_ENTRY_AEAD_TAG_SIZE];

	uint8		key_base_iv[INTERNAL_KEY_IV_LEN];
	uint8		encrypted_key_data[INTERNAL_KEY_MAX_LEN];
} TDESmgrKeyEntry;

typedef struct TDESmgrKeyAAD
{
	uint32		cipher;
	Oid			spcOid;
	RelFileNumber relNumber;
} TDESmgrKeyAAD;

StaticAssertDecl(sizeof(TDESmgrKeyAAD) == sizeof(uint32) + sizeof(Oid) + sizeof(RelFileNumber),
				 "TDESmgrKeyAAD must have no padding");

static void pg_tde_set_key_file_path(RelFileLocator rel, char *path);
static void pg_tde_set_pkey_file_path(Oid dbOid, char *path);
static TDESignedPrincipalKeyInfo *pg_tde_read_principal_key_file(const char *path);
static bool pg_tde_read_key_entry(const RelFileLocator *rlocator, TDESmgrKeyEntry *key_entry);
static void pg_tde_read_key_file(const char *file_path, TDESmgrKeyEntry *key_entry);
static InternalKey *tde_decrypt_rel_key(const TDEPrincipalKey *principal_key, TDESmgrKeyEntry *key_entry, const RelFileLocator *rlocator);
static void pg_tde_initialize_key_entry(TDESmgrKeyEntry *key_entry, const TDEPrincipalKey *principal_key, const RelFileLocator *rlocator, const InternalKey *rel_key_data);
static void pg_tde_write_file(const char *path, const void *data, size_t len);
static void pg_tde_durable_write_file(const char *path, const void *data, size_t len);
#ifndef FRONTEND
static void pg_tde_set_db_dir_path(Oid dbOid, const char *suffix, char *path);
static void pg_tde_save_signed_principal_key(const TDESignedPrincipalKeyInfo *signed_key_info);
static void pg_tde_rotate_rel_key(const char *old_path, const char *new_path, const RelFileLocator *rlocator, const TDEPrincipalKey *old_principal_key, const TDEPrincipalKey *new_principal_key);
static bool pg_tde_parse_key_file_name(const char *name, Oid *spcOid, RelFileNumber *relNumber);
static List *pg_tde_list_key_files(Oid dbOid, Oid spcOid);
static void pg_tde_remove_dir_if_exists(const char *path);
static bool pg_tde_is_current_principal_key(Oid dbOid, const TDEPrincipalKey *principal_key);
static void pg_tde_finish_rotation_on_start(Oid dbOid);
#endif

#ifndef FRONTEND
static void
pg_tde_set_db_dir_path(Oid dbOid, const char *suffix, char *path)
{
	snprintf(path, MAXPGPATH, "%s/%u%s", pg_tde_get_data_dir(), dbOid, suffix);
}
#endif

static void
pg_tde_set_key_file_path(RelFileLocator rel, char *path)
{
	snprintf(path, MAXPGPATH, "%s/%u/" PG_TDE_KEY_FILENAME,
			 pg_tde_get_data_dir(), rel.dbOid, rel.spcOid, rel.relNumber);
}

static void
pg_tde_set_pkey_file_path(Oid dbOid, char *path)
{
	snprintf(path, MAXPGPATH, "%s/%u/" PG_TDE_PRINCIPAL_KEY_FILE,
			 pg_tde_get_data_dir(), dbOid);
}

static void
pg_tde_write_file(const char *path, const void *data, size_t len)
{
	int			fd;

	fd = OpenTransientFile(path, O_WRONLY | O_CREAT | O_TRUNC | PG_BINARY);

	if (fd < 0)
	{
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not create tde file \"%s\": %m", path));
	}

	if (pg_pwrite(fd, data, len, 0) != len)
	{
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not write tde file \"%s\": %m", path));
	}

	if (pg_fsync(fd) != 0)
	{
		ereport(data_sync_elevel(ERROR),
				errcode_for_file_access(),
				errmsg("could not fsync tde file \"%s\": %m", path));
	}

	CloseTransientFile(fd);
}

/*
 * Atomically writes or replaces the file by writing a temporary one and
 * renaming it.
 */
static void
pg_tde_durable_write_file(const char *path, const void *data, size_t len)
{
	char		path_tmp[MAXPGPATH];

	snprintf(path_tmp, MAXPGPATH, "%s.r", path);

	pg_tde_write_file(path_tmp, data, len);

#ifdef FRONTEND
	if (durable_rename(path_tmp, path) != 0)
		exit(1);
#else
	durable_rename(path_tmp, path, ERROR);
#endif
}

/*
 * Saves an internal key for the given relation. If replace_existing is false,
 * the function will not overwrite an existing key for the relation, but will
 * instead do nothing.
 */
void
pg_tde_save_smgr_key(RelFileLocator rel,
					 const InternalKey *rel_key_data,
					 bool replace_existing)
{
	char		file_path[MAXPGPATH];
	LWLock	   *lock_pk = tde_lwlock_enc_keys();
	TDEPrincipalKey *principal_key;
	TDESmgrKeyEntry entry = {0};

	pg_tde_set_key_file_path(rel, file_path);

	LWLockAcquire(lock_pk, LW_EXCLUSIVE);

	if (!replace_existing && access(file_path, F_OK) == 0)
	{
		LWLockRelease(lock_pk);
		return;
	}

	principal_key = GetPrincipalKey(rel.dbOid, LW_EXCLUSIVE);
	if (principal_key == NULL)
	{
		ereport(ERROR,
				errmsg("principal key not configured"),
				errhint("Use pg_tde_set_key_using_database_key_provider() or pg_tde_set_key_using_global_key_provider() to configure one."));
	}

	pg_tde_initialize_key_entry(&entry, principal_key, &rel, rel_key_data);

#ifdef FRONTEND
	pfree(principal_key);
#endif

	pg_tde_durable_write_file(file_path, &entry, sizeof(entry));

	LWLockRelease(lock_pk);
}

#ifndef FRONTEND
const char *
tde_sprint_key(InternalKey *k)
{
	static char buf[256];
	int			i;

	for (i = 0; i < sizeof(k->key); i++)
		sprintf(buf + i, "%02X", k->key[i]);

	return buf;
}

static void
pg_tde_save_signed_principal_key(const TDESignedPrincipalKeyInfo *signed_key_info)
{
	char		pkey_path[MAXPGPATH];
	char		dir_path[MAXPGPATH];
	TDEFileHeader fheader;

	fheader.file_version = PG_TDE_SMGR_FILE_MAGIC;
	fheader.signed_key_info = *signed_key_info;

	pg_tde_set_pkey_file_path(signed_key_info->data.databaseId, pkey_path);
	pg_tde_set_db_dir_path(signed_key_info->data.databaseId, "", dir_path);

	if (MakePGDirectory(dir_path) != 0 && errno != EEXIST)
	{
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not create tde directory \"%s\": %m", dir_path));
	}

	/*
	 * we'd have to fsync dir_path here as well, but it will be done in
	 * pg_tde_durable_write_file() anyway.
	 */
	fsync_fname(pg_tde_get_data_dir(), true);

	pg_tde_durable_write_file(pkey_path, &fheader, sizeof(TDEFileHeader));
}

/*
 * Removes the directory with all its content if it exists.
 */
static void
pg_tde_remove_dir_if_exists(const char *path)
{
	if (access(path, F_OK) != 0)
	{
		if (errno == ENOENT)
			return;

		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not access tde directory \"%s\": %m", path));
	}

	if (!rmtree(path, true))
		ereport(ERROR,
				errmsg("could not remove tde directory \"%s\"", path));
}

/*
 * Deletes the key files for a given database.
 *
 * The directory is renamed first so the deletion is atomic. If we fail to
 * remove the renamed directory, it is removed on the next start.
 */
void
pg_tde_delete_tde_files(Oid dbOid)
{
	char		db_dir[MAXPGPATH];
	char		rm_dir[MAXPGPATH];
	char		path[MAXPGPATH];

	pg_tde_set_db_dir_path(dbOid, "", db_dir);
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_DELETE_SUFFIX, rm_dir);

	LWLockAcquire(tde_lwlock_enc_keys(), LW_EXCLUSIVE);

	/*
	 * Remove the leftovers of a rotation that failed with an error. Must be
	 * done before the database directory is removed, otherwise the crash
	 * recovery could bring the keys back.
	 */
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_ROTATE_SUFFIX, path);
	pg_tde_remove_dir_if_exists(path);
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_OLD_SUFFIX, path);
	pg_tde_remove_dir_if_exists(path);

	/* Leftover of a previous deletion that failed with an error */
	pg_tde_remove_dir_if_exists(rm_dir);

	if (rename(db_dir, rm_dir) < 0)
	{
		if (errno != ENOENT)
			ereport(ERROR,
					errcode_for_file_access(),
					errmsg("delete tde directory: could not rename \"%s\" to \"%s\": %m",
						   db_dir, rm_dir));
	}
	else
	{
		fsync_fname(pg_tde_get_data_dir(), true);
		pg_tde_remove_dir_if_exists(rm_dir);
	}

	LWLockRelease(tde_lwlock_enc_keys());
}

/*
 * Checks if the database already uses the given principal key. Creation time
 * is ignored as it differs when the rotation is replayed from WAL.
 */
static bool
pg_tde_is_current_principal_key(Oid dbOid, const TDEPrincipalKey *principal_key)
{
	TDESignedPrincipalKeyInfo *current;
	bool		result;

	current = pg_tde_get_principal_key_info(dbOid);
	if (current == NULL)
		return false;

	result = current->data.keyringId == principal_key->keyInfo.keyringId &&
		strncmp(current->data.name, principal_key->keyInfo.name, PRINCIPAL_KEY_NAME_LEN) == 0;

	pfree(current);

	return result;
}

static void
pg_tde_finish_rotation_on_start(Oid dbOid)
{
	char		new_dir[MAXPGPATH];
	char		new_pkey_path[MAXPGPATH];
	TDESignedPrincipalKeyInfo *new_key_info;
	TDESignedPrincipalKeyInfo *old_key_info;
	TDEPrincipalKey *principal_key;
	TDEPrincipalKey *new_principal_key;

	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_ROTATE_SUFFIX, new_dir);
	snprintf(new_pkey_path, MAXPGPATH, "%s/" PG_TDE_PRINCIPAL_KEY_FILE, new_dir);

	new_key_info = pg_tde_read_principal_key_file(new_pkey_path);
	old_key_info = pg_tde_get_principal_key_info(dbOid);

	if (new_key_info == NULL || old_key_info == NULL)
	{
		ereport(LOG,
				errmsg("removing incomplete principal key rotation for database %u", dbOid));
		pg_tde_remove_dir_if_exists(new_dir);

		if (new_key_info)
			pfree(new_key_info);
		if (old_key_info)
			pfree(old_key_info);
		return;
	}

	ereport(LOG,
			errmsg("finishing interrupted principal key rotation for database %u", dbOid));

	principal_key = pg_tde_load_principal_key(old_key_info);
	new_principal_key = pg_tde_load_principal_key(new_key_info);

	/* The WAL record has been written already */
	pg_tde_perform_rotate_key(dbOid, principal_key, new_principal_key, false);

	pfree(new_key_info);
	pfree(old_key_info);
	pfree(principal_key);
	pfree(new_principal_key);
}

/*
 * Brings the key directories to a consistent state after a crash in the
 * middle of a rotation or a deletion and removes leftovers:
 *
 *	<dbOid>.rm					- removed, the deletion was interrupted.
 *	<dbOid>.rotate with <dbOid>	- the rotation hasn't finished building the
 *								  new directory. It is done again, as its WAL
 *								  record may be already sent to replicas.
 *	<dbOid>.rotate with			- renamed to <dbOid>, the rotation was
 *	  <dbOid>.old but without	  interrupted between the two renames.
 *	  <dbOid>
 *	<dbOid>.old with <dbOid>	- removed, the rotation is complete.
 *
 * Should be called on server start.
 */
void
pg_tde_ensure_key_dirs_on_start(void)
{
	const char *data_dir = pg_tde_get_data_dir();
	DIR		   *dir;
	struct dirent *de;
	List	   *rotate_dirs = NIL;
	List	   *old_dirs = NIL;

	LWLockAcquire(tde_lwlock_enc_keys(), LW_EXCLUSIVE);

	dir = AllocateDir(data_dir);
	if (dir == NULL)
	{
		if (errno != ENOENT)
			ereport(ERROR,
					errcode_for_file_access(),
					errmsg("could not open directory \"%s\": %m", data_dir));

		LWLockRelease(tde_lwlock_enc_keys());
		return;
	}

	while ((de = ReadDir(dir, data_dir)) != NULL)
	{
		Oid			dbOid;
		int			n = 0;
		const char *suffix;

		if (sscanf(de->d_name, "%u%n", &dbOid, &n) != 1 || n == 0)
			continue;

		suffix = de->d_name + n;

		if (strcmp(suffix, PG_TDE_DB_DIR_DELETE_SUFFIX) == 0)
		{
			char		path[MAXPGPATH];

			pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_DELETE_SUFFIX, path);
			old_dirs = lappend(old_dirs, pstrdup(path));
		}
		else if (strcmp(suffix, PG_TDE_DB_DIR_ROTATE_SUFFIX) == 0)
			rotate_dirs = lappend_oid(rotate_dirs, dbOid);
		else if (strcmp(suffix, PG_TDE_DB_DIR_OLD_SUFFIX) == 0)
		{
			char		path[MAXPGPATH];

			pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_OLD_SUFFIX, path);
			old_dirs = lappend(old_dirs, pstrdup(path));
		}
	}

	FreeDir(dir);

	/* Rotations first, as they decide what to do with the old directories */
	foreach_oid(dbOid, rotate_dirs)
	{
		char		db_dir[MAXPGPATH];
		char		new_dir[MAXPGPATH];
		char		old_dir[MAXPGPATH];

		pg_tde_set_db_dir_path(dbOid, "", db_dir);
		pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_ROTATE_SUFFIX, new_dir);
		pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_OLD_SUFFIX, old_dir);

		if (access(db_dir, F_OK) != 0 && access(old_dir, F_OK) == 0)
		{
			ereport(LOG,
					errmsg("finishing interrupted principal key rotation for database %u", dbOid));

			if (rename(new_dir, db_dir) < 0)
				ereport(ERROR,
						errcode_for_file_access(),
						errmsg("could not rename tde directory \"%s\" to \"%s\": %m",
							   new_dir, db_dir));
			fsync_fname(data_dir, true);
		}
		else
			pg_tde_finish_rotation_on_start(dbOid);
	}

	foreach_ptr(char, path, old_dirs)
	{
		char		db_dir[MAXPGPATH];
		Oid			dbOid = atooid(path + strlen(data_dir) + 1);
		const char *suffix = strrchr(path, '.');

		pg_tde_set_db_dir_path(dbOid, "", db_dir);

		/*
		 * Shouldn't happen, as the old directory is only renamed after the
		 * new one is complete. But better be safe than sorry.
		 */
		if (strcmp(suffix, PG_TDE_DB_DIR_OLD_SUFFIX) == 0 &&
			access(db_dir, F_OK) != 0)
		{
			ereport(WARNING,
					errmsg("restoring keys of database %u from \"%s\"", dbOid, path));

			if (rename(path, db_dir) < 0)
				ereport(ERROR,
						errcode_for_file_access(),
						errmsg("could not rename tde directory \"%s\" to \"%s\": %m",
							   path, db_dir));
			fsync_fname(data_dir, true);
			continue;
		}

		if (strcmp(suffix, PG_TDE_DB_DIR_DELETE_SUFFIX) == 0)
			ereport(LOG,
					errmsg("removing keys of database %u left by an interrupted deletion", dbOid));

		pg_tde_remove_dir_if_exists(path);
	}

	LWLockRelease(tde_lwlock_enc_keys());

	list_free(rotate_dirs);
	list_free_deep(old_dirs);
}

/*
 * It doesn't overwrite an existing principal key. The file may already hold a
 * newer (rotated) key when we're replaying an old record.
 */
void
pg_tde_save_principal_key_redo(const TDESignedPrincipalKeyInfo *signed_key_info)
{
	char		pkey_path[MAXPGPATH];

	pg_tde_set_pkey_file_path(signed_key_info->data.databaseId, pkey_path);

	LWLockAcquire(tde_lwlock_enc_keys(), LW_EXCLUSIVE);

	if (access(pkey_path, F_OK) != 0)
		pg_tde_save_signed_principal_key(signed_key_info);

	LWLockRelease(tde_lwlock_enc_keys());
}

/*
 * Creates a new file and saves the principal key information.
 *
 * If the file already exists, it will be rewritten. Errors out if the database
 * has encrypted relations, as their keys are encrypted with the existing
 * principal key.
 *
 * write_xlog: if true, the function will write an XLOG record about the
 * principal key addition. We may want to skip this during server recovery/startup
 * or in some other cases when WAL writes are not allowed.
 */
void
pg_tde_save_principal_key(Oid dbOid, const TDEPrincipalKey *principal_key, bool write_xlog)
{
	TDESignedPrincipalKeyInfo signed_key_info;

	Assert(LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_EXCLUSIVE));

	/*
	 * Should not happen, but if it does, the existing keys and encrypted data
	 * become unreadable. So better be safe.
	 */
	if (pg_tde_count_encryption_keys(dbOid, InvalidOid) != 0)
		ereport(ERROR,
				errcode(ERRCODE_OBJECT_IN_USE),
				errmsg("cannot set principal key of database %u", dbOid),
				errdetail("There are encrypted relations in the database."));

	pg_tde_sign_principal_key_info(dbOid, &signed_key_info, principal_key);

	if (write_xlog)
	{
		XLogBeginInsert();
		XLogRegisterData((char *) &signed_key_info, sizeof(TDESignedPrincipalKeyInfo));
		XLogInsert(RM_TDERMGR_ID, XLOG_TDE_ADD_PRINCIPAL_KEY);
	}

	pg_tde_save_signed_principal_key(&signed_key_info);
}

/*
 * Removes the key file of the relation.
 *
 * This function is called by the pg_tde SMGR when storage is unlinked on
 * transaction commit/abort.
 *
 * WARNING not ERROR following mdunlink():
 *   Note: any failure should be reported as WARNING not ERROR, because
 *   we are usually not in a transaction anymore when this is called.
 */
void
pg_tde_delete_rel_key(const RelFileLocator rlocator)
{
	char		file_path[MAXPGPATH];
	char		db_dir[MAXPGPATH];
	bool		has_key;
	bool		removed = false;

	pg_tde_set_key_file_path(rlocator, file_path);
	pg_tde_set_db_dir_path(rlocator.dbOid, "", db_dir);

	/* most relations have no key, no need in the exclusive lock for them */
	LWLockAcquire(tde_lwlock_enc_keys(), LW_SHARED);
	has_key = access(file_path, F_OK) == 0 || errno != ENOENT;
	LWLockRelease(tde_lwlock_enc_keys());

	if (!has_key)
		return;

	LWLockAcquire(tde_lwlock_enc_keys(), LW_EXCLUSIVE);

	if (unlink(file_path) == 0)
		removed = true;
	else if (errno != ENOENT)
		ereport(WARNING,
				errcode_for_file_access(),
				errmsg("could not remove tde file \"%s\": %m", file_path));

	LWLockRelease(tde_lwlock_enc_keys());

	if (removed)
		fsync_fname_ext(db_dir, true, false, WARNING);
}

/*
 * Re-encrypts the relation key from old_path with the new principal key and
 * writes it to new_path.
 */
static void
pg_tde_rotate_rel_key(const char *old_path, const char *new_path,
					  const RelFileLocator *rlocator,
					  const TDEPrincipalKey *old_principal_key,
					  const TDEPrincipalKey *new_principal_key)
{
	TDESmgrKeyEntry key_entry;
	TDESmgrKeyEntry new_key_entry = {0};
	InternalKey *rel_key_data;

	pg_tde_read_key_file(old_path, &key_entry);

	rel_key_data = tde_decrypt_rel_key(old_principal_key, &key_entry, rlocator);
	pg_tde_initialize_key_entry(&new_key_entry, new_principal_key, rlocator, rel_key_data);
	pfree(rel_key_data);

	pg_tde_write_file(new_path, &new_key_entry, sizeof(TDESmgrKeyEntry));
}

/*
 * Rotate keys and generates the WAL record for it.
 */
void
pg_tde_perform_rotate_key(Oid dbOid, const TDEPrincipalKey *principal_key, const TDEPrincipalKey *new_principal_key, bool write_xlog)
{
	const char *data_dir = pg_tde_get_data_dir();
	char		db_dir[MAXPGPATH];
	char		new_dir[MAXPGPATH];
	char		old_dir[MAXPGPATH];
	char		old_path[MAXPGPATH];
	char		new_path[MAXPGPATH];
	List	   *key_files;
	TDEFileHeader fheader;

	Assert(LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_EXCLUSIVE));
	Assert(principal_key);
	/* This function cannot be used to rotate the server key. */
	Assert(dbOid != GLOBAL_DATA_TDE_OID);

	pg_tde_set_db_dir_path(dbOid, "", db_dir);
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_ROTATE_SUFFIX, new_dir);
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_OLD_SUFFIX, old_dir);

	/* Should have been created along with the current principal key file */
	Assert(access(db_dir, F_OK) == 0);

	/* Leftovers of a rotation that failed with an error */
	pg_tde_remove_dir_if_exists(new_dir);
	pg_tde_remove_dir_if_exists(old_dir);

	/*
	 * When replaying, there is nothing to do if the database already uses the
	 * new key. E.g. the rotation was finished on start and now its WAL record
	 * is replayed.
	 */
	if (!write_xlog && pg_tde_is_current_principal_key(dbOid, new_principal_key))
		return;

	/* Log the rotation before starting it (if needed) */
	/* TODO: should be XLogFlush'd */
	if (write_xlog)
	{
		XLogPrincipalKeyRotate xlrec;

		xlrec.databaseId = dbOid;
		xlrec.keyringId = new_principal_key->keyInfo.keyringId;
		memcpy(xlrec.keyName, new_principal_key->keyInfo.name, sizeof(new_principal_key->keyInfo.name));

		XLogBeginInsert();
		XLogRegisterData((char *) &xlrec, sizeof(XLogPrincipalKeyRotate));
		XLogInsert(RM_TDERMGR_ID, XLOG_TDE_ROTATE_PRINCIPAL_KEY);
	}

	/*
	 * TODO: a checkpoint can happen here. And if a crash too... So on redo,
	 * no pg_tde_finish_rotation_on_start, hence replicas have rotated keys
	 * but primary hasn't.
	 */
	if (MakePGDirectory(new_dir) < 0)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not create tde directory \"%s\": %m", new_dir));

	fheader.file_version = PG_TDE_SMGR_FILE_MAGIC;
	pg_tde_sign_principal_key_info(dbOid, &fheader.signed_key_info, new_principal_key);
	snprintf(new_path, MAXPGPATH, "%s/" PG_TDE_PRINCIPAL_KEY_FILE, new_dir);
	pg_tde_write_file(new_path, &fheader, sizeof(TDEFileHeader));
	fsync_fname(new_dir, true);
	fsync_fname(data_dir, true);

	key_files = pg_tde_list_key_files(dbOid, InvalidOid);
	foreach_ptr(char, file_name, key_files)
	{
		RelFileLocator rloc = {.dbOid = dbOid};
		bool		parsed PG_USED_FOR_ASSERTS_ONLY;

		parsed = pg_tde_parse_key_file_name(file_name, &rloc.spcOid, &rloc.relNumber);
		Assert(parsed);

		snprintf(old_path, MAXPGPATH, "%s/%s", db_dir, file_name);
		snprintf(new_path, MAXPGPATH, "%s/%s", new_dir, file_name);

		pg_tde_rotate_rel_key(old_path, new_path, &rloc, principal_key, new_principal_key);
	}
	list_free_deep(key_files);

	fsync_fname(new_dir, true);

	/*
	 * Swap the directories. After the first rename, there is no key directory
	 * until the second one is done, so any failure must cause the crash
	 * recovery.
	 */
	if (rename(db_dir, old_dir) < 0)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not rename tde directory \"%s\" to \"%s\": %m",
					   db_dir, old_dir));

	START_CRIT_SECTION();

	fsync_fname(data_dir, true);

	if (rename(new_dir, db_dir) < 0)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not rename tde directory \"%s\" to \"%s\": %m",
					   new_dir, db_dir));

	fsync_fname(data_dir, true);

	END_CRIT_SECTION();

	/* If it fails, it gets removed on the next start or rotation */
	if (!rmtree(old_dir, true))
		ereport(WARNING,
				errmsg("could not remove tde directory \"%s\"", old_dir));
}

void
pg_tde_delete_principal_key_redo(Oid dbOid)
{
	char		pkey_path[MAXPGPATH];

	pg_tde_set_pkey_file_path(dbOid, pkey_path);

	LWLockAcquire(tde_lwlock_enc_keys(), LW_EXCLUSIVE);
	durable_unlink(pkey_path, WARNING);
	LWLockRelease(tde_lwlock_enc_keys());
}

/*
 * Deletes the principal key for the database. Errors out if there are still
 * encrypted relations in the database.
 */
void
pg_tde_delete_principal_key(Oid dbOid)
{
	char		pkey_path[MAXPGPATH];

	Assert(LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_EXCLUSIVE));

	if (pg_tde_count_encryption_keys(dbOid, InvalidOid) != 0)
		ereport(ERROR,
				errcode(ERRCODE_OBJECT_IN_USE),
				errmsg("cannot delete principal key of database %u", dbOid),
				errdetail("There are encrypted relations in the database."));

	pg_tde_set_pkey_file_path(dbOid, pkey_path);

	XLogBeginInsert();
	XLogRegisterData((char *) &dbOid, sizeof(Oid));
	XLogInsert(RM_TDERMGR_ID, XLOG_TDE_DELETE_PRINCIPAL_KEY);

	durable_unlink(pkey_path, ERROR);
}

#endif							/* !FRONTEND */

void
pg_tde_sign_principal_key_info(Oid dbOid, TDESignedPrincipalKeyInfo *signed_key_info, const TDEPrincipalKey *principal_key)
{
	signed_key_info->data.databaseId = dbOid;	/* Legacy field */
	signed_key_info->data.keyringId = principal_key->keyInfo.keyringId;
	signed_key_info->data.creationTime = principal_key->keyInfo.creationTime;
	memcpy(signed_key_info->data.name, principal_key->keyInfo.name, sizeof(signed_key_info->data.name));


	if (!RAND_bytes(signed_key_info->sign_iv, MAP_ENTRY_IV_SIZE))
		ereport(ERROR,
				errcode(ERRCODE_INTERNAL_ERROR),
				errmsg("could not generate iv for key map: %s", ERR_error_string(ERR_get_error(), NULL)));

	AesGcmEncrypt(principal_key->keyData, principal_key->keyLength,
				  signed_key_info->sign_iv, MAP_ENTRY_IV_SIZE,
				  (unsigned char *) &signed_key_info->data, sizeof(signed_key_info->data),
				  (unsigned char *) "", 0,
				  (unsigned char *) "",
				  signed_key_info->aead_tag, MAP_ENTRY_AEAD_TAG_SIZE);
}

static void
pg_tde_initialize_key_entry(TDESmgrKeyEntry *key_entry, const TDEPrincipalKey *principal_key, const RelFileLocator *rlocator, const InternalKey *rel_key_data)
{
	TDESmgrKeyAAD aad;

	key_entry->file_version = PG_TDE_SMGR_FILE_MAGIC;
	memcpy(key_entry->key_base_iv, rel_key_data->base_iv, INTERNAL_KEY_IV_LEN);

	Assert(rel_key_data->key_len == 16 || rel_key_data->key_len == 32);
	key_entry->cipher = rel_key_data->key_len == 32 ? CIPHER_AES_256 : CIPHER_AES_128;	/* We support only those
																						 * for now */

	aad.cipher = key_entry->cipher;
	aad.spcOid = rlocator->spcOid;
	aad.relNumber = rlocator->relNumber;

	if (!RAND_bytes(key_entry->entry_iv, MAP_ENTRY_IV_SIZE))
		ereport(ERROR,
				errcode(ERRCODE_INTERNAL_ERROR),
				errmsg("could not generate iv for key map: %s", ERR_error_string(ERR_get_error(), NULL)));

	AesGcmEncrypt(principal_key->keyData, principal_key->keyLength,
				  key_entry->entry_iv, MAP_ENTRY_IV_SIZE,
				  (unsigned char *) &aad, sizeof(TDESmgrKeyAAD),
				  rel_key_data->key, rel_key_data->key_len,
				  key_entry->encrypted_key_data,
				  key_entry->aead_tag, MAP_ENTRY_AEAD_TAG_SIZE);
}

/*
 * Reads a relation key file. Fails if the file can't be read or is corrupted.
 */
static void
pg_tde_read_key_file(const char *file_path, TDESmgrKeyEntry *key_entry)
{
	int			fd;
	off_t		bytes_read;

	fd = OpenTransientFile(file_path, O_RDONLY | PG_BINARY);

	if (fd < 0)
	{
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not open tde file \"%s\": %m", file_path));
	}

	bytes_read = pg_pread(fd, key_entry, sizeof(TDESmgrKeyEntry), 0);
	if (bytes_read < 0)
	{
		int			save_errno = errno;

		/* not to leak on frontend */
		CloseTransientFile(fd);
		errno = save_errno;
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not read tde file \"%s\": %m", file_path));
	}
	CloseTransientFile(fd);

	if (bytes_read != sizeof(TDESmgrKeyEntry))
	{
		ereport(ERROR,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("could not read tde file \"%s\": read %zd of %zu",
					   file_path, (ssize_t) bytes_read, sizeof(TDESmgrKeyEntry)));
	}

	if (FILEMAGIC_TYPE(key_entry->file_version) != FILEMAGIC_TYPE(PG_TDE_SMGR_FILE_MAGIC))
	{
		ereport(ERROR,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("key file \"%s\" is corrupted or has wrong version 0x%08X", file_path, key_entry->file_version));
	}
}

/*
 * Reads the key file of the relation into key_entry. Returns false if the
 * relation has no key file.
 */
static bool
pg_tde_read_key_entry(const RelFileLocator *rlocator, TDESmgrKeyEntry *key_entry)
{
	char		file_path[MAXPGPATH];

	Assert(rlocator != NULL);
	Assert(LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_SHARED) || LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_EXCLUSIVE));

	pg_tde_set_key_file_path(*rlocator, file_path);

	if (access(file_path, F_OK) == -1)
	{
		if (errno == ENOENT)
			return false;

		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not access tde file \"%s\": %m", file_path));
	}

	pg_tde_read_key_file(file_path, key_entry);

	return true;
}

#ifndef FRONTEND

/*
 * Parses the name of a relation key file. Returns false if it isn't one.
 */
static bool
pg_tde_parse_key_file_name(const char *name, Oid *spcOid, RelFileNumber *relNumber)
{
	int			n = 0;

	return sscanf(name, PG_TDE_KEY_FILENAME "%n", spcOid, relNumber, &n) == 2 &&
		n != 0 && name[n] == '\0';
}

/*
 * Lists names of the relation key files of the database. If spcOid is
 * InvalidOid, files of all the tablespaces are listed, otherwise only the
 * ones of the given tablespace. The caller is responsible for freeing the list
 * with list_free_deep().
 */
static List *
pg_tde_list_key_files(Oid dbOid, Oid spcOid)
{
	char		db_dir[MAXPGPATH];
	DIR		   *dir;
	struct dirent *de;
	List	   *files = NIL;

	pg_tde_set_db_dir_path(dbOid, "", db_dir);

	dir = AllocateDir(db_dir);

	if (dir == NULL)
	{
		if (errno != ENOENT)
			ereport(ERROR,
					errcode_for_file_access(),
					errmsg("could not open directory \"%s\": %m", db_dir));

		return NIL;
	}

	while ((de = ReadDir(dir, db_dir)) != NULL)
	{
		Oid			file_spcOid;
		RelFileNumber file_relNumber;

		if (!pg_tde_parse_key_file_name(de->d_name, &file_spcOid, &file_relNumber))
			continue;

		if (spcOid != InvalidOid && file_spcOid != spcOid)
			continue;

		files = lappend(files, pstrdup(de->d_name));
	}

	FreeDir(dir);

	return files;
}

/*
 * Counts number of encryption keys of the database.
 *
 * Does not check if files are valid.
 */
int
pg_tde_count_encryption_keys(Oid dbOid, Oid spcOid)
{
	List	   *files;
	int			count;

	Assert(LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_SHARED) || LWLockHeldByMeInMode(tde_lwlock_enc_keys(), LW_EXCLUSIVE));

	files = pg_tde_list_key_files(dbOid, spcOid);
	count = list_length(files);

	list_free_deep(files);

	return count;
}

#endif							/* !FRONTEND */

bool
pg_tde_verify_principal_key_info(TDESignedPrincipalKeyInfo *signed_key_info, const KeyData *principal_key_data)
{
	return AesGcmDecrypt(principal_key_data->data, principal_key_data->len,
						 signed_key_info->sign_iv, MAP_ENTRY_IV_SIZE,
						 (unsigned char *) &signed_key_info->data, sizeof(signed_key_info->data),
						 (unsigned char *) "", 0,
						 (unsigned char *) "",
						 signed_key_info->aead_tag, MAP_ENTRY_AEAD_TAG_SIZE);
}

static InternalKey *
tde_decrypt_rel_key(const TDEPrincipalKey *principal_key, TDESmgrKeyEntry *key_entry,
					const RelFileLocator *rlocator)
{
	InternalKey *key = palloc_object(InternalKey);
	uint32		key_len = pg_tde_cipher_key_length(key_entry->cipher);
	TDESmgrKeyAAD aad;

	Assert(principal_key);

	aad.cipher = key_entry->cipher;
	aad.spcOid = rlocator->spcOid;
	aad.relNumber = rlocator->relNumber;

	if (!AesGcmDecrypt(principal_key->keyData, principal_key->keyLength,
					   key_entry->entry_iv, MAP_ENTRY_IV_SIZE,
					   (unsigned char *) &aad, sizeof(TDESmgrKeyAAD),
					   key_entry->encrypted_key_data, key_len,
					   key->key,
					   key_entry->aead_tag, MAP_ENTRY_AEAD_TAG_SIZE))
		ereport(ERROR,
				errmsg("Failed to decrypt key, incorrect principal key or corrupted key file"));

	memcpy(key->base_iv, key_entry->key_base_iv, INTERNAL_KEY_IV_LEN);
	key->key_len = key_len;

	return key;
}

/*
 * Reads one fixed size entry of a key file.
 *
 * Returns true if a complete entry was read, false at the end of the file.
 * Read errors are always reported as ERROR. An incomplete entry at the end
 * of the file, which can be the result of a failed write, is reported with
 * partial_elevel and treated as end of file if that returns.
 */
bool
pg_tde_read_key_file_entry(int fd, void *entry, size_t entry_size, off_t *offset,
						   const char *path, int partial_elevel)
{
	size_t		bytes_read = 0;

	Assert(entry);
	Assert(offset);

	while (bytes_read < entry_size)
	{
		ssize_t		rc;

		rc = pg_pread(fd, (char *) entry + bytes_read, entry_size - bytes_read,
					  *offset + bytes_read);

		if (rc < 0)
			ereport(ERROR,
					errcode_for_file_access(),
					errmsg("could not read key file \"%s\": %m", path));

		if (rc == 0)
			break;

		bytes_read += rc;
	}

	if (bytes_read == 0)
		return false;

	if (bytes_read != entry_size)
	{
		ereport(partial_elevel,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("key file \"%s\" has an incomplete entry at offset %lld",
					   path, (long long) *offset),
				errdetail("Read %zu of %zu bytes.", bytes_read, entry_size));
		return false;
	}

	*offset += bytes_read;

	return true;
}

/*
 * Get the principal key from the key file. The caller must hold
 * a LW_SHARED or higher lock on files before calling this function.
 */
TDESignedPrincipalKeyInfo *
pg_tde_get_principal_key_info(Oid dbOid)
{
	char		pkey_path[MAXPGPATH];

	pg_tde_set_pkey_file_path(dbOid, pkey_path);

	return pg_tde_read_principal_key_file(pkey_path);
}

/*
 * Reads the principal key file. Returns NULL if there is no such file.
 */
static TDESignedPrincipalKeyInfo *
pg_tde_read_principal_key_file(const char *pkey_path)
{
	int			fd;
	TDESignedPrincipalKeyInfo *signed_key_info;
	off_t		bytes_read;
	TDEFileHeader fheader;

	fd = OpenTransientFile(pkey_path, O_RDONLY | PG_BINARY);

	/* The file does not exist. */
	if (fd < 0)
	{
		if (errno == ENOENT)
			return NULL;

		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not open tde file \"%s\": %m", pkey_path));
	}

	bytes_read = pg_pread(fd, &fheader, sizeof(TDEFileHeader), 0);
	if (bytes_read < 0)
	{
		int			save_errno = errno;

		/* not to leak on frontend */
		CloseTransientFile(fd);
		errno = save_errno;
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not read tde file \"%s\": %m", pkey_path));
	}
	CloseTransientFile(fd);

	if (bytes_read == 0)
		return NULL;

	if (bytes_read != sizeof(TDEFileHeader))
	{
		ereport(ERROR,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("could not read tde file \"%s\": read %zd of %zu",
					   pkey_path, (ssize_t) bytes_read, sizeof(TDEFileHeader)));
	}

	if (FILEMAGIC_TYPE(fheader.file_version) != FILEMAGIC_TYPE(PG_TDE_SMGR_FILE_MAGIC))
	{
		ereport(ERROR,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("principal key file \"%s\" is corrupted or has wrong version 0x%08X", pkey_path, fheader.file_version));
	}

	signed_key_info = palloc_object(TDESignedPrincipalKeyInfo);
	*signed_key_info = fheader.signed_key_info;

	return signed_key_info;
}

/*
 * Figures out whether a relation is encrypted or not, but without trying to
 * decrypt the key if it is.
 */
bool
pg_tde_has_smgr_key(RelFileLocator rel)
{
	bool		result;
	char		file_path[MAXPGPATH];

	Assert(rel.relNumber != InvalidRelFileNumber);

	pg_tde_set_key_file_path(rel, file_path);

	LWLockAcquire(tde_lwlock_enc_keys(), LW_SHARED);

	if (access(file_path, F_OK) == 0)
		result = true;
	else if (errno == ENOENT)
		result = false;
	else
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not access tde file \"%s\": %m", file_path));

	LWLockRelease(tde_lwlock_enc_keys());
	return result;
}

/*
 * Reads the key file of the relation and decrypts the key.
 */
InternalKey *
pg_tde_get_smgr_key(RelFileLocator rel)
{
	TDESmgrKeyEntry key_entry;
	TDEPrincipalKey *principal_key;
	LWLock	   *lock_pk = tde_lwlock_enc_keys();
	InternalKey *rel_key;

	Assert(rel.relNumber != InvalidRelFileNumber);

	LWLockAcquire(lock_pk, LW_SHARED);

	/* Don't bother with the principal key if the relation has no key */
	if (!pg_tde_read_key_entry(&rel, &key_entry))
	{
		LWLockRelease(lock_pk);
		return NULL;
	}

	principal_key = GetPrincipalKey(rel.dbOid, LW_SHARED);

#ifndef FRONTEND

	/*
	 * On a cache miss, GetPrincipalKey() releases the lock and takes it again
	 * in the exclusive mode. Another process could have rotated the principal
	 * key or dropped the relation in between, so read the internal key again.
	 * From here on, the lock is held until the key is decrypted.
	 */
	if (LWLockHeldByMeInMode(lock_pk, LW_EXCLUSIVE) &&
		!pg_tde_read_key_entry(&rel, &key_entry))
	{
		/* The relation was dropped while we didn't hold the lock */
		LWLockRelease(lock_pk);
		return NULL;
	}
#endif

	if (principal_key == NULL)
		ereport(ERROR,
				errmsg("principal key not configured"),
				errhint("Use pg_tde_set_key_using_database_key_provider() or pg_tde_set_key_using_global_key_provider() to configure one."));
	rel_key = tde_decrypt_rel_key(principal_key, &key_entry, &rel);

	/* principal_key may point to the cache, which needs the lock held */
	if (principal_key->keyLength != rel_key->key_len)
	{
		ereport(LOG,
				errmsg("length \"%u\" of principal key \"%s\" does not match the length \"%d\" of the internal key", principal_key->keyLength, principal_key->keyInfo.name, rel_key->key_len),
				errhint("Create a new principal key and set it instead of the current one."));
	}

	LWLockRelease(lock_pk);

#ifdef FRONTEND
	/* There is no principal key cache in the frontend. */
	pfree(principal_key);
#endif

	return rel_key;
}

#ifndef FRONTEND

/*****************************************
 * Functions for migrating old smgr keys into a new format file.
 *****************************************/

/*
 * Old format map file, which holds all the keys of a database. The old
 * versions print the OID as a signed number.
 */
#define PG_TDE_MAP_FILENAME			"%d_keys"

/* Entry types of the old map files */
enum
{
	MAP_ENTRY_TYPE_EMPTY = 0,
	MAP_ENTRY_TYPE_KEY = 1,
};

/*
 * Reads the next key of an old format map file and decrypts it. Returns
 * false at the end of the file.
 */
typedef bool (*MapFromDiskEntry) (int fd, off_t *offset, const char *path,
								  const TDEPrincipalKey *principal_key,
								  RelFileLocator *rlocator, InternalKey *key);

/* Old entries use literal sizes, as the current macros may change */
typedef struct TDEMapEntryV3
{
	Oid			spcOid;			/* Part of AAD */
	RelFileNumber relNumber;	/* Part of AAD */
	uint32		type;			/* Part of AAD */
	uint32		_unused1;		/* Part of AAD */

	uint8		encrypted_key_data[16];
	uint8		key_base_iv[16];

	uint32		_unused2;		/* Will be 1 in existing files entries. */
	uint32		_unused3;
	uint64		_unused4;		/* Will be 0 in existing files entries. */

	/* IV and tag used when encrypting the key itself */
	unsigned char entry_iv[16];
	unsigned char aead_tag[16];
} TDEMapEntryV3;

typedef struct TDEMapEntryV4
{
	uint32		cipher;
	Oid			spcOid;
	RelFileNumber relNumber;
	uint32		type;
	unsigned char entry_iv[16];
	unsigned char aead_tag[16];
	uint8		key_base_iv[16];
	uint8		encrypted_key_data[32];
} TDEMapEntryV4;

static bool map_from_disk_entry_v3(int fd, off_t *offset, const char *path, const TDEPrincipalKey *principal_key, RelFileLocator *rlocator, InternalKey *key);
static bool map_from_disk_entry_v4(int fd, off_t *offset, const char *path, const TDEPrincipalKey *principal_key, RelFileLocator *rlocator, InternalKey *key);
static void pg_tde_migrate_build_key_dir(Oid dbOid);
static void pg_tde_migrate_switch_key_dir(Oid dbOid);
static void pg_tde_migrate_error_callback(void *arg);

static bool
map_from_disk_entry_v3(int fd, off_t *offset, const char *path,
					   const TDEPrincipalKey *principal_key,
					   RelFileLocator *rlocator, InternalKey *key)
{
	TDEMapEntryV3 entry;

	do
	{
		if (!pg_tde_read_key_file_entry(fd, &entry, sizeof(TDEMapEntryV3), offset, path, LOG))
			return false;
	} while (entry.type == MAP_ENTRY_TYPE_EMPTY);

	key->key_len = sizeof(entry.encrypted_key_data);
	memcpy(key->base_iv, entry.key_base_iv, sizeof(entry.key_base_iv));

	if (!AesGcmDecrypt(principal_key->keyData, principal_key->keyLength,
					   entry.entry_iv, sizeof(entry.entry_iv),
					   (unsigned char *) &entry, offsetof(TDEMapEntryV3, encrypted_key_data),
					   entry.encrypted_key_data, key->key_len,
					   key->key,
					   entry.aead_tag, sizeof(entry.aead_tag)))
		ereport(ERROR,
				errmsg("failed to decrypt key, incorrect principal key or corrupted key file"));

	rlocator->spcOid = entry.spcOid;
	rlocator->relNumber = entry.relNumber;

	return true;
}

static bool
map_from_disk_entry_v4(int fd, off_t *offset, const char *path,
					   const TDEPrincipalKey *principal_key,
					   RelFileLocator *rlocator, InternalKey *key)
{
	TDEMapEntryV4 entry;

	do
	{
		if (!pg_tde_read_key_file_entry(fd, &entry, sizeof(TDEMapEntryV4), offset, path, LOG))
			return false;
	} while (entry.type == MAP_ENTRY_TYPE_EMPTY);

	key->key_len = pg_tde_cipher_key_length(entry.cipher);
	memcpy(key->base_iv, entry.key_base_iv, sizeof(entry.key_base_iv));

	if (!AesGcmDecrypt(principal_key->keyData, principal_key->keyLength,
					   entry.entry_iv, sizeof(entry.entry_iv),
					   (unsigned char *) &entry, offsetof(TDEMapEntryV4, entry_iv),
					   entry.encrypted_key_data, key->key_len,
					   key->key,
					   entry.aead_tag, sizeof(entry.aead_tag)))
		ereport(ERROR,
				errmsg("failed to decrypt key, incorrect principal key or corrupted key file"));

	rlocator->spcOid = entry.spcOid;
	rlocator->relNumber = entry.relNumber;

	return true;
}

/*
 * Writes the keys of the old map file of the database into <dbOid>.migrate.
 */
static void
pg_tde_migrate_build_key_dir(Oid dbOid)
{
	char		map_path[MAXPGPATH];
	char		db_dir[MAXPGPATH];
	char		new_dir[MAXPGPATH];
	char		path[MAXPGPATH];
	int			fd;
	ssize_t		bytes_read;
	off_t		offset;
	TDEFileHeader fheader;
	MapFromDiskEntry read_entry;
	TDEPrincipalKey *principal_key;
	RelFileLocator rlocator = {.dbOid = dbOid};
	InternalKey key;

	snprintf(map_path, MAXPGPATH, "%s/" PG_TDE_MAP_FILENAME,
			 pg_tde_get_data_dir(), (int) dbOid);
	pg_tde_set_db_dir_path(dbOid, "", db_dir);
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_MIGRATE_SUFFIX, new_dir);

	/* leftover of a failed or interrupted migration */
	pg_tde_remove_dir_if_exists(new_dir);

	fd = OpenTransientFile(map_path, O_RDONLY | PG_BINARY);
	if (fd < 0)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not open tde file \"%s\": %m", map_path));

	bytes_read = pg_pread(fd, &fheader, sizeof(TDEFileHeader), 0);
	if (bytes_read < 0)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not read tde file \"%s\": %m", map_path));

	/* empty file, nothing to build */
	if (bytes_read == 0)
	{
		CloseTransientFile(fd);
		return;
	}

	if (bytes_read != sizeof(TDEFileHeader))
		ereport(ERROR,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("could not read tde file \"%s\": read %zd of %zu",
					   map_path, bytes_read, sizeof(TDEFileHeader)));

	if (FILEMAGIC_TYPE(fheader.file_version) != FILEMAGIC_TYPE(PG_TDE_SMGR_FILE_MAGIC))
		ereport(ERROR,
				errcode(ERRCODE_DATA_CORRUPTED),
				errmsg("key file \"%s\" is corrupted or has wrong version 0x%08X", map_path, fheader.file_version));

	switch (FILEMAGIC_VERSION(fheader.file_version))
	{
		case 3:
			read_entry = map_from_disk_entry_v3;
			break;
		case 4:
			read_entry = map_from_disk_entry_v4;
			break;
		default:
			ereport(ERROR,
					errcode(ERRCODE_DATA_CORRUPTED),
					errmsg("key file \"%s\" has unsupported version %d",
						   map_path, FILEMAGIC_VERSION(fheader.file_version)));
	}

	/* an earlier migration stopped after the rename, only the removal is left */
	if (access(db_dir, F_OK) == 0)
	{
		CloseTransientFile(fd);
		return;
	}

	principal_key = pg_tde_load_principal_key(&fheader.signed_key_info);

	if (MakePGDirectory(new_dir) < 0)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not create tde directory \"%s\": %m", new_dir));

	fheader.file_version = PG_TDE_SMGR_FILE_MAGIC;
	pg_tde_sign_principal_key_info(dbOid, &fheader.signed_key_info, principal_key);
	snprintf(path, MAXPGPATH, "%s/" PG_TDE_PRINCIPAL_KEY_FILE, new_dir);
	pg_tde_write_file(path, &fheader, sizeof(TDEFileHeader));

	offset = sizeof(TDEFileHeader);
	while (read_entry(fd, &offset, map_path, principal_key, &rlocator, &key))
	{
		TDESmgrKeyEntry key_entry = {0};

		pg_tde_initialize_key_entry(&key_entry, principal_key, &rlocator, &key);
		snprintf(path, MAXPGPATH, "%s/" PG_TDE_KEY_FILENAME,
				 new_dir, rlocator.spcOid, rlocator.relNumber);
		pg_tde_write_file(path, &key_entry, sizeof(TDESmgrKeyEntry));
	}

	fsync_fname(new_dir, true);

	CloseTransientFile(fd);
	pfree(principal_key);
}

/*
 * Replaces the old map file of the database with the directory built by
 * pg_tde_migrate_build_key_dir().
 */
static void
pg_tde_migrate_switch_key_dir(Oid dbOid)
{
	char		map_path[MAXPGPATH];
	char		db_dir[MAXPGPATH];
	char		new_dir[MAXPGPATH];

	snprintf(map_path, MAXPGPATH, "%s/" PG_TDE_MAP_FILENAME,
			 pg_tde_get_data_dir(), (int) dbOid);
	pg_tde_set_db_dir_path(dbOid, "", db_dir);
	pg_tde_set_db_dir_path(dbOid, PG_TDE_DB_DIR_MIGRATE_SUFFIX, new_dir);

	if (rename(new_dir, db_dir) == 0)
		fsync_fname(pg_tde_get_data_dir(), true);
	else if (errno != ENOENT)
		ereport(ERROR,
				errcode_for_file_access(),
				errmsg("could not rename tde directory \"%s\" to \"%s\": %m",
					   new_dir, db_dir));

	durable_unlink(map_path, ERROR);
}

static void
pg_tde_migrate_error_callback(void *arg)
{
	errcontext("while migrating key file \"%s/" PG_TDE_MAP_FILENAME "\"",
			   pg_tde_get_data_dir(), (int) *(Oid *) arg);
}

/*
 * Converts the old format map files <dbOid>_keys into key directories.
 *
 * Called on server start, when no other process uses the keys yet, hence no
 * lock.
 */
void
pg_tde_migrate_smgr_keys_file(void)
{
	const char *data_dir = pg_tde_get_data_dir();
	DIR		   *dir;
	struct dirent *de;
	List	   *db_oids = NIL;
	Oid			cur_db_oid = InvalidOid;
	ErrorContextCallback errcallback;

	dir = AllocateDir(data_dir);
	if (dir == NULL)
	{
		if (errno != ENOENT)
			ereport(ERROR,
					errcode_for_file_access(),
					errmsg("could not open directory \"%s\": %m", data_dir));

		return;
	}

	while ((de = ReadDir(dir, data_dir)) != NULL)
	{
		int			oid;
		char		name[MAXPGPATH];

		if (sscanf(de->d_name, "%d", &oid) != 1)
			continue;

		/* round trip, as sscanf() also accepts "05", "+5" and " 5" */
		snprintf(name, MAXPGPATH, PG_TDE_MAP_FILENAME, oid);
		if (strcmp(de->d_name, name) == 0)
			db_oids = lappend_oid(db_oids, (Oid) oid);
	}

	FreeDir(dir);

	/* same order on every machine */
	list_sort(db_oids, list_oid_cmp);

	errcallback.callback = pg_tde_migrate_error_callback;
	errcallback.arg = &cur_db_oid;
	errcallback.previous = error_context_stack;
	error_context_stack = &errcallback;

	/*
	 * Build all the directories before switching any. Thus a failed migration
	 * leaves every old relation key file in place.
	 */
	foreach_oid(dbOid, db_oids)
	{
		cur_db_oid = dbOid;
		pg_tde_migrate_build_key_dir(dbOid);
	}

	foreach_oid(dbOid, db_oids)
	{
		cur_db_oid = dbOid;
		pg_tde_migrate_switch_key_dir(dbOid);
	}

	error_context_stack = errcallback.previous;

	list_free(db_oids);
}

#endif							/* !FRONTEND */
