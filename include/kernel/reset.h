/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_RESET_H
#define _KERNEL_RESET_H
#ifdef __cplusplus
extern "C"{
#endif

typedef struct reset_control reset_control;
typedef struct reset_controller reset_controller;
typedef struct reset_controller_ops reset_controller_ops;

#if defined(HAVE_device)&&defined(HAVE_uint32_t)&&defined(HAVE_bool)
struct reset_controller_ops{
	int(*assert_reset)(reset_controller*controller,uint32_t id);
	int(*deassert_reset)(reset_controller*controller,uint32_t id);
	int(*status)(reset_controller*controller,uint32_t id);
};

struct reset_controller{
	device*dev;
	const reset_controller_ops*ops;
	uint32_t count;
	void*private;
	reset_controller*next;
	bool registered;
};

struct reset_control{
	reset_controller*controller;
	device*consumer;
	uint32_t id;
	reset_control*next;
};

extern int reset_controller_register(reset_controller*controller);
extern int reset_controller_unregister(reset_controller*controller);
extern reset_control*reset_control_get(device*consumer,const char*name);
extern reset_control*reset_control_get_optional(device*consumer,const char*name);
extern void reset_control_put(reset_control*control);
extern int reset_control_assert(reset_control*control);
extern int reset_control_deassert(reset_control*control);
extern int reset_control_status(reset_control*control);
extern int reset_control_reset(reset_control*control);
#endif

#ifdef __cplusplus
}
#endif
#endif
