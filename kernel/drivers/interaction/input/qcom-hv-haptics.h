/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_HV_HAPTICS_H
#define KERNEL_QCOM_HV_HAPTICS_H

#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/interaction/input/input.h>

#define HV_HAP_EFFECTS 1
#define HV_HAP_MIN_MS 10U
#define HV_HAP_MAX_MS 250U
#define HV_HAP_MIN_OFF_MS 100U
#define HV_HAP_REVIEW_API 1
#define HV_HAP_REVIEW_API 1

typedef struct qcom_hv_hap_config{
	uint16_t cfg,ptn,hbst;
	bool has_hbst;
	uint32_t vmax_uv,lra_period_us;
	unsigned fifo_irq;
}qcom_hv_hap_config;

typedef struct qcom_hv_haptics{
	device*dev;
	spmi_device cfg,ptn,hbst;
	qcom_hv_hap_config config;
	input_dev input;
	mutex lock;
	completion wake;
	task*worker;
	uint32_t hw_vmax_uv;
	uint16_t magnitude;
	uint16_t duration_ms;
	uint8_t amplitude;
	uint64_t deadline_ms,cooldown_until_ms;
	bool worker_started,registered,playing,quiescing,suspended,fault;
	bool notifier_registered;
}qcom_hv_haptics;

extern int qcom_hv_hap_parse(of_node*node,qcom_hv_hap_config*config);
extern int qcom_hv_hap_upload(input_dev*dev,input_ff_effect*effect,
	const input_ff_effect*old_effect);
extern int qcom_hv_hap_playback(input_dev*dev,unsigned effect_id,int value);
extern int qcom_hv_hap_step(qcom_hv_haptics*h,uint64_t now_ms);
extern int qcom_hv_hap_validate_module(qcom_hv_haptics*h);
extern int qcom_hv_hap_quiesce(qcom_hv_haptics*h);
extern int qcom_hv_hap_suspend(qcom_hv_haptics*h);
extern int qcom_hv_hap_resume(qcom_hv_haptics*h);

#endif
