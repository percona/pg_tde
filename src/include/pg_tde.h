#ifndef PG_TDE_H
#define PG_TDE_H

#ifdef WIN32
#include <windows.h>
/*
 * Windows has no mlock(); VirtualLock pins pages in the process working
 * set, which matches the intent (keep keys out of the swap file).
 * VirtualLock returns nonzero on success, so translate to 0/-1.
 */
#define mlock(addr, len) (VirtualLock((addr), (len)) ? 0 : -1)
#else
#include <sys/mman.h>
#endif

#define PG_TDE_NAME "pg_tde"
#define PG_TDE_VERSION "2.3.0"
#define PG_TDE_VERSION_STRING PG_TDE_NAME " " PG_TDE_VERSION

#define PG_TDE_DATA_DIR	"pg_tde"
#define PG_TDE_WAL_KEY_FILE_NAME "wal_keys"

#define TDE_TRANCHE_NAME "pg_tde_tranche"

/*
 * Only numeric version (the most left byte) should be changed when updating
 * file format. Otherwise, it will break the migration process.
 */
#define PG_TDE_WAL_KEY_FILE_MAGIC 0x034B4557	/* version ID value = WEK 03 */
#define PG_TDE_SMGR_FILE_MAGIC		  0x04454454	/* version ID value = TDE
													 * 04 */

#define FILEMAGIC_VERSION(FM) ((FM & 0xF000000) >> 24)
#define FILEMAGIC_TYPE(FM) ((FM & 0x0FFFFFF))

typedef enum
{
	TDE_LWLOCK_ENC_KEY,
	TDE_LWLOCK_PI_FILES,

	/* Must be the last entry in the enum */
	TDE_LWLOCK_COUNT
}			TDELockTypes;

typedef struct XLogExtensionInstall
{
	Oid			database_id;
} XLogExtensionInstall;

extern void extension_install_redo(XLogExtensionInstall *xlrec);

#endif							/* PG_TDE_H */
