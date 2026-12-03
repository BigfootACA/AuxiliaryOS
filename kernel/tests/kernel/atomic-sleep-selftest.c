/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "atomic-sleep-test"
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/irq.h>
#include<kernel/task/sync.h>
#include<irqflags.h>

static unsigned passed,failed;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static __attribute__((noinline)) int atomic_sleep_mutex_probe(mutex*lock){
	int result=mutex_lock_uninterruptible_timeout(lock,0);
	asm volatile("":::"memory");
	return result;
}

static __attribute__((noinline)) int atomic_sleep_selftest_run(void){
	spinlock lock=spinlock_initiator;
	mutex immediate;
	spinlock_init(&lock);
	unsigned warnings=might_sleep_warning_count();
#if defined(CONFIG_DEBUG_ATOMIC_SLEEP)
	unsigned expected=1;
#else
	unsigned expected=0;
#endif
	uintn_t flags;
	passed=failed=0;
	log_debug("atomic sleep probe: initial-normal");
	might_sleep();
	check(might_sleep_warning_count()==warnings,
		"sleeping call outside atomic context is quiet");
	log_debug("atomic sleep probe: spinlock");
	spinlock_lock(&lock);
	might_sleep();
	spinlock_unlock(&lock);
	check(might_sleep_warning_count()==warnings+expected,
		"spinlock diagnostic matches detector configuration");
	warnings=might_sleep_warning_count();
	log_debug("atomic sleep probe: user-frame-spinlock");
	task*current=task_current();
	task_scope scope=current->scope;
	cpu_context*frame=current->user_frame;
	flags=spinlock_lock_irqsave(&lock);
	current->scope=TASK_USER;
	current->user_frame=&current->ctx;
	might_sleep();
	current->user_frame=frame;
	current->scope=scope;
	spinlock_unlock_irqrestore(&lock,flags);
	check(might_sleep_warning_count()==warnings+expected,
		"a user frame cannot hide a sleeping call under a spinlock");
	warnings=might_sleep_warning_count();
	log_debug("atomic sleep probe: irq-save");
	flags=irq_save();
	might_sleep();
	irq_restore(flags);
	check(might_sleep_warning_count()==warnings+expected,
		"explicit IRQ-save diagnostic matches detector configuration");
	warnings=might_sleep_warning_count();
	flags=arch_local_irq_save();
	might_sleep();
	arch_local_irq_restore(flags);
	check(might_sleep_warning_count()==warnings,
		"raw exception masking is quiet unless it enters an atomic scope");
	mutex_init(&immediate,"atomic-sleep-zero-timeout");
	warnings=might_sleep_warning_count();
	flags=irq_save();
	log_debug("atomic sleep probe: zero-timeout-mutex");
	int immediate_result=atomic_sleep_mutex_probe(&immediate);
	irq_restore(flags);
	check(!immediate_result,"zero-timeout mutex acquires an unlocked mutex");
	check(might_sleep_warning_count()==warnings+expected,
		"zero-timeout mutex acquisition emits one sleep diagnostic");
	if(!immediate_result)mutex_unlock(&immediate);
	warnings=might_sleep_warning_count();
	log_debug("atomic sleep probe: final-normal");
	might_sleep();
	check(might_sleep_warning_count()==warnings,
		"the same call outside the lock does not warn again");
	log_info("atomic sleep self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(atomic_sleep,"atomic-sleep",
	"atomic-context sleeping detector",atomic_sleep_selftest_run,SELFTEST_DEFAULT);
