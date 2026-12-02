#include "postgres.h"

#include <openssl/err.h>
#include <openssl/rand.h>

#include "keyring/keyring_api.h"
#include "keyring/keyring_file.h"
#include "keyring/keyring_kmip.h"
#include "keyring/keyring_vault.h"
#include "pg_tde_guc.h"

#ifdef FRONTEND
#include "pg_tde_fe.h"
#endif

typedef struct
{
	KeyData    *(*get_key) (GenericKeyring *keyring, const char *key_name, KeyringReturnCode *returnCode);
	void		(*set_key) (GenericKeyring *keyring, const char *key_name, const KeyData *key);
	void		(*validate) (GenericKeyring *keyring);
} KeyProviderType;

static const KeyProviderType provider_types[] =
{
	[FILE_KEY_PROVIDER] = {
		.get_key = keyring_file_get_key,
		.set_key = keyring_file_set_key,
		.validate = keyring_file_validate,
	},
	[KMIP_KEY_PROVIDER] = {
		.get_key = keyring_kmip_get_key,
		.set_key = keyring_kmip_set_key,
		.validate = keyring_kmip_validate,
	},
	[VAULT_V2_KEY_PROVIDER] = {
		.get_key = keyring_vault_v2_get_key,
		.set_key = keyring_vault_v2_set_key,
		.validate = keyring_vault_v2_validate,
	},
};

static bool ValidateKey(const KeyData *key, const char *key_name);
static KeyData *KeyringGenerateNewKey(unsigned key_len);

KeyData *
KeyringGetKey(GenericKeyring *keyring, const char *key_name, KeyringReturnCode *returnCode)
{
	KeyData    *key;

	if (keyring->type == UNKNOWN_KEY_PROVIDER)
	{
		ereport(WARNING,
				errmsg("key provider of type %d not registered", keyring->type));
		*returnCode = KEYRING_CODE_INVALID_PROVIDER;
		return NULL;
	}

	key = provider_types[keyring->type].get_key(keyring, key_name, returnCode);

	if (*returnCode != KEYRING_CODE_SUCCESS || key == NULL)
		return NULL;

	if (!ValidateKey(key, key_name))
	{
		*returnCode = KEYRING_CODE_INVALID_KEY;
		pfree(key);
		return NULL;
	}

	return key;
}

static bool
ValidateKey(const KeyData *key, const char *key_name)
{
	if (key->len == 0)
	{
		ereport(WARNING, errmsg("invalid key: data length is zero"));
		return false;
	}

	/* For now we only support 128 and 256-bit keys */
	if (key->len != KEY_DATA_SIZE_128 && key->len != KEY_DATA_SIZE_256)
	{
		ereport(WARNING,
				errmsg("invalid key: unsupported key length \"%u\"", key->len));
		return false;
	}

/*
 * This check doesn't quite work for frontend tools as they don't have GUCs
 *
 * TODO: Avoid the global state here
 */
#ifndef FRONTEND
	if (key->len != KeyLength)
	{
		ereport(WARNING,
				errmsg("length \"%u\" of key \"%s\" does not match the length \"%d\" of the current cipher setting", key->len, key_name, KeyLength),
				errhint("Create a new principal key and set it instead of the current one."));
	}
#endif

	return true;
}

static KeyData *
KeyringGenerateNewKey(unsigned key_len)
{
	KeyData    *key;

	Assert(key_len <= sizeof(key->data));
	/* Struct will be saved to disk so keep clean */
	key = palloc0_object(KeyData);
	key->len = key_len;
	if (!RAND_bytes(key->data, key_len))
		ereport(ERROR,
				errcode(ERRCODE_INTERNAL_ERROR),
				errmsg("could not generate new principal key: %s",
					   ERR_error_string(ERR_get_error(), NULL)));
	return key;
}

KeyData *
KeyringGenerateNewKeyAndStore(GenericKeyring *keyring, const char *key_name, unsigned key_len)
{
	KeyData    *key;

	if (keyring->type == UNKNOWN_KEY_PROVIDER)
		ereport(ERROR,
				errmsg("Key provider of type %d not registered", keyring->type));

	key = KeyringGenerateNewKey(key_len);

	provider_types[keyring->type].set_key(keyring, key_name, key);

	return key;
}

void
KeyringValidate(GenericKeyring *keyring)
{
	if (keyring->type == UNKNOWN_KEY_PROVIDER)
		ereport(ERROR,
				errmsg("Key provider of type %d not registered", keyring->type));

	provider_types[keyring->type].validate(keyring);
}

const char *
KeyringErrorCodeToString(KeyringReturnCode code)
{
	switch (code)
	{
		case KEYRING_CODE_SUCCESS:
			return "Success";
		case KEYRING_CODE_INVALID_PROVIDER:
			return "Invalid key";
		case KEYRING_CODE_RESOURCE_NOT_AVAILABLE:
			return "Resource not available";
		case KEYRING_CODE_INVALID_RESPONSE:
			return "Invalid response from keyring provider";
		case KEYRING_CODE_INVALID_KEY:
			return "Invalid key";
		case KEYRING_CODE_DATA_CORRUPTED:
			return "Data corrupted";
		default:
			return "Unknown error code";
	}
}
