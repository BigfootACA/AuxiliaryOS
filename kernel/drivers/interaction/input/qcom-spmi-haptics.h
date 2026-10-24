/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_QCOM_SPMI_HAPTICS_H
#define KERNEL_QCOM_SPMI_HAPTICS_H
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/interaction/input/input.h>

#define HAP_EFFECTS 8

typedef struct hap_effect{
	uint8_t samples[8];
	uint16_t strength;
	unsigned duration_ms;
	bool buffered;
}hap_effect;

typedef struct qcom_haptics{
	device*dev;
	spmi_device spmi;
	input_dev input;
	mutex lock;
	completion event;
	task*worker;
	uint16_t base,vmax,strength,playing;
	uint64_t start,end,next_wave;
	unsigned irq,max_play_ms,rate_us,effect_count,wave_ms;
	uint8_t repeat,mode,samples[8];
	uint8_t*predefined;
	hap_effect effects[HAP_EFFECTS],active;
	int active_id;
	bool dirty,irq_registered,worker_started,stopping,fault,configured;
}qcom_haptics;

extern int hap_configure(qcom_haptics*h);
extern int hap_upload(input_dev*input,input_ff_effect*effect,const input_ff_effect*old);
extern int hap_playback(input_dev*input,unsigned id,int value);
extern int hap_step(qcom_haptics*h,uint64_t now);
#endif
