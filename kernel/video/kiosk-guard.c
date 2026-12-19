/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "kiosk-guard"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/boot-info.h>
#include<kernel/video/kiosk-guard.h>

#define KIOSK_GUARD_PATH "/kernel/kiosk"

static spinlock kiosk_guard_lock=spinlock_initiator;
static kiosk_guard_status kiosk_guard={
	.state=KIOSK_GUARD_NORMAL,.profile=KIOSK_GUARD_PROFILE_NORMAL,
	.generation=1,.display_epoch=1,.input_epoch=1,.online_app_only=false,
};
static ipcbus_kmethod*kiosk_status_method;
static ipcbus_kmethod*kiosk_activate_method;
static ipcbus_kmethod*kiosk_recover_method;

extern void fbdev_kiosk_guard_transition(void);
extern int hid_ipcbus_guard_transition(void);
extern void hidraw_kiosk_guard_transition(void);
extern void input_ipcbus_guard_transition(void);

/* Stage 2 replaces this with validation of a kernel-issued capability. */
static bool kiosk_coordinator_capability_valid(void){
	return false;
}

static uint64_t kiosk_next(uint64_t value){
	value++;
	return value?:1;
}

static int kiosk_guard_fence_devices(void){
	int result=0,r;
	fbdev_kiosk_guard_transition();
	r=hid_ipcbus_guard_transition();
	if(r&&!result)result=r;
	hidraw_kiosk_guard_transition();
	input_ipcbus_guard_transition();
	return result;
}

int kiosk_guard_status_get(kiosk_guard_status*status){
	uintn_t flags;
	if(!status)return EINVAL;
	flags=spinlock_lock_irqsave(&kiosk_guard_lock);
	*status=kiosk_guard;
	spinlock_unlock_irqrestore(&kiosk_guard_lock,flags);
	return 0;
}

int kiosk_guard_display_check(const void*owner){
	kiosk_guard_status status;
	(void)owner;
	if(kiosk_guard_status_get(&status))return EIO;
	return status.state==KIOSK_GUARD_NORMAL?0:EPERM;
}

int kiosk_guard_input_check(bool synthetic){
	kiosk_guard_status status;
	(void)synthetic;
	if(kiosk_guard_status_get(&status))return EIO;
	return status.state==KIOSK_GUARD_NORMAL?0:EPERM;
}

int kiosk_guard_activate(void){
	uintn_t flags;
	int r;
	if(!kiosk_coordinator_capability_valid())return EPERM;
	flags=spinlock_lock_irqsave(&kiosk_guard_lock);
	if(kiosk_guard.state==KIOSK_GUARD_KIOSK_ACTIVE){
		spinlock_unlock_irqrestore(&kiosk_guard_lock,flags);
		return EALREADY;
	}
	kiosk_guard.state=KIOSK_GUARD_KIOSK_ACTIVE;
	kiosk_guard.generation=kiosk_next(kiosk_guard.generation);
	kiosk_guard.display_epoch=kiosk_next(kiosk_guard.display_epoch);
	kiosk_guard.input_epoch=kiosk_next(kiosk_guard.input_epoch);
	spinlock_unlock_irqrestore(&kiosk_guard_lock,flags);
	r=kiosk_guard_fence_devices();
	return r;
}

int kiosk_guard_recover(void){
	uintn_t flags;
	int r;
	if(!kiosk_coordinator_capability_valid())return EPERM;
	flags=spinlock_lock_irqsave(&kiosk_guard_lock);
	kiosk_guard.state=KIOSK_GUARD_RECOVERY_LOCKED;
	kiosk_guard.generation=kiosk_next(kiosk_guard.generation);
	kiosk_guard.display_epoch=kiosk_next(kiosk_guard.display_epoch);
	kiosk_guard.input_epoch=kiosk_next(kiosk_guard.input_epoch);
	spinlock_unlock_irqrestore(&kiosk_guard_lock,flags);
	r=kiosk_guard_fence_devices();
	return r;
}

int kiosk_guard_boot_unavailable(void){
	uintn_t flags=spinlock_lock_irqsave(&kiosk_guard_lock);
	int r;
	kiosk_guard.online_app_only=true;
	kiosk_guard.profile=KIOSK_GUARD_PROFILE_ONLINE_ONLY;
	kiosk_guard.state=KIOSK_GUARD_RECOVERY_LOCKED;
	kiosk_guard.generation=kiosk_next(kiosk_guard.generation);
	kiosk_guard.display_epoch=kiosk_next(kiosk_guard.display_epoch);
	kiosk_guard.input_epoch=kiosk_next(kiosk_guard.input_epoch);
	spinlock_unlock_irqrestore(&kiosk_guard_lock,flags);
	r=kiosk_guard_fence_devices();
	return r;
}

int kiosk_guard_boot_handoff(const kiosk_guard_boot_policy*policy){
	uintn_t flags;
	int r;
	if(!policy||!policy->verified||
		(!policy->kiosk&&!policy->online_only))
		return kiosk_guard_boot_unavailable();
	flags=spinlock_lock_irqsave(&kiosk_guard_lock);
	kiosk_guard.profile=policy->kiosk?KIOSK_GUARD_PROFILE_KIOSK:
		KIOSK_GUARD_PROFILE_ONLINE_ONLY;
	kiosk_guard.online_app_only=policy->online_only;
	/* Stage 1 has no issuer, so a verified kiosk policy still fences. */
	kiosk_guard.state=KIOSK_GUARD_RECOVERY_LOCKED;
	kiosk_guard.generation=kiosk_next(kiosk_guard.generation);
	kiosk_guard.display_epoch=kiosk_next(kiosk_guard.display_epoch);
	kiosk_guard.input_epoch=kiosk_next(kiosk_guard.input_epoch);
	spinlock_unlock_irqrestore(&kiosk_guard_lock,flags);
	r=kiosk_guard_fence_devices();
	return r;
}

int kiosk_guard_boot_init(void){
	kiosk_guard_boot_policy policy;
	if(boot_info.kiosk_policy==BOOT_KIOSK_POLICY_NONE)return 0;
	policy=(kiosk_guard_boot_policy){
		.verified=boot_info.kiosk_policy_verified,
		.kiosk=boot_info.kiosk_policy==BOOT_KIOSK_POLICY_KIOSK,
		.online_only=boot_info.kiosk_policy==BOOT_KIOSK_POLICY_ONLINE_ONLY,
	};
	return kiosk_guard_boot_handoff(&policy);
}

int kiosk_guard_selftest_restore(const kiosk_guard_status*status){
	if(!status)return EINVAL;
	spinlock_lock(&kiosk_guard_lock);
	kiosk_guard=*status;
	spinlock_unlock(&kiosk_guard_lock);
	return 0;
}

static int kiosk_reply_status(ipcbus_kcall*call){
	kiosk_guard_status status;
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int r=kiosk_guard_status_get(&status);
	if(r)return -r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"state");ipcbus_write_int(&writer,status.state);
	ipcbus_write_key(&writer,"profile");ipcbus_write_int(&writer,status.profile);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,status.generation);
	ipcbus_write_key(&writer,"display_epoch");ipcbus_write_int(&writer,status.display_epoch);
	ipcbus_write_key(&writer,"input_epoch");ipcbus_write_int(&writer,status.input_epoch);
	ipcbus_write_key(&writer,"online_app_only");ipcbus_write_bool(&writer,status.online_app_only);
	ipcbus_write_map_end(&writer);
	r=writer.error?:ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	return r?-r:0;
}

static int kiosk_activate_call(ipcbus_kcall*call,void*data){
	(void)data;
	int r=kiosk_guard_activate();
	return r?-r:kiosk_reply_status(call);
}

static int kiosk_recover_call(ipcbus_kcall*call,void*data){
	(void)data;
	int r=kiosk_guard_recover();
	return r?-r:kiosk_reply_status(call);
}

static int kiosk_status_call(ipcbus_kcall*call,void*data){
	(void)data;
	return kiosk_reply_status(call);
}

static void kiosk_guard_init(void){
	int r;
	if((r=ipcbus_kmethod_create_group(KIOSK_GUARD_PATH,"Status",0,0,0444,
		kiosk_status_call,NULL,&kiosk_status_method))||
		(r=ipcbus_kmethod_create_group(KIOSK_GUARD_PATH,"Activate",0,0,0600,
		kiosk_activate_call,NULL,&kiosk_activate_method))||
		(r=ipcbus_kmethod_create_group(KIOSK_GUARD_PATH,"Recover",0,0,0600,
		kiosk_recover_call,NULL,&kiosk_recover_method))){
		log_error("kiosk guard IPC: %s",strerror(r));
		ipcbus_kmethod_destroy(kiosk_recover_method);
		ipcbus_kmethod_destroy(kiosk_activate_method);
		ipcbus_kmethod_destroy(kiosk_status_method);
		kiosk_recover_method=kiosk_activate_method=kiosk_status_method=NULL;
	}
}
REGISTER_TASK_INIT(kiosk_guard_init);
