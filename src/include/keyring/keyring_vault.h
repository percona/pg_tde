/*
 * HashiCorp Vault 2 based keyring provider
 */

#ifndef KEYRING_VAULT_H
#define KEYRING_VAULT_H

#include "keyring/keyring_api.h"

extern KeyData *keyring_vault_v2_get_key(GenericKeyring *keyring, const char *key_name, KeyringReturnCode *returnCode);
extern void keyring_vault_v2_set_key(GenericKeyring *keyring, const char *key_name, const KeyData *key);
extern void keyring_vault_v2_validate(GenericKeyring *keyring);

#endif							/* KEYRING_FILE_H */
