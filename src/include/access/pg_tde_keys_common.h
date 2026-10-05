#ifndef PG_TDE_KEYS_COMMON_H
#define PG_TDE_KEYS_COMMON_H

#include "catalog/tde_principal_key.h"

#define MAP_ENTRY_IV_SIZE 16
#define MAP_ENTRY_AEAD_TAG_SIZE 16

typedef struct
{
	/* Old version of TDEPrincipalKeyInfo */
	struct
	{
		Oid			databaseId; /* Remove this on next format bump */
		Oid			keyringId;
		struct timeval creationTime;
		char		name[PRINCIPAL_KEY_NAME_LEN];
	}			data;
	unsigned char sign_iv[MAP_ENTRY_IV_SIZE];
	unsigned char aead_tag[MAP_ENTRY_AEAD_TAG_SIZE];
} TDESignedPrincipalKeyInfo;

extern TDEPrincipalKey *pg_tde_load_principal_key(const TDESignedPrincipalKeyInfo *principalKeyInfo);

#endif							/* PG_TDE_KEYS_COMMON_H */
