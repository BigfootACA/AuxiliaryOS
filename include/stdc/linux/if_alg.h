/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _LINUX_IF_ALG_H
#define _LINUX_IF_ALG_H
#include<sys/socket.h>
#include<stdint.h>

#define SOL_ALG 279
#define ALG_SET_KEY 1
#define ALG_SET_IV 2
#define ALG_SET_OP 3
#define ALG_SET_AEAD_ASSOCLEN 4
#define ALG_SET_AEAD_AUTHSIZE 5
/* AuxiliaryOS selftest hook: inject a selected AF_ALG allocation failure. */
#define ALG_SET_TEST_FAIL_ALLOC 6
#define ALG_OP_DECRYPT 0
#define ALG_OP_ENCRYPT 1

struct sockaddr_alg{
	sa_family_t salg_family;
	uint8_t salg_type[14];
	uint32_t salg_feat;
	uint32_t salg_mask;
	uint8_t salg_name[64];
};

struct af_alg_iv{
	uint32_t ivlen;
	uint8_t iv[0];
};
#endif
