/*
 * Encryption / Decryption of functions for TDE
 */

#ifndef ENC_TDE_H
#define ENC_TDE_H

#include "common/relpath.h"
#include "storage/block.h"

#define KEY_DATA_SIZE_128 16	/* 128 bit encryption */
#define KEY_DATA_SIZE_256 32	/* 256 bit encryption */
#define MAX_KEY_DATA_SIZE KEY_DATA_SIZE_256 /* maximum 256 bit encryption */

typedef enum CipherType
{
	CIPHER_AES_128,
	CIPHER_AES_256,
} CipherType;

extern uint32 pg_tde_cipher_key_length(CipherType cipher);
extern CipherType pg_tde_key_length_to_cipher(uint32 key_len);
extern const char *pg_tde_cipher_name(CipherType cipher);

#define INTERNAL_KEY_MAX_LEN 32 /* Max size of an Internal Key */
#define INTERNAL_KEY_IV_LEN 16

typedef struct InternalKey
{
	uint32		key_len;
	uint8		base_iv[INTERNAL_KEY_IV_LEN];
	uint8		key[INTERNAL_KEY_MAX_LEN];
} InternalKey;

extern void pg_tde_generate_internal_key(InternalKey *int_key, int key_len);
extern void pg_tde_stream_crypt(const char *iv_prefix,
								uint32 start_offset,
								const char *data,
								uint32 data_len,
								char *out,
								const uint8 *key,
								int key_len,
								void **ctxPtr);

extern void tde_crypto_init(void);
extern void tde_decrypt_smgr_block(InternalKey *rel_key, ForkNumber forknum,
								   BlockNumber blocknum, const unsigned char *in,
								   unsigned char *out);
extern void tde_encrypt_smgr_block(InternalKey *rel_key, ForkNumber forknum,
								   BlockNumber blocknum, const unsigned char *in,
								   unsigned char *out);
extern bool tde_decrypt_aes_gcm(const unsigned char *key, int key_len, const unsigned char *iv, int iv_len, const unsigned char *aad, int aad_len, const unsigned char *in, int in_len, unsigned char *out, unsigned char *tag, int tag_len);
extern void tde_encrypt_aes_gcm(const unsigned char *key, int key_len, const unsigned char *iv, int iv_len, const unsigned char *aad, int aad_len, const unsigned char *in, int in_len, unsigned char *out, unsigned char *tag, int tag_len);

#endif							/* ENC_TDE_H */
