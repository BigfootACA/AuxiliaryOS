/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_QTEE_KEYMINT_H
#define KERNEL_QCOM_QTEE_KEYMINT_H

#include"qcom-qtee.h"

#define QCOM_KEYMINT_LIMIT 1024U
#define QCOM_KEYMINT_CONFIGURE 0x2116U
#define QCOM_KEYMINT_CHARACTERISTICS 0x2109U
#define QCOM_KEYMINT_BEGIN 0x310fU
#define QCOM_KEYMINT_UPDATE 0x3111U
#define QCOM_KEYMINT_FINISH 0x3112U
#define QCOM_KEYMINT_ABORT 0x2113U
#define QCOM_KEYMINT_CONVERT 0x311dU
#define QCOM_KEYMINT_ENCRYPTED_SIZE 282U
#define QCOM_KEYMINT_PLAIN_SIZE 254U
#define QCOM_KEYMINT_EPHEMERAL_SIZE 100U
#define QCOM_KEYMINT_TAG_LIMIT 64U

typedef struct qcom_keymint_input{
	uint32_t os_version,os_patch,vendor_patch;
	uint8_t blob[QCOM_KEYMINT_LIMIT],appid[64];
	uint8_t encrypted[QCOM_KEYMINT_ENCRYPTED_SIZE];
	size_t blob_size,encrypted_size;
	bool decrypt,convert;
	int(*metadata)(void*data,const uint8_t*wrapped,size_t size);
	void*metadata_data;
}qcom_keymint_input;

typedef struct qcom_keymint_metadata{
	struct gendisk*disk;
	bool retained;
}qcom_keymint_metadata;

extern int qcom_keymint_metadata_probe(void*data,const uint8_t*wrapped,size_t size);

typedef struct qcom_keymint_policy{
	uint32_t tags[2][QCOM_KEYMINT_TAG_LIMIT];
	unsigned count[2];
	bool decrypt_allowed;
}qcom_keymint_policy;

typedef struct qcom_keymint_operation{
	uint8_t request[QCOM_KEYMINT_LIMIT],response[QCOM_KEYMINT_LIMIT];
	uint8_t plaintext[QCOM_KEYMINT_PLAIN_SIZE];
	uint64_t handle;
	size_t plaintext_size;
}qcom_keymint_operation;

extern int qcom_keymint_encode(uint32_t command,const qcom_keymint_input*input,void*buffer,size_t capacity,size_t*used);
extern int qcom_keymint_encode_operation(uint32_t command,const qcom_keymint_input*input,uint64_t handle,void*buffer,size_t capacity,size_t*used);
extern int qcom_keymint_status(const void*buffer,size_t size,int32_t*status);
extern int qcom_keymint_parse_policy(const void*blob,size_t size,qcom_keymint_policy*policy);
extern int qcom_keymint_read_input(qcom_keymint_input *input, bool decrypt, bool configure);
extern int qcom_keymint_unwrap(qcom_qtee_session*session,uint32_t hal,const qcom_keymint_input*input,qcom_keymint_operation*operation);
extern int qcom_keymint_gate(qcom_qtee_session*session,uint32_t app,const qcom_keymint_input*input);

#endif
