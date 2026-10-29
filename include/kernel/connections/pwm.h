/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_PWM_H
#define _KERNEL_PWM_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/spinlock.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct pwm_chip pwm_chip;
typedef struct pwm_device pwm_device;
typedef struct pwm_state pwm_state;
typedef struct pwm_ops pwm_ops;
typedef struct pwm_pattern_entry{
	uint64_t duty_cycle_ns;
	unsigned raw_value;
	unsigned duration_ms;
}pwm_pattern_entry;
typedef pwm_device*(*pwm_of_xlate_fn)(
	pwm_chip*chip,const uint32_t*args,unsigned count
);

#define PWM_POLARITY_INVERTED BIT(0)
#define PWM_PATTERN_LOOP BIT(0)
#define PWM_PATTERN_RAMP_UP BIT(1)
#define PWM_PATTERN_REVERSE BIT(2)
#define PWM_PATTERN_PAUSE_HI BIT(3)
#define PWM_PATTERN_PAUSE_LO BIT(4)
#define PWM_PATTERN_NO_TABLE BIT(5)
#define PWM_PATTERN_RAW BIT(6)
#define PWM_PATTERN_FLAGS_MASK 0x7fU

struct pwm_state{
	uint64_t period_ns;
	uint64_t duty_cycle_ns;
	bool enabled;
	bool polarity_inversed;
};
struct pwm_ops{
	int(*request)(pwm_chip*chip,pwm_device*pwm);
	void(*free)(pwm_chip*chip,pwm_device*pwm);
	int(*apply)(pwm_chip*chip,pwm_device*pwm,const pwm_state*state);
	int(*get_state)(pwm_chip*chip,pwm_device*pwm,pwm_state*state);
	int(*apply_pattern)(pwm_chip*chip,pwm_device*pwm,const pwm_state*state,
		const pwm_pattern_entry*pattern,unsigned count,unsigned flags);
};
struct pwm_device{
	pwm_chip*chip;
	unsigned hwpwm;
	unsigned index;
	const char*label;
	pwm_state state;
	pwm_state args;
	bool requested;
	bool args_valid;
};
struct pwm_chip{
	const char*name;
	device*dev;
	unsigned npwm;
	pwm_device*pwms;
	const pwm_ops*ops;
	pwm_of_xlate_fn of_xlate;
	unsigned of_cells;
	spinlock lock;
	pwm_chip*next;
	bool registered;
};

extern int pwmchip_add(pwm_chip*chip);
extern int pwmchip_remove(pwm_chip*chip);
extern pwm_device*pwm_get(device*consumer,const char*con_id);
extern pwm_device*pwm_get_from_node(device*consumer,of_node*node,const char*con_id);
extern void pwm_put(pwm_device*pwm);
extern int pwm_request(pwm_device*pwm,const char*label);
extern void pwm_free(pwm_device*pwm);
extern int pwm_apply_state(pwm_device*pwm,const pwm_state*state);
extern int pwm_apply_pattern(pwm_device*pwm,const pwm_state*state,
	const pwm_pattern_entry*pattern,unsigned count,unsigned flags);
extern int pwm_get_state(pwm_device*pwm,pwm_state*state);
extern int pwm_init_state(pwm_device*pwm,pwm_state*state);
extern int pwm_enable(pwm_device*pwm);
extern void pwm_disable(pwm_device*pwm);

#endif
