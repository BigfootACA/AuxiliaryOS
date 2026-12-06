/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef FSCRYPT_PRIVATE_H
#define FSCRYPT_PRIVATE_H

#include<kernel/fs/fscrypt.h>
#include<kernel/crypt/crypto.h>

struct fscrypt_inode_info{
	uint64_t ino;
	uint32_t hashed_ino;
	uint8_t flags,data_unit_bits;
	bool contents,dirhash_key_ready;
	uint8_t key[64];
	uint8_t dirhash_key[16];
};

static inline void fscrypt_put_le32(uint8_t*p,uint32_t value){
	for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(value>>(8*i));
}

#endif
