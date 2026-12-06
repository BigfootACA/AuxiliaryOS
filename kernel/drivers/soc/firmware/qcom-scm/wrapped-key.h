/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_SCM_WRAPPED_KEY_H
#define KERNEL_QCOM_SCM_WRAPPED_KEY_H

#include<kernel/soc/qcom/scm.h>

#define QCOM_SCM_WRAPPED_KEY_SIZE 100U
#define QCOM_SCM_SW_SECRET_SIZE 32U
#define QCOM_SCM_WRAPPED_BUFFER_SIZE 4096U

typedef struct qcom_scm_wrapped_buffer{
	void*data;
	uint64_t address,bridge;
	size_t size;
	bool shared;
}qcom_scm_wrapped_buffer;

typedef struct qcom_scm_wrapped_ops{
	int(*alloc)(void*data,qcom_scm_wrapped_buffer*buffer);
	int(*share)(void*data,qcom_scm_wrapped_buffer*buffer);
	int(*call)(void*data,const qcom_scm_desc*desc);
	int(*unshare)(void*data,qcom_scm_wrapped_buffer*buffer);
	void(*sync)(void*data,qcom_scm_wrapped_buffer*buffer);
	void(*free)(void*data,qcom_scm_wrapped_buffer*buffer);
}qcom_scm_wrapped_ops;

extern int qcom_scm_wrapped_program(const qcom_scm_wrapped_ops*ops,void*data,uint32_t index,
	const uint8_t*key,size_t size,bool*retained);
extern int qcom_scm_wrapped_clear(const qcom_scm_wrapped_ops*ops,void*data,uint32_t index);

#endif
