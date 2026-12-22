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

struct clocksource;
struct completion;
struct task;
typedef struct selftest_wait{
	struct clocksource*source;
	uint64_t raw,cycles,frequency,mask;
	const char*condition,*file;
	unsigned line;
}selftest_wait;

extern selftest_wait selftest_wait_begin(const char*,const char*,unsigned);
extern uint32_t selftest_wait_budget(void);
extern void selftest_watchdog_arm(uint32_t ms);
extern void selftest_watchdog_disarm(void);
extern bool selftest_watchdog_expired(void);
extern bool selftest_wait_check(selftest_wait*,bool,const char*,...)
	__attribute__((format(printf,3,4)));
extern int selftest_completion_wait(struct completion*,const char*,const char*,unsigned);
extern int selftest_join_wait(struct task*,int*,const char*,const char*,unsigned);
extern int selftest_event_result(int,bool,const char*,const char*,unsigned);

#define selftest_wait_while_state(condition,format,...) \
	for(selftest_wait _selftest_wait=selftest_wait_begin(#condition,__FILE__,__LINE__); \
		selftest_wait_check(&_selftest_wait,!!(condition),format,##__VA_ARGS__);)
#define selftest_wait_while(...) \
	selftest_wait_while_state((__VA_ARGS__),"pending=1")
#define selftest_wait_loop_state(condition,format,...) \
	for(selftest_wait _selftest_wait=selftest_wait_begin(condition,__FILE__,__LINE__); \
		(selftest_wait_check(&_selftest_wait,true,format,##__VA_ARGS__),true);)
#define selftest_wait_loop(condition) \
	selftest_wait_loop_state(condition,"success_predicate=0")
#define selftest_wait_completion(c) \
	selftest_completion_wait((c),#c,__FILE__,__LINE__)
#define selftest_task_join(t,code) \
	selftest_join_wait((t),(code),#t,__FILE__,__LINE__)
#define selftest_wait_event(queue,condition) ({ \
	int _selftest_result=wait_event_timeout((queue),(condition),selftest_wait_budget()); \
	selftest_event_result(_selftest_result,_selftest_result?!!(condition):true,#condition,__FILE__,__LINE__); \
})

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
