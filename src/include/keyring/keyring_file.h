/*
 * File vault implementation
 */

#ifndef KEYRING_FILE_H
#define KEYRING_FILE_H

#include "keyring/keyring_api.h"

extern KeyData *keyring_file_get_key(GenericKeyring *keyring, const char *key_name, KeyringReturnCode *returnCode);
extern void keyring_file_set_key(GenericKeyring *keyring, const char *key_name, const KeyData *key);
extern void keyring_file_validate(GenericKeyring *keyring);

#endif							/* KEYRING_FILE_H */
