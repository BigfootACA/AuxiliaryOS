/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input.h"
#include<aux/permissions.h>
#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

/* A keyboard opened and not held this long is one whose caller is gone. */
#define KEYBOARD_HOLD_MS 5000U
#define KEYBOARD_PRESS_MS (1000U/EMULATED_INPUT_KEYBOARD_RATE)

struct keyboard_device{
	char path[EMULATED_INPUT_PATH_MAX];
	char name[EMULATED_INPUT_NAME_MAX];
};

/* What one user has open, and how far its presses are ahead of the rate. */
struct keyboard_user{
	uid_t uid;
	unsigned sessions;
	uint64_t paid_ms;
};

struct keyboard_session{
	uint64_t bus;
	uint64_t opened_ms;
	struct keyboard_user*user;
	ipcbus_call*hold;
	emulated_input_client client;
	uint16_t held[EMULATED_INPUT_KEYBOARD_HELD_MAX];
	unsigned held_count;
};

static struct{
	int query;
	int property;
	struct keyboard_device devices[EMULATED_INPUT_KEYBOARD_MAX];
	size_t device_count;
	struct keyboard_user users[EMULATED_INPUT_KEYBOARD_SESSION_MAX];
	struct keyboard_session sessions[EMULATED_INPUT_KEYBOARD_SESSION_MAX];
}keyboard;

static uint64_t now_ms(void){
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC,&time);
	return (uint64_t)time.tv_sec*1000U+(uint64_t)time.tv_nsec/1000000U;
}

bool emulated_input_keyboard_code(int64_t code){
	return (code>=KEY_ESC&&code<=KEY_KPDOT)||(code>=KEY_102ND&&code<=KEY_F12)||
		(code>=KEY_KPENTER&&code<=KEY_KPSLASH)||code==KEY_RIGHTALT||
		(code>=KEY_HOME&&code<=KEY_DELETE)||(code>=KEY_MUTE&&code<=KEY_VOLUMEUP)||
		(code>=KEY_LEFTMETA&&code<=KEY_COMPOSE);
}

static bool add_device(void*opaque,const char*path,const char*name){
	struct keyboard_device*device=&keyboard.devices[keyboard.device_count];
	(void)opaque;
	if(strlen(path)>=sizeof(device->path))return false;
	strcpy(device->path,path);
	snprintf(device->name,sizeof(device->name),"%s",name);
	return ++keyboard.device_count==EMULATED_INPUT_KEYBOARD_MAX;
}

static int write_devices(ipcbus_writer*writer){
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<keyboard.device_count;index++){
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"device");
		ipcbus_write_string(writer,keyboard.devices[index].path);
		ipcbus_write_key(writer,"name");
		ipcbus_write_string(writer,keyboard.devices[index].name);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
	return writer->error;
}

static int scan_devices(void){
	ipcbus_writer writer;
	int error;
	keyboard.device_count=0;
	if(emulated_input_list_keyboards(keyboard.query,add_device,NULL)<0)return errno;
	if(keyboard.property<0)return 0;
	ipcbus_writer_init(&writer,NULL,0);
	if(!(error=write_devices(&writer))&&
		ipcbus_property_set_writer(keyboard.property,&writer)<0)error=errno;
	ipcbus_writer_fini(&writer);
	return error;
}

static void devices_changed(int bus,int watch,const ipcbus_message*message,void*opaque){
	(void)bus;(void)watch;(void)opaque;
	/* A session coming or going changes no device. */
	if(message->type!=IPCBUS_MSG_LOST&&(!message->path||!message->name||
		strcmp(message->name,"Open")||strstr(message->path,"/session/")))return;
	(void)scan_devices();
}

static struct keyboard_session*session_find(const ipcbus_message*message){
	for(size_t index=0;index<EMULATED_INPUT_KEYBOARD_SESSION_MAX;index++){
		struct keyboard_session*session=&keyboard.sessions[index];
		if(session->user&&session->bus==message->bus&&session->user->uid==message->uid)
			return session;
	}
	return NULL;
}

/* The kernel lifts the keys an input session holds as it closes. */
static void session_close(struct keyboard_session*session){
	ipcbus_call*hold=session->hold;
	emulated_input_client_close(&session->client);
	session->user->sessions--;
	*session=(struct keyboard_session){.client.bus=-1};
	if(hold)(void)ipcbus_reply(hold,0,NULL);
}

static struct keyboard_user*user_get(uid_t uid,uint64_t now){
	struct keyboard_user*unused=NULL;
	for(size_t index=0;index<EMULATED_INPUT_KEYBOARD_SESSION_MAX;index++){
		struct keyboard_user*user=&keyboard.users[index];
		bool idle=!user->sessions&&user->paid_ms<=now;
		if(!idle&&user->uid==uid)return user;
		if(idle&&!unused)unused=user;
	}
	if(unused)*unused=(struct keyboard_user){.uid=uid};
	return unused;
}

/* A second's worth of presses at once, and then no more than the rate. */
static bool user_press(struct keyboard_user*user){
	uint64_t now=now_ms();
	if(user->paid_ms<now)user->paid_ms=now;
	if(user->paid_ms+KEYBOARD_PRESS_MS>now+1000U)return false;
	user->paid_ms+=KEYBOARD_PRESS_MS;
	return true;
}

static int32_t caller_check(const ipcbus_message*message){
	if(!ipcbus_peer_in_group(message,AUX_INPUT_GID))return -EACCES;
	return message->flags&IPCBUS_MSGF_NOREPLY?-EINVAL:0;
}

static int32_t refresh_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	int32_t status=caller_check(message);
	(void)bus;(void)call;(void)opaque;
	return status?status:-scan_devices();
}

static int32_t open_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	ipcbus_view field=ipcbus_view_get(message->value,"device");
	const char*device=ipcbus_view_string(field,NULL);
	struct keyboard_session*session=NULL;
	struct keyboard_user*user;
	ipcbus_writer writer;
	size_t at=0;
	uint64_t now=now_ms();
	int32_t status=caller_check(message);
	int error;
	(void)bus;(void)opaque;
	if(status)return status;
	if(field.at&&!device)return -EINVAL;
	if(session_find(message))return -EBUSY;
	for(size_t index=0;index<EMULATED_INPUT_KEYBOARD_SESSION_MAX;index++){
		struct keyboard_session*slot=&keyboard.sessions[index];
		if(slot->user&&!slot->hold&&now-slot->opened_ms>KEYBOARD_HOLD_MS)session_close(slot);
		if(!slot->user&&!session)session=slot;
	}
	if(!session||!(user=user_get(message->uid,now))||
		user->sessions>=EMULATED_INPUT_KEYBOARD_UID_MAX)return -EBUSY;
	if((error=scan_devices()))return -error;
	while(at<keyboard.device_count&&device&&strcmp(device,keyboard.devices[at].path))at++;
	if(at==keyboard.device_count)return -ENODEV;
	if(emulated_input_client_open(&session->client,keyboard.devices[at].path)<0)return -errno;
	session->bus=message->bus;
	session->opened_ms=now;
	session->user=user;
	user->sessions++;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"device");ipcbus_write_string(&writer,session->client.device);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,session->client.name);
	ipcbus_write_map_end(&writer);
	error=writer.error;
	if(!error&&ipcbus_reply_writer(call,0,&writer)<0)error=errno;
	ipcbus_writer_fini(&writer);
	if(error)session_close(session);
	return -error;
}

static int32_t hold_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	struct keyboard_session*session;
	int32_t status=caller_check(message);
	(void)bus;(void)opaque;
	if(status)return status;
	if(!(session=session_find(message)))return -ENOTCONN;
	if(session->hold)return -EBUSY;
	return (session->hold=ipcbus_defer(call))?0:-errno;
}

static void hold_canceled(int bus,int method,const ipcbus_message*message,void*opaque){
	(void)bus;(void)method;(void)opaque;
	for(size_t index=0;index<EMULATED_INPUT_KEYBOARD_SESSION_MAX;index++){
		struct keyboard_session*session=&keyboard.sessions[index];
		if(session->hold&&ipcbus_call_id(session->hold)==message->call_id){
			session_close(session);
			return;
		}
	}
}

static int32_t send_key(struct keyboard_session*session,uint16_t code,bool press,bool lift){
	emulated_input_event events[4];
	size_t count=0;
	if(press){
		events[count++]=(emulated_input_event){EV_KEY,code,1};
		events[count++]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	}
	if(lift){
		events[count++]=(emulated_input_event){EV_KEY,code,0};
		events[count++]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	}
	return emulated_input_client_send(&session->client,events,count)<0?-errno:0;
}

/* Key and Tap; opaque is set for Tap. */
static int32_t key_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	struct keyboard_session*session;
	int32_t status=caller_check(message);
	bool pressed=true;
	unsigned at=0;
	int64_t code;
	(void)bus;(void)call;
	if(status)return status;
	if(!(session=session_find(message))||!session->hold)return -ENOTCONN;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"code"),&code)||
		!emulated_input_keyboard_code(code)||
		(!opaque&&!ipcbus_view_bool(ipcbus_view_get(message->value,"pressed"),&pressed)))
		return -EINVAL;
	while(at<session->held_count&&session->held[at]!=code)at++;
	if(!pressed){
		if(at==session->held_count)return 0;
		/* A key that cannot be lifted alone goes up with the keyboard. */
		if((status=send_key(session,(uint16_t)code,false,true)))session_close(session);
		else session->held[at]=session->held[--session->held_count];
		return status;
	}
	if(at<session->held_count)return opaque?-EBUSY:0;
	if(!opaque&&at==EMULATED_INPUT_KEYBOARD_HELD_MAX)return -ENOSPC;
	if(!user_press(session->user))return -EAGAIN;
	status=send_key(session,(uint16_t)code,true,opaque!=NULL);
	/* It may be down for all that; only over the rate is nothing sent. */
	if(status&&status!=-EAGAIN)session_close(session);
	else if(!status&&!opaque)session->held[session->held_count++]=(uint16_t)code;
	return status;
}

static int32_t close_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	struct keyboard_session*session;
	int32_t status=caller_check(message);
	(void)bus;(void)call;(void)opaque;
	if(status)return status;
	if(!(session=session_find(message)))return -ENOTCONN;
	session_close(session);
	return 0;
}

/* The unit runs in the group already; whoever else serves this does not. */
static int to_group(int handle){
	return handle<0?-1:ipcbus_chown(handle,(uid_t)-1,AUX_INPUT_GID);
}

int emulated_input_keyboard_serve(const char*path,int bus,void(*ready)(void)){
	static const struct{
		const char*name;
		ipcbus_method_cb call;
		void*opaque;
	}methods[]={
		{"Refresh",refresh_method,NULL},{"Open",open_method,NULL},
		{"Key",key_method,NULL},{"Tap",key_method,&keyboard},{"Close",close_method,NULL},
	};
	ipcbus_writer writer;
	int hold;
	keyboard.property=-1;
	for(size_t index=0;index<EMULATED_INPUT_KEYBOARD_SESSION_MAX;index++)
		keyboard.sessions[index].client.bus=-1;
	if(bus<0&&(bus=ipcbus_create())<0)return -1;
	if((keyboard.query=ipcbus_create())<0)return -1;
	ipcbus_set_timeout(keyboard.query,3000);
	if(ipcbus_watch_names(bus,EMULATED_INPUT_BUS_PATH,devices_changed,NULL)<0)return -1;
	(void)scan_devices();
	/* A call that started the service goes ahead as its method appears, so with its mode. */
	if(ipcbus_set_mode(bus,0440)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	if(!write_devices(&writer))keyboard.property=ipcbus_create_property_writer(
		bus,path,"Keyboards",IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	if(to_group(keyboard.property)<0||ipcbus_set_mode(bus,0510)<0)return -1;
	hold=ipcbus_create_method_ex(bus,path,"Hold",IPCBUS_REG_CANCEL,hold_method,NULL);
	if(to_group(hold)<0||ipcbus_method_on_cancel(hold,hold_canceled)<0)return -1;
	for(size_t index=0;index<sizeof(methods)/sizeof(methods[0]);index++)
		if(to_group(ipcbus_create_method(
			bus,path,methods[index].name,methods[index].call,methods[index].opaque
		))<0)return -1;
	if(ready)ready();
	while(ipcbus_poll(bus,-1)>=0||errno==EINTR);
	return -1;
}
