/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * VirtIO crypto wire-format self test.
 */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../drivers/crypt/crypto/virtio-crypto-protocol.h"

static int virtio_crypto_selftest(void){
	int failed=0;
#define check(_condition,_message) do{ \
	if(!(_condition)){ \
		failed++; \
		log_error("virtio-crypto selftest: %s",(_message)); \
	} \
}while(0)
	check(
		sizeof(virtio_crypto_ctrl_header)==16&&
		sizeof(virtio_crypto_op_ctrl_req)==72&&
		offsetof(virtio_crypto_op_ctrl_req,sym_create_session)==16,
		"control request ABI"
	);
	check(
		sizeof(virtio_crypto_op_header)==24&&
		sizeof(virtio_crypto_op_data_req)==72&&
		offsetof(virtio_crypto_op_data_req,sym_req)==24,
		"data request ABI"
	);
	check(
		sizeof(virtio_crypto_config)==56&&
		offsetof(virtio_crypto_config,max_size)==48,
		"configuration ABI"
	);
	check(
		VIRTIO_CRYPTO_CIPHER_CREATE_SESSION==0x0002U&&
		VIRTIO_CRYPTO_CIPHER_DESTROY_SESSION==0x0003U&&
		VIRTIO_CRYPTO_CIPHER_ENCRYPT==0x0000U&&
		VIRTIO_CRYPTO_CIPHER_DECRYPT==0x0001U,
		"cipher opcodes"
	);
	check(
		VIRTIO_CRYPTO_CIPHER_AES_ECB==2U&&
		VIRTIO_CRYPTO_CIPHER_AES_CBC==3U&&
		VIRTIO_CRYPTO_SYM_OP_CIPHER==1U&&
		VIRTIO_CRYPTO_S_HW_READY==BIT(0),
		"cipher algorithm identifiers"
	);
#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	virtio_crypto,"virtio-crypto","VirtIO crypto wire-format self test",
	virtio_crypto_selftest,SELFTEST_DEFAULT
);
