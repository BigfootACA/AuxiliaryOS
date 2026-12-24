/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_QTEE_CE_H
#define KERNEL_QCOM_QTEE_CE_H

#include"qcom-qtee.h"

struct file;

extern int qcom_keymint_ce_weaver_unlock(qcom_qtee_session*session,uint32_t hal,struct file*data_root,
	const char*pin,uint8_t disk_key_out[32]);
/* The pieces of the unlock that only read their input; tests use them directly. */
extern int qcom_ce_protector_alias(uint64_t handle,char*out,size_t cap);
/* The Keystore2 (domain, namespace) a protector key is looked up in. */
extern void qcom_ce_protector_keystore(int64_t*domain,int64_t*ns);
extern int qcom_ce_parse_pwd(const uint8_t*buf,size_t sz,uint8_t*log_n,uint8_t*log_r,uint8_t*log_p,
	uint8_t*salt,size_t salt_cap,size_t*salt_len);
extern int qcom_ce_parse_weaver(const uint8_t*buf,size_t sz,uint32_t*slot);
#define QCOM_CE_SECDISCARDABLE_SIZE 16384U
/* What takes the place of a credential for a user without a screen lock. */
extern int qcom_ce_unlocked_secret(struct file*data_root,uint64_t handle,uint8_t token[32],uint8_t secret[64]);

#endif
