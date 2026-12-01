/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-composite"
#include<errno.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include"composite.h"

static mutex switch_lock=mutex_initiator("usb-switch");
static usb_composite_switch status;
static char target[CMDLINE_VALUE_MAX];
static unsigned test_seconds;
static workqueue*change_queue;
static delayed_work fallback_work;
static void(*notify_change)(void);
static bool recovering;
static char change_selection[CMDLINE_VALUE_MAX];
static char previous_selection[CMDLINE_VALUE_MAX];
static char fallback_selection[CMDLINE_VALUE_MAX];

REGISTER_CMDLINE(usb_gadget_test_timeout){
	.key="usb_gadget_test_timeout=",.type=cmd_cb_unsigned,
	.target.uint32=&test_seconds,.val_len=sizeof(test_seconds),
	.min.uint32=0,.max.uint32=3600,
};

static void publish(work_struct*work){
	(void)work;
	if(notify_change)notify_change();
}

static DECLARE_WORK(publish_work,publish);

static void change(work_struct*work){
	uint64_t generation,deadline;
	int r;
	bool restore_failed=false;
	(void)work;
	mutex_lock_uninterruptible(&switch_lock);
	if(!status.pending){mutex_unlock(&switch_lock);return;}
	generation=status.generation;deadline=status.deadline;
	strlcpy(change_selection,target,sizeof(change_selection));
	mutex_unlock(&switch_lock);
	publish(NULL);
	log_debug("switch %llu to '%s'", (unsigned long long)generation,
		  change_selection);
	if(usb_composite_get_functions(previous_selection,sizeof(previous_selection)))
		strlcpy(previous_selection,"adb",sizeof(previous_selection));
	r=usb_composite_set_functions_until(change_selection,deadline);
	if(r&&r!=EINVAL&&r!=ENOENT){
		int restore=usb_composite_set_functions(previous_selection);
		restore_failed=restore!=0;
		if(restore)log_error("restore '%s' after failed switch: %s",
			previous_selection,strerror(restore));
	}
	mutex_lock_uninterruptible(&switch_lock);
	if(status.generation==generation){
		status.pending=false;
		status.error=r;
		if(r){
			status.testing=false;status.deadline=0;
			if(restore_failed){
				status.pending=true;recovering=true;
				strlcpy(target,previous_selection,sizeof(target));
				queue_delayed_work(change_queue,&fallback_work,100);
			}else{recovering=false;cancel_delayed_work(&fallback_work);}
		}
	}
	mutex_unlock(&switch_lock);
	if(r)log_error("switch %llu failed: %s",(unsigned long long)generation,strerror(r));
	publish(NULL);
	if (!r)
		log_debug("switch %llu applied", (unsigned long long)generation);
}

static DECLARE_WORK(change_work,change);

static void fallback(work_struct*work){
	uint64_t generation;
	int r;
	bool expired=false;
	(void)work;
	mutex_lock_uninterruptible(&switch_lock);
	if(recovering){
		generation=status.generation;
		strlcpy(fallback_selection,target,sizeof(fallback_selection));
	}else if(!status.pending&&status.testing&&timer_read_milliseconds()>=status.deadline){
		generation=++status.generation;
		status.testing=false;status.pending=true;status.deadline=0;
		recovering=true;expired=true;
		strlcpy(target,"adb",sizeof(target));
		strlcpy(fallback_selection,target,sizeof(fallback_selection));
	}else{mutex_unlock(&switch_lock);return;}
	mutex_unlock(&switch_lock);
	if(expired)log_warn("unconfirmed composition expired; restoring adb");
	else log_warn("retrying composition restore '%s'",fallback_selection);
	r=usb_composite_set_functions(fallback_selection);
	mutex_lock_uninterruptible(&switch_lock);
	if(status.generation==generation){
		if(r){status.error=r;queue_delayed_work(change_queue,&fallback_work,100);}
		else{
			status.pending=false;status.deadline=0;recovering=false;
			if(expired)status.error=ETIMEDOUT;
		}
	}
	mutex_unlock(&switch_lock);
	publish(NULL);
	if(r)log_error("restore '%s' failed: %s",fallback_selection,strerror(r));
	else
		log_debug("composition '%s' restored", fallback_selection);
}

static DECLARE_DELAYED_WORK(fallback_work,fallback);

int usb_composite_request_functions(const char*selection,unsigned seconds,uint64_t*generation){
	int r;
	if(seconds>3600U)return EINVAL;
	mutex_lock_uninterruptible(&switch_lock);
	if(status.pending||status.testing){r=EBUSY;goto out;}
	seconds=seconds?:test_seconds;
	if(selection&&!strcmp(selection,"none")&&!seconds){r=EINVAL;goto out;}
	if((r=usb_composite_validate_functions(selection)))goto out;
	if(!change_queue)change_queue=alloc_ordered_workqueue("usb-switch",0);
	if(!change_queue){r=ENOMEM;goto out;}
	strlcpy(target,selection,sizeof(target));
	status.generation++;
	status.pending=true;status.testing=seconds!=0;status.error=0;
	status.deadline=seconds?timer_read_milliseconds()+(uint64_t)seconds*1000U:0;
	recovering=false;
	if(generation)*generation=status.generation;
	if(seconds)queue_delayed_work(change_queue,&fallback_work,seconds*1000U);
	queue_work(change_queue,&change_work);
	r=0;
out:
	mutex_unlock(&switch_lock);
	return r;
}

int usb_composite_confirm(uint64_t generation){
	int r=0;
	mutex_lock_uninterruptible(&switch_lock);
	if(status.pending)r=EBUSY;
	else if(!status.testing||generation!=status.generation)r=ESTALE;
	else if(status.error)r=status.error;
	else if(timer_read_milliseconds()>=status.deadline)r=ETIMEDOUT;
	else if(!usb_composite_is_configured())r=ENOTCONN;
	else{
		status.testing=false;status.deadline=0;
		cancel_delayed_work(&fallback_work);
	}
	mutex_unlock(&switch_lock);
	if(!r)schedule_work(&publish_work);
	return r;
}

void usb_composite_switch_status(usb_composite_switch*value){
	mutex_lock_uninterruptible(&switch_lock);
	*value=status;
	mutex_unlock(&switch_lock);
}

#ifdef CONFIG_SELFTEST
int usb_composite_selftest_expire(uint64_t generation,bool confirmed){
	int r=0;
	mutex_lock_uninterruptible(&switch_lock);
	bool armed=delayed_work_pending(&fallback_work);
	if(status.generation!=generation||
		(confirmed?(status.pending||status.testing||armed):(!status.testing||!armed))
	)r=EINVAL;
	else{
		if(!confirmed)status.deadline=timer_read_milliseconds();
		bool previous=mod_delayed_work(change_queue,&fallback_work,0);
		if(confirmed?previous:!previous)r=EIO;
	}
	mutex_unlock(&switch_lock);
	if(!r&&confirmed)(void)flush_delayed_work(&fallback_work);
	return r;
}
#endif

void usb_composite_switch_notify(void(*notify)(void)){
	notify_change=notify;
}
