/*
 * AES Encryption / Decryption routines using OpenSSL
 */

#ifndef ENC_AES_H
#define ENC_AES_H

#include <stddef.h>
#include <stdint.h>

extern void AesInit(void);
extern void AesEncrypt(const unsigned char *key, int key_len, const unsigned char *iv, const unsigned char *in, int in_len, unsigned char *out);
extern void AesDecrypt(const unsigned char *key, int key_len, const unsigned char *iv, const unsigned char *in, int in_len, unsigned char *out);
extern void AesGcmEncrypt(const unsigned char *key, int key_len, const unsigned char *iv, int iv_len, const unsigned char *aad, int aad_len, const unsigned char *in, int in_len, unsigned char *out, unsigned char *tag, int tag_len);
extern bool AesGcmDecrypt(const unsigned char *key, int key_len, const unsigned char *iv, int iv_len, const unsigned char *aad, int aad_len, const unsigned char *in, int in_len, unsigned char *out, unsigned char *tag, int tag_len);
extern void AesCtrEncryptedZeroBlocks(void *ctxPtr, const unsigned char *key, int key_len, const char *iv_prefix, uint64_t blockNumber1, uint64_t blockNumber2, unsigned char *out);

/*
 * A scheduled AES-CTR key. AesCtrCtxNew allocates and may raise ERROR, so it
 * must not be called in a critical section. The others neither allocate
 * (with OpenSSL's default provider) nor report errors below PANIC once the
 * context exists, so they may run in a critical section.
 */
typedef struct AesCtrCtx AesCtrCtx;

extern AesCtrCtx *AesCtrCtxNew(const unsigned char *key, int key_len);
extern void AesCtrCtxFree(AesCtrCtx *ctx);
extern void AesCtrStart(AesCtrCtx *ctx, const unsigned char *iv);
extern void AesCtrUpdate(AesCtrCtx *ctx, const unsigned char *in, unsigned char *out, size_t len);
extern void AesCtrCrypt(AesCtrCtx *ctx, const unsigned char *iv, const unsigned char *in, unsigned char *out, size_t len);

#endif							/* ENC_AES_H */
