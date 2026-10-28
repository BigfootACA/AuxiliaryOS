/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_QTEE_KEYMINT_H
#define KERNEL_QCOM_QTEE_KEYMINT_H

#include"qcom-qtee.h"

#define QCOM_KEYMINT_LIMIT 1024U
#define QCOM_KEYMINT_CONFIGURE 0x2116U
#define QCOM_KEYMINT_CHARACTERISTICS 0x2109U
#define QCOM_KEYMINT_TAG_LIMIT 64U

typedef struct qcom_keymint_input{
	uint32_t os_version,os_patch,vendor_patch;
	uint8_t blob[QCOM_KEYMINT_LIMIT],appid[64];
	size_t blob_size;
}qcom_keymint_input;

typedef struct qcom_keymint_policy{
	uint32_t tags[2][QCOM_KEYMINT_TAG_LIMIT];
	unsigned count[2];
}qcom_keymint_policy;

extern int qcom_keymint_encode(uint32_t command,const qcom_keymint_input*input,void*buffer,size_t capacity,size_t*used);
extern int qcom_keymint_status(const void*buffer,size_t size,int32_t*status);
extern int qcom_keymint_parse_policy(const void*blob,size_t size,qcom_keymint_policy*policy);
extern int qcom_keymint_read_input(qcom_keymint_input*input);
extern int qcom_keymint_gate(qcom_qtee_session*session,uint32_t app,const qcom_keymint_input*input);

#endif
