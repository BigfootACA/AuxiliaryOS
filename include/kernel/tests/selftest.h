/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Initdata-backed kernel self-test registry. */

#ifndef _KERNEL_TESTS_SELFTEST_H
#define _KERNEL_TESTS_SELFTEST_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

typedef int(*selftest_callback)(void);

typedef enum selftest_flags{
	SELFTEST_DEFAULT       = 0,
	SELFTEST_DRIVER        = BIT(0),
	SELFTEST_ALLOW_ENODEV  = BIT(1),
	SELFTEST_ALLOW_ENOTSUP = BIT(2),
	SELFTEST_NO_BUS_FLUSH  = BIT(3),
	SELFTEST_DEFER         = BIT(4),
	SELFTEST_EXPLICIT      = BIT(5),
}selftest_flags;

typedef struct selftest_entry{
	const char*selector;
	const char*command;
	const char*description;
	selftest_callback run;
	uint32_t flags;
}selftest_entry;

extern const char*selftest_get_argument(const char*command);
extern bool selftest_requested(void);

#if defined(INITDATA)&&defined(HAVE_initdata_type)
#define REGISTER_SELFTEST(_id,_selector,_command,_description,_run,_flags) \
	static const selftest_entry selftest_##_id={ \
		.selector=(_selector),\
		.command=(_command),\
		.description=(_description),\
		.run=(_run),\
		.flags=(_flags),\
	}; \
	INITDATA(selftest_##_id,INITDATA_SELFTEST,&selftest_##_id)

#define REGISTER_DRIVER_SELFTEST(_id,_selector,_description,_run,_flags) \
	REGISTER_SELFTEST(_id,_selector,"driver_selftest",_description,_run,(_flags)|SELFTEST_DRIVER)
#endif

#endif
