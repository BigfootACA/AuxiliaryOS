/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CONFD_POLICY_H
#define _CONFD_POLICY_H
#include <stddef.h>
#include <stdint.h>

extern int confd_policy_signature(const void *policy,size_t size,
	const uint8_t signature[64],const uint8_t public_key[32]);
extern int confd_policy_register(int bus,const char *directory);
extern int confd_policy_restore(int bus,const char *directory);
#endif
