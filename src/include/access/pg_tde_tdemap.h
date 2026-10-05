#ifndef PG_TDE_MAP_H
#define PG_TDE_MAP_H

#include "storage/relfilelocator.h"

#include "access/pg_tde_keys_common.h"
#include "encryption/enc_tde.h"

extern void pg_tde_save_smgr_key(RelFileLocator rel, const InternalKey *key, bool replace_existing);
extern bool pg_tde_has_smgr_key(RelFileLocator rel);
extern InternalKey *pg_tde_get_smgr_key(RelFileLocator rel);
extern void pg_tde_delete_rel_key(RelFileLocator rel);

extern int	pg_tde_count_encryption_keys(Oid dbOid, Oid spcOid);

extern void pg_tde_delete_tde_files(Oid dbOid);
extern void pg_tde_ensure_key_dirs_on_start(void);

extern TDESignedPrincipalKeyInfo *pg_tde_get_principal_key_info(Oid dbOid);
extern bool pg_tde_verify_principal_key_info(TDESignedPrincipalKeyInfo *signed_key_info, const KeyData *principal_key_data);
extern void pg_tde_save_principal_key(Oid dbOid, const TDEPrincipalKey *principal_key, bool write_xlog);
extern void pg_tde_save_principal_key_redo(const TDESignedPrincipalKeyInfo *signed_key_info);
extern void pg_tde_perform_rotate_key(Oid dbOid, const TDEPrincipalKey *principal_key, const TDEPrincipalKey *new_principal_key, bool write_xlog);
extern void pg_tde_delete_principal_key(Oid dbOid);
extern void pg_tde_delete_principal_key_redo(Oid dbOid);

extern bool pg_tde_read_key_file_entry(int fd, void *entry, size_t entry_size, off_t *offset, const char *path, int partial_elevel);
extern void pg_tde_sign_principal_key_info(Oid dbOid, TDESignedPrincipalKeyInfo *signed_key_info, const TDEPrincipalKey *principal_key);

const char *tde_sprint_key(InternalKey *k);

/* TODO: extern void pg_tde_migrate_smgr_keys_file(void); */

#endif							/* PG_TDE_MAP_H */
