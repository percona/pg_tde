/*
 * Record-level WAL encryption through the server's XLogRecordCrypt hook.
 *
 * Every record body becomes: cipher (1) | key id (4) | iv (12) | AES-CTR
 * ciphertext. The write key is the newest RECORD_KEY entry of wal_keys,
 * published by the postmaster in shared memory and scheduled per process
 * in process_init, so encrypt never allocates. Readers resolve key ids
 * through a small process-local cache that falls back to the file.
 *
 * The IV is a random per-process base with a counter added to its low 8
 * bytes: divergent copies of a cluster draw their own bases, so no key
 * ever sees the same IV twice.
 */
#ifdef FRONTEND
#include "postgres_fe.h"
#else
#include "postgres.h"
#endif

#include "access/xlog_crypt.h"
#include "access/xlogrecord.h"

#include "access/pg_tde_xlog_keys.h"
#include "access/pg_tde_xlog_record.h"
#include "access/pg_tde_xlog_smgr.h"
#include "common/pg_tde_utils.h"
#include "encryption/enc_aes.h"

#ifdef FRONTEND
#include "pg_tde_fe.h"
#else
#include "pg_tde_guc.h"
#include "utils/memutils.h"
#endif

#define READ_CTX_CACHE_SIZE 8

typedef struct ReadKeyCtx
{
	bool		valid;
	uint32		id;
	AesCtrCtx  *ctx;
} ReadKeyCtx;

#ifndef FRONTEND
static AesCtrCtx *write_ctx = NULL;
static uint32 write_key_id = 0;
static uint8 write_cipher = 0;
static uint8 iv_base[TDE_WAL_RECORD_IV_LEN];
static uint64 iv_counter = 0;
#endif

static ReadKeyCtx read_ctxs[READ_CTX_CACHE_SIZE];
static int	read_ctx_next = 0;
static uint32 last_decrypted_key_id = 0;
static bool have_last = false;

static int
key_len_for_cipher(uint8 cipher)
{
	switch (cipher)
	{
		case TDE_WAL_CIPHER_AES_128_CTR:
			return 16;
		case TDE_WAL_CIPHER_AES_256_CTR:
			return 32;
		default:
			return 0;
	}
}

/*
 * Schedule rk and wipe it, also when scheduling fails. Contexts are cached
 * across calls, so they live in TopMemoryContext: decrypt runs in transient
 * contexts (logical decoding in a walsender, for one).
 */
static AesCtrCtx *
ctx_new_wipe_key(WalRecordKey *rk)
{
	AesCtrCtx  *ctx;

#ifndef FRONTEND
	MemoryContext oldcxt = MemoryContextSwitchTo(TopMemoryContext);

	PG_TRY();
	{
		ctx = AesCtrCtxNew(rk->key.key, rk->key.key_len);
	}
	PG_FINALLY();
	{
		MemoryContextSwitchTo(oldcxt);
		explicit_bzero(rk, sizeof(*rk));
	}
	PG_END_TRY();
#else
	ctx = AesCtrCtxNew(rk->key.key, rk->key.key_len);
	explicit_bzero(rk, sizeof(*rk));
#endif
	return ctx;
}

void
pg_tde_free_wal_record_key_cache(void)
{
	for (int i = 0; i < READ_CTX_CACHE_SIZE; i++)
	{
		if (read_ctxs[i].valid)
			AesCtrCtxFree(read_ctxs[i].ctx);
		read_ctxs[i].valid = false;
		read_ctxs[i].ctx = NULL;
	}
	read_ctx_next = 0;
}

/*
 * Scheduled context for a key id: cache hit, or the file.
 */
static AesCtrCtx *
lookup_read_ctx(uint32 id, uint8 cipher)
{
	WalRecordKey rk;
	ReadKeyCtx *slot;

	for (int i = 0; i < READ_CTX_CACHE_SIZE; i++)
		if (read_ctxs[i].valid && read_ctxs[i].id == id)
			return read_ctxs[i].ctx;

	if (!pg_tde_find_wal_record_key(id, &rk))
		ereport(ERROR,
				errmsg("WAL record uses WAL key %08x which is not in \"%s\"",
					   id, get_wal_key_file_path()),
				errhint("The WAL was written by a server whose WAL keys this server does not have."));

	if (key_len_for_cipher(cipher) != (int) rk.key.key_len)
	{
		uint32		key_len = rk.key.key_len;

		explicit_bzero(&rk, sizeof(rk));
		ereport(ERROR,
				errmsg("WAL key %08x has a %u byte key but the record says cipher %u",
					   id, key_len, cipher));
	}

	slot = &read_ctxs[read_ctx_next];
	read_ctx_next = (read_ctx_next + 1) % READ_CTX_CACHE_SIZE;
	if (slot->valid)
	{
		slot->valid = false;
		AesCtrCtxFree(slot->ctx);
		slot->ctx = NULL;
	}

	slot->ctx = ctx_new_wipe_key(&rk);

	slot->id = id;
	slot->valid = true;
	return slot->ctx;
}

#ifndef FRONTEND
static uint8
cipher_for_key_len(int key_len)
{
	return key_len == 32 ? TDE_WAL_CIPHER_AES_256_CTR : TDE_WAL_CIPHER_AES_128_CTR;
}

static void
next_iv(unsigned char *iv16)
{
	uint64		tail;

	iv_counter++;
	memcpy(iv16, iv_base, TDE_WAL_RECORD_IV_LEN);
	memcpy(&tail, iv16 + 4, sizeof(tail));
	tail += iv_counter;
	memcpy(iv16 + 4, &tail, sizeof(tail));
	/* low 32 bits are the CTR block counter, starting at 0 */
	memset(iv16 + TDE_WAL_RECORD_IV_LEN, 0, 4);
}

static void
tde_record_process_init(void)
{
	WalRecordKey rk;

	/* a repeated call (crash restart, fork) re-schedules from scratch */
	if (write_ctx != NULL)
	{
		AesCtrCtxFree(write_ctx);
		write_ctx = NULL;
	}
	pg_tde_free_wal_record_key_cache();

	if (TDEXLogGetWriteKey(&rk))
	{
		write_key_id = rk.id;
		write_cipher = cipher_for_key_len(rk.key.key_len);
		write_ctx = ctx_new_wipe_key(&rk);
	}

	if (!pg_strong_random(iv_base, sizeof(iv_base)))
		elog(FATAL, "could not generate a WAL record IV base");
	iv_counter = 0;
}

static bool
tde_record_wants_encryption(RmgrId rmid, uint8 info)
{
	if (!EncryptXLog)
		return false;
	if (write_ctx == NULL)
		elog(PANIC, "pg_tde.wal_encrypt is on but no WAL key is loaded in this process");
	return true;
}

static size_t
tde_record_encrypt(const XLogRecord *hdr, const char *body, size_t len, char *out)
{
	unsigned char iv16[16];

	next_iv(iv16);

	out[0] = (char) write_cipher;
	memcpy(out + 1, &write_key_id, sizeof(uint32));
	memcpy(out + 1 + sizeof(uint32), iv16, TDE_WAL_RECORD_IV_LEN);

	AesCtrCrypt(write_ctx, iv16, (const unsigned char *) body,
				(unsigned char *) out + TDE_WAL_RECORD_PREFIX_LEN, len);

	return TDE_WAL_RECORD_PREFIX_LEN + len;
}
#endif							/* !FRONTEND */

static bool
tde_record_decrypt(const XLogRecord *hdr, const char *body, size_t len, char *out, size_t *plain_len)
{
	uint8		cipher;
	uint32		id;
	unsigned char iv16[16];
	AesCtrCtx  *ctx;
	size_t		clen;

	if (len < TDE_WAL_RECORD_PREFIX_LEN)
		return false;

	cipher = (uint8) body[0];
	if (key_len_for_cipher(cipher) == 0)
		ereport(ERROR,
				errmsg("WAL record uses unsupported cipher %u", cipher),
				errhint("Upgrade pg_tde."));
	memcpy(&id, body + 1, sizeof(uint32));
	memcpy(iv16, body + 1 + sizeof(uint32), TDE_WAL_RECORD_IV_LEN);
	memset(iv16 + TDE_WAL_RECORD_IV_LEN, 0, 4);

	ctx = lookup_read_ctx(id, cipher);
	clen = len - TDE_WAL_RECORD_PREFIX_LEN;

	/*
	 * In place (multi-page records) the ciphertext sits after the prefix,
	 * a partial overlap OpenSSL rejects: move it down first, then run the
	 * cipher in place. Otherwise decrypt straight into out.
	 */
	if (out == body)
	{
		memmove(out, body + TDE_WAL_RECORD_PREFIX_LEN, clen);
		AesCtrCrypt(ctx, iv16, (const unsigned char *) out, (unsigned char *) out, clen);
	}
	else
		AesCtrCrypt(ctx, iv16, (const unsigned char *) body + TDE_WAL_RECORD_PREFIX_LEN,
					(unsigned char *) out, clen);

	last_decrypted_key_id = id;
	have_last = true;
	*plain_len = clen;
	return true;
}

static size_t
tde_record_describe_last(char *buf, size_t bufsz)
{
	int			n;

	if (bufsz == 0 || !have_last)
		return 0;
	n = snprintf(buf, bufsz, "key %08x", last_decrypted_key_id);
	if (n < 0)
		return 0;
	return Min((size_t) n, bufsz - 1);
}

#ifndef FRONTEND
static const XLogRecordCrypt tde_record_crypt = {
	.max_overhead = TDE_WAL_RECORD_MAX_OVERHEAD,
	.process_init = tde_record_process_init,
	.wants_encryption = tde_record_wants_encryption,
	.encrypt = tde_record_encrypt,
	.decrypt = tde_record_decrypt,
	.describe_last = tde_record_describe_last,
};

void
TDEXLogRecordCryptRegister(void)
{
	SetXLogRecordCrypt(&tde_record_crypt);
}
#else
static bool
tde_record_never_encrypts(RmgrId rmid, uint8 info)
{
	return false;
}

static size_t
tde_record_no_encrypt(const XLogRecord *hdr, const char *body, size_t len, char *out)
{
	pg_fatal("frontend tools do not encrypt WAL records");
	return 0;
}

const XLogRecordCrypt tde_record_crypt_fe = {
	.max_overhead = TDE_WAL_RECORD_MAX_OVERHEAD,
	.process_init = NULL,
	.wants_encryption = tde_record_never_encrypts,
	.encrypt = tde_record_no_encrypt,
	.decrypt = tde_record_decrypt,
	.describe_last = tde_record_describe_last,
};
#endif
