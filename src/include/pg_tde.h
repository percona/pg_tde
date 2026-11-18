#ifndef PG_TDE_H
#define PG_TDE_H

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
#define PG_TDE_WAL_KEY_FILE_MAGIC 0x024B4557	/* version ID value = WEK 02 */
#define PG_TDE_SMGR_FILE_MAGIC		  0x05454454	/* version ID value = TDE
													 * 05 */

#define FILEMAGIC_VERSION(FM) ((FM & 0xF000000) >> 24)
#define FILEMAGIC_TYPE(FM) ((FM & 0x0FFFFFF))

typedef enum
{
	TDE_LWLOCK_ENC_KEY,
	TDE_LWLOCK_PI_FILES,
	TDE_LWLOCK_WAL_KEYS,

	/* Must be the last entry in the enum */
	TDE_LWLOCK_COUNT
}			TDELockTypes;

typedef struct XLogExtensionInstall
{
	Oid			database_id;
} XLogExtensionInstall;

extern void extension_install_redo(XLogExtensionInstall *xlrec);

#if PG_VERSION_NUM < 170000

/* Backported from src/include/nodes/pg_list.h to support PostgreSQL 16 */
#define foreach_ptr(type, var, lst) foreach_internal(type, *, var, lst, lfirst)
#define foreach_int(var, lst)	foreach_internal(int, , var, lst, lfirst_int)
#define foreach_oid(var, lst)	foreach_internal(Oid, , var, lst, lfirst_oid)
#define foreach_xid(var, lst)	foreach_internal(TransactionId, , var, lst, lfirst_xid)

#define foreach_internal(type, pointer, var, lst, func) \
	for (type pointer var = 0, pointer var##__outerloop = (type pointer) 1; \
		 var##__outerloop; \
		 var##__outerloop = 0) \
		for (ForEachState var##__state = {(lst), 0}; \
			(var##__state.l != NIL && \
			 var##__state.i < var##__state.l->length && \
			(var = func(&var##__state.l->elements[var##__state.i]), true)); \
			var##__state.i++)

#endif

#endif							/* PG_TDE_H */
