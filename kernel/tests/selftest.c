/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Initdata-backed kernel self-test dispatcher. */

#define TAG "selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<value.h>
#include<stdarg.h>
#include<stdio.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/boot.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/task/task.h>
#include<kernel/task/fs.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include"../drivers/base/bus-private.h"

#define SELFTEST_SELECTOR_MAX CMDLINE_VALUE_MAX

static char driver_selectors[SELFTEST_SELECTOR_MAX];
static char memtest_argument[64];
static bool driver_selftest_requested;
static unsigned selftest_passed,selftest_failed,selftest_skipped;
static bool mm_selftest_requested;
static bool fs_selftest_requested;
static bool sched_selftest_requested;
static bool memtest_requested;
static bool kconf_selftest_requested;

/* Controlled handshake stalls reached2.5s; allow24 times that observation. */
static uint32_t selftest_wait_limit_ms=60000;
static spinlock wait_clock_lock=spinlock_initiator;
static clocksource*wait_reference;
static uint64_t wait_frequency,wait_mask;
REGISTER_CMDLINE(selftest_wait_limit){
	.key="selftest_wait_ms=",
	.type=cmd_cb_unsigned,
	.target.uint32=&selftest_wait_limit_ms,
	.val_len=sizeof(selftest_wait_limit_ms),
	.min.uint32=1,.max.uint32=1800000,
};

uint32_t selftest_wait_budget(void){return selftest_wait_limit_ms;}

static _Atomic uint64_t selftest_watchdog_deadline;
static _Atomic uint64_t selftest_watchdog_owner;

void selftest_watchdog_arm(uint32_t ms){
	task*current=task_current();
	uint64_t deadline=0;
	if(ms)deadline=timer_deadline(timer_read_milliseconds(),ms);
	__atomic_store_n(&selftest_watchdog_owner,ms&&current?task_instance(current):0,__ATOMIC_RELEASE);
	__atomic_store_n(&selftest_watchdog_deadline,deadline,__ATOMIC_RELEASE);
}

void selftest_watchdog_disarm(void){
	__atomic_store_n(&selftest_watchdog_deadline,0,__ATOMIC_RELEASE);
	__atomic_store_n(&selftest_watchdog_owner,0,__ATOMIC_RELEASE);
}

bool selftest_watchdog_expired(void){
	uint64_t deadline=__atomic_load_n(&selftest_watchdog_deadline,__ATOMIC_ACQUIRE);
	if(!deadline||timer_read_milliseconds()<deadline)return false;
	if(!__atomic_compare_exchange_n(&selftest_watchdog_deadline,&deadline,0,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return false;
	__atomic_store_n(&selftest_watchdog_owner,0,__ATOMIC_RELEASE);
	return true;
}

static void selftest_watchdog_kick(void){
	/* Only the arming selftest extends its budget; background waits must
	 * not mask a stuck owner or resurrect a concurrent disarm. */
	task*current=task_current();
	uint64_t owner=__atomic_load_n(&selftest_watchdog_owner,__ATOMIC_ACQUIRE);
	if(!current||!owner||task_instance(current)!=owner)return;
	uint64_t deadline=__atomic_load_n(&selftest_watchdog_deadline,__ATOMIC_ACQUIRE);
	while(deadline){
		uint64_t next=timer_deadline(timer_read_milliseconds(),selftest_wait_limit_ms);
		if(__atomic_compare_exchange_n(&selftest_watchdog_deadline,&deadline,next,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
	}
}

static clocksource*selftest_wait_reference(void){
	clocksource*source=__atomic_load_n(&wait_reference,__ATOMIC_ACQUIRE);
	if(source)return source;
	uintn_t flags=spinlock_lock_irqsave(&wait_clock_lock);
	source=wait_reference;
	if(!source){
		source=clocksource_get_current();
		if(source){
			wait_frequency=source->frequency;
			wait_mask=source->mask;
			__atomic_store_n(&wait_reference,source,__ATOMIC_RELEASE);
		}
	}
	spinlock_unlock_irqrestore(&wait_clock_lock,flags);
	return source;
}

selftest_wait selftest_wait_begin(const char*condition,const char*file,unsigned line){
	clocksource*source=selftest_wait_reference();
	return (selftest_wait){.source=source,.raw=source?source->read(source):0,
		.frequency=source?wait_frequency:0,.mask=source?wait_mask:0,
		.condition=condition,.file=file,.line=line};
}

bool selftest_wait_check(selftest_wait*wait,bool pending,const char*format,...){
	if(!pending)return false;
	selftest_watchdog_kick();
	if(!wait->source||!wait->frequency)
		panic("selftest wait failed: %s at %s:%u; last state=no reference clock",
			wait->condition,wait->file,wait->line);
	uint64_t raw=wait->source->read(wait->source);
	wait->cycles+=(raw-wait->raw)&wait->mask;
	wait->raw=raw;
	uint64_t elapsed=wait->cycles/wait->frequency*1000+
		wait->cycles%wait->frequency*1000/wait->frequency;
	if(elapsed<selftest_wait_limit_ms)return true;
	char state[192];
	va_list args;
	va_start(args,format);
	vsnprintf(state,sizeof(state),format,args);
	va_end(args);
	sched_dump_waiters();
	panic("selftest wait expired: %s at %s:%u; last state=%s; elapsed=%llu limit=%u ms",
		wait->condition,wait->file,wait->line,state,
		(unsigned long long)elapsed,selftest_wait_limit_ms);
}

int selftest_completion_wait(completion*c,const char*condition,const char*file,unsigned line){
	if(c){
		uintn_t flags=spinlock_lock_irqsave(&c->lock);
		if(c->all||c->done){
			if(!c->all)c->done--;
			spinlock_unlock_irqrestore(&c->lock,flags);
			selftest_watchdog_kick();
			return 0;
		}
		spinlock_unlock_irqrestore(&c->lock,flags);
	}
	int result=wait_for_completion_timeout(c,selftest_wait_limit_ms);
	if(result){
		sched_dump_waiters();
		panic("selftest wait failed: %s at %s:%u; last completion=%s done=%u all=%u result=%d limit=%u ms",
		condition,file,line,c?c->wait.name:"null",c?__atomic_load_n(&c->done,__ATOMIC_ACQUIRE):0,
		c?__atomic_load_n(&c->all,__ATOMIC_ACQUIRE):0,result,selftest_wait_limit_ms);
	}
	selftest_watchdog_kick();
	return 0;
}

int selftest_event_result(int result,bool observed,const char*condition,const char*file,unsigned line){
	if(result||!observed){
		sched_dump_waiters();
		panic("selftest event wait failed: %s at %s:%u; last result=%d observed=%u limit=%u ms",
			condition,file,line,result,(unsigned)observed,selftest_wait_limit_ms);
	}
	selftest_watchdog_kick();
	return 0;
}

int selftest_join_wait(task*t,int*code,const char*condition,const char*file,unsigned line){
	selftest_wait wait=selftest_wait_begin(condition,file,line);
	if(!t)panic("selftest join: %s at %s:%u; last task=null",condition,file,line);
	for(;;){
		sched_lock_acquire();
		task_state state=t->state;
		bool oncpu=t->oncpu;
		pid_t pid=t->pid;
		bool exited=(state==TASK_ZOMBIE||state==TASK_DEAD)&&!oncpu;
		sched_lock_release();
		if(exited)break;
		selftest_wait_check(&wait,true,"pid=%d state=%u oncpu=%u",pid,(unsigned)state,oncpu);
		task_msleep(1);
	}
	int result=task_join(t,code);
	if(result)panic("selftest join failed: %s at %s:%u; last result=%d",condition,file,line,result);
	return 0;
}

static int selftest_wait_condition_control(void){
	unsigned observed=0;
	selftest_wait_while_state(observed!=1,"observed=%u expected=1",observed)
		task_msleep(1);
	return EIO;
}

static int selftest_wait_completion_control(void){
	completion empty=completion_initiator("deliberately-empty-completion");
	return selftest_wait_completion(&empty);
}

static int selftest_wait_error_control(void){return selftest_wait_completion(NULL);}

static int selftest_wait_event_control(void){
	wait_queue empty=wait_queue_initiator("deliberately-empty-event");
	bool observed=false;
	return selftest_wait_event(&empty,observed);
}

REGISTER_DRIVER_SELFTEST(guard_condition_control,"selftest-wait-condition",
	"Missing condition diagnostic control",selftest_wait_condition_control,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(guard_completion_control,"selftest-wait-completion",
	"Missing completion diagnostic control",selftest_wait_completion_control,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(guard_error_control,"selftest-wait-error",
	"Completion error diagnostic control",selftest_wait_error_control,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(guard_event_control,"selftest-wait-event",
	"Missing event diagnostic control",selftest_wait_event_control,SELFTEST_EXPLICIT);

bool selftest_requested(void){
	/* Deferred tests still follow the normal init handshake. */
	return driver_selftest_requested||mm_selftest_requested||fs_selftest_requested||
		sched_selftest_requested||memtest_requested;
}

static void driver_selftest_cmdline(cmdline_argument*argument){
	(void)argument;
	driver_selftest_requested=true;
}

REGISTER_CMDLINE(driver_selftest){
	.key="driver_selftest=",
	.type=cmd_cb_str,
	.callback.func=driver_selftest_cmdline,
	.target.ptr=driver_selectors,
	.val_len=sizeof(driver_selectors),
};

REGISTER_CMDLINE(mm_selftest){
	.key="mm_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&mm_selftest_requested,
	.val_len=sizeof(mm_selftest_requested),
};

REGISTER_CMDLINE(fs_selftest){
	.key="fs_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&fs_selftest_requested,
	.val_len=sizeof(fs_selftest_requested),
};

REGISTER_CMDLINE(sched_selftest){
	.key="sched_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&sched_selftest_requested,
	.val_len=sizeof(sched_selftest_requested),
};

REGISTER_CMDLINE(kconf_selftest){
	.key="kconf_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&kconf_selftest_requested,
	.val_len=sizeof(kconf_selftest_requested),
};

static void memtest_cmdline(cmdline_argument*argument){
	(void)argument;
	memtest_requested=true;
}

REGISTER_CMDLINE(memtest){
	.key="memtest=",
	.type=cmd_cb_str,
	.callback.func=memtest_cmdline,
	.target.ptr=memtest_argument,
	.val_len=sizeof(memtest_argument),
};

static bool selftest_token_equal(
	const char*token,size_t length,const char*selector
){
	return selector&&strlen(selector)==length&&
		strncmp(token,selector,length)==0;
}

static bool selftest_selector_has(const char*value,const char*selector){
	const char*token=value,*end;
	if(unlikely(!value||!selector||!*selector))return false;
	while(*token){
		while(*token==',')token++;
		if(!*token)break;
		end=strchr(token,',');
		if(!end)end=token+strlen(token);
		if(selftest_token_equal(token,(size_t)(end-token),selector))return true;
		token=end;
	}
	return false;
}

static bool selftest_selector_excludes(const char*value,const char*selector){
	const char*token=value,*end;
	size_t selector_length;
	if(unlikely(!value||!selector||!*selector))return false;
	selector_length=strlen(selector);
	while(*token){
		while(*token==',')token++;
		if(!*token)break;
		end=strchr(token,',');
		size_t length=end?(size_t)(end-token):strlen(token);
		if(length==selector_length+1&&token[0]=='-'&&
			!strncmp(token+1,selector,selector_length))return true;
		token=end?end+1:token+length;
	}
	return false;
}

static bool selftest_command_requested(const char*command){
	if(!strcmp(command,"mm_selftest"))return mm_selftest_requested;
	if(!strcmp(command,"fs_selftest"))return fs_selftest_requested;
	if(!strcmp(command,"sched_selftest"))return sched_selftest_requested;
	if(!strcmp(command,"memtest"))return memtest_requested;
	if(!strcmp(command,"kconf_selftest"))return kconf_selftest_requested;
	return false;
}

const char*selftest_get_argument(const char*command){
	if(!command)return NULL;
	if(!strcmp(command,"memtest")&&memtest_requested)return memtest_argument;
	return NULL;
}

static bool selftest_is_registered_driver(const char*token,size_t length){
	FOREACH_INITDATA(INITDATA_SELFTEST,item){
		const selftest_entry*entry=item.data->value;
		if(entry&&(entry->flags&SELFTEST_DRIVER)&&selftest_token_equal(token,length,entry->selector))return true;
	}
	return false;
}

static void selftest_warn_unknown(const char*value){
	const char*token=value,*end;
	while(token&&*token){
		while(*token==',')token++;
		if(!*token)break;
		end=strchr(token,',');
		if(!end)end=token+strlen(token);
		if(!selftest_is_registered_driver(token,(size_t)(end-token)))
			log_warn("unknown driver self test: %.*s",(int)(end-token),token);
		token=end;
	}
}

#ifdef CONFIG_SELFTEST
/* What a test may borrow from the thread it runs on and has to give back. */
typedef struct selftest_identity{
	uid_t uid,euid,suid;
	gid_t gid,egid,sgid;
	uint32_t ngroups,securebits;
	gid_t groups[TASK_NGROUPS];
	uint64_t cap_permitted,cap_effective,cap_inheritable,cap_bounding,cap_ambient;
	bool keep_caps,no_new_privs;
	uint8_t aux_role,aux_role_pending;
	const void*security,*cred_security,*perm_override,*seccomp;
	const void*namespaces[NS_INDEX_MAX],*time_for_children,*pid_for_children;
	const void*root,*cwd;
	mode_t umask;
}selftest_identity;

static void selftest_identity_read(selftest_identity*id){
	task*t=task_current();
	memzero(id,sizeof(*id));
	if(!t)return;
	id->uid=t->uid,id->euid=t->euid,id->suid=t->suid;
	id->gid=t->gid,id->egid=t->egid,id->sgid=t->sgid;
	id->ngroups=t->ngroups,id->securebits=t->securebits;
	memcpy(id->groups,t->groups,sizeof(id->groups[0])*MIN(t->ngroups,(uint32_t)TASK_NGROUPS));
	id->cap_permitted=t->cap_permitted,id->cap_effective=t->cap_effective;
	id->cap_inheritable=t->cap_inheritable,id->cap_bounding=t->cap_bounding;
	id->cap_ambient=t->cap_ambient;
	id->keep_caps=t->keep_caps,id->no_new_privs=t->no_new_privs;
	id->aux_role=t->aux_role,id->aux_role_pending=t->aux_role_pending;
	id->security=t->security,id->cred_security=t->cred_security;
	id->perm_override=t->perm_override,id->seccomp=t->seccomp;
	if(t->nsproxy){
		memcpy(id->namespaces,t->nsproxy->ns,sizeof(id->namespaces));
		id->time_for_children=t->nsproxy->time_for_children;
		id->pid_for_children=t->nsproxy->pid_for_children;
	}
	if(t->fs)id->root=t->fs->root,id->cwd=t->fs->cwd,id->umask=t->fs->umask;
}

static bool selftest_identity_kept(const selftest_identity*before,const char*selector){
	selftest_identity after;
	bool kept=true;
	selftest_identity_read(&after);
#define KEPT(field) do{if(memcmp(&before->field,&after.field,sizeof(after.field))){ \
		log_error("FAIL: %s changed the test thread's %s",selector,#field);kept=false;}}while(0)
	KEPT(uid);KEPT(euid);KEPT(suid);KEPT(gid);KEPT(egid);KEPT(sgid);
	KEPT(ngroups);KEPT(groups);KEPT(securebits);KEPT(keep_caps);KEPT(no_new_privs);
	KEPT(cap_permitted);KEPT(cap_effective);KEPT(cap_inheritable);KEPT(cap_bounding);KEPT(cap_ambient);
	KEPT(aux_role);KEPT(aux_role_pending);
	KEPT(security);KEPT(cred_security);KEPT(perm_override);KEPT(seccomp);
	KEPT(namespaces);KEPT(time_for_children);KEPT(pid_for_children);
	KEPT(root);KEPT(cwd);KEPT(umask);
#undef KEPT
	return kept;
}
#endif

static int selftest_run_one(const selftest_entry*entry){
	int r;
	uint64_t start;
	if(unlikely(!entry||!entry->run||!entry->description))return EINVAL;
	(void)selftest_wait_reference();
	log_debug("starting %s",entry->selector);
	start=timer_read_milliseconds();
	if(!(entry->flags&SELFTEST_NO_BUS_FLUSH))device_bus_flush();
#ifdef CONFIG_SELFTEST
	selftest_identity identity;
	selftest_identity_read(&identity);
#endif
	r=entry->run();
	log_debug("finished %s in %llu ms",entry->selector,
		(unsigned long long)(timer_read_milliseconds()-start));
#ifdef CONFIG_SELFTEST
	if(!selftest_identity_kept(&identity,entry->selector))r=EPERM;
#endif
	if(!r){
		selftest_passed++;
		log_debug("%s passed",entry->description);
		log_debug("selector %s passed",entry->selector);
		return 0;
	}
	if((r==ENODEV&&(entry->flags&SELFTEST_ALLOW_ENODEV))||(r==ENOTSUP&&(entry->flags&SELFTEST_ALLOW_ENOTSUP))){
		selftest_skipped++;
		log_info("SKIP: %s: %s",entry->description,strerror(r));
		return 0;
	}
	selftest_failed++;
	log_error("FAIL: %s: %s",entry->description,strerror(r));
	return r;
}

static bool selftest_all_drivers_selected(void){
	if(!driver_selftest_requested)return false;
	if(!driver_selectors[0])return true;
	return selftest_selector_has(driver_selectors,"all")||
		selftest_selector_has(driver_selectors,"yes")||
		selftest_selector_has(driver_selectors,"1")||
		selftest_selector_has(driver_selectors,"true");
}

static bool selftest_driver_selected(const selftest_entry*entry,const char*selectors,bool all){
	if(selftest_selector_excludes(selectors,entry->selector))return false;
	return (all&&!(entry->flags&SELFTEST_EXPLICIT))||
		selftest_selector_has(selectors,entry->selector);
}

static bool selftest_entry_selected(const selftest_entry*entry,
	bool all_drivers,bool have_drivers
){
	if(entry->flags&SELFTEST_DRIVER)
		return have_drivers&&selftest_driver_selected(entry,driver_selectors,all_drivers);
	return selftest_command_requested(entry->command);
}

static int selftest_deferred_task(void*arg){
	bool all_drivers=selftest_all_drivers_selected();
	bool have_drivers=all_drivers||(driver_selftest_requested&&driver_selectors[0]!=0);
	(void)arg;
	while(!kernel_boot_completed())task_msleep(10);
	FOREACH_INITDATA(INITDATA_SELFTEST,item){
		const selftest_entry*entry=item.data->value;
		if(!entry||!(entry->flags&SELFTEST_DEFER))continue;
		if(selftest_entry_selected(entry,all_drivers,have_drivers))
			(void)selftest_run_one(entry);
	}
	log_info("selftest summary: %u passed, %u failed",selftest_passed,selftest_failed);
	if(selftest_skipped)log_info("selftests skipped: %u",selftest_skipped);
	return 0;
}

static int selftest_selection_test(void){
	selftest_entry entry={.selector="fault-probe",.flags=SELFTEST_DRIVER|SELFTEST_EXPLICIT};
	if(selftest_driver_selected(&entry,"all",true)||
		selftest_driver_selected(&entry,"",true)||
		selftest_driver_selected(&entry,"other-fault-probe",false)||
		selftest_driver_selected(&entry,"fault-probe-other",false)||
		!selftest_driver_selected(&entry,"fault-probe",false)||
		!selftest_driver_selected(&entry,"other,fault-probe,last",false))return EIO;
	entry.flags=SELFTEST_DRIVER;
	if(!selftest_driver_selected(&entry,"all",true))return EIO;
	if(selftest_driver_selected(&entry,"all,-fault-probe",true))return EIO;
	entry.selector="other-probe";
	if(!selftest_driver_selected(&entry,"all,-fault-probe",true))return EIO;
	log_debug("selftest selection: 9 checks, 0 failures");
	return 0;
}
REGISTER_DRIVER_SELFTEST(selftest_selection,"selftest-selection","Explicit selftest selection",
	selftest_selection_test,SELFTEST_DEFAULT);

static void selftest_run_requested(void){
	bool all_drivers=selftest_all_drivers_selected();
	bool have_drivers=all_drivers||(driver_selftest_requested&&driver_selectors[0]!=0);
	bool deferred=false;
	selftest_passed=0;
	selftest_failed=0;
	selftest_skipped=0;

#ifndef CONFIG_FULL_SELFTEST
#ifndef CONFIG_EFI_STORAGE_PASSTHRU_SELFTEST
	if(have_drivers)log_info("unavailable driver integration selftests skipped: disabled in configuration");
#endif
	if(fs_selftest_requested)log_info("filesystem selftests skipped: disabled in configuration");
#endif
#ifndef CONFIG_MM_SELFTEST
	if(mm_selftest_requested||memtest_requested)log_info("memory selftests skipped: disabled in configuration");
#endif
#ifndef CONFIG_SCHED_SELFTEST
	if(sched_selftest_requested)log_info("scheduler selftests skipped: disabled in configuration");
#endif
#ifndef CONFIG_FULL_SELFTEST
	if(kconf_selftest_requested)log_info("kconf selftests skipped: disabled in configuration");
#endif
	if(have_drivers&&!all_drivers)selftest_warn_unknown(driver_selectors);

	FOREACH_INITDATA(INITDATA_SELFTEST,item){
		const selftest_entry*entry=item.data->value;
		if(unlikely(!entry||!entry->selector||!entry->command))continue;
		if(!selftest_entry_selected(entry,all_drivers,have_drivers))continue;
		if(entry->flags&SELFTEST_DEFER)deferred=true;
		else (void)selftest_run_one(entry);
	}
	if(deferred){
		task*worker=task_create_kernel_ex("selftest-deferred",selftest_deferred_task,
			NULL,TASK_PRIORITY_DEFAULT,true);
		if(!worker||task_start(worker)){
			log_error("cannot start deferred selftests");
			log_info("selftest summary: %u passed, %u failed",selftest_passed,selftest_failed);
			if(selftest_skipped)log_info("selftests skipped: %u",selftest_skipped);
		}
	}else{
		log_info("selftest summary: %u passed, %u failed",selftest_passed,selftest_failed);
		if(selftest_skipped)log_info("selftests skipped: %u",selftest_skipped);
	}
}

REGISTER_PROBE_INIT(selftest_run_requested);
