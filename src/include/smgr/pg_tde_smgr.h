#ifndef PG_TDE_SMGR_H
#define PG_TDE_SMGR_H

#include "storage/relfilelocator.h"
#include "storage/smgr.h"

#include "encryption/enc_tde.h"

extern void RegisterStorageMgr(void);
extern Size TDESmgrShmemSize(void);
extern void TDESmgrShmemInit(void);
extern void tde_smgr_create_key_redo(const RelFileLocator *rlocator);
extern void tde_smgr_delete_leftover_key_redo(const RelFileLocator *rlocator);
extern bool tde_smgr_rel_is_encrypted(SMgrRelation reln);
extern bool tde_smgr_rel_get_cipher(SMgrRelation reln, CipherType *cipher);

#endif							/* PG_TDE_SMGR_H */
