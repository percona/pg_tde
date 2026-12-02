/*
 * KMIP based keyring provider
 */

#ifndef KEYRING_KMIP_H
#define KEYRING_KMIP_H

#include "keyring/keyring_api.h"

extern KeyData *keyring_kmip_get_key(GenericKeyring *keyring, const char *key_name, KeyringReturnCode *returnCode);
extern void keyring_kmip_set_key(GenericKeyring *keyring, const char *key_name, const KeyData *key);
extern void keyring_kmip_validate(GenericKeyring *keyring);

#endif							/* // KEYRING_KMIP_H */
