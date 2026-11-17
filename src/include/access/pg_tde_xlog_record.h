/*
 * Record-level WAL encryption: pg_tde's XLogRecordCrypt implementation.
 */
#ifndef PG_TDE_XLOG_RECORD_H
#define PG_TDE_XLOG_RECORD_H

#include "access/pg_tde_xlog_keys.h"

/* cipher byte of the record prefix, appended only */
#define TDE_WAL_CIPHER_AES_128_CTR	1
#define TDE_WAL_CIPHER_AES_256_CTR	2

/* prefix: cipher (1) | key id (4) | iv (12) */
#define TDE_WAL_RECORD_IV_LEN		12
#define TDE_WAL_RECORD_PREFIX_LEN	(1 + sizeof(uint32) + TDE_WAL_RECORD_IV_LEN)
#define TDE_WAL_RECORD_MAX_OVERHEAD	TDE_WAL_RECORD_PREFIX_LEN

extern void pg_tde_free_wal_record_key_cache(void);

#ifndef FRONTEND
extern void TDEXLogRecordCryptRegister(void);	/* from _PG_init */
#else
#include "access/xlog_crypt.h"

extern const XLogRecordCrypt tde_record_crypt_fe;

/*
 * For tools after pg_tde_fe_init. Inline so that only tools linking the
 * frontend xlogreader copy pull in SetXLogRecordCrypt.
 */
static inline void
TDEXLogRecordCryptInit(void)
{
	SetXLogRecordCrypt(&tde_record_crypt_fe);
}
#endif

#endif							/* PG_TDE_XLOG_RECORD_H */
