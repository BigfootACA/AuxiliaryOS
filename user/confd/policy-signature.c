/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <monocypher-ed25519.h>
#include "policy.h"

int confd_policy_signature(const void *policy,size_t size,
	const uint8_t signature[64],const uint8_t public_key[32])
{
	if(size>16U*1024*1024)return E2BIG;
	if((!policy&&size)||!signature||!public_key)return EINVAL;
	return crypto_ed25519_check(signature,public_key,policy,size)?EBADMSG:0;
}
