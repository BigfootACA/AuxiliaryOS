/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "input-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/input-ipcbus.h>
#include<kernel/time/timer.h>
#include<kernel/video/kiosk-guard.h>
#include<kernel/video/seat.h>
#include<aux/permissions.h>
#include<linux/posix_acl_xattr.h>

#define INPUT_BUS_PATH "/kernel/input"
#define INPUT_SESSION_NAME "session"
#define INPUT_SESSION_CAPACITY 256U
#define INPUT_INJECT_EVENTS_MAX 64U
#define INPUT_INJECT_RATE 256U
#define INPUT_INJECT_BURST 512U
/* Virtual touch devices one owner may hold, and all of them together. */
#define INPUT_VIRTUAL_PER_OWNER 4U
#define INPUT_VIRTUAL_MAX 8U
/* How soon a destruction nothing could run is asked for again, and the longest it waits between. */
#define INPUT_RETRY_MIN_MS 100U
#define INPUT_RETRY_MAX_MS 3200U
#define INPUT_FF_RATE 8U
#define INPUT_FF_BURST 4U
#define INPUT_FF_SESSIONS_PER_BUS 4U

static const struct{
	struct posix_acl_xattr_header header;
	struct posix_acl_xattr_entry entries[5];
}input_open_acl={
	.header={.a_version=POSIX_ACL_XATTR_VERSION},
	.entries={
		{ACL_USER_OBJ,ACL_READ|ACL_WRITE,ACL_UNDEFINED_ID},
		{ACL_GROUP_OBJ,ACL_EXECUTE,ACL_UNDEFINED_ID},
		{ACL_GROUP,ACL_EXECUTE,AUX_HAPTICS_GID},
		{ACL_MASK,ACL_EXECUTE,ACL_UNDEFINED_ID},
		{ACL_OTHER,0,ACL_UNDEFINED_ID},
	},
};

struct input_object;

/* A destruction no context could run, kept until another asks for it again. */
struct input_stranded{
	struct input_stranded*next;
	void(*retry)(void*owner);
	void*owner;
};

/* A touch device an injector owns; it goes away with the session that made it. */
struct input_virtual{
	work_struct work;
	input_dev*dev;
	uint64_t owner_bus;
	/* The process that owns it; none for a kernel caller, which counts by bus. */
	pid_t owner_tgid;
	struct input_virtual*next;
};

struct input_session{
	struct input_object*object;
	input_endpoint*endpoint;
	input_subscription*subscription;
	input_handler handler;
	ipcbus_kwatch*watch;
	ipcbus_kchannel*events;
	ipcbus_kproperty*owner_bus_prop;
	ipcbus_kproperty*state;
	ipcbus_kproperty*configuration;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*grab;
	ipcbus_kmethod*inject;
	ipcbus_kmethod*set_repeat;
	ipcbus_kmethod*set_axis;
	ipcbus_kmethod*set_keycode;
	ipcbus_kmethod*resync;
	ipcbus_kmethod*upload_effect;
	ipcbus_kmethod*erase_effect;
	ipcbus_kmethod*play_effect;
	ipcbus_kmethod*revoke;
	work_struct wake_work;
	work_struct destroy_work;
	struct input_stranded stranded;
	mutex stream_lock;
	mutex operation_lock;
	mutex rate_lock;
	mutex key_lock;
	char path[64];
	uint64_t instance;
	uint64_t owner_bus;
	clockid_t clock;
	uint64_t*masks[EV_CNT];
	uint64_t injected_keys[INPUT_BITMAP_WORDS(KEY_MAX)];
	/* Set when this session made, and so may drive, a virtual touch device. */
	struct input_virtual*virtual;
	/* MT slots this session holds down, and the slot its frames address. */
	uint32_t injected_slots;
	unsigned injected_slot;
	uint32_t types;
	uint64_t rate_tokens;
	uint64_t rate_last_ms;
	uint64_t ff_rate_tokens;
	uint64_t ff_rate_last_ms;
	uint64_t ff_rate_remainder;
	unsigned refs;
	bool grabbed;
	bool closed;
	bool stopping;
	bool mask_active;
	bool destroying;
	bool rate_ready;
	bool ff_rate_ready;
	bool ff_only;
	bool ff_tracked;
	struct input_session*next;
	struct input_session*ff_next;
};

struct input_object{
	input_endpoint*endpoint;
	input_handler handler;
	struct input_session*sessions;
	ipcbus_kproperty*device;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*supported_events;
	ipcbus_kproperty*axes;
	ipcbus_kproperty*keys;
	ipcbus_kproperty*switches;
	ipcbus_kproperty*leds;
	ipcbus_kproperty*properties;
	ipcbus_kproperty*sounds;
	ipcbus_kproperty*repeat;
	ipcbus_kproperty*keymap;
	ipcbus_kproperty*multitouch;
	ipcbus_kproperty*effects;
	ipcbus_kproperty*gamepad_layout;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*capabilities;
	ipcbus_kchannel*changed;
	ipcbus_kmethod*snapshot;
	ipcbus_kmethod*open;
	ipcbus_kmethod*create_virtual;
	work_struct changed_work;
	work_struct release_work;
	struct input_stranded stranded;
	char path[64];
	uint64_t id;
	uint64_t instance;
	unsigned refs;
	uint64_t generation;
	bool removed;
	struct input_object*next;
};

static const char*input_clock_name(clockid_t clock);
static bool input_session_event_allowed_locked(struct input_session*session,
	unsigned type,unsigned code);
static uint64_t input_event_timestamp_ns(clockid_t clock,uint64_t timestamp_ms);
static void input_session_masks_free(uint64_t*masks[EV_CNT]);
static void input_session_destroy(struct input_session*session);
static void input_objects_sync(void);
static void input_destroy_retry(void);

void input_ipcbus_guard_transition(void);

static mutex input_objects_lock=mutex_initiator("input-ipcbus");
static mutex input_sync_lock=mutex_initiator("input-ipcbus-sync");
static mutex input_root_lock=mutex_initiator("input-ipcbus-root");
static struct input_object*input_objects;
static struct input_session*input_ff_sessions;
static workqueue*input_event_wq,*input_destroy_wq;
/* Destructions nothing could run, and the lock that keeps them. */
static spinlock input_stranded_lock=spinlock_initiator;
static struct input_stranded*input_stranded;
static unsigned input_stranded_count;
/* The wait before they are asked for again, in ms, and the work that waits it. */
static unsigned input_retry_delay=INPUT_RETRY_MIN_MS;
static void input_retry_work_fn(work_struct*work);
static DECLARE_DELAYED_WORK(input_retry_work,input_retry_work_fn);
/* Tests only: whose destruction is refused, and how many times in each way. */
static spinlock input_refuse_lock=spinlock_initiator;
static char input_refuse_path[64];
static unsigned input_refuse_queues,input_refuse_tasks;
static struct input_virtual*input_virtuals;
static ipcbus_collection input_root;
static uint64_t next_session=1,next_object=1;
static bool input_root_ready;

static bool bit(const uint64_t*map,unsigned bit){
	return !!(map[bit/64U]&BIT(bit%64U));
}

static bool type_added(input_dev*dev,unsigned type,unsigned code){
	if(type>EV_MAX||!bit(dev->evbit,type))return false;
	switch(type){
		case EV_KEY:return code<=KEY_MAX&&bit(dev->keybit,code);
		case EV_REL:return code<=REL_MAX&&bit(dev->relbit,code);
		case EV_ABS:return code<=ABS_MAX&&bit(dev->absbit,code);
		case EV_SW:return code<=SW_MAX&&bit(dev->swbit,code);
		case EV_MSC:return code<=MSC_MAX&&bit(dev->mscbit,code);
		case EV_LED:return code<=LED_MAX&&bit(dev->ledbit,code);
		case EV_SND:return code<=SND_MAX&&bit(dev->sndbit,code);
		case EV_REP:return code<=REP_MAX&&bit(dev->repbit,code);
		case EV_FF:return code<=FF_MAX&&bit(dev->ffbit,code);
		default:return true;
	}
}

bool input_inject_authorized(const ipcbus_kcall*call){
	ipcbus_kread read;
	pid_t pid=0;
	const char *unit;
	if(!call)return false;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	/* Kernel callers are internals and tests, not a userspace authority. */
	if(!pid)return true;
	if(ipcbus_kcall_full_admin(call,NS_CAP_SYS_ADMIN))return true;
	unit = ipcbus_kcall_role_unit(call);
	if(ipcbus_kcall_role(call)==AUX_ROLE_SERVICE&&
		(!strcmp(unit,"emulated-input")||!strcmp(unit,"apphost-input-test")))return true;
	ipcbus_kcall_read(call,&read);
	if(read.gid==AUX_INPUT_GID)return true;
	for(uint32_t i=0;i<read.ngroups;i++)
		if(read.groups[i]==AUX_INPUT_GID)return true;
	return false;
}

static bool input_force_feedback_authorized(const ipcbus_kcall*call){
	ipcbus_kread read;
	pid_t pid=0;
	if(!call)return false;
	ipcbus_kcall_sender(call,&pid,NULL,NULL);
	if(!pid)return false;
	ipcbus_kcall_read(call,&read);
	if(read.gid==AUX_HAPTICS_GID)return true;
	for(uint32_t i=0;i<read.ngroups;i++)
		if(read.groups[i]==AUX_HAPTICS_GID)return true;
	return false;
}

static int input_session_rate_take(struct input_session*session,size_t count){
	uint64_t now,elapsed,tokens;
	if(!count)return 0;
	mutex_lock_uninterruptible(&session->rate_lock);
	now=timer_read_milliseconds();
	if(!session->rate_ready){
		session->rate_tokens=INPUT_INJECT_BURST;
		session->rate_last_ms=now;
		session->rate_ready=true;
	}else{
		elapsed=now-session->rate_last_ms;
		session->rate_last_ms=now;
		if(elapsed>UINT64_MAX/(uint64_t)INPUT_INJECT_RATE/1000U)
			session->rate_tokens=INPUT_INJECT_BURST;
		else session->rate_tokens=MIN((uint64_t)INPUT_INJECT_BURST,
			session->rate_tokens+elapsed*(uint64_t)INPUT_INJECT_RATE/1000U);
	}
	tokens=session->rate_tokens;
	if(tokens>=count)session->rate_tokens=tokens-count;
	mutex_unlock(&session->rate_lock);
	return tokens>=count?0:EAGAIN;
}

static int input_session_ff_rate_take(struct input_session*session){
	uint64_t now,elapsed,tokens;
	mutex_lock_uninterruptible(&session->rate_lock);
	now=timer_read_milliseconds();
	if(!session->ff_rate_ready){
		session->ff_rate_tokens=INPUT_FF_BURST;
		session->ff_rate_last_ms=now;
		session->ff_rate_ready=true;
	}else{
		elapsed=now-session->ff_rate_last_ms;
		session->ff_rate_last_ms=now;
		if(elapsed>=(uint64_t)INPUT_FF_BURST*1000U/INPUT_FF_RATE)
			session->ff_rate_tokens=INPUT_FF_BURST,
			session->ff_rate_remainder=0;
		else{
			uint64_t credit=elapsed*(uint64_t)INPUT_FF_RATE+
				session->ff_rate_remainder;
			uint64_t add=credit/1000U;
			session->ff_rate_remainder=credit%1000U;
			if(add>=INPUT_FF_BURST-session->ff_rate_tokens){
				session->ff_rate_tokens=INPUT_FF_BURST;
				session->ff_rate_remainder=0;
			}else session->ff_rate_tokens+=add;
		}
	}
	tokens=session->ff_rate_tokens;
	if(tokens)session->ff_rate_tokens=tokens-1U;
	mutex_unlock(&session->rate_lock);
	return tokens?0:EAGAIN;
}

static int input_session_ff_track(struct input_session*session){
	unsigned count=0;
	int r=0;
	mutex_lock_uninterruptible(&input_objects_lock);
	for(struct input_session*at=input_ff_sessions;at;at=at->ff_next)
		if(at->owner_bus==session->owner_bus)count++;
	if(count>=INPUT_FF_SESSIONS_PER_BUS)r=EBUSY;
	else{
		session->ff_next=input_ff_sessions;
		input_ff_sessions=session;
		session->ff_tracked=true;
	}
	mutex_unlock(&input_objects_lock);
	return r;
}

static void input_session_ff_untrack(struct input_session*session){
	struct input_session**link;
	if(!session->ff_tracked)return;
	mutex_lock_uninterruptible(&input_objects_lock);
	for(link=&input_ff_sessions;*link&&*link!=session;
	    link=&(*link)->ff_next);
	if(*link)*link=session->ff_next;
	session->ff_next=NULL;
	session->ff_tracked=false;
	mutex_unlock(&input_objects_lock);
}

static void input_session_track_key(struct input_session*session,unsigned code,
	int value){
	if(code>KEY_MAX)return;
	mutex_lock_uninterruptible(&session->key_lock);
	if(value)session->injected_keys[code/64U]|=BIT(code%64U);
	else session->injected_keys[code/64U]&=~BIT(code%64U);
	mutex_unlock(&session->key_lock);
}

/* The one place that decides which absolute axes a session may inject. */
static bool input_inject_abs_allowed(unsigned code){
	switch(code){
		case ABS_X:case ABS_Y:
		case ABS_MT_SLOT:case ABS_MT_TRACKING_ID:
		case ABS_MT_POSITION_X:case ABS_MT_POSITION_Y:
		case ABS_MT_TOUCH_MAJOR:case ABS_MT_PRESSURE:
			return true;
		default:return false;
	}
}

/*
 * Validates one injected event against what the device itself advertises.
 * Keys and sync keep their existing handling. The touch axes are for the
 * session that owns a virtual touch device and for no other: there they are
 * limited to the axes the device advertises and to its own range, which is
 * refused, never clamped. Every other type is refused.
 */
static int input_inject_validate(input_dev*dev,bool touch,unsigned type,
	unsigned code,int value){
	input_absinfo info;
	uintn_t flags;
	switch(type){
		case EV_KEY:case EV_SYN:return 0;
		case EV_ABS:break;
		default:return EINVAL;
	}
	if(!touch||!input_inject_abs_allowed(code)||
	   !input_test_capability(dev,EV_ABS,code))return EINVAL;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	info=dev->absinfo[code];
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	return value<info.minimum||value>info.maximum?EINVAL:0;
}

/* Follows the slot a frame addresses so a dying session can lift its touches. */
static void input_session_track_touch(struct input_session*session,unsigned code,
	int value){
	if(code!=ABS_MT_SLOT&&code!=ABS_MT_TRACKING_ID)return;
	mutex_lock_uninterruptible(&session->key_lock);
	if(code==ABS_MT_SLOT)session->injected_slot=(unsigned)value;
	else if(session->injected_slot<INPUT_MT_MAX_SLOTS){
		if(value>=0)session->injected_slots|=BIT(session->injected_slot);
		else session->injected_slots&=~BIT(session->injected_slot);
	}
	mutex_unlock(&session->key_lock);
}

/*
 * Lifts what the session holds. With the kiosk guard up the core refuses these
 * events like any other; the window manager cancels a removed device's contacts
 * itself, so the device goes with nothing held down all the same.
 */
static void input_session_release_keys(struct input_session*session,input_dev*dev){
	uint64_t keys[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint32_t slots;
	bool any=false;
	if(!dev||!session->handler.registered)return;
	mutex_lock_uninterruptible(&session->key_lock);
	memcpy(keys,session->injected_keys,sizeof(keys));
	memset(session->injected_keys,0,sizeof(session->injected_keys));
	slots=session->injected_slots;
	session->injected_slots=0;
	mutex_unlock(&session->key_lock);
	for(unsigned slot=0;slot<INPUT_MT_MAX_SLOTS;slot++)
		if(slots&BIT(slot)){
			input_inject_event(dev,&session->handler,EV_ABS,ABS_MT_SLOT,(int)slot);
			input_inject_event(dev,&session->handler,EV_ABS,ABS_MT_TRACKING_ID,-1);
			any=true;
		}
	for(unsigned code=0;code<=KEY_MAX;code++)
		if(keys[code/64U]&BIT(code%64U)){
			input_inject_event(dev,&session->handler,EV_KEY,code,0);
			any=true;
		}
	if(any)input_inject_event(dev,&session->handler,EV_SYN,SYN_REPORT,0);
}

static unsigned max_code(unsigned type){
	switch(type){
		case EV_KEY:return KEY_MAX;
		case EV_REL:return REL_MAX;
		case EV_ABS:return ABS_MAX;
		case EV_SW:return SW_MAX;
		case EV_MSC:return MSC_MAX;
		case EV_LED:return LED_MAX;
		case EV_SND:return SND_MAX;
		case EV_REP:return REP_MAX;
		case EV_FF:return FF_MAX;
		default:return 0;
	}
}

static void write_capabilities(ipcbus_writer*w,const char*const*properties,
	size_t nproperties,const char*const*writable,size_t nwritable,
	const char*const*methods,size_t nmethods,const char*const*channels,
	size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nwritable;i++)ipcbus_write_string(w,writable[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int input_string_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	const char*value=priv;
	(void)read;
	return ipcbus_write_string(w,value);
}

static int input_session_owner_bus_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct input_session*session=priv;
	(void)read;
	return ipcbus_write_int(w,session->owner_bus);
}

static int input_object_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct input_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->instance);
}

static int input_object_generation_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct input_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE));
}

static int input_object_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	/* GamepadLayout, last, only on a gamepad whose protocol states its layout. */
	static const char*const properties[]={
		"Device","Instance","Info","SupportedEvents","Axes","Keys",
		"Switches","Leds","Properties","Sounds","Repeat","Keymap",
		"Multitouch","Effects","Generation","Capabilities","GamepadLayout",
	};
	static const char*const methods[]={"Snapshot","Open","CreateVirtual"};
	static const char*const channels[]={"Changed"};
	struct input_object*object=priv;
	(void)read;
	write_capabilities(w,properties,ARRAY_SIZE(properties)-(object->gamepad_layout?0U:1U),NULL,0,methods,
		ARRAY_SIZE(methods),channels,ARRAY_SIZE(channels));
	return w->error;
}

static int write_codes(ipcbus_writer*w,input_dev*dev,unsigned type){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"type");ipcbus_write_int(w,type);
	ipcbus_write_key(w,"codes");ipcbus_write_array_begin(w);
	unsigned maximum=max_code(type);
	for(unsigned code=0;code<=maximum;code++)if(type_added(dev,type,code))
		ipcbus_write_int(w,code);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int input_write_info(ipcbus_writer*w,input_dev*dev){
	input_record record;
	if(input_endpoint_record_get(dev->endpoint,&record))return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,record.name);
	ipcbus_write_key(w,"phys");ipcbus_write_string(w,record.phys);
	ipcbus_write_key(w,"bus");ipcbus_write_int(w,record.identity.bustype);
	ipcbus_write_key(w,"vendor");ipcbus_write_int(w,record.identity.vendor);
	ipcbus_write_key(w,"product");ipcbus_write_int(w,record.identity.product);
	ipcbus_write_key(w,"version");ipcbus_write_int(w,record.identity.version);
	ipcbus_write_key(w,"imeRoles");ipcbus_write_array_begin(w);
	for(input_ime_role role=0;role<INPUT_IME_ROLE_COUNT;role++)
		if(record.ime_roles&INPUT_IME_ROLE_BIT(role))
			ipcbus_write_string(w,input_ime_role_name(role));
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int input_write_supported(ipcbus_writer*w,input_dev*dev,bool snapshot,
	const char*name){
	if(!snapshot){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"types");ipcbus_write_array_begin(w);
		for(unsigned type=0;type<=EV_MAX;type++)
			if(bit(dev->evbit,type))ipcbus_write_int(w,type);
		ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
		return w->error;
	}
	if(!name||strcmp(name,"SupportedEvents"))return ENOENT;
	ipcbus_write_array_begin(w);
	for(unsigned type=0;type<=EV_MAX;type++)
		if(bit(dev->evbit,type))write_codes(w,dev,type);
	ipcbus_write_array_end(w);
	return w->error;
}

static int input_write_axes(ipcbus_writer*w,input_dev*dev,bool snapshot){
	if(!snapshot){
		unsigned count=0;
		for(unsigned code=0;code<=ABS_MAX;code++)
			if(type_added(dev,EV_ABS,code))count++;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
		ipcbus_write_map_end(w);
		return w->error;
	}
	ipcbus_write_array_begin(w);
	for(unsigned code=0;code<=ABS_MAX;code++)if(type_added(dev,EV_ABS,code)){
		input_absinfo*info=&dev->absinfo[code];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"code");ipcbus_write_int(w,code);
		ipcbus_write_key(w,"value");ipcbus_write_int(w,info->value);
		ipcbus_write_key(w,"min");ipcbus_write_int(w,info->minimum);
		ipcbus_write_key(w,"max");ipcbus_write_int(w,info->maximum);
		ipcbus_write_key(w,"fuzz");ipcbus_write_int(w,info->fuzz);
		ipcbus_write_key(w,"flat");ipcbus_write_int(w,info->flat);
		ipcbus_write_key(w,"resolution");ipcbus_write_int(w,info->resolution);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int input_write_state_map(ipcbus_writer*w,input_dev*dev,unsigned type,
	const uint64_t*state){
	ipcbus_write_map_begin(w);
	unsigned maximum=max_code(type);
	for(unsigned code=0;code<=maximum;code++)if(type_added(dev,type,code)){
		char key[16];
		snprintf(key,sizeof(key),"%u",code);
		ipcbus_write_key(w,key);ipcbus_write_bool(w,bit(state,code));
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static int input_write_keymap(ipcbus_writer*w,input_dev*dev,bool snapshot){
	unsigned count=dev->keycodemax;
	if(!snapshot){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
		ipcbus_write_map_end(w);
		return w->error;
	}
	ipcbus_write_array_begin(w);
	for(unsigned index=0;index<count;index++){
		input_keymap_entry entry={.flags=INPUT_KEYMAP_BY_INDEX,.index=index};
		if(input_get_keycode(dev,&entry))continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"index");ipcbus_write_int(w,index);
		ipcbus_write_key(w,"scancode");
		ipcbus_write_blob(w,entry.scancode,entry.len);
		ipcbus_write_key(w,"keycode");ipcbus_write_int(w,entry.keycode);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int input_write_multitouch(ipcbus_writer*w,input_dev*dev,bool snapshot){
	if(!snapshot){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"slots");ipcbus_write_int(w,dev->mt_slot_count);
		ipcbus_write_key(w,"active");
		ipcbus_write_int(w,__builtin_popcount(dev->mt_active));
		ipcbus_write_map_end(w);
		return w->error;
	}
	ipcbus_write_array_begin(w);
	for(unsigned slot=0;slot<dev->mt_slot_count;slot++){
		if(dev->mt_tracking_id[slot]<0)continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"slot");ipcbus_write_int(w,slot);
		ipcbus_write_key(w,"axes");ipcbus_write_map_begin(w);
		for(unsigned code=INPUT_MT_VALUE_MIN;code<=INPUT_MT_VALUE_MAX;code++){
			char key[16];
			snprintf(key,sizeof(key),"%u",code);
			ipcbus_write_key(w,key);
			ipcbus_write_int(w,dev->mt_values[slot][code-INPUT_MT_VALUE_MIN]);
		}
		ipcbus_write_map_end(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int input_write_effects(ipcbus_writer*w,input_dev*dev){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"maximum");
	ipcbus_write_int(w,dev->ff?dev->ff->max_effects:0);
	ipcbus_write_key(w,"supported");ipcbus_write_array_begin(w);
	for(unsigned code=0;code<=FF_MAX;code++)
		if(bit(dev->ffbit,code))ipcbus_write_int(w,code);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int input_write_gamepad_layout(ipcbus_writer*w,input_dev*dev){
	static const char*const roles[]={"left-x","left-y","right-x","right-y","l2","r2"};
	static const char*const pressing[]={"none","decreases"};
	static const char*const signs[]={"unknown","positive","negative"};
	const input_gamepad_layout*layout=dev->gamepad_layout;
	if(!layout)return ENOENT;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"protocol");ipcbus_write_string(w,layout->protocol?:"");
	ipcbus_write_key(w,"axes");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<layout->axis_count;i++){
		const input_gamepad_axis*axis=&layout->axes[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"code");ipcbus_write_int(w,axis->code);
		ipcbus_write_key(w,"role");
		ipcbus_write_string(w,axis->role<ARRAY_SIZE(roles)?roles[axis->role]:"unknown");
		ipcbus_write_key(w,"pressing");
		ipcbus_write_string(w,axis->pressing<ARRAY_SIZE(pressing)?pressing[axis->pressing]:"none");
		ipcbus_write_key(w,"sign");
		ipcbus_write_string(w,axis->sign<ARRAY_SIZE(signs)?signs[axis->sign]:"unknown");
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int input_property_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv,unsigned property){
	struct input_object*object=priv;
	input_dev*dev;
	int r=ENODEV;
	(void)read;
	mutex_lock_uninterruptible(&input_objects_lock);
	if(kiosk_guard_input_check(false)){
		r=EPERM;
		goto out;
	}
	dev=input_endpoint_device(object->endpoint);
	if(!dev)goto out;
	switch(property){
		case 0:r=input_write_info(w,dev);break;
		case 1:r=input_write_supported(w,dev,false,NULL);break;
		case 2:r=input_write_axes(w,dev,false);break;
		case 3:r=input_write_state_map(w,dev,EV_KEY,dev->keystate);break;
		case 4:r=input_write_state_map(w,dev,EV_SW,dev->swstate);break;
		case 5:r=input_write_state_map(w,dev,EV_LED,dev->ledstate);break;
		case 6:
			ipcbus_write_array_begin(w);
			for(unsigned p=0;p<32;p++)if(dev->properties&BIT(p))
				ipcbus_write_int(w,p);
			ipcbus_write_array_end(w);
			r=w->error;
			break;
		case 7:r=input_write_state_map(w,dev,EV_SND,dev->sndstate);break;
		case 8:
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"delay_ms");ipcbus_write_int(w,dev->rep[REP_DELAY]);
			ipcbus_write_key(w,"period_ms");ipcbus_write_int(w,dev->rep[REP_PERIOD]);
			ipcbus_write_map_end(w);
			r=w->error;
			break;
		case 9:r=input_write_keymap(w,dev,false);break;
		case 10:r=input_write_multitouch(w,dev,false);break;
		case 11:r=input_write_effects(w,dev);break;
		case 12:r=input_write_gamepad_layout(w,dev);break;
		default:r=EINVAL;break;
	}
	if(!r&&kiosk_guard_input_check(false))r=EPERM;
	input_device_put(dev);
	out:
	mutex_unlock(&input_objects_lock);
	return r;
}

#define PROP_READ(_name,_id) \
static int input_##_name##_read(ipcbus_writer*w, \
	const ipcbus_kread*read,void*priv){ \
	return input_property_read(w,read,priv,_id); \
}
PROP_READ(info,0)
PROP_READ(supported_events,1)
PROP_READ(axes,2)
PROP_READ(keys,3)
PROP_READ(switches,4)
PROP_READ(leds,5)
PROP_READ(properties,6)
PROP_READ(sounds,7)
PROP_READ(repeat,8)
PROP_READ(keymap,9)
PROP_READ(multitouch,10)
PROP_READ(effects,11)
PROP_READ(gamepad_layout,12)

static bool input_object_match(input_dev*dev,void*data){
	struct input_object*object=data;
	return input_endpoint_is_device(object->endpoint,dev);
}

static void input_object_event(input_dev*dev,unsigned type,unsigned code,
	int value,void*data){
	struct input_object*object=data;
	uint64_t generation;
	(void)dev;(void)type;(void)code;(void)value;
	if(kiosk_guard_input_check(false))return;
	generation=__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	if(generation>INT64_MAX)__atomic_store_n(&object->generation,1,
		__ATOMIC_RELEASE);
	(void)queue_work(input_event_wq?input_event_wq:system_wq,
		&object->changed_work);
}

static void input_object_attach(input_dev*dev,void*data){
	struct input_object*object=data;
	uint64_t generation;
	(void)dev;
	generation=__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	if(generation>INT64_MAX)__atomic_store_n(&object->generation,1,
		__ATOMIC_RELEASE);
	(void)queue_work(input_event_wq?input_event_wq:system_wq,
		&object->changed_work);
}

static void input_object_changed_work(work_struct*work){
	struct input_object*object=container_of_work(work,struct input_object,
		changed_work);
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t generation;
	if(!object->changed||kiosk_guard_input_check(false))return;
	generation=__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&length))
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
}

static void input_session_destroy_work(work_struct*work);
static void input_session_queue_destroy(struct input_session*session);
static void input_session_close(struct input_session*session);

static void input_session_close_locked(struct input_session*session){
	struct input_session**link;
	if(session->closed)return;
	__atomic_store_n(&session->closed,true,__ATOMIC_RELEASE);
	if(session->object){
		struct input_object*object=session->object;
		for(link=&object->sessions;*link&&*link!=session;
		    link=&(*link)->next);
		if(*link)*link=session->next;
		session->next=NULL;
		session->object=NULL;
	}
	if(!session->refs)input_session_queue_destroy(session);
}

void input_ipcbus_guard_transition(void){
	mutex_lock_uninterruptible(&input_objects_lock);
	for(struct input_object*object=input_objects;object;object=object->next)
		while(object->sessions){
			struct input_session*session=object->sessions;
			__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
			if(session->subscription){
				input_stream_state state;
				(void)input_stream_reset(session->subscription,UINT32_MAX,&state);
			}
			ipcbus_kchannel_revoke(session->events);
			input_session_close_locked(session);
		}
	mutex_unlock(&input_objects_lock);
}

static void input_session_put_ref(struct input_session*session){
	bool drop;
	mutex_lock_uninterruptible(&input_objects_lock);
	if(session->refs)session->refs--;
	drop=session->closed&&!session->refs;
	mutex_unlock(&input_objects_lock);
	if(drop)input_session_queue_destroy(session);
}

static void input_session_close_active(struct input_session*session,input_dev*dev){
	bool close;
	mutex_lock_uninterruptible(&input_objects_lock);
	close=!session->closed;
	if(close)input_session_close_locked(session);
	mutex_unlock(&input_objects_lock);
	if(close&&dev)input_ff_flush(dev,session);
}

static void input_session_close(struct input_session*session){
	input_dev*dev=NULL;
	bool close;
	mutex_lock_uninterruptible(&input_objects_lock);
	close=!session->closed;
	if(close){
		/* Keep the object alive while the owner slot is synchronously flushed. */
		session->refs++;
		input_session_close_locked(session);
	}
	mutex_unlock(&input_objects_lock);
	if(!close)return;
	mutex_lock_uninterruptible(&session->operation_lock);
	dev=input_endpoint_device(session->endpoint);
	if(dev){
		input_ff_flush(dev,session);
		input_device_put(dev);
	}
	mutex_unlock(&session->operation_lock);
	input_session_put_ref(session);
}

static int input_session_enter(struct input_session*session,ipcbus_kcall*call,
	bool force_feedback,input_dev**out){
	input_dev*dev=NULL;
	int r=0;
	*out=NULL;
	if((r=kiosk_guard_input_check(false))!=0)return r;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return EACCES;
	mutex_lock_uninterruptible(&input_objects_lock);
	if(session->closed)r=ESTALE;
	else if(session->ff_only&&!force_feedback)r=EACCES;
	else if(!(dev=input_endpoint_device(session->endpoint)))r=ENODEV;
	else{
		session->refs++;
		*out=dev;
	}
	mutex_unlock(&input_objects_lock);
	if(r)return r;
	mutex_lock_uninterruptible(&session->operation_lock);
	if(__atomic_load_n(&session->closed,__ATOMIC_ACQUIRE)){
		mutex_unlock(&session->operation_lock);
		input_device_put(dev);
		input_session_put_ref(session);
		return ESTALE;
	}
	*out=dev;
	return r;
}

static void input_session_leave(struct input_session*session,input_dev*dev){
	bool drop;
	if(dev)input_device_put(dev);
	mutex_unlock(&session->operation_lock);
	mutex_lock_uninterruptible(&input_objects_lock);
	if(session->refs)session->refs--;
	drop=session->closed&&!session->refs;
	mutex_unlock(&input_objects_lock);
	if(drop)input_session_queue_destroy(session);
}

static void input_session_gone(uint64_t bus,void*priv){
	struct input_session*session=priv;
	(void)bus;
	input_session_close(session);
}

static void input_session_wake(void*context){
	struct input_session*session=context;
	if(__atomic_load_n(&session->stopping,__ATOMIC_ACQUIRE))return;
	(void)queue_work(input_event_wq?input_event_wq:system_wq,
		&session->wake_work);
}

static void input_session_event_work(work_struct*work){
	struct input_session*session=container_of_work(work,
		struct input_session,wake_work);
	input_event_data events[16];
	size_t read=0;
	int r=0;
	if(kiosk_guard_input_check(false)||
	   __atomic_load_n(&session->stopping,__ATOMIC_ACQUIRE)||
	   !session->events)return;
	mutex_lock_uninterruptible(&session->stream_lock);
	if(session->closed)goto out;
	while((r=input_stream_read(session->subscription,events,
	   ARRAY_SIZE(events),&read))==0&&read){
		for(size_t i=0;i<read;i++){
			ipcbus_writer w;
			const void*data;
			size_t length;
			if(!input_session_event_allowed_locked(session,events[i].type,
			   events[i].code))continue;
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"sequence");
			ipcbus_write_int(&w,events[i].sequence);
			if(session->clock==CLOCK_MONOTONIC){
				ipcbus_write_key(&w,"monotonic_ns");
				ipcbus_write_int(&w,events[i].timestamp_ms*
					UINT64_C(1000000));
			}else{
				ipcbus_write_key(&w,"clock");
				ipcbus_write_string(&w,input_clock_name(session->clock));
				ipcbus_write_key(&w,"timestamp_ns");
				ipcbus_write_int(&w,input_event_timestamp_ns(
					session->clock,events[i].timestamp_ms));
			}
			ipcbus_write_key(&w,"type");ipcbus_write_int(&w,events[i].type);
			ipcbus_write_key(&w,"code");ipcbus_write_int(&w,events[i].code);
			ipcbus_write_key(&w,"value");ipcbus_write_int(&w,events[i].value);
			ipcbus_write_key(&w,"synthetic");
			ipcbus_write_bool(&w,events[i].synthetic);
			ipcbus_write_map_end(&w);
			if(!ipcbus_writer_finish(&w,&data,&length)&&
			   !kiosk_guard_input_check(false)&&session->events)
				(void)ipcbus_kchannel_send(session->events,data,length);
			ipcbus_writer_fini(&w);
		}
	}
out:
	mutex_unlock(&session->stream_lock);
}

static int input_session_write_state(ipcbus_writer*w,
	struct input_session*session,uint32_t types,bool filter){
	input_stream_state state;
	if(input_endpoint_state_get(session->endpoint,&state))return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sequence");ipcbus_write_int(w,state.sequence);
	if(!filter||(types&BIT(EV_KEY))){
		ipcbus_write_key(w,"keys");ipcbus_write_map_begin(w);
		for(unsigned code=0;code<=KEY_MAX;code++)if(bit(state.keys,code)){
			char key[16];
			snprintf(key,sizeof(key),"%u",code);
			ipcbus_write_key(w,key);ipcbus_write_bool(w,true);
		}
		ipcbus_write_map_end(w);
	}
	if(!filter||(types&BIT(EV_LED))){
		ipcbus_write_key(w,"leds");ipcbus_write_map_begin(w);
		for(unsigned code=0;code<=LED_MAX;code++)if(bit(state.leds,code)){
			char key[16];
			snprintf(key,sizeof(key),"%u",code);
			ipcbus_write_key(w,key);ipcbus_write_bool(w,true);
		}
		ipcbus_write_map_end(w);
	}
	if(!filter||(types&BIT(EV_ABS))){
		ipcbus_write_key(w,"axes");ipcbus_write_map_begin(w);
		for(unsigned code=0;code<=ABS_MAX;code++){
			char key[16];
			snprintf(key,sizeof(key),"%u",code);
			ipcbus_write_key(w,key);ipcbus_write_int(w,state.absolute[code]);
		}
		ipcbus_write_map_end(w);
		ipcbus_write_key(w,"multitouch");ipcbus_write_array_begin(w);
		for(unsigned slot=0;slot<state.mt_slot_count;slot++){
			if(state.mt_tracking_id[slot]<0)continue;
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"slot");ipcbus_write_int(w,slot);
			ipcbus_write_key(w,"tracking_id");
			ipcbus_write_int(w,state.mt_tracking_id[slot]);
			ipcbus_write_map_end(w);
		}
		ipcbus_write_array_end(w);
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static int input_session_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct input_session*session=priv;
	int r;
	(void)read;
	if(session->ff_only)return EACCES;
	mutex_lock_uninterruptible(&input_objects_lock);
	if(kiosk_guard_input_check(false))r=EPERM;
	else{
		r=input_session_write_state(w,session,0,false);
		if(!r&&kiosk_guard_input_check(false))r=EPERM;
	}
	mutex_unlock(&input_objects_lock);
	return r;
}

static const char*input_clock_name(clockid_t clock){
	switch(clock){
		case CLOCK_REALTIME:return "realtime";
		case CLOCK_BOOTTIME:return "boottime";
		default:return "monotonic";
	}
}

static int input_clock_parse(ipcbus_view value,clockid_t*out){
	const char*name=ipcbus_view_string(value,NULL);
	if(!name)return EINVAL;
	if(!strcmp(name,"monotonic"))*out=CLOCK_MONOTONIC;
	else if(!strcmp(name,"realtime"))*out=CLOCK_REALTIME;
	else if(!strcmp(name,"boottime"))*out=CLOCK_BOOTTIME;
	else return EINVAL;
	return 0;
}

static void input_session_masks_free(uint64_t*masks[EV_CNT]){
	for(unsigned type=0;type<EV_CNT;type++){
		free(masks[type]);
		masks[type]=NULL;
	}
}

static int input_session_masks_parse(ipcbus_view value,
	uint64_t*masks[EV_CNT],uint32_t*types){
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	for(size_t i=0;i<ipcbus_view_count(value);i++){
		ipcbus_view row=ipcbus_view_at(value,i);
		ipcbus_view codes=ipcbus_view_get(row,"codes");
		int64_t type,code;
		unsigned maximum,words;
		if(!row.at||ipcbus_view_type(row)!=IPCBUS_TYPE_MAP||
		   !ipcbus_view_int(ipcbus_view_get(row,"type"),&type)||
		   type<0||type>EV_MAX||!codes.at||
		   ipcbus_view_type(codes)!=IPCBUS_TYPE_ARRAY)return EINVAL;
		maximum=max_code((unsigned)type);
		words=(maximum+64U)/64U;
		if(!masks[type]&&!(masks[type]=zalloc(words*sizeof(uint64_t))))
			return ENOMEM;
		for(size_t n=0;n<ipcbus_view_count(codes);n++){
			if(!ipcbus_view_int(ipcbus_view_at(codes,n),&code)||code<0||
			   code>maximum)return EINVAL;
			masks[type][code/64U]|=BIT(code%64U);
		}
		*types|=(uint32_t)BIT((unsigned)type);
	}
	return 0;
}

static bool input_session_event_allowed_locked(struct input_session*session,
	unsigned type,unsigned code){
	unsigned maximum;
	if(type==EV_SYN)return true;
	if(!session->mask_active)return true;
	if(type>=EV_CNT||!(session->types&BIT(type)))return false;
	if(!session->masks[type])return true;
	maximum=max_code(type);
	return code<=maximum&&!!(session->masks[type][code/64U]&BIT(code%64U));
}

static uint64_t input_event_timestamp_ns(clockid_t clock,uint64_t timestamp_ms){
	timespec now;
	int64_t clock_ns,monotonic_ns,offset;
	if(clock==CLOCK_MONOTONIC||kernel_clock_gettime(clock,&now))
		return timestamp_ms*UINT64_C(1000000);
	clock_ns=(int64_t)now.tv_sec*INT64_C(1000000000)+now.tv_nsec;
	monotonic_ns=(int64_t)timer_read_milliseconds()*INT64_C(1000000);
	offset=clock_ns-monotonic_ns;
	if(offset<0&&timestamp_ms*UINT64_C(1000000)<(uint64_t)-offset)return 0;
	return (uint64_t)((int64_t)(timestamp_ms*UINT64_C(1000000))+offset);
}

static int input_session_configuration_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct input_session*session=priv;
	(void)read;
	if(session->ff_only)return EACCES;
	if(kiosk_guard_input_check(false))return EPERM;
	mutex_lock_uninterruptible(&session->stream_lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"clock");
	ipcbus_write_string(w,input_clock_name(session->clock));
	ipcbus_write_key(w,"event_masks");ipcbus_write_array_begin(w);
	if(session->mask_active)for(unsigned type=0;type<EV_CNT;type++){
		if(!(session->types&BIT(type)))continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"type");ipcbus_write_int(w,type);
		ipcbus_write_key(w,"codes");ipcbus_write_array_begin(w);
		if(session->masks[type])for(unsigned code=0;
		   code<=max_code(type);code++)
			if(session->masks[type][code/64U]&BIT(code%64U))
				ipcbus_write_int(w,code);
		ipcbus_write_array_end(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	mutex_unlock(&session->stream_lock);
	return w->error;
}

static int input_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct input_session*session=priv;
	static const char*const properties[]={
		"OwnerBus","State","Configuration","Capabilities",
	};
	static const char*const ff_properties[]={"OwnerBus","Capabilities"};
	static const char*const writable[]={"Configuration"};
	static const char*const methods[]={
		"Grab","Inject","SetRepeat","SetAxis","SetKeycode","Resync",
		"UploadEffect","EraseEffect","PlayEffect","Revoke",
	};
	static const char*const ff_methods[]={
		"UploadEffect","EraseEffect","PlayEffect",
	};
	static const char*const channels[]={"Events"};
	(void)read;
	write_capabilities(w,session->ff_only?ff_properties:properties,
		session->ff_only?ARRAY_SIZE(ff_properties):ARRAY_SIZE(properties),
		session->ff_only?NULL:writable,
		session->ff_only?0:ARRAY_SIZE(writable),
		session->ff_only?ff_methods:methods,
		session->ff_only?ARRAY_SIZE(ff_methods):ARRAY_SIZE(methods),
		session->ff_only?NULL:channels,
		session->ff_only?0:ARRAY_SIZE(channels));
	return w->error;
}

static int input_session_configuration_review(ipcbus_kproperty*prop,
	ipcbus_view value,const ipcbus_sender*sender,void*priv){
	struct input_session*session=priv;
	uint64_t*masks[EV_CNT]={0};
	uint64_t*old[EV_CNT];
	input_stream_state state;
	clockid_t clock;
	uint32_t types=0;
	int r;
	(void)prop;(void)sender;
	if(session->ff_only)return -EACCES;
	if(kiosk_guard_input_check(true))return -EPERM;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=input_clock_parse(ipcbus_view_get(value,"clock"),&clock)))goto out;
	if((r=input_session_masks_parse(ipcbus_view_get(value,"event_masks"),
	   masks,&types)))goto out;
	mutex_lock_uninterruptible(&session->stream_lock);
	if(session->closed){r=ESTALE;goto unlock;}
	if((r=input_stream_reset(session->subscription,UINT32_MAX,&state))){
		mutex_unlock(&session->stream_lock);
		goto out;
	}
	memcpy(old,session->masks,sizeof(old));
	memcpy(session->masks,masks,sizeof(session->masks));
	session->clock=clock;
	session->types=types;
	session->mask_active=types!=0;
	memset(masks,0,sizeof(masks));
	mutex_unlock(&session->stream_lock);
	input_session_masks_free(old);
out:
	input_session_masks_free(masks);
	return r?-r:0;
unlock:
	mutex_unlock(&session->stream_lock);
	goto out;
}

/*
 * A touch device is driven by its driver, or by the owner of a virtual one.
 * No session may move its multitouch state, commit its frames or change its
 * axes by any other way: not Inject, not SetAxis.
 */
static bool input_dev_is_touch(input_dev*dev){
	return dev->virtual_touch||dev->kind==INPUT_DEVICE_TOUCHSCREEN||
		dev->kind==INPUT_DEVICE_TOUCHPAD||dev->kind==INPUT_DEVICE_TABLET||
		input_test_capability(dev,EV_ABS,ABS_MT_POSITION_X)||
		input_test_capability(dev,EV_ABS,ABS_MT_SLOT)||
		(input_test_capability(dev,EV_ABS,ABS_X)&&
		input_test_capability(dev,EV_KEY,BTN_TOUCH));
}

/*
 * What a session may inject into its device: a touch device is its owner's
 * alone, and a real one nobody's. A real keyboard or gamepad takes events an
 * authorized session injects, which its readers see marked synthetic.
 */
static int input_session_injectable(const struct input_session*session,
	input_dev*dev){
	return !session->virtual&&input_dev_is_touch(dev)?EPERM:0;
}

/*
 * What a session may reconfigure on its device: Grab, SetRepeat, SetAxis and
 * SetKeycode are for the owner of a virtual device alone. A real device of any
 * kind, a keyboard and a gamepad as much as a touchscreen, stays as its driver
 * made it and as its readers hold it: an injector may not take its events from
 * them, retime its repeat, move its axes or remap its keys.
 */
static int input_session_configurable(const struct input_session*session){
	return session->virtual?0:EPERM;
}

static int input_arg_int(ipcbus_view request,const char*name,int64_t minimum,
	int64_t maximum,int64_t*out){
	ipcbus_view value=ipcbus_view_get(request,name);
	if(!value.at||!ipcbus_view_int(value,out)||*out<minimum||*out>maximum)
		return EINVAL;
	return 0;
}

static int input_session_grab_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value=ipcbus_view_get(request,"exclusive");
	bool exclusive=false;
	int r;
	if((r=input_session_enter(session,call,false,&dev)))return -r;
	if((r=input_session_configurable(session)))goto out;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if(!value.at||!ipcbus_view_bool(value,&exclusive)){r=EINVAL;goto out;}
	if(exclusive){
		if(!session->grabbed){
			r=input_grab_device(dev,&session->handler);
			if(!r)session->grabbed=true;
		}
	}else if(session->grabbed){
		r=input_release_device(dev,&session->handler);
		if(!r)session->grabbed=false;
	}
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_inject_parse(ipcbus_view event,int64_t*type,int64_t*code,
	int64_t*value){
	if(!event.at||ipcbus_view_type(event)!=IPCBUS_TYPE_MAP||
	   input_arg_int(event,"type",0,EV_MAX,type)||
	   input_arg_int(event,"code",0,UINT16_MAX,code)||
	   input_arg_int(event,"value",INT32_MIN,INT32_MAX,value))return EINVAL;
	return 0;
}

static int input_session_inject_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view events=ipcbus_view_get(ipcbus_kcall_request(call),"events");
	size_t count=ipcbus_view_count(events);
	bool touch=false;
	int64_t type=0,code=0,value=0;
	int r;
	if(!input_inject_authorized(call))return -EACCES;
	if((r=input_session_enter(session,call,false,&dev)))return -r;
	/* Touch is injected through a virtual device of one's own, nowhere else. */
	if((r=input_session_injectable(session,dev)))goto out;
	if(!events.at||ipcbus_view_type(events)!=IPCBUS_TYPE_ARRAY){r=EINVAL;goto out;}
	if(count>INPUT_INJECT_EVENTS_MAX){r=E2BIG;goto out;}
	/* The whole batch is checked first, so a bad event applies nothing. */
	for(size_t i=0;i<count;i++){
		if((r=input_inject_parse(ipcbus_view_at(events,i),&type,&code,&value))||
		   (r=input_inject_validate(dev,session->virtual!=NULL,(unsigned)type,
		   (unsigned)code,(int)value)))goto out;
		if(type==EV_ABS)touch=true;
	}
	/* A touch frame is whole: it ends where a reader may commit it. */
	if(touch&&(type!=EV_SYN||code!=SYN_REPORT)){r=EINVAL;goto out;}
	/* Nothing is dropped silently: another session's grab refuses it. */
	if(dev->grab&&dev->grab!=&session->handler){r=EBUSY;goto out;}
	if((r=input_session_rate_take(session,count)))goto out;
	for(size_t i=0;i<count;i++){
		(void)input_inject_parse(ipcbus_view_at(events,i),&type,&code,&value);
		if((r=input_inject_event_owned(dev,&session->handler,session,
			(unsigned)type,(unsigned)code,(int)value)))break;
		if(type==EV_ABS)
			input_session_track_touch(session,(unsigned)code,(int)value);
		else if(type==EV_KEY&&(value==0||value==1)&&
		   input_test_capability(dev,EV_KEY,(unsigned)code))
			input_session_track_key(session,(unsigned)code,(int)value);
	}
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_repeat_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t delay,period;
	int r;
	if((r=input_session_enter(session,call,false,&dev)))return -r;
	if((r=input_session_configurable(session)))goto out;
	if((r=input_arg_int(request,"delay_ms",0,UINT32_MAX,&delay))||
	   (r=input_arg_int(request,"period_ms",0,UINT32_MAX,&period)))
		goto out;
	r=input_set_repeat(dev,(unsigned)delay,(unsigned)period);
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_axis_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t code,value,minimum,maximum,fuzz,flat,resolution;
	int r;
	if((r=input_session_enter(session,call,false,&dev)))return -r;
	/* A touch device's ranges are its driver's; a virtual one's are the real one's. */
	if((r=input_session_configurable(session))||
	   (input_dev_is_touch(dev)&&(r=EPERM)))goto out;
	if((r=input_arg_int(request,"code",0,ABS_MAX,&code))||
	   (r=input_arg_int(request,"value",INT32_MIN,INT32_MAX,&value))||
	   (r=input_arg_int(request,"min",INT32_MIN,INT32_MAX,&minimum))||
	   (r=input_arg_int(request,"max",INT32_MIN,INT32_MAX,&maximum))||
	   (r=input_arg_int(request,"fuzz",0,INT32_MAX,&fuzz))||
	   (r=input_arg_int(request,"flat",0,INT32_MAX,&flat))||
	   (r=input_arg_int(request,"resolution",0,INT32_MAX,&resolution)))
		goto out;
	if(minimum>=maximum){r=EINVAL;goto out;}
	/* No new axis, ever. */
	if(!input_test_capability(dev,EV_ABS,(unsigned)code)){r=EINVAL;goto out;}
	r=input_set_abs_params(dev,(unsigned)code,(int)minimum,
		(int)maximum,(int)fuzz,(int)flat,(int)resolution);
	if(!r)input_inject_event(dev,&session->handler,EV_ABS,
		(unsigned)code,(int)value);
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_keycode_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view index_view=ipcbus_view_get(request,"index");
	ipcbus_view scan_view=ipcbus_view_get(request,"scancode");
	input_keymap_entry entry={0};
	const uint8_t*scancode;
	size_t scancode_length;
	int64_t keycode,index;
	bool have_index=index_view.at&&!ipcbus_view_is_null(index_view);
	bool have_scan=scan_view.at&&!ipcbus_view_is_null(scan_view);
	int r;
	if((r=input_session_enter(session,call,false,&dev)))return -r;
	if((r=input_session_configurable(session)))goto out;
	if(have_index==have_scan){r=EINVAL;goto out;}
	if((r=input_arg_int(request,"keycode",0,KEY_MAX,&keycode)))goto out;
	if(have_index){
		if((r=input_arg_int(request,"index",0,UINT16_MAX,&index)))goto out;
		entry.flags=INPUT_KEYMAP_BY_INDEX;
		entry.index=(uint16_t)index;
	}else{
		if(!(scancode=ipcbus_view_blob(scan_view,&scancode_length))||
		   !scancode_length||scancode_length>sizeof(entry.scancode)){
			r=EINVAL;
			goto out;
		}
		entry.len=(uint8_t)scancode_length;
		memcpy(entry.scancode,scancode,scancode_length);
	}
	entry.keycode=(uint32_t)keycode;
	r=input_set_keycode(dev,&entry);
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_resync_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view types_view=ipcbus_view_get(request,"types");
	input_stream_state state;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint32_t types=0;
	int r;
	if((r=input_session_enter(session,call,false,&dev)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||
	   !types_view.at||ipcbus_view_type(types_view)!=IPCBUS_TYPE_ARRAY){
		r=EINVAL;
		goto out;
	}
	for(size_t i=0;i<ipcbus_view_count(types_view);i++){
		int64_t type;
		if(!ipcbus_view_int(ipcbus_view_at(types_view,i),&type)||type<0||
		   type>EV_MAX){r=EINVAL;goto out;}
		types|=(uint32_t)BIT((unsigned)type);
	}
	mutex_lock_uninterruptible(&session->stream_lock);
	if((r=input_stream_reset(session->subscription,types,&state))){
		mutex_unlock(&session->stream_lock);
		goto out;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"state");
	input_session_write_state(&w,session,types,true);
	ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,state.sequence);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	mutex_unlock(&session->stream_lock);
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_view_int_opt(ipcbus_view view,const char*name,int64_t minimum,
	int64_t maximum,int64_t*out,bool*present){
	ipcbus_view value=ipcbus_view_get(view,name);
	*present=false;
	if(!value.at||ipcbus_view_is_null(value))return 0;
	if(!ipcbus_view_int(value,out)||*out<minimum||*out>maximum)return EINVAL;
	*present=true;
	return 0;
}

static int input_parse_envelope(ipcbus_view parameters,input_ff_envelope*out){
	ipcbus_view envelope=ipcbus_view_get(parameters,"envelope");
	int64_t value;
	bool present;
	int r;
	if(!envelope.at||ipcbus_view_is_null(envelope))return 0;
	if(ipcbus_view_type(envelope)!=IPCBUS_TYPE_MAP)return EINVAL;
	if((r=input_view_int_opt(envelope,"attack_length_ms",0,UINT16_MAX,&value,
	   &present)))return r;
	if(present)out->attack_length=(uint16_t)value;
	if((r=input_view_int_opt(envelope,"attack_level",0,UINT16_MAX,&value,
	   &present)))return r;
	if(present)out->attack_level=(uint16_t)value;
	if((r=input_view_int_opt(envelope,"fade_length_ms",0,UINT16_MAX,&value,
	   &present)))return r;
	if(present)out->fade_length=(uint16_t)value;
	if((r=input_view_int_opt(envelope,"fade_level",0,UINT16_MAX,&value,
	   &present)))return r;
	if(present)out->fade_level=(uint16_t)value;
	return 0;
}

static int input_parse_condition(ipcbus_view parameters,input_ff_effect*effect){
	ipcbus_view axes=ipcbus_view_get(parameters,"axes");
	int64_t value;
	int r;
	if(!axes.at||ipcbus_view_count(axes)!=2)return EINVAL;
	for(unsigned i=0;i<2;i++){
		ipcbus_view axis=ipcbus_view_at(axes,i);
		input_ff_condition_effect*condition=&effect->u.condition[i];
		if(ipcbus_view_type(axis)!=IPCBUS_TYPE_MAP)return EINVAL;
		if((r=input_arg_int(axis,"right_saturation",0,UINT16_MAX,&value)))
			return r;
		condition->right_saturation=(uint16_t)value;
		if((r=input_arg_int(axis,"left_saturation",0,UINT16_MAX,&value)))
			return r;
		condition->left_saturation=(uint16_t)value;
		if((r=input_arg_int(axis,"right_coefficient",INT16_MIN,INT16_MAX,
		   &value)))return r;
		condition->right_coeff=(int16_t)value;
		if((r=input_arg_int(axis,"left_coefficient",INT16_MIN,INT16_MAX,
		   &value)))return r;
		condition->left_coeff=(int16_t)value;
		if((r=input_arg_int(axis,"deadband",0,UINT16_MAX,&value)))return r;
		condition->deadband=(uint16_t)value;
		if((r=input_arg_int(axis,"center",INT16_MIN,INT16_MAX,&value)))
			return r;
		condition->center=(int16_t)value;
	}
	return 0;
}

static int input_parse_periodic(ipcbus_view parameters,input_ff_effect*effect,
	int16_t**custom_out){
	input_ff_periodic_effect*periodic=&effect->u.periodic;
	ipcbus_view samples=ipcbus_view_get(parameters,"samples");
	int64_t value;
	int r;
	if((r=input_arg_int(parameters,"waveform",FF_WAVEFORM_MIN,FF_WAVEFORM_MAX,
	   &value)))return r;
	periodic->waveform=(uint16_t)value;
	if((r=input_arg_int(parameters,"period_ms",0,UINT16_MAX,&value)))return r;
	periodic->period=(uint16_t)value;
	if((r=input_arg_int(parameters,"magnitude",INT16_MIN,INT16_MAX,&value)))
		return r;
	periodic->magnitude=(int16_t)value;
	if((r=input_arg_int(parameters,"offset",INT16_MIN,INT16_MAX,&value)))
		return r;
	periodic->offset=(int16_t)value;
	if((r=input_arg_int(parameters,"phase",0,UINT16_MAX,&value)))return r;
	periodic->phase=(uint16_t)value;
	if((r=input_parse_envelope(parameters,&periodic->envelope)))return r;
	if(samples.at&&!ipcbus_view_is_null(samples)){
		if(ipcbus_view_type(samples)!=IPCBUS_TYPE_ARRAY||
		   ipcbus_view_count(samples)>1024)return EINVAL;
		size_t count=ipcbus_view_count(samples);
		if(count){
			int16_t*data=malloc(count*sizeof(*data));
			if(!data)return ENOMEM;
			for(size_t i=0;i<count;i++){
				if(!ipcbus_view_int(ipcbus_view_at(samples,i),&value)||
				   value<INT16_MIN||value>INT16_MAX){
					free(data);
					return EINVAL;
				}
				data[i]=(int16_t)value;
			}
			periodic->custom_data=data;
			periodic->custom_len=(uint32_t)count;
			*custom_out=data;
		}
	}
	return 0;
}

static int input_session_upload_effect_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view parameters=ipcbus_view_get(request,"parameters");
	input_ff_effect effect={.id=-1};
	int16_t*custom=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int64_t value;
	int r;
	if((r=input_session_enter(session,call,true,&dev)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||
	   !parameters.at||ipcbus_view_type(parameters)!=IPCBUS_TYPE_MAP){
		r=EINVAL;
		goto out;
	}
	if((r=input_arg_int(request,"type",0,UINT16_MAX,&value)))goto out;
	effect.type=(uint16_t)value;
	if((r=input_arg_int(request,"direction",0,UINT16_MAX,&value)))goto out;
	effect.direction=(uint16_t)value;
	ipcbus_view id_view=ipcbus_view_get(request,"id");
	if(id_view.at&&!ipcbus_view_is_null(id_view)){
		if((r=input_arg_int(request,"id",-1,INT16_MAX,&value)))goto out;
		effect.id=(int16_t)value;
	}
	ipcbus_view trigger=ipcbus_view_get(request,"trigger");
	if(trigger.at&&!ipcbus_view_is_null(trigger)){
		if(ipcbus_view_type(trigger)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
		if((r=input_arg_int(trigger,"button",0,UINT16_MAX,&value)))goto out;
		effect.trigger.button=(uint16_t)value;
		if((r=input_arg_int(trigger,"interval_ms",0,UINT16_MAX,&value)))
			goto out;
		effect.trigger.interval=(uint16_t)value;
	}
	ipcbus_view replay=ipcbus_view_get(request,"replay");
	if(replay.at&&!ipcbus_view_is_null(replay)){
		if(ipcbus_view_type(replay)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
		if((r=input_arg_int(replay,"length_ms",0,UINT16_MAX,&value)))goto out;
		effect.replay.length=(uint16_t)value;
		if((r=input_arg_int(replay,"delay_ms",0,UINT16_MAX,&value)))goto out;
		effect.replay.delay=(uint16_t)value;
	}
	switch(effect.type){
		case FF_RUMBLE:
			if((r=input_arg_int(parameters,"strong",0,UINT16_MAX,&value)))
				goto out;
			effect.u.rumble.strong_magnitude=(uint16_t)value;
			if((r=input_arg_int(parameters,"weak",0,UINT16_MAX,&value)))
				goto out;
			effect.u.rumble.weak_magnitude=(uint16_t)value;
			break;
		case FF_CONSTANT:
			if((r=input_arg_int(parameters,"level",INT16_MIN,INT16_MAX,
			   &value)))goto out;
			effect.u.constant.level=(int16_t)value;
			if((r=input_parse_envelope(parameters,&effect.u.constant.envelope)))
				goto out;
			break;
		case FF_RAMP:
			if((r=input_arg_int(parameters,"start",INT16_MIN,INT16_MAX,
			   &value)))goto out;
			effect.u.ramp.start_level=(int16_t)value;
			if((r=input_arg_int(parameters,"end",INT16_MIN,INT16_MAX,
			   &value)))goto out;
			effect.u.ramp.end_level=(int16_t)value;
			if((r=input_parse_envelope(parameters,&effect.u.ramp.envelope)))
				goto out;
			break;
		case FF_PERIODIC:
			if((r=input_parse_periodic(parameters,&effect,&custom)))goto out;
			break;
		case FF_SPRING:
		case FF_FRICTION:
		case FF_DAMPER:
		case FF_INERTIA:
			if((r=input_parse_condition(parameters,&effect)))goto out;
			break;
		default:r=EOPNOTSUPP;goto out;
	}
	if((r=input_session_ff_rate_take(session)))goto out;
	r=input_ff_upload(dev,&effect,session);
	if(!r){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,effect.id);
		ipcbus_write_map_end(&w);
		r=ipcbus_writer_finish(&w,&data,&length);
		if(!r)r=ipcbus_kcall_reply(call,data,length);
		ipcbus_writer_fini(&w);
	}
out:
	free(custom);
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_erase_effect_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	int64_t id;
	int r;
	if((r=input_session_enter(session,call,true,&dev)))return -r;
	if((r=input_arg_int(ipcbus_kcall_request(call),"id",0,INT16_MAX,&id)))
		goto out;
	r=input_ff_erase(dev,(int)id,session);
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_play_effect_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t id,count;
	int r;
	if((r=input_session_enter(session,call,true,&dev)))return -r;
	if((r=input_arg_int(request,"id",0,INT16_MAX,&id))||
	   (r=input_arg_int(request,"count",0,INT32_MAX,&count)))goto out;
	if(count&&(r=input_session_ff_rate_take(session)))goto out;
	r=input_ff_play(dev,(int)id,(int)count,session);
out:
	input_session_leave(session,dev);
	return r?-r:0;
}

static int input_session_revoke_call(ipcbus_kcall*call,void*priv){
	struct input_session*session=priv;
	input_dev*dev;
	(void)call;
	int r=input_session_enter(session,call,false,&dev);
	if(r)return -r;
	input_session_close_active(session,dev);
	input_session_leave(session,dev);
	return 0;
}

/*
 * Takes a place for an owner's device, within its own and the system's limits.
 * An owner is a process, however many buses it opens; a kernel caller has no
 * process, and is its bus.
 */
static int input_virtual_reserve(struct input_virtual*virtual,uint64_t bus,
	pid_t tgid){
	unsigned total=0,mine=0;
	/* A session nothing could destroy still holds a place; try that again first. */
	input_destroy_retry();
	mutex_lock_uninterruptible(&input_objects_lock);
	for(struct input_virtual*it=input_virtuals;it;it=it->next){
		total++;
		if(tgid?it->owner_tgid==tgid:!it->owner_tgid&&it->owner_bus==bus)mine++;
	}
	if(total>=INPUT_VIRTUAL_MAX||mine>=INPUT_VIRTUAL_PER_OWNER){
		mutex_unlock(&input_objects_lock);
		return EBUSY;
	}
	virtual->owner_bus=bus;
	virtual->owner_tgid=tgid;
	virtual->next=input_virtuals;
	input_virtuals=virtual;
	mutex_unlock(&input_objects_lock);
	return 0;
}

static void input_virtual_forget(struct input_virtual*virtual){
	struct input_virtual**link;
	mutex_lock_uninterruptible(&input_objects_lock);
	for(link=&input_virtuals;*link&&*link!=virtual;link=&(*link)->next);
	if(*link)*link=virtual->next;
	mutex_unlock(&input_objects_lock);
}

void input_ipcbus_test_refuse_destroy(const char*path,unsigned queues,
	unsigned tasks){
	spinlock_lock(&input_refuse_lock);
	strlcpy(input_refuse_path,path?path:"",sizeof(input_refuse_path));
	input_refuse_queues=path?queues:0;
	input_refuse_tasks=path?tasks:0;
	spinlock_unlock(&input_refuse_lock);
}

unsigned input_ipcbus_test_stranded(void){
	return __atomic_load_n(&input_stranded_count,__ATOMIC_ACQUIRE);
}

/* Whether the test hook refuses this time the destruction of path, spending one of its count. */
static bool input_destroy_refused(const char*path,unsigned*count){
	bool refused=false;
	if(!path)return false;
	spinlock_lock(&input_refuse_lock);
	if(*count&&!strcmp(input_refuse_path,path)){
		(*count)--;
		refused=true;
	}
	spinlock_unlock(&input_refuse_lock);
	return refused;
}

static int input_destroy_task(void*argument){
	work_struct*work=argument;
	work_func_t run=work->func;
	run(work);
	return 0;
}

/*
 * Runs a destruction where it may sleep: on the destroy queue, and were that
 * to refuse it, in a task of its own. False when neither ran, and then the
 * caller keeps it, to be asked for again.
 *
 * queue_work refuses a work only for no queue or function, or when it is
 * pending already. Each destruction is asked for once, and its work was not
 * queued before, so a refusal is none of the latter, and running the work in
 * a task of its own cannot run it twice. path names it for the test hook; NULL
 * is never refused.
 */
static bool input_destroy_queue(work_struct*work,const char*path){
	task*worker;
	if(!input_destroy_refused(path,&input_refuse_queues)&&
	   queue_work(input_destroy_wq?input_destroy_wq:system_wq,work))return true;
	log_error("cannot queue input destruction, running it in a task");
	if(input_destroy_refused(path,&input_refuse_tasks))return false;
	worker=task_create_kernel_ex("input-destroy",input_destroy_task,work,
		TASK_PRIORITY_DEFAULT,true);
	if(worker&&!task_start(worker))return true;
	if(worker)task_free(worker);
	return false;
}

/*
 * Keeps a destruction nothing could run, in the very session or object it
 * frees. It stays asked for, so no one starts it twice, and its owner stays,
 * as it would have until the destruction ran, with its place in the limits
 * held. It is asked for again when another session or object is made, or
 * another ends, and else by a timer that backs off from INPUT_RETRY_MIN_MS to
 * INPUT_RETRY_MAX_MS while one is kept, and is idle with none.
 */
static void input_destroy_strand(struct input_stranded*entry,
	void(*retry)(void*owner),void*owner){
	unsigned delay;
	entry->retry=retry;
	entry->owner=owner;
	spinlock_lock(&input_stranded_lock);
	entry->next=input_stranded;
	input_stranded=entry;
	/* Counted under the lock the retry detaches it under, so never behind that. */
	__atomic_add_fetch(&input_stranded_count,1,__ATOMIC_ACQ_REL);
	delay=input_retry_delay;
	input_retry_delay=MIN(input_retry_delay*2U,INPUT_RETRY_MAX_MS);
	spinlock_unlock(&input_stranded_lock);
	(void)queue_delayed_work(system_wq,&input_retry_work,delay);
}

/* Asks again for each destruction kept; one that is refused again is kept again. */
static void input_destroy_retry(void){
	struct input_stranded*list;
	spinlock_lock(&input_stranded_lock);
	list=input_stranded;
	input_stranded=NULL;
	spinlock_unlock(&input_stranded_lock);
	while(list){
		struct input_stranded*entry=list;
		void(*retry)(void*owner)=entry->retry;
		void*owner=entry->owner;
		list=entry->next;
		__atomic_sub_fetch(&input_stranded_count,1,__ATOMIC_ACQ_REL);
		retry(owner);
	}
	/* Nothing refused again: the next one that is starts the backoff over. */
	spinlock_lock(&input_stranded_lock);
	if(!input_stranded)input_retry_delay=INPUT_RETRY_MIN_MS;
	spinlock_unlock(&input_stranded_lock);
}

static void input_retry_work_fn(work_struct*work){
	(void)work;
	input_destroy_retry();
}

static void input_virtual_release_work(work_struct*work){
	struct input_virtual*virtual=container_of_work(work,struct input_virtual,
		work);
	(void)input_unregister_device(virtual->dev);
	free(virtual->dev);
	input_virtual_forget(virtual);
	free(virtual);
}

/*
 * Unregisters and frees a virtual device from the destroy queue. Were it run
 * by none, it is done here: a device must never be left registered, nor its
 * place in the limits kept.
 */
static void input_virtual_release(struct input_virtual*virtual){
	INIT_WORK(&virtual->work,input_virtual_release_work);
	if(!input_destroy_queue(&virtual->work,NULL)){
		log_error("cannot run virtual input device release");
		input_virtual_release_work(&virtual->work);
	}
}

static void input_session_destroy(struct input_session*session){
	input_session_ff_untrack(session);
	ipcbus_kwatch_cancel(session->watch);
	session->watch=NULL;
	__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
	(void)cancel_work_sync(&session->wake_work);
	if(session->subscription){
		input_stream_unsubscribe(session->subscription);
		session->subscription=NULL;
	}
	(void)cancel_work_sync(&session->wake_work);
	input_session_masks_free(session->masks);
	input_dev*dev=session->endpoint?input_endpoint_device(session->endpoint):NULL;
	input_session_release_keys(session,dev);
	if(session->grabbed&&dev){
		(void)input_release_device(dev,&session->handler);
		session->grabbed=false;
	}
	if(session->handler.registered)
		(void)input_unregister_handler(&session->handler);
	if(dev)input_ff_flush(dev,session);
	if(dev)input_device_put(dev);
	/* The contacts are lifted above; now the device itself goes. */
	if(session->virtual)input_virtual_release(session->virtual);
	session->virtual=NULL;
	ipcbus_kmethod_destroy(session->revoke);session->revoke=NULL;
	ipcbus_kmethod_destroy(session->play_effect);session->play_effect=NULL;
	ipcbus_kmethod_destroy(session->erase_effect);session->erase_effect=NULL;
	ipcbus_kmethod_destroy(session->upload_effect);session->upload_effect=NULL;
	ipcbus_kmethod_destroy(session->resync);session->resync=NULL;
	ipcbus_kmethod_destroy(session->set_keycode);session->set_keycode=NULL;
	ipcbus_kmethod_destroy(session->set_axis);session->set_axis=NULL;
	ipcbus_kmethod_destroy(session->set_repeat);session->set_repeat=NULL;
	ipcbus_kmethod_destroy(session->inject);session->inject=NULL;
	ipcbus_kmethod_destroy(session->grab);session->grab=NULL;
	ipcbus_kproperty_destroy(session->capabilities);
	session->capabilities=NULL;
	ipcbus_kproperty_destroy(session->configuration);
	session->configuration=NULL;
	ipcbus_kproperty_destroy(session->owner_bus_prop);
	session->owner_bus_prop=NULL;
	ipcbus_kproperty_destroy(session->state);session->state=NULL;
	ipcbus_kchannel_destroy(session->events);session->events=NULL;
	input_endpoint_put(session->endpoint);session->endpoint=NULL;
	free(session);
	/* One more is gone; a destruction nothing could run before may now. */
	input_destroy_retry();
}

static void input_session_destroy_work(work_struct*work){
	input_session_destroy(container_of_work(work,struct input_session,
		destroy_work));
}

/*
 * Starts the destruction, once asked for. Where nothing can run it, the
 * session stays kept, closed and out of its object's reach, to be tried
 * again: a call on it is refused, so no later put_ref or close would.
 */
static void input_session_start_destroy(void*owner){
	struct input_session*session=owner;
	INIT_WORK(&session->destroy_work,input_session_destroy_work);
	if(input_destroy_queue(&session->destroy_work,session->path))return;
	log_error("cannot run input session destruction, keeping it to try again");
	input_destroy_strand(&session->stranded,input_session_start_destroy,session);
}

static void input_session_queue_destroy(struct input_session*session){
	if(!session||__atomic_exchange_n(&session->destroying,true,
	   __ATOMIC_ACQ_REL))return;
	input_session_start_destroy(session);
}

static bool input_session_match(input_dev*dev,void*data){
	struct input_session*session=data;
	return input_endpoint_is_device(session->endpoint,dev);
}

static void input_session_handler_event(input_dev*dev,unsigned type,
	unsigned code,int value,void*data){
	(void)dev;(void)type;(void)code;(void)value;(void)data;
}

static int input_session_method_create(struct input_session*session,
	const char*name,ipcbus_kmethod_fn fn,ipcbus_kmethod**out){
	int r=ipcbus_kmethod_create_group_bus(session->path,name,0,0,0610,
		session->owner_bus,fn,session,out);
	if(!r)r=ipcbus_kmethod_set_perm(*out,0,
		session->ff_only?AUX_HAPTICS_GID:AUX_INPUT_GID,0610,NULL,0);
	return r;
}

static int input_session_methods_create(struct input_session*session){
	int r;
	if((r=input_session_method_create(session,"Grab",
	   input_session_grab_call,&session->grab)))return r;
	if((r=input_session_method_create(session,"Inject",
	   input_session_inject_call,&session->inject)))return r;
	if((r=input_session_method_create(session,"SetRepeat",
	   input_session_repeat_call,&session->set_repeat)))return r;
	if((r=input_session_method_create(session,"SetAxis",
	   input_session_axis_call,&session->set_axis)))return r;
	if((r=input_session_method_create(session,"SetKeycode",
	   input_session_keycode_call,&session->set_keycode)))return r;
	if((r=input_session_method_create(session,"Resync",
	   input_session_resync_call,&session->resync)))return r;
	if((r=input_session_method_create(session,"UploadEffect",
	   input_session_upload_effect_call,&session->upload_effect)))return r;
	if((r=input_session_method_create(session,"EraseEffect",
	   input_session_erase_effect_call,&session->erase_effect)))return r;
	if((r=input_session_method_create(session,"PlayEffect",
	   input_session_play_effect_call,&session->play_effect)))return r;
	return input_session_method_create(session,"Revoke",
		input_session_revoke_call,&session->revoke);
}

static int input_session_create(struct input_object*object,ipcbus_kcall*call,
	struct input_virtual**virtual,bool force_feedback){
	struct input_session*session=NULL;
	input_stream_state initial;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t instance,bus=ipcbus_kcall_bus(call);
	int r;
	input_destroy_retry();
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	/* From here the session owns the virtual device and releases it. */
	if(virtual){session->virtual=*virtual;*virtual=NULL;}
	INIT_WORK(&session->wake_work,input_session_event_work);
	mutex_init(&session->stream_lock,"input-session");
	mutex_init(&session->operation_lock,"input-session-operation");
	mutex_init(&session->rate_lock,"input-session-rate");
	mutex_init(&session->key_lock,"input-session-keys");
	session->clock=CLOCK_MONOTONIC;
	session->owner_bus=bus;
	session->ff_only=force_feedback;
	if(force_feedback&&(r=input_session_ff_track(session)))goto fail;
	session->endpoint=input_endpoint_ref(object->endpoint);
	if(!session->endpoint){r=ENODEV;goto fail;}
	do{
		instance=__atomic_add_fetch(&next_session,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	session->instance=instance;
	if(snprintf(session->path,sizeof(session->path),"%s/"INPUT_SESSION_NAME
	   "/%llx",object->path,(unsigned long long)session->instance)>=
	   (int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	session->handler=(input_handler){
		.match=input_session_match,
		.event=input_session_handler_event,
		.data=session,
	};
	if(!force_feedback&&(r=input_register_handler(&session->handler)))goto fail;
	if(!force_feedback&&(r=ipcbus_kchannel_create_mode_bus(session->path,
	   "Events",0400,bus,&session->events)))goto fail;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"OwnerBus",
	   IPCBUS_PROP_READONLY,0400,bus,NULL,input_session_owner_bus_read,
	   session,&session->owner_bus_prop)))goto fail;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"State",
	   IPCBUS_PROP_READONLY,0400,bus,NULL,input_session_state_read,session,
	   &session->state)))goto fail;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Configuration",
	   IPCBUS_PROP_REVIEW,0600,bus,input_session_configuration_review,
	   input_session_configuration_read,session,&session->configuration)))
		goto fail;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0400,bus,NULL,input_session_capabilities_read,session,
	   &session->capabilities)))goto fail;
	if((r=input_session_methods_create(session)))goto fail;
	ipcbus_kproperty_set_owner_bus(session->owner_bus_prop,bus);
	if(session->events)ipcbus_kchannel_set_owner_bus(session->events,bus);
	if(!force_feedback&&(r=input_stream_subscribe(session->endpoint,
	   INPUT_SESSION_CAPACITY,input_session_wake,session,
	   &session->subscription,&initial)))goto fail;
	mutex_lock_uninterruptible(&input_objects_lock);
	if(object->removed){
		mutex_unlock(&input_objects_lock);
		r=ENODEV;
		goto fail;
	}
	session->object=object;
	session->next=object->sessions;
	object->sessions=session;
	/* Keep the creator alive until publication, watch arming and reply finish. */
	session->refs=1;
	mutex_unlock(&input_objects_lock);
	if((r=ipcbus_kcall_watch_bus(call,input_session_gone,session,
		&session->watch))){
		input_session_close(session);
		input_session_put_ref(session);
		return -r;
	}
	if(__atomic_load_n(&session->closed,__ATOMIC_ACQUIRE))
		r=ESTALE;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,session->instance);
	ipcbus_write_key(&w,"device");ipcbus_write_string(&w,object->path);
	ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	if(r){
		input_session_close(session);
	}
	input_session_put_ref(session);
	return -r;
fail:
	input_session_destroy(session);
	return -r;
}

/* The axes and keys a virtual touch device takes over from the real one. */
static const uint16_t input_virtual_axes[]={
	ABS_X,ABS_Y,ABS_MT_POSITION_X,ABS_MT_POSITION_Y,ABS_MT_TOUCH_MAJOR,
	ABS_MT_PRESSURE,
};

static int input_virtual_build(input_dev*vdev,input_dev*source){
	input_absinfo info[ARRAY_SIZE(input_virtual_axes)];
	input_absinfo tracking={0};
	bool present[ARRAY_SIZE(input_virtual_axes)];
	unsigned slots;
	uintn_t flags;
	int r;
	if(!input_test_capability(source,EV_ABS,ABS_MT_POSITION_X)&&
	   !input_test_capability(source,EV_ABS,ABS_X))return EINVAL;
	flags=spinlock_lock_irqsave(&source->event_lock);
	slots=source->mt_slot_count;
	tracking=source->absinfo[ABS_MT_TRACKING_ID];
	for(size_t i=0;i<ARRAY_SIZE(input_virtual_axes);i++){
		present[i]=input_test_capability(source,EV_ABS,input_virtual_axes[i]);
		if(present[i])info[i]=source->absinfo[input_virtual_axes[i]];
	}
	spinlock_unlock_irqrestore(&source->event_lock,flags);
	vdev->name="emulated-input virtual touchscreen";
	vdev->phys="emulated-input/touch";
	vdev->kind=INPUT_DEVICE_TOUCHSCREEN;
	vdev->id=(input_id){.bustype=BUS_VIRTUAL,.vendor=0x1209,.product=0x7001,
		.version=1};
	vdev->virtual_touch=true;
	/* Multitouch protocol B has slots; positions without them are not it. */
	if(!slots&&(input_test_capability(source,EV_ABS,ABS_MT_POSITION_X)||
	   input_test_capability(source,EV_ABS,ABS_MT_POSITION_Y)))return EINVAL;
	if(slots&&(r=input_mt_init_slots(vdev,slots,INPUT_MT_DIRECT)))return r;
	if(!slots)vdev->properties|=INPUT_PROP_DIRECT;
	/* The very ranges of the real device, so a position lands where it would. */
	for(size_t i=0;i<ARRAY_SIZE(input_virtual_axes);i++)
		if(present[i]&&(r=input_set_abs_params(vdev,input_virtual_axes[i],
		   info[i].minimum,info[i].maximum,0,0,info[i].resolution)))return r;
	if(slots&&tracking.minimum<tracking.maximum&&
	   (r=input_set_abs_params(vdev,ABS_MT_TRACKING_ID,tracking.minimum,
	   tracking.maximum,0,0,0)))return r;
	if(input_test_capability(source,EV_KEY,BTN_TOUCH)&&
	   (r=input_set_capability(vdev,EV_KEY,BTN_TOUCH)))return r;
	if(input_test_capability(source,EV_KEY,BTN_TOOL_FINGER)&&
	   (r=input_set_capability(vdev,EV_KEY,BTN_TOOL_FINGER)))return r;
	return 0;
}

static struct input_object*input_object_for_device(input_dev*dev){
	struct input_object*found=NULL;
	mutex_lock_uninterruptible(&input_objects_lock);
	for(struct input_object*object=input_objects;object;object=object->next)
		if(!object->removed&&input_endpoint_is_device(object->endpoint,dev)){
			found=object;
			break;
		}
	mutex_unlock(&input_objects_lock);
	return found;
}

/*
 * Makes a touch device of the injector's own, with the axes and ranges of
 * this one, and opens the session that drives it. Injected touches then
 * never share slots or tracking ids with the real driver, as with uinput.
 * The device goes when the session does.
 */
static int input_object_create_virtual_call(ipcbus_kcall*call,void*priv){
	struct input_object*object=priv;
	struct input_virtual*virtual=NULL;
	struct input_object*created;
	input_dev*source,*vdev=NULL;
	unsigned output=WINDOW_INPUT_NO_OUTPUT;
	pid_t tgid=0;
	int r;
	if(kiosk_guard_input_check(false))return -EPERM;
	if(!input_inject_authorized(call))return -EACCES;
	ipcbus_kcall_sender(call,NULL,&tgid,NULL);
	if(!(source=input_endpoint_device(object->endpoint)))return -ENODEV;
	if(source->virtual_touch){r=EPERM;goto out;}
	virtual=zalloc(sizeof(*virtual));
	vdev=zalloc(sizeof(*vdev));
	if(!virtual||!vdev){
		r=ENOMEM;
		free(vdev);
		free(virtual);
		goto out;
	}
	if((r=input_virtual_reserve(virtual,ipcbus_kcall_bus(call),tgid))){
		free(vdev);
		free(virtual);
		goto out;
	}
	virtual->dev=vdev;
	if((r=input_virtual_build(vdev,source)))goto fail;
	if(window_input_bound_output(source,&output))output=WINDOW_INPUT_NO_OUTPUT;
	if((r=input_register_device(vdev)))goto fail;
	if(output!=WINDOW_INPUT_NO_OUTPUT)
		(void)window_input_bind_output(vdev,output);
	if(!(created=input_object_for_device(vdev))){
		r=ENODEV;
		goto fail_registered;
	}
	r=-input_session_create(created,call,&virtual,false);
	/* Once the session has the device, it alone releases it, even on failure. */
	if(!virtual)goto out;
fail_registered:
	(void)input_unregister_device(vdev);
fail:
	input_virtual_forget(virtual);
	free(vdev);
	free(virtual);
out:
	input_device_put(source);
	return -r;
}

static int input_object_open_call(ipcbus_kcall*call,void*priv){
	struct input_object*object=priv;
	bool force_feedback=false;
	int r;
	if(kiosk_guard_input_check(false))return -EPERM;
	if(!input_inject_authorized(call)){
		if(!input_force_feedback_authorized(call))return -EACCES;
		force_feedback=true;
	}
	if((r=input_session_create(object,call,NULL,force_feedback)))return r;
	return 0;
}

static int input_object_snapshot_call(ipcbus_kcall*call,void*priv){
	struct input_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	input_dev*dev=input_endpoint_device(object->endpoint);
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r=ENODEV;
	if(kiosk_guard_input_check(false))return -EPERM;
	if(!dev)return -ENODEV;
	if(!name||!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){
		r=EINVAL;
		goto out;
	}
	if(!strcmp(name,"SupportedEvents")||!strcmp(name,"Axes")||
	   !strcmp(name,"Keymap")||!strcmp(name,"Multitouch")){
		/* known, and written below */
	}else{
		r=ENOENT;
		goto out;
	}
	ipcbus_writer_init(&w,NULL,0);
	if(!strcmp(name,"SupportedEvents"))r=input_write_supported(&w,dev,true,name);
	else if(!strcmp(name,"Axes"))r=input_write_axes(&w,dev,true);
	else if(!strcmp(name,"Keymap"))r=input_write_keymap(&w,dev,true);
	else r=input_write_multitouch(&w,dev,true);
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
out:
	input_device_put(dev);
	return r?-r:0;
}

/* What the handler and the work it queues use, once neither can run any more. */
static void input_object_free(struct input_object*object){
	(void)cancel_work_sync(&object->changed_work);
	ipcbus_kchannel_destroy(object->changed);
	input_endpoint_put(object->endpoint);
	free(object);
}

static void input_object_release_work(work_struct*work){
	struct input_object*object=container_of_work(work,struct input_object,
		release_work);
	if(object->handler.registered)
		(void)input_unregister_handler(&object->handler);
	input_object_free(object);
	input_destroy_retry();
}

/* Starts the release of an object's handler; where nothing can run it, it is kept to try again. */
static void input_object_start_release(void*owner){
	struct input_object*object=owner;
	INIT_WORK(&object->release_work,input_object_release_work);
	if(input_destroy_queue(&object->release_work,object->path))return;
	log_error("cannot run input object release, keeping it to try again");
	input_destroy_strand(&object->stranded,input_object_start_release,object);
}

static void input_object_destroy(struct input_object*object){
	bool deferred=object->handler.registered;
	ipcbus_kmethod_destroy(object->create_virtual);object->create_virtual=NULL;
	ipcbus_kmethod_destroy(object->open);object->open=NULL;
	ipcbus_kmethod_destroy(object->snapshot);object->snapshot=NULL;
	ipcbus_kproperty_destroy(object->capabilities);object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->generation_prop);
	object->generation_prop=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);
	object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device);object->device=NULL;
	ipcbus_kproperty_destroy(object->effects);object->effects=NULL;
	ipcbus_kproperty_destroy(object->gamepad_layout);object->gamepad_layout=NULL;
	ipcbus_kproperty_destroy(object->multitouch);object->multitouch=NULL;
	ipcbus_kproperty_destroy(object->keymap);object->keymap=NULL;
	ipcbus_kproperty_destroy(object->repeat);object->repeat=NULL;
	ipcbus_kproperty_destroy(object->sounds);object->sounds=NULL;
	ipcbus_kproperty_destroy(object->properties);object->properties=NULL;
	ipcbus_kproperty_destroy(object->leds);object->leds=NULL;
	ipcbus_kproperty_destroy(object->switches);object->switches=NULL;
	ipcbus_kproperty_destroy(object->keys);object->keys=NULL;
	ipcbus_kproperty_destroy(object->axes);object->axes=NULL;
	ipcbus_kproperty_destroy(object->supported_events);
	object->supported_events=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	if(deferred)input_object_start_release(object);
	else input_object_free(object);
}

static int input_object_create(const input_record*record){
	struct input_object*object;
	uint64_t generation;
	int r=0;
	if(!(object=zalloc(sizeof(*object))))return ENOMEM;
	object->id=record->id;
	if(snprintf(object->path,sizeof(object->path),INPUT_BUS_PATH"/%llu",
	   (unsigned long long)object->id)>=(int)sizeof(object->path)){
		free(object);
		return ENAMETOOLONG;
	}
	do{
		generation=__atomic_add_fetch(&next_object,1,__ATOMIC_ACQ_REL);
	}while(!generation);
	object->instance=generation;
	object->generation=1;
	if(!(object->endpoint=input_endpoint_get_by_id(record->id))){
		free(object);
		return ENODEV;
	}
	INIT_WORK(&object->changed_work,input_object_changed_work);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,input_string_read,object->path,
		&object->device);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0444,NULL,input_object_instance_read,object,
		&object->instance_prop);
#define CREATE_PROP(_field,_name,_read,_mode) \
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,_name, \
		IPCBUS_PROP_READONLY,_mode,NULL,_read,object,&object->_field)
	CREATE_PROP(info,"Info",input_info_read,0444);
	CREATE_PROP(supported_events,"SupportedEvents",
		input_supported_events_read,0444);
	CREATE_PROP(axes,"Axes",input_axes_read,0400);
	CREATE_PROP(keys,"Keys",input_keys_read,0400);
	CREATE_PROP(switches,"Switches",input_switches_read,0400);
	CREATE_PROP(leds,"Leds",input_leds_read,0400);
	CREATE_PROP(properties,"Properties",input_properties_read,0400);
	CREATE_PROP(sounds,"Sounds",input_sounds_read,0400);
	CREATE_PROP(repeat,"Repeat",input_repeat_read,0400);
	CREATE_PROP(keymap,"Keymap",input_keymap_read,0400);
	CREATE_PROP(multitouch,"Multitouch",input_multitouch_read,0400);
	CREATE_PROP(effects,"Effects",input_effects_read,0444);
	/*
	 * Only a gamepad whose protocol states its layout has one, root's only:
	 * desktop-session reads it; applications get mappings through their window.
	 */
	input_dev*described=input_endpoint_device(object->endpoint);
	bool layout=described&&described->gamepad_layout;
	if(described)input_device_put(described);
	if(layout)CREATE_PROP(gamepad_layout,"GamepadLayout",input_gamepad_layout_read,0400);
	CREATE_PROP(generation_prop,"Generation",input_object_generation_read,0444);
	CREATE_PROP(capabilities,"Capabilities",input_object_capabilities_read,0444);
#undef CREATE_PROP
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0400,
		&object->changed);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"Snapshot",0,0,0500,
		input_object_snapshot_call,object,&object->snapshot);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"Open",0,AUX_INPUT_GID,0610,
		input_object_open_call,object,&object->open);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"CreateVirtual",0,0,0600,
		input_object_create_virtual_call,object,&object->create_virtual);
	if(!r)r=ipcbus_kmethod_set_perm(object->open,0,AUX_INPUT_GID,0610,
		&input_open_acl,sizeof(input_open_acl));
	if(r)goto fail;
	object->handler=(input_handler){
		.match=input_object_match,
		.attach=input_object_attach,
		.event=input_object_event,
		.data=object,
	};
	if((r=input_register_handler(&object->handler)))goto fail;
	if((r=ipcbus_collection_add(&input_root,object->path,
	   (uint32_t)object->instance)))goto fail;
	mutex_lock_uninterruptible(&input_objects_lock);
	object->next=input_objects;
	input_objects=object;
	mutex_unlock(&input_objects_lock);
	return 0;
fail:
	input_object_destroy(object);
	return r;
}

static int input_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&input_root_lock);
	if(!input_root_ready){
		if(!(r=ipcbus_collection_init_modes(&input_root,INPUT_BUS_PATH,
			0444,0555)))
			input_root_ready=true;
	}
	mutex_unlock(&input_root_lock);
	return r;
}

static void input_objects_sync(void){
	input_record*records=NULL;
	size_t written=0,total=0;
	struct input_object**link;
	int r;
	if(input_root_prepare())return;
	mutex_lock_uninterruptible(&input_sync_lock);
	r=input_inventory_snapshot(NULL,0,&written,&total);
	if(total){
		if(!(records=malloc(total*sizeof(*records))))goto out;
		r=input_inventory_snapshot(records,total,&written,&total);
		if(r&&r!=ENOSPC)goto out;
	}
	for(size_t i=0;i<written;i++){
		bool found=false;
		mutex_lock_uninterruptible(&input_objects_lock);
		for(struct input_object*object=input_objects;object;
		    object=object->next)
			if(object->id==records[i].id){found=true;break;}
		mutex_unlock(&input_objects_lock);
		if(!found)(void)input_object_create(&records[i]);
	}
	mutex_lock_uninterruptible(&input_objects_lock);
	link=&input_objects;
	while(*link){
		struct input_object*object=*link;
		char path[sizeof(object->path)];
		/* A record whose endpoint is gone is removed below. */
		input_endpoint*endpoint=input_endpoint_get_by_id(object->id);
		if(endpoint){
			input_endpoint_put(endpoint);
			link=&object->next;
			continue;
		}
		*link=object->next;
		object->removed=true;
		memcpy(path,object->path,sizeof(path));
		mutex_unlock(&input_objects_lock);
		for(;;){
			struct input_session*session;
			mutex_lock_uninterruptible(&input_objects_lock);
			session=object->sessions;
			mutex_unlock(&input_objects_lock);
			if(!session)break;
			input_session_close(session);
		}
		ipcbus_collection_remove(&input_root,path);
		input_object_destroy(object);
		mutex_lock_uninterruptible(&input_objects_lock);
	}
	mutex_unlock(&input_objects_lock);
out:
	free(records);
	mutex_unlock(&input_sync_lock);
}

static void input_objects_inventory_changed(uint64_t generation){
	(void)generation;
	input_objects_sync();
}

static int input_objects_prepare(void){
	int r=input_root_prepare();
	if(!r)input_objects_sync();
	return r;
}

static void input_objects_init(void){
	input_event_wq=alloc_ordered_workqueue("input-ipcbus-events",0);
	input_destroy_wq=alloc_ordered_workqueue("input-ipcbus-destroy",0);
	if(!input_event_wq||!input_destroy_wq)
		log_error("input ipcbus work queues unavailable");
	(void)input_objects_prepare();
}

REGISTER_INPUT_OBSERVER(input_objects,input_objects_inventory_changed);
REGISTER_IPCBUS_NAMESPACE(input_objects,INPUT_BUS_PATH,input_objects_prepare);
REGISTER_TASK_INIT(input_objects_init);
