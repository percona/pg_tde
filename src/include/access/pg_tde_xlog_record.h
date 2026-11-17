/*
 * Record-level WAL encryption: pg_tde's PerconaXLogRecordCrypt implementation.
 */
#ifndef PG_TDE_XLOG_RECORD_H
#define PG_TDE_XLOG_RECORD_H

#include "access/pg_tde_xlog_keys.h"
#include "access/xlogrecord.h"

/* cipher byte of the record prefix, appended only */
#define TDE_WAL_CIPHER_AES_128_CTR	1
#define TDE_WAL_CIPHER_AES_256_CTR	2

/* prefix: cipher (1) | key id (4) | iv (12) */
#define TDE_WAL_RECORD_PREFIX_LEN	(1 + sizeof(uint32) + TDE_WAL_RECORD_IV_LEN)

/*
 * Records with a body up to this size are encrypted before the WAL insertion
 * lock is taken, larger ones while holding it. Every record built from
 * registered buffers alone fits, with 64 kB of main data. Build with 0 to
 * encrypt everything with the lock held.
 */
#ifndef TDE_WAL_RECORD_BUFFER_SIZE
#define TDE_WAL_RECORD_BUFFER_SIZE	((XLR_MAX_BLOCK_ID + 1) * BLCKSZ + 64 * 1024)
#endif

extern void pg_tde_free_wal_record_key_cache(void);

#ifndef FRONTEND
extern void TDEXLogRecordCryptRegister(void);	/* from _PG_init */
#else
#include "access/percona_xlog_crypt.h"

extern const PerconaXLogRecordCrypt tde_record_crypt_fe;

/*
 * For tools after pg_tde_fe_init. Inline so that only tools linking the
 * frontend xlogreader copy pull in SetPerconaXLogRecordCrypt.
 */
static inline void
TDEXLogRecordCryptInit(void)
{
	SetPerconaXLogRecordCrypt(&tde_record_crypt_fe);
}
#endif

#endif							/* PG_TDE_XLOG_RECORD_H */
