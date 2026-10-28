/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_QTEE_RPMB_H
#define KERNEL_QCOM_QTEE_RPMB_H

#include<kernel/storage/rpmb.h>

#define QCOM_QTEE_RPMB_SIZE (25U*1024U)

typedef struct qcom_qtee_rpmb{
	rpmb_device*device;
	rpmb_info info;
	unsigned requests,reads;
	bool stopped;
}qcom_qtee_rpmb;

struct qcom_qtee_session;
struct qcom_keymint_input;

extern int qcom_qtee_rpmb_init(qcom_qtee_rpmb*rpmb,rpmb_device*device);
extern int qcom_qtee_rpmb_dispatch(qcom_qtee_rpmb*rpmb,void*buffer,size_t size);
extern int qcom_qtee_readonly_app_query(struct qcom_qtee_session*session,qcom_qtee_rpmb*rpmb,const struct qcom_keymint_input*input);

#endif
