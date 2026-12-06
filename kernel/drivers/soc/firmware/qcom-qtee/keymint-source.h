/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_QTEE_KEYMINT_SOURCE_H
#define KERNEL_QCOM_QTEE_KEYMINT_SOURCE_H

#include"keymint.h"
#include<kernel/storage/userdata-key.h>

typedef struct qcom_keymint_key_source{
	userdata_key_source source;
	qcom_qtee_session*session;
	uint32_t app;
	file*directory[USERDATA_KEY_ROLE_COUNT];
}qcom_keymint_key_source;

/* Directories are caller-owned, read-only mounted key container parents. */
extern int qcom_keymint_key_source_init(qcom_keymint_key_source*keys,
	qcom_qtee_session*session,uint32_t app,file*const directory[USERDATA_KEY_ROLE_COUNT]);
extern void qcom_keymint_key_source_destroy(qcom_keymint_key_source*keys);

#endif
