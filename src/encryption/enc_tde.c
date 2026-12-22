#include "postgres.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <stdint.h>

#include <openssl/err.h>
#include <openssl/rand.h>

#include "encryption/enc_tde.h"

#ifdef FRONTEND
#include "pg_tde_fe.h"
#endif

#define AES_BLOCK_SIZE 		        16
#define NUM_AES_BLOCKS_IN_BATCH     200
#define DATA_BYTES_PER_AES_BATCH    (NUM_AES_BLOCKS_IN_BATCH * AES_BLOCK_SIZE)
#define TDE_BLOCK_IV_LEN            16

static const EVP_CIPHER *cipher_gcm_128 = NULL;
static const EVP_CIPHER *cipher_gcm_256 = NULL;
static const EVP_CIPHER *cipher_ctr_ecb_128 = NULL;
static const EVP_CIPHER *cipher_ctr_ecb_256 = NULL;
static EVP_CIPHER_CTX *ctx_cbc_128 = NULL;
static EVP_CIPHER_CTX *ctx_cbc_256 = NULL;

#ifdef ENCRYPTION_DEBUG
static void
iv_prefix_debug(const char *iv_prefix, char *out_hex)
{
	for (int i = 0; i < 16; ++i)
	{
		sprintf(out_hex + i * 2, "%02x", (int) *(iv_prefix + i));
	}
	out_hex[32] = 0;
}
#endif

uint32
pg_tde_cipher_key_length(CipherType cipher)
{
	switch (cipher)
	{
		case CIPHER_AES_128:
			return KEY_DATA_SIZE_128;
		case CIPHER_AES_256:
			return KEY_DATA_SIZE_256;

		default:
			elog(ERROR, "failed to get key size from the unknown cipher %d",
				 cipher);
	}
}

/*
 * Returns the cipher type corresponding to the given key length.
 * For now it works because we only support AES-128 and AES-256 keys.
 * TODO: We need store the cipher type along with the key length to properly determine the cipher in the future.
 */
CipherType
pg_tde_key_length_to_cipher(uint32 key_len)
{
	switch (key_len)
	{
		case KEY_DATA_SIZE_128:
			return CIPHER_AES_128;
		case KEY_DATA_SIZE_256:
			return CIPHER_AES_256;

		default:
			elog(ERROR, "failed to get cipher from the unsupported key length %u",
				 key_len);
	}
}

/*
 * Returns cipher name.
 */
const char *
pg_tde_cipher_name(CipherType cipher)
{
	switch (cipher)
	{
		case CIPHER_AES_128:
			return "aes_128";
		case CIPHER_AES_256:
			return "aes_256";

		default:
			elog(ERROR, "failed to get name of the unknown cipher %d",
				 cipher);
	}
}

void
pg_tde_generate_internal_key(InternalKey *int_key, int key_len)
{
	Assert(key_len == 16 || key_len == 32);

	/*
	 * key_len might be less then a size of the memory allocated for the key,
	 * so zero it just in case.
	 */
	memset(&int_key->key, 0, sizeof(int_key->key));

	if (!RAND_bytes(int_key->key, key_len))
		ereport(ERROR,
				errcode(ERRCODE_INTERNAL_ERROR),
				errmsg("could not generate internal key: %s",
					   ERR_error_string(ERR_get_error(), NULL)));
	if (!RAND_bytes(int_key->base_iv, INTERNAL_KEY_IV_LEN))
		ereport(ERROR,
				errcode(ERRCODE_INTERNAL_ERROR),
				errmsg("could not generate IV: %s",
					   ERR_error_string(ERR_get_error(), NULL)));

	int_key->key_len = key_len;
}

static EVP_CIPHER_CTX *
aes_cbc_init_ctx(const EVP_CIPHER *cipher, const char *name)
{
	EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();

	if (EVP_CipherInit_ex(ctx, cipher, NULL, NULL, NULL, 1) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherInit_ex of %s failed. OpenSSL error: %s",
					   name, ERR_error_string(ERR_get_error(), NULL)));

	EVP_CIPHER_CTX_set_padding(ctx, 0);

	return ctx;
}

void
tde_crypto_init(void)
{
	/* Make sure we do not try to initialize crypto twice */
	Assert(cipher_gcm_128 == NULL);

	OPENSSL_init_crypto(OPENSSL_INIT_ADD_ALL_CIPHERS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS, NULL);

	cipher_gcm_128 = EVP_aes_128_gcm();
	cipher_ctr_ecb_128 = EVP_aes_128_ecb();
	ctx_cbc_128 = aes_cbc_init_ctx(EVP_aes_128_cbc(), "AES-128-CBC");

	cipher_gcm_256 = EVP_aes_256_gcm();
	cipher_ctr_ecb_256 = EVP_aes_256_ecb();
	ctx_cbc_256 = aes_cbc_init_ctx(EVP_aes_256_cbc(), "AES-256-CBC");
}

/*
 * Implementation notes
 * =====================
 *
 * AES-CTR in a nutshell:
 * * Uses a counter, 0 for the first block, 1 for the next block, ...
 * * Encrypts the counter using AES-ECB
 * * XORs the data to the encrypted counter
 *
 * In our implementation, we want random access into any 16 byte part of the encrypted datafile.
 * This is doable with OpenSSL and directly using AES-CTR, by passing the offset in the correct format as IV.
 * Unfortunately this requires reinitializing the OpenSSL context for every seek, and that's a costly operation.
 * Initialization and then decryption of 8192 bytes takes just double the time of initialization and deecryption
 * of 16 bytes.
 *
 * To mitigate this, we reimplement AES-CTR using AES-ECB:
 * * We only initialize one ECB context per encryption key (e.g. table), and store this context
 * * When a new block is requested, we use this stored context to encrypt the position information
 * * And then XOR it with the data
 *
 * This is still not as fast as using 8k blocks, but already 2 orders of magnitude better than direct CTR with
 * 16 byte blocks.
 */

static void
aes_ecb_encrypt(EVP_CIPHER_CTX **ctxPtr, const unsigned char *key, int key_len, const unsigned char *in, int in_len, unsigned char *out)
{
	int			out_len;

	if (*ctxPtr == NULL)
	{
		const EVP_CIPHER *cipher;

		Assert(key_len == 16 || key_len == 32);
		cipher = key_len == 32 ? cipher_ctr_ecb_256 : cipher_ctr_ecb_128;
		Assert(cipher != NULL);

		*ctxPtr = EVP_CIPHER_CTX_new();

		if (EVP_CipherInit_ex(*ctxPtr, cipher, NULL, key, NULL, 1) == 0)
			ereport(ERROR,
					errmsg("EVP_CipherInit_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

		EVP_CIPHER_CTX_set_padding(*ctxPtr, 0);
	}
	else
		Assert(EVP_CIPHER_CTX_key_length(*ctxPtr) == key_len);

	if (EVP_CipherUpdate(*ctxPtr, out, &out_len, in, in_len) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherUpdate failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	Assert(out_len == in_len);
}

/*
 * This function assumes that the out buffer is big enough: at least (blockNumber2 - blockNumber1) * 16 bytes
 */
static void
aes_ctr_encrypted_zero_blocks(void *ctxPtr, const unsigned char *key, int key_len, const char *iv_prefix, uint64_t blockNumber1, uint64_t blockNumber2, unsigned char *out)
{
	unsigned char *p;

	Assert(blockNumber2 >= blockNumber1);

	p = out;

	for (int32 j = blockNumber1; j < blockNumber2; ++j)
	{
		/*
		 * We have 16 bytes, and a 4 byte counter. The counter is the last 4
		 * bytes. Technically, this isn't correct: the byte order of the
		 * counter depends on the endianness of the CPU running it. As this is
		 * a generic limitation of Postgres, it's fine.
		 */
		memcpy(p, iv_prefix, 16 - sizeof(j));
		p += 16 - sizeof(j);
		memcpy(p, (char *) &j, sizeof(j));
		p += sizeof(j);
	}

	aes_ecb_encrypt(ctxPtr, key, key_len, out, p - out, out);
}

/*
 * XOR n bytes of data with keystream into out.
 *
 * The distinct variant's restrict qualifiers let the compiler
 * auto-vectorize the XOR, but require non-overlapping buffers.
 * The plain variant is used for in-place operation (out == data).
 */
static inline void
tde_xor_stream(char *out, const char *data, const unsigned char *keystream, uint32 n)
{
	for (uint32 i = 0; i < n; i++)
		out[i] = data[i] ^ keystream[i];
}

static inline void
tde_xor_stream_distinct(char *restrict out, const char *restrict data,
						const unsigned char *restrict keystream, uint32 n)
{
	Assert(((uintptr_t) out + n <= (uintptr_t) data) || ((uintptr_t) out > (uintptr_t) data + n));
	for (uint32 i = 0; i < n; i++)
		out[i] = data[i] ^ keystream[i];
}

/*
 * Encrypts/decrypts data with a given key. The result is written to out,
 * which may alias data (in-place operation is supported).
 *
 * start_offset: is the absolute location of start of data in the file.
 */
void
pg_tde_stream_crypt(const char *iv_prefix,
					uint32 start_offset,
					const char *data,
					uint32 data_len,
					char *out,
					const uint8 *key,
					int key_len,
					void **ctxPtr)
{
	const uint64 aes_start_block = start_offset / AES_BLOCK_SIZE;
	const uint64 aes_end_block = (start_offset + data_len + (AES_BLOCK_SIZE - 1)) / AES_BLOCK_SIZE;
	const uint64 aes_block_no = start_offset % AES_BLOCK_SIZE;
	uint32		batch_no = 0;
	uint32		data_index = 0;

	/*
	 * Our callers pass either fully overlapping (out == data, in-place) or
	 * fully disjoint buffers, never partial overlap.
	 */
	const bool	in_place = (out == data);

	/* do max NUM_AES_BLOCKS_IN_BATCH blocks at a time */
	for (uint64 batch_start_block = aes_start_block; batch_start_block < aes_end_block; batch_start_block += NUM_AES_BLOCKS_IN_BATCH)
	{
		unsigned char enc_key[DATA_BYTES_PER_AES_BATCH];
		uint32		current_batch_bytes;
		uint32		key_offset;
		uint64		batch_end_block = Min(batch_start_block + NUM_AES_BLOCKS_IN_BATCH, aes_end_block);

		aes_ctr_encrypted_zero_blocks(ctxPtr, key, key_len, iv_prefix, batch_start_block, batch_end_block, enc_key);

#ifdef ENCRYPTION_DEBUG
		{
			char		ivp_debug[33];

			iv_prefix_debug(iv_prefix, ivp_debug);
			ereport(LOG,
					errmsg("pg_tde_stream_crypt batch_no: %d start_offset: %lu data_len: %u, batch_start_block: %lu, batch_end_block: %lu, iv_prefix: %s",
						   batch_no, start_offset, data_len, batch_start_block, batch_end_block, ivp_debug));
		}
#endif

		current_batch_bytes = ((batch_end_block - batch_start_block) * AES_BLOCK_SIZE)
			- (batch_no > 0 ? 0 : aes_block_no);	/* first batch skips
													 * aes_block_no-th bytes
													 * of enc_key */
		if ((data_index + current_batch_bytes) > data_len)
			current_batch_bytes = data_len - data_index;

		/*
		 * The key stream is tied to the absolute file position, so byte N
		 * must use the same key stream byte regardless of start_offset.
		 * enc_key is block-aligned, so the first batch starts reading it at
		 * aes_block_no (= start_offset % AES_BLOCK_SIZE); later batches start
		 * at 0.
		 */
		key_offset = (batch_no > 0 ? 0 : aes_block_no);

		if (in_place)
			tde_xor_stream(out + data_index, data + data_index,
						   enc_key + key_offset, current_batch_bytes);
		else
			tde_xor_stream_distinct(out + data_index, data + data_index,
									enc_key + key_offset, current_batch_bytes);

		data_index += current_batch_bytes;
		batch_no++;
	}
}

/*
 * The initialization vector of a block is its block number converted to a
 * 128 bit big endian number plus the forknumber XOR the base IV of the
 * relation file.
 */
static void
calc_block_iv(ForkNumber forknum, BlockNumber bn, const unsigned char *base_iv, unsigned char *iv)
{
	memset(iv, 0, TDE_BLOCK_IV_LEN);

	/* The init fork is copied to the main fork so we must use the same IV */
	iv[7] = forknum == INIT_FORKNUM ? MAIN_FORKNUM : forknum;

	iv[12] = bn >> 24;
	iv[13] = bn >> 16;
	iv[14] = bn >> 8;
	iv[15] = bn;

	for (int i = 0; i < TDE_BLOCK_IV_LEN; i++)
		iv[i] ^= base_iv[i];
}

/*
 * Used to encrypt or decrypt a page in shared buffers
 *
 * For performance reasons the cipher context is created once on startup and
 * re-used with different key and IV.
 */
static void
aes_run_cbc(bool enc, const unsigned char *key, int key_len, const unsigned char *iv, const unsigned char *in, int in_len, unsigned char *out)
{
	int			out_len;
	int			out_len_final;
	EVP_CIPHER_CTX *ctx;

	Assert(key_len == 16 || key_len == 32);
	ctx = key_len == 32 ? ctx_cbc_256 : ctx_cbc_128;

	Assert(ctx != NULL);
	Assert(in_len % EVP_CIPHER_CTX_block_size(ctx) == 0);

	if (EVP_CipherInit_ex(ctx, NULL, NULL, key, iv, enc ? 1 : 0) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherInit_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CipherUpdate(ctx, out, &out_len, in, in_len) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherUpdate failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CipherFinal_ex(ctx, out + out_len, &out_len_final) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherFinal_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	/*
	 * We encrypt one block (16 bytes) Our expectation is that the result
	 * should also be 16 bytes, without any additional padding.
	 */
	out_len += out_len_final;
	Assert(in_len == out_len);
}

void
tde_decrypt_smgr_block(InternalKey *rel_key, ForkNumber forknum, BlockNumber blocknum, const unsigned char *in, unsigned char *out)
{
	unsigned char iv[TDE_BLOCK_IV_LEN];
	bool		allZero = true;

	/*
	 * Detect unencrypted all-zero pages written by smgrzeroextend() by
	 * looking at the first 32 bytes of the page.
	 *
	 * Not encrypting all-zero pages is safe because they are only written at
	 * the end of the file when extending a table on disk so they tend to be
	 * short lived plus they only leak a slightly more accurate table size
	 * than one can glean from just the file size.
	 */
	for (int i = 0; i < 32; ++i)
	{
		if (in[i] != 0)
		{
			allZero = false;
			break;
		}
	}

	if (allZero)
		return;

	calc_block_iv(forknum, blocknum, rel_key->base_iv, iv);

	aes_run_cbc(false, rel_key->key, rel_key->key_len, iv, in, BLCKSZ, out);
}

void
tde_encrypt_smgr_block(InternalKey *rel_key, ForkNumber forknum, BlockNumber blocknum, const unsigned char *in, unsigned char *out)
{
	unsigned char iv[TDE_BLOCK_IV_LEN];

	calc_block_iv(forknum, blocknum, rel_key->base_iv, iv);

	aes_run_cbc(true, rel_key->key, rel_key->key_len, iv, in, BLCKSZ, out);
}

void
tde_encrypt_aes_gcm(const unsigned char *key, int key_len, const unsigned char *iv, int iv_len, const unsigned char *aad, int aad_len, const unsigned char *in, int in_len, unsigned char *out, unsigned char *tag, int tag_len)
{
	int			out_len;
	int			out_len_final;
	EVP_CIPHER_CTX *ctx;
	const EVP_CIPHER *cipher;

	Assert(key_len == 16 || key_len == 32);
	cipher = key_len == 32 ? cipher_gcm_256 : cipher_gcm_128;

	Assert(cipher != NULL);
	Assert(aad != NULL);
	Assert(in != NULL);
	Assert(out != NULL);
	Assert(in_len % EVP_CIPHER_block_size(cipher) == 0);

	ctx = EVP_CIPHER_CTX_new();

	if (EVP_EncryptInit_ex(ctx, cipher, NULL, NULL, NULL) == 0)
		ereport(ERROR,
				errmsg("EVP_EncryptInit_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CIPHER_CTX_set_padding(ctx, 0) == 0)
		ereport(ERROR,
				errmsg("EVP_CIPHER_CTX_set_padding failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, iv_len, NULL) == 0)
		ereport(ERROR,
				errmsg("EVP_CTRL_GCM_SET_IVLEN failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_EncryptInit_ex(ctx, NULL, NULL, key, iv) == 0)
		ereport(ERROR,
				errmsg("EVP_EncryptInit_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_EncryptUpdate(ctx, NULL, &out_len, (unsigned char *) aad, aad_len) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherUpdate failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_EncryptUpdate(ctx, out, &out_len, in, in_len) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherUpdate failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_EncryptFinal_ex(ctx, out + out_len, &out_len_final) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherFinal_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, tag_len, tag) == 0)
		ereport(ERROR,
				errmsg("EVP_CTRL_GCM_GET_TAG failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	/*
	 * We encrypt one block (16 bytes) Our expectation is that the result
	 * should also be 16 bytes, without any additional padding
	 */
	out_len += out_len_final;
	Assert(in_len == out_len);

	EVP_CIPHER_CTX_free(ctx);
}

bool
tde_decrypt_aes_gcm(const unsigned char *key, int key_len, const unsigned char *iv, int iv_len, const unsigned char *aad, int aad_len, const unsigned char *in, int in_len, unsigned char *out, unsigned char *tag, int tag_len)
{
	int			out_len;
	int			out_len_final;
	EVP_CIPHER_CTX *ctx;
	const EVP_CIPHER *cipher;

	Assert(key_len == 16 || key_len == 32);
	cipher = key_len == 32 ? cipher_gcm_256 : cipher_gcm_128;

	Assert(aad != NULL);
	Assert(in != NULL);
	Assert(out != NULL);
	Assert(in_len % EVP_CIPHER_block_size(cipher) == 0);

	ctx = EVP_CIPHER_CTX_new();

	if (EVP_DecryptInit_ex(ctx, cipher, NULL, NULL, NULL) == 0)
		ereport(ERROR,
				errmsg("EVP_EncryptInit_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CIPHER_CTX_set_padding(ctx, 0) == 0)
		ereport(ERROR,
				errmsg("EVP_CIPHER_CTX_set_padding failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, iv_len, NULL) == 0)
		ereport(ERROR,
				errmsg("EVP_CTRL_GCM_SET_IVLEN failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_DecryptInit_ex(ctx, NULL, NULL, key, iv) == 0)
		ereport(ERROR,
				errmsg("EVP_EncryptInit_ex failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, tag_len, tag) == 0)
		ereport(ERROR,
				errmsg("EVP_CTRL_GCM_SET_TAG failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_DecryptUpdate(ctx, NULL, &out_len, aad, aad_len) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherUpdate failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_DecryptUpdate(ctx, out, &out_len, in, in_len) == 0)
		ereport(ERROR,
				errmsg("EVP_CipherUpdate failed. OpenSSL error: %s", ERR_error_string(ERR_get_error(), NULL)));

	if (EVP_DecryptFinal_ex(ctx, out + out_len, &out_len_final) == 0)
	{
		EVP_CIPHER_CTX_free(ctx);
		return false;
	}

	/*
	 * We encrypt one block (16 bytes) Our expectation is that the result
	 * should also be 16 bytes, without any additional padding
	 */
	out_len += out_len_final;
	Assert(in_len == out_len);

	EVP_CIPHER_CTX_free(ctx);

	return true;
}
