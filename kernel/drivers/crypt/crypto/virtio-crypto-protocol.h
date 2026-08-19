/* SPDX-License-Identifier: BSD-3-Clause */

#ifndef KERNEL_VIRTIO_CRYPTO_PROTOCOL_H
#define KERNEL_VIRTIO_CRYPTO_PROTOCOL_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>

#define VIRTIO_CRYPTO_SERVICE_CIPHER 0U
#define VIRTIO_CRYPTO_OPCODE(_service,_operation) (((_service)<<8U)|(_operation))

#define VIRTIO_CRYPTO_CIPHER_CREATE_SESSION \
	VIRTIO_CRYPTO_OPCODE(VIRTIO_CRYPTO_SERVICE_CIPHER,0x02U)
#define VIRTIO_CRYPTO_CIPHER_DESTROY_SESSION \
	VIRTIO_CRYPTO_OPCODE(VIRTIO_CRYPTO_SERVICE_CIPHER,0x03U)
#define VIRTIO_CRYPTO_CIPHER_ENCRYPT \
	VIRTIO_CRYPTO_OPCODE(VIRTIO_CRYPTO_SERVICE_CIPHER,0x00U)
#define VIRTIO_CRYPTO_CIPHER_DECRYPT \
	VIRTIO_CRYPTO_OPCODE(VIRTIO_CRYPTO_SERVICE_CIPHER,0x01U)

#define VIRTIO_CRYPTO_CIPHER_AES_ECB 2U
#define VIRTIO_CRYPTO_CIPHER_AES_CBC 3U
#define VIRTIO_CRYPTO_OP_ENCRYPT 1U
#define VIRTIO_CRYPTO_OP_DECRYPT 2U
#define VIRTIO_CRYPTO_SYM_OP_CIPHER 1U

#define VIRTIO_CRYPTO_OK 0U
#define VIRTIO_CRYPTO_ERR 1U
#define VIRTIO_CRYPTO_BADMSG 2U
#define VIRTIO_CRYPTO_NOTSUPP 3U
#define VIRTIO_CRYPTO_INVSESS 4U
#define VIRTIO_CRYPTO_NOSPC 5U
#define VIRTIO_CRYPTO_KEY_REJECTED 6U
#define VIRTIO_CRYPTO_S_HW_READY BIT(0)

typedef struct virtio_crypto_ctrl_header{
	uint32_t opcode;
	uint32_t algo;
	uint32_t flag;
	uint32_t queue_id;
}cdecl_attr_packed virtio_crypto_ctrl_header;

typedef struct virtio_crypto_cipher_session_para{
	uint32_t algo;
	uint32_t keylen;
	uint32_t op;
	uint32_t padding;
}cdecl_attr_packed virtio_crypto_cipher_session_para;

typedef struct virtio_crypto_cipher_session_req{
	virtio_crypto_cipher_session_para para;
	uint8_t padding[32];
}cdecl_attr_packed virtio_crypto_cipher_session_req;

typedef struct virtio_crypto_sym_create_session_req{
	virtio_crypto_cipher_session_req cipher;
	uint32_t op_type;
	uint32_t padding;
}cdecl_attr_packed virtio_crypto_sym_create_session_req;

typedef struct virtio_crypto_destroy_session_req{
	uint64_t session_id;
	uint8_t padding[48];
}cdecl_attr_packed virtio_crypto_destroy_session_req;

typedef struct virtio_crypto_op_ctrl_req{
	virtio_crypto_ctrl_header header;
	union{
		virtio_crypto_sym_create_session_req sym_create_session;
		virtio_crypto_destroy_session_req destroy_session;
		uint8_t padding[56];
	};
}cdecl_attr_packed virtio_crypto_op_ctrl_req;

typedef struct virtio_crypto_session_input{
	uint64_t session_id;
	uint32_t status;
	uint32_t padding;
}cdecl_attr_packed virtio_crypto_session_input;

typedef struct virtio_crypto_inhdr{
	uint8_t status;
}cdecl_attr_packed virtio_crypto_inhdr;

typedef struct virtio_crypto_op_header{
	uint32_t opcode;
	uint32_t algo;
	uint64_t session_id;
	uint32_t flag;
	uint32_t padding;
}cdecl_attr_packed virtio_crypto_op_header;

typedef struct virtio_crypto_cipher_para{
	uint32_t iv_len;
	uint32_t src_data_len;
	uint32_t dst_data_len;
	uint32_t padding;
}cdecl_attr_packed virtio_crypto_cipher_para;

typedef struct virtio_crypto_cipher_data_req{
	virtio_crypto_cipher_para para;
	uint8_t padding[24];
}cdecl_attr_packed virtio_crypto_cipher_data_req;

typedef struct virtio_crypto_sym_data_req{
	virtio_crypto_cipher_data_req cipher;
	uint32_t op_type;
	uint32_t padding;
}cdecl_attr_packed virtio_crypto_sym_data_req;

typedef struct virtio_crypto_op_data_req{
	virtio_crypto_op_header header;
	union{
		virtio_crypto_sym_data_req sym_req;
		uint8_t padding[48];
	};
}cdecl_attr_packed virtio_crypto_op_data_req;

typedef struct virtio_crypto_config{
	uint32_t status;
	uint32_t max_dataqueues;
	uint32_t crypto_services;
	uint32_t cipher_algo_l;
	uint32_t cipher_algo_h;
	uint32_t hash_algo;
	uint32_t mac_algo_l;
	uint32_t mac_algo_h;
	uint32_t aead_algo;
	uint32_t max_cipher_key_len;
	uint32_t max_auth_key_len;
	uint32_t akcipher_algo;
	uint64_t max_size;
}cdecl_attr_packed virtio_crypto_config;

static_assert(sizeof(virtio_crypto_ctrl_header)==16,"VirtIO crypto control header mismatch");
static_assert(sizeof(virtio_crypto_op_ctrl_req)==72,"VirtIO crypto control request mismatch");
static_assert(sizeof(virtio_crypto_session_input)==16,"VirtIO crypto session response mismatch");
static_assert(sizeof(virtio_crypto_op_header)==24,"VirtIO crypto operation header mismatch");
static_assert(sizeof(virtio_crypto_op_data_req)==72,"VirtIO crypto data request mismatch");
static_assert(sizeof(virtio_crypto_config)==56,"VirtIO crypto configuration mismatch");
static_assert(offsetof(virtio_crypto_config,max_size)==48,"VirtIO crypto max_size offset mismatch");

#endif
