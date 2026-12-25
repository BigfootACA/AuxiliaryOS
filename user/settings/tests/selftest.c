/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"../settings-private.h"
#include"../preferences.h"
#include"../menu.h"
#include"../live-information.h"
#include"../datetime.h"
#include"../backlight.h"
#include"../services.h"
#include"../ui.h"
#include"../../notification/protocol.h"
#include"../vibration.h"
#include"../usb-gadget.h"
#include"../pin-keys.h"
#include"../errors.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<linux/input.h>
#include<linux/input-event-codes.h>
#include<net/if.h>
#include<poll.h>
#include<signal.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/resource.h>
#include<sys/un.h>
#include<sys/stat.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>
#include"widgets/textarea/lv_textarea_private.h"

/* Tall enough that every row of the home page is in view. */
#define MOCK_WIDTH 480U
#define MOCK_HEIGHT 600U
/* Long enough for a page rebuilt on a timer and its accessibility tree to come due. */
#define MOCK_SETTLE_MS 300

typedef struct settings_preferences_mock settings_preferences_mock;

struct settings_preferences_mock{
	shell_prefs saved;
	unsigned saves;
	unsigned notifications;
	int save_error;
	int notify_error;
};

static unsigned failures;
static unsigned network_calls;
static unsigned system_calls;
static int fixture_error;
static unsigned fixture_calls,fixture_fail_at;
static window_fake window_mock;
static settings_preferences_mock preferences_mock;

static int mock_fixture_set(ipcbus_value*map,const char*key,ipcbus_value*item){
	int error;
	if(fixture_fail_at&&++fixture_calls==fixture_fail_at){
		ipcbus_value_free(item);
		error=ENOMEM;
	}else error=ipcbus_value_set(map,key,item);
	if(error)fixture_error=error;
	return error;
}

static int mock_fixture_append(ipcbus_value*array,ipcbus_value*item){
	int error;
	if(fixture_fail_at&&++fixture_calls==fixture_fail_at){
		ipcbus_value_free(item);
		error=ENOMEM;
	}else error=ipcbus_value_append(array,item);
	if(error)fixture_error=error;
	return error;
}

static void mock_fixture_reset(unsigned fail_at){
	fixture_error=0;
	fixture_calls=0;
	fixture_fail_at=fail_at;
}

typedef struct services_mock{
	int bus;
	int wireless_state;
	int wifi_events;
	int governor;
	int power_event;
	int log_level;
	int log_size;
	int boot_entries;
	unsigned wifi_scans;
	unsigned wifi_connects;
	unsigned wifi_disconnects;
	unsigned log_clears;
	unsigned boot_rescans;
	int boot_rescan_error;
}services_mock;

static services_mock services_mock_state;

typedef struct mock_owner{
	int command_fd;
	int acknowledgement_fd;
	pid_t child;
	int secret_error;
	int connect_error;
	bool secret_migrating;
}mock_owner;

typedef struct vibration_capture{
	int64_t upload_error,play_error,erase_error,open_error_first,open_error_second;
	unsigned opens,opens_first,opens_second,uploads,plays,stops,erases,open_delay_us;
	unsigned erase_before_stop;
	int64_t id,type,direction,length,delay,strong,weak,count,erased_id,opened;
	bool stop_seen;
}vibration_capture;

typedef struct mock_owner_command{
	uint32_t kind;
	int32_t secret_error;
	int32_t connect_error;
	bool secret_migrating;
}mock_owner_command;

enum{
	MOCK_OWNER_SECRET,
	MOCK_OWNER_CONNECT,
	MOCK_OWNER_VIBRATION_REMOVE,
	MOCK_OWNER_VIBRATION_DENY,
	MOCK_OWNER_VIBRATION_ALLOW,
	MOCK_OWNER_VIBRATION_SWITCH,
	MOCK_OWNER_VIBRATION_MANY,
	MOCK_OWNER_VIBRATION_DENY_EFFECTS,
	MOCK_OWNER_VIBRATION_ALLOW_EFFECTS,
	MOCK_OWNER_VIBRATION_PUBLISH,
	MOCK_OWNER_VIBRATION_FAIL_LIST,
};

static mock_owner service_owner={.command_fd=-1,.acknowledgement_fd=-1,.child=-1};
static vibration_capture*vibration_mock;

#define CONNECT_CAPTURE_MAX 11U

typedef struct connect_capture{
	uint8_t ssid[SETTINGS_WIFI_SSID_MAX];
	char security[16];
	char credential_type[16];
	uint8_t credential[256];
	size_t ssid_length;
	size_t credential_length;
	bool has_ssid;
	bool has_bssid;
	bool has_frequency;
	bool has_credential;
	bool reconnect;
}connect_capture;

static connect_capture connect_captures[CONNECT_CAPTURE_MAX];
static unsigned connect_capture_count;

static void copy_capture_text(char*out,size_t size,ipcbus_view value){
	size_t length=0;
	const char*text=ipcbus_view_string(value,&length);
	if(!size)return;
	if(!text)length=0;
	if(length>=size)length=size-1U;
	if(length)memcpy(out,text,length);
	out[length]=0;
}

static int32_t mock_connect(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	connect_capture*capture;
	ipcbus_view credential;
	const uint8_t*value;
	bool flag=false;
	size_t length=0;
	(void)bus;(void)call;(void)opaque;
	if(connect_capture_count>=CONNECT_CAPTURE_MAX)return -ENOSPC;
	capture=&connect_captures[connect_capture_count++];
	memset(capture,0,sizeof(*capture));
	value=ipcbus_view_blob(ipcbus_view_get(message->value,"ssid"),&length);
	capture->has_ssid=value!=NULL;
	if(value&&length<=sizeof(capture->ssid)){
		memcpy(capture->ssid,value,length);
		capture->ssid_length=length;
	}
	capture->has_bssid=ipcbus_view_get(message->value,"bssid").at!=NULL;
	capture->has_frequency=ipcbus_view_get(message->value,"frequency").at!=NULL;
	copy_capture_text(capture->security,sizeof(capture->security),
		ipcbus_view_get(message->value,"security"));
	capture->reconnect=ipcbus_view_bool(
		ipcbus_view_get(message->value,"reconnect"),&flag
	)&&flag;
	credential=ipcbus_view_get(message->value,"credential");
	capture->has_credential=credential.at!=NULL;
	if(capture->has_credential){
		copy_capture_text(capture->credential_type,sizeof(capture->credential_type),
			ipcbus_view_get(credential,"type"));
		value=ipcbus_view_blob(ipcbus_view_get(credential,"value"),&length);
		if(value&&length<=sizeof(capture->credential)){
			memcpy(capture->credential,value,length);
			capture->credential_length=length;
		}
	}
	return 0;
}

static int mock_connect_owner(int ready_fd,int result_fd){
	int bus=-1,method=-1,result=1;
	char ready='1';
	bus = ipcbus_create();
	if (bus < 0)
		goto done;
	method = ipcbus_create_method_ex(
		bus, SETTINGS_WIFI_ROOT "/wphy0", "Join", IPCBUS_REG_SECRET,
		mock_connect, NULL
	);
	if (method < 0 || write(ready_fd, &ready, 1) != 1)
		goto done;
	test_wait_while(connect_capture_count<CONNECT_CAPTURE_MAX)
		if(ipcbus_poll(bus,100)<0)goto done;
	if(connect_capture_count!=CONNECT_CAPTURE_MAX)goto done;
	if(write(result_fd,connect_captures,sizeof(connect_captures))!=
		(ssize_t)sizeof(connect_captures))goto done;
	result=0;
done:
	if(method>=0)(void)ipcbus_close(method);
	if(bus>=0)(void)ipcbus_destroy(bus);
	return result;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int mock_preferences_save(void*opaque,const shell_prefs*prefs){
	settings_preferences_mock*state=opaque;
	state->saves++;
	if(state->save_error){errno=state->save_error;return -1;}
	state->saved=*prefs;
	return 0;
}

static int mock_preferences_notify(void*opaque){
	settings_preferences_mock*state=opaque;
	state->notifications++;
	if(state->notify_error){errno=state->notify_error;return -1;}
	return 0;
}

static const settings_preferences_ops mock_preferences_ops={
	.save=mock_preferences_save,
	.notify=mock_preferences_notify,
};

static int mock_property(int bus,const char*path,const char*name,ipcbus_value*value){
	int property=ipcbus_create_property(bus,path,name,0,value,NULL,NULL);
	ipcbus_value_free(value);
	return property;
}

static int mock_property_string(int bus,const char*path,const char*name,const char*text){
	return mock_property(bus,path,name,ipcbus_value_string(text));
}

static int mock_property_int(int bus,const char*path,const char*name,int64_t value){
	return mock_property(bus,path,name,ipcbus_value_int(value));
}

static int32_t mock_wifi_scan(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_blocks(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ctx){
	(void)bus;(void)msg;(void)ctx;
	ipcbus_value*generation=ipcbus_value_int(7);
	if(!generation)return -ENOMEM;
	int rc=ipcbus_reply(call,0,generation);
	ipcbus_value_free(generation);
	return rc<0?-errno:0;
}
static int32_t mock_wifi_results(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_firmware(int bus,ipcbus_call*call,const ipcbus_message*msg,void*ctx){
	ipcbus_result res={0};
	ipcbus_writer w;
	(void)msg;(void)ctx;
	if(ipcbus_read_property(bus,"/kernel/firmware/smbios","Info",&res)<0)return -errno;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"source");ipcbus_write_view(&w,ipcbus_view_get(res.value,"source"));
	ipcbus_write_key(&w,"size");ipcbus_write_view(&w,ipcbus_view_get(res.value,"size_bytes"));
	/* A guest started without firmware has no table to take them from. */
	ipcbus_write_key(&w,"bios_vendor");ipcbus_write_string(&w,"Mock BIOS");
	ipcbus_write_key(&w,"system_vendor");ipcbus_write_string(&w,"Mock system");
	ipcbus_write_map_end(&w);
	int e=w.error?:ipcbus_reply_writer(call,0,&w)<0?errno:0;
	ipcbus_writer_fini(&w);
	ipcbus_result_release(bus,&res);
	return -e;
}
static int32_t mock_wifi_connect(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_wifi_disconnect(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_log_clear(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_boot_rescan(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_notification_set_dnd(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_notification_set_channel(int,ipcbus_call*,const ipcbus_message*,void*);
static int32_t mock_set_governor(int,ipcbus_call*,const ipcbus_message*,void*);
static int mock_notification_publish(int);
static notification_policy mock_notification_policy;
static int mock_notification_property=-1;

static void mock_notification_policy_reset(void){
	notification_channel channel;
	notification_policy_init(&mock_notification_policy);
	notification_channel_init(&channel);
	strlcpy(channel.app,"chat",sizeof(channel.app));
	strlcpy(channel.category,"messages",sizeof(channel.category));
	channel.importance=NOTIFICATION_IMPORTANCE_HIGH;
	(void)notification_policy_set_channel(&mock_notification_policy,&channel);
	mock_notification_property=-1;
}

static void mock_services_open(void){
	int bus=services_mock_state.bus=ipcbus_create();
	ipcbus_value*state,*memory,*entries,*array,*entry;
	ipcbus_value*failure=ipcbus_value_map();
	uint8_t bssid[6]={0x02,0,0,0,0,1};
	services_mock_state.wireless_state = services_mock_state.wifi_events =
		services_mock_state.governor = services_mock_state.power_event = -1;
	services_mock_state.log_level=services_mock_state.log_size=-1;
	services_mock_state.boot_entries=-1;
	if(bus<0)return;
	services_mock_state.power_event=ipcbus_create_channel(bus,SETTINGS_POWER_ROOT,"Changed");
	state=ipcbus_value_map();
	(void)mock_fixture_set(state,"state",ipcbus_value_string("associated"));
	(void)mock_fixture_set(state,"authentication",ipcbus_value_string("connected"));
	(void)mock_fixture_set(state,"ifname",ipcbus_value_string("wlan0"));
	(void)mock_fixture_set(state,"authorized",ipcbus_value_bool(true));
	(void)mock_fixture_set(state,"claimed",ipcbus_value_bool(false));
	(void)mock_fixture_set(state,"scanning",ipcbus_value_bool(false));
	(void)mock_fixture_set(state,"error",ipcbus_value_int(0));
	(void)mock_fixture_set(state,"bssid",ipcbus_value_blob(bssid,sizeof(bssid)));
	(void)mock_fixture_set(failure,"code",ipcbus_value_int(0));
	(void)mock_fixture_set(state,"last_error",failure);
	(void)mock_fixture_set(state,"ssid_hex",ipcbus_value_string("486f6d65206e6574776f726b"));
	services_mock_state.wireless_state=mock_property(
		bus,SETTINGS_WIFI_ROOT "/wphy0","State",state
	);
	services_mock_state.wifi_events = ipcbus_create_channel(
		bus, SETTINGS_WIFI_ROOT "/wphy0", "Events"
	);
	if (services_mock_state.wifi_events >= 0)
		(void)ipcbus_chmod(services_mock_state.wifi_events, 0444);
	services_mock_state.governor=mock_property_string(
		bus,SETTINGS_KERNEL_ROOT "/cpufreq/policy0","Governor","performance"
	);
	(void)mock_property_string(bus,SETTINGS_KERNEL_ROOT "/cpufreq/policy0","AvailableGovernors",
		"performance powersave schedutil");
	(void)mock_property_int(bus,SETTINGS_KERNEL_ROOT "/cpufreq/policy0","MinFreq",500000000);
	(void)mock_property_int(bus,SETTINGS_KERNEL_ROOT "/cpufreq/policy0","MaxFreq",2400000000);
	(void)mock_property_int(bus,SETTINGS_KERNEL_ROOT "/cpufreq/policy0","CurFreq",1800000000);
	services_mock_state.log_level=mock_property_int(bus,"/system/log","Level",4);
	(void)mock_property_int(bus,"/system/log","ConsoleLevel",4);
	(void)mock_property_int(bus,"/system/log","Capacity",128);
	services_mock_state.log_size=mock_property_int(bus,"/system/log","Size",3);
	memory=ipcbus_value_map();
	ipcbus_value_set(memory,"total_bytes",ipcbus_value_int(6ULL*1024U*1024U*1024U));
	ipcbus_value_set(memory,"free_bytes",ipcbus_value_int(2ULL*1024U*1024U*1024U));
	ipcbus_value_set(memory,"available_bytes",ipcbus_value_int(3ULL*1024U*1024U*1024U));
	(void)mock_property(bus,SETTINGS_KERNEL_ROOT,"Memory",memory);
	entries=ipcbus_value_map();
	(void)mock_fixture_set(entries,"generation",ipcbus_value_int(2));
	array=ipcbus_value_array();
	entry=ipcbus_value_map();
	(void)mock_fixture_set(entry,"id",ipcbus_value_string("test"));
	(void)mock_fixture_set(entry,"title",ipcbus_value_string("Test entry"));
	(void)mock_fixture_set(entry,"detail",ipcbus_value_string("Mock boot target"));
	(void)mock_fixture_set(entry,"backend",ipcbus_value_string("efi"));
	(void)mock_fixture_set(entry,"efi",ipcbus_value_bool(true));
	(void)mock_fixture_append(array,entry);
	(void)mock_fixture_set(entries,"entries",array);
	services_mock_state.boot_entries=mock_property(bus,"/system/bootmgr","Entries",entries);
	(void)mock_property_int(bus,SETTINGS_KERNEL_ROOT "/devices","Blocks",7);
	if(fixture_error){
		(void)ipcbus_destroy(bus);
		services_mock_state.bus=-1;
	}
}

static void mock_service_methods_open(void){
	int bus=services_mock_state.bus;
	if(bus<0)return;
	(void)ipcbus_create_method(bus,SETTINGS_DEVICE_ROOT,"Blocks",mock_blocks,NULL);
	mock_notification_policy_reset();
	(void)ipcbus_create_method(
		bus, SETTINGS_WIFI_ROOT "/wphy0", "Scan", mock_wifi_scan, NULL
	);
	(void)ipcbus_create_method(
		bus, SETTINGS_WIFI_ROOT "/wphy0", "ScanResults", mock_wifi_results, NULL
	);
	(void)ipcbus_create_method_ex(
		bus, SETTINGS_WIFI_ROOT "/wphy0", "Join", IPCBUS_REG_SECRET,
		mock_wifi_connect, NULL
	);
	(void)ipcbus_create_method(
		bus, SETTINGS_WIFI_ROOT "/wphy0", "Disconnect", mock_wifi_disconnect, NULL
	);
	(void)ipcbus_create_method(bus,SETTINGS_POWER_ROOT,"SetGovernor",mock_set_governor,NULL);
	(void)ipcbus_create_method(bus,"/system/log","Clear",mock_log_clear,NULL);
	(void)ipcbus_create_method(bus,"/system/bootmgr","Rescan",mock_boot_rescan,NULL);
	(void)ipcbus_create_method(bus,NOTIFICATION_BUS_PATH,"SetDnd",
		mock_notification_set_dnd,NULL);
	(void)ipcbus_create_method(bus,NOTIFICATION_BUS_PATH,"SetChannel",
		mock_notification_set_channel,NULL);
	(void)mock_notification_publish(bus);
}

static void mock_services_close(void){
	if(services_mock_state.bus>=0)(void)ipcbus_destroy(services_mock_state.bus);
	memset(&services_mock_state,0,sizeof(services_mock_state));
	services_mock_state.bus=-1;
}

/* The radio's State says a scan is running. */
static bool mock_wifi_scanning;

static void mock_wifi_publish(
	const char*state_text,const char*authentication,bool authorized,int error
){
	ipcbus_value*failure=ipcbus_value_map();
	ipcbus_value*state=ipcbus_value_map();
	uint8_t bssid[6]={0x02,0,0,0,0,1};
	(void)mock_fixture_set(state,"state",ipcbus_value_string(state_text));
	(void)mock_fixture_set(state,"authentication",ipcbus_value_string(authentication));
	(void)mock_fixture_set(state,"ifname",ipcbus_value_string("wlan0"));
	(void)mock_fixture_set(state,"authorized",ipcbus_value_bool(authorized));
	(void)mock_fixture_set(state,"claimed",ipcbus_value_bool(false));
	(void)mock_fixture_set(state,"scanning",ipcbus_value_bool(mock_wifi_scanning));
	(void)mock_fixture_set(state,"error",ipcbus_value_int(error));
	(void)mock_fixture_set(state,"bssid",ipcbus_value_blob(bssid,sizeof(bssid)));
	(void)mock_fixture_set(failure,"code",ipcbus_value_int(error));
	(void)mock_fixture_set(state,"last_error",failure);
	(void)mock_fixture_set(state,"ssid_hex",ipcbus_value_string("486f6d65206e6574776f726b"));
	if(fixture_error){
		ipcbus_value_free(state);
		return;
	}
	if(services_mock_state.wireless_state>=0)
		(void)ipcbus_property_set(services_mock_state.wireless_state,state);
	if (services_mock_state.wifi_events >= 0)
		(void)ipcbus_send_channel(services_mock_state.wifi_events, state);
	ipcbus_value_free(state);
}

static void mock_publish_wifi(const char*authentication,int error){
	mock_wifi_publish("associated",authentication,true,error);
}

static int32_t mock_reply_empty(ipcbus_call*call,int32_t status){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	result=ipcbus_reply_writer(call,status,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:status;
}

static int mock_notification_publish(int bus){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	notification_policy_write(&writer,&mock_notification_policy);
	if(mock_notification_property<0){
		result=ipcbus_create_property_writer(
			bus,NOTIFICATION_BUS_PATH,"Policy",IPCBUS_PROP_READONLY,&writer,NULL,NULL
		);
		if(result>=0)mock_notification_property=result;
	}else result=ipcbus_property_set_writer(mock_notification_property,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-1:0;
}

static int32_t mock_notification_set_dnd(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	bool enabled,allow_critical;
	(void)bus;(void)opaque;
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"enabled"),&enabled)||
		!ipcbus_view_bool(ipcbus_view_get(message->value,"allowCritical"),&allow_critical))
		return -EINVAL;
	mock_notification_policy.dnd=enabled;
	mock_notification_policy.dnd_allow_critical=allow_critical;
	if(mock_notification_publish(bus)<0)return -errno;
	return mock_reply_empty(call,0);
}

static int32_t mock_notification_set_channel(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	notification_channel channel;
	(void)bus;(void)opaque;
	if(notification_channel_read(message->value,&channel)<0)return -errno;
	if(notification_policy_set_channel(&mock_notification_policy,&channel)<0)return -errno;
	if(mock_notification_publish(bus)<0)return -errno;
	return mock_reply_empty(call,0);
}

static void mock_write_bss(
	ipcbus_writer*writer,const char*ssid,uint8_t last,const char*security,
	int64_t frequency,int64_t signal_mbm
){
	static const uint8_t psk_ies[]={
		0x30,0x14,0x01,0x00,0x00,0x0f,0xac,0x04,0x01,0x00,0x00,0x0f,
		0xac,0x04,0x01,0x00,0x00,0x0f,0xac,0x02,0x00,0x00,
	};
	static const uint8_t sae_ies[]={
		0x30,0x14,0x01,0x00,0x00,0x0f,0xac,0x04,0x01,0x00,0x00,0x0f,
		0xac,0x04,0x01,0x00,0x00,0x0f,0xac,0x08,0x80,0x00,
	};
	/* CCMP pairwise under a legacy TKIP group. */
	static const uint8_t psk_tkip_ies[]={
		0x30,0x14,0x01,0x00,0x00,0x0f,0xac,0x02,0x01,0x00,0x00,0x0f,
		0xac,0x04,0x01,0x00,0x00,0x0f,0xac,0x02,0x00,0x00,
	};
	uint8_t bssid[6]={0x02,0,0,0,0,last};
	const uint8_t*ies=!strcmp(security,"psk")?psk_ies:
		!strcmp(security,"sae")?sae_ies:
		!strcmp(security,"psk-tkip")?psk_tkip_ies:NULL;
	size_t ies_length=ies?sizeof(psk_ies):0;
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"bssid");
	ipcbus_write_blob(writer,bssid,sizeof(bssid));
	ipcbus_write_key(writer,"ssid");
	ipcbus_write_blob(writer,ssid,strlen(ssid));
	ipcbus_write_key(writer,"frequency");
	ipcbus_write_int(writer,frequency);
	ipcbus_write_key(writer,"signal_mbm");
	ipcbus_write_int(writer,signal_mbm);
	ipcbus_write_key(writer,"capability");
	ipcbus_write_int(writer,ies?0x0010:0);
	if(ies){
		ipcbus_write_key(writer,"ies");
		ipcbus_write_blob(writer,ies,ies_length);
	}
	ipcbus_write_map_end(writer);
}

static int32_t mock_wifi_scan(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)message;(void)opaque;
	services_mock_state.wifi_scans++;
	mock_wifi_publish("associated","scanning",false,0);
	printf("mock wifi: scan\n");
	fflush(stdout);
	return mock_reply_empty(call,0);
}

static int32_t mock_wifi_results(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	void*map=NULL;
	ipcbus_writer data,response;
	const void*payload=NULL;
	size_t length=0;
	int fd,result;
	(void)bus;(void)message;(void)opaque;
	if((fd=ipcbus_shm_create("settings-scan",8192,&map))<0)return -errno;
	ipcbus_writer_init(&data,map,8192);
	ipcbus_write_array_begin(&data);
	mock_write_bss(&data,"Guest network",1,"open",2412,-4500);
	mock_write_bss(&data,"Home network",2,"psk",5180,-5000);
	mock_write_bss(&data,"WPA3 network",3,"sae",5745,-5200);
	mock_write_bss(&data,"Legacy network",4,"psk-tkip",2437,-5500);
	ipcbus_write_array_end(&data);
	if(data.error||ipcbus_writer_finish(&data,&payload,&length)<0){
		result=-EIO;
		goto done;
	}
	ipcbus_writer_init(&response,NULL,0);
	ipcbus_write_map_begin(&response);
	ipcbus_write_key(&response,"results");
	ipcbus_write_shm(&response,fd,0,length,false);
	ipcbus_write_map_end(&response);
	result=ipcbus_reply_writer(call,response.error?-EIO:0,&response);
	ipcbus_writer_fini(&response);
	result=result<0?-errno:0;
done:
	ipcbus_writer_fini(&data);
	munmap(map,8192);
	close(fd);
	return result;
}

static int32_t mock_wifi_disconnect(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)message;(void)opaque;
	services_mock_state.wifi_disconnects++;
	mock_wifi_publish("idle","idle",false,0);
	printf("mock wifi: disconnect\n");
	fflush(stdout);
	return mock_reply_empty(call,0);
}

static const char*mock_scan_security(const uint8_t*ssid,size_t length){
	if(length==13U&&!memcmp(ssid,"Guest network",13U))return "open";
	if(length==12U&&!memcmp(ssid,"Home network",12U))return "psk";
	if(length==12U&&!memcmp(ssid,"WPA3 network",12U))return "sae";
	if (length == 14U && !memcmp(ssid, "Legacy network", 14U))
		return "psk-tkip";
	return NULL;
}

static bool mock_password_ok(
	const char *security, const char *credential_type, size_t length
)
{
	if (!strcmp(security, "open"))
		return !length;
	if (!credential_type)
		return false;
	if (!strcmp(credential_type, "pmk"))
		return (!strcmp(security, "psk") ||
			!strcmp(security, "psk-sha256") ||
			!strcmp(security, "psk-tkip")) && length == 32U;
	if (strcmp(credential_type, "passphrase"))
		return false;
	if (!strcmp(security, "sae"))
		return length >= 1U && length <= 255U;
	if (!strcmp(security, "psk") || !strcmp(security, "psk-sha256") ||
		!strcmp(security, "psk-tkip"))
		return length >= 8U && length <= 63U;
	return false;
}

static bool mock_credential_type_ok(const char *security, const char *type)
{
	return (type && !strcmp(type, "passphrase")) ||
		(security && type && !strcmp(type, "pmk") &&
			(!strcmp(security, "psk") ||
			 !strcmp(security, "psk-sha256") ||
			 !strcmp(security, "psk-tkip")));
}

static int32_t mock_wifi_connect(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	ipcbus_view credential;
	const uint8_t*ssid,*password=NULL;
	const char*security,*credential_type=NULL,*expected;
	size_t ssid_length=0,password_length=0,security_length=0;
	char name[16];
	int error=0;
	(void)bus;(void)opaque;
	ssid=ipcbus_view_blob(ipcbus_view_get(message->value,"ssid"),&ssid_length);
	security=ipcbus_view_string(ipcbus_view_get(message->value,"security"),&security_length);
	credential=ipcbus_view_get(message->value,"credential");
	if(credential.at){
		password=ipcbus_view_blob(ipcbus_view_get(credential,"value"),&password_length);
		credential_type=ipcbus_view_string(ipcbus_view_get(credential,"type"),NULL);
	}
	if(!ssid||!ssid_length||ssid_length>SETTINGS_WIFI_SSID_MAX||
		!security||security_length>=sizeof(name))
		error=EINVAL;
	if(!error){
		memcpy(name,security,security_length);
		name[security_length]=0;
		if(!strcmp(name,"open")&&credential.at)error=EINVAL;
		else if(!(expected=mock_scan_security(ssid,ssid_length))||strcmp(expected,name))
			error=EINVAL;
		else if (strcmp(name, "open") &&
			(!credential.at || !password || !credential_type ||
			 !mock_credential_type_ok(name, credential_type)))
			error = EINVAL;
		else if (!mock_password_ok(name, credential_type, password_length))
			error = !strcmp(name, "open") || !strcmp(name, "sae") ||
			!strcmp(name, "psk") || !strcmp(name, "psk-sha256") ||
			!strcmp(name, "psk-tkip") ? EINVAL : EOPNOTSUPP;
	}
	if(error){
		mock_wifi_publish("associated","idle",false,error);
		return mock_reply_empty(call,-error);
	}
	services_mock_state.wifi_connects++;
	mock_wifi_publish("associated","connected",true,0);
	printf("mock wifi: connect security=%s ssid=%zu credential=%zu\n",
		name,ssid_length,password_length);
	fflush(stdout);
	return mock_reply_empty(call,0);
}

static int32_t mock_log_clear(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	ipcbus_value*value;
	(void)bus;(void)message;(void)opaque;
	services_mock_state.log_clears++;
	printf("mock log: clear\n");
	fflush(stdout);
	if(services_mock_state.log_size>=0){
		value=ipcbus_value_int(0);
		if(value)(void)ipcbus_property_set(services_mock_state.log_size,value);
		ipcbus_value_free(value);
	}
	return mock_reply_empty(call,0);
}

static int32_t mock_set_governor(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	char id[16],class[16],governor[16];
	ipcbus_value*value;
	int error=0;
	(void)bus;(void)opaque;
	copy_capture_text(id,sizeof(id),ipcbus_view_get(message->value,"id"));
	copy_capture_text(class,sizeof(class),ipcbus_view_get(message->value,"class"));
	copy_capture_text(governor,sizeof(governor),ipcbus_view_get(message->value,"value"));
	if(strcmp(id,"policy0")||strcmp(class,"cpu")||!governor[0])return mock_reply_empty(call,-EINVAL);
	if(!(value=ipcbus_value_string(governor)))return -ENOMEM;
	if(ipcbus_property_set(services_mock_state.governor,value)<0||
		ipcbus_send_channel(services_mock_state.power_event,NULL)<0)error=errno;
	ipcbus_value_free(value);
	return mock_reply_empty(call,-error);
}

static int32_t mock_boot_rescan(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)message;(void)opaque;
	services_mock_state.boot_rescans++;
	printf("mock boot: rescan\n");
	fflush(stdout);
	return mock_reply_empty(call,-services_mock_state.boot_rescan_error);
}

static int32_t mock_reply_bool(ipcbus_call*call,bool value){
	uint64_t bytes[8]={0};
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,bytes,sizeof(bytes));
	ipcbus_write_bool(&writer,value);
	result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t mock_reply_int(ipcbus_call*call,int64_t value){
	uint64_t bytes[8]={0};
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,bytes,sizeof(bytes));
	ipcbus_write_int(&writer,value);
	result=ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t mock_secret_status(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)message;(void)opaque;
	return mock_reply_int(call,service_owner.secret_error);
}

static int32_t mock_secret_migration(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)message;(void)opaque;
	return mock_reply_bool(call,service_owner.secret_migrating);
}

static int32_t mock_owner_connect(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	(void)bus;(void)message;(void)opaque;
	return mock_reply_empty(call,-service_owner.connect_error);
}

static int32_t mock_policies(int bus,ipcbus_call*call,const ipcbus_message*m,void*ctx){
	ipcbus_writer w;
	ipcbus_result res={0};
	(void)m;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	if(!ctx){
		int rc=ipcbus_read_property(bus,SETTINGS_KERNEL_ROOT "/cpufreq/policy0","Governor",&res);
		if(rc<0){int e=errno;ipcbus_writer_fini(&w);return -e;}
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,"policy0");
		ipcbus_write_key(&w,"Governor");ipcbus_write_view(&w,res.value);
		ipcbus_write_key(&w,"AvailableGovernors");ipcbus_write_string(&w,"performance powersave schedutil");
		ipcbus_write_key(&w,"MinFreq");ipcbus_write_int(&w,500000000);
		ipcbus_write_key(&w,"MaxFreq");ipcbus_write_int(&w,2400000000LL);
		ipcbus_write_key(&w,"CurFreq");ipcbus_write_int(&w,1800000000);
		ipcbus_write_map_end(&w);
		ipcbus_result_release(bus,&res);
	}
	ipcbus_write_array_end(&w);
	int rc=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return rc<0?-errno:0;
}

static uint32_t mock_panel_level;
static unsigned mock_panel_gets;
static unsigned mock_panel_sets;

static int mock_panel_window(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	ipcbus_writer*writer;
	int64_t level;
	(void)fake;
	if(strcmp(method,"PanelBrightness"))return WINDOW_FAKE_UNHANDLED;
	if(window_fake_arg_int(args,"level",&level)){
		if(level<1||level>200){errno=ERANGE;return -1;}
		mock_panel_level=(uint32_t)level;
		mock_panel_sets++;
		return 0;
	}
	mock_panel_gets++;
	writer=gui_window_answer_begin(answer);
	if(!writer)return -1;
	ipcbus_write_key(writer,"level");
	ipcbus_write_int(writer,mock_panel_level);
	ipcbus_write_key(writer,"maximum");
	ipcbus_write_int(writer,200);
	return gui_window_answer_finish(answer);
}
static int mock_vibration_publish(int bus);
static int mock_vibration_publish_second(int bus);
static int mock_vibration_publish_many(int bus);
static void mock_vibration_remove_objects(void);
static void mock_vibration_set_mode(mode_t mode);
static void mock_vibration_set_effects_owner(bool allow);

/* On a desktop, whose own services have the secrets and the notifications. */
static bool mock_on_desktop;

static int mock_owner_run(int command,int acknowledgement){
	static const char*const paths[]={
		CONF_SECRET_BUS_PATH, CONF_SECRET_BUS_PATH,
		SETTINGS_WIFI_ROOT "/wphy0",
		NOTIFICATION_BUS_PATH,NOTIFICATION_BUS_PATH,
	};
	static const char*const names[]={
		"Status", "MigrationPending", "Join", "SetDnd", "SetChannel",
	};
	ipcbus_method_cb callbacks[]={
		mock_secret_status,mock_secret_migration,mock_owner_connect,
		mock_notification_set_dnd,mock_notification_set_channel,
	};
	int bus=-1,methods[5]={-1,-1,-1,-1,-1},result=1;
	bool parent_services=mock_on_desktop||mock_notification_property>=0;
	bool destroy_after_ack=false;
	char ready='1';
	mock_notification_policy_reset();
	if((bus=ipcbus_create())<0)goto done;
	if(ipcbus_create_method(bus,SETTINGS_POWER_ROOT,"Policies",mock_policies,NULL)<0||
	   ipcbus_create_method(bus,SETTINGS_POWER_ROOT,"Devfreq",mock_policies,(void*)1)<0||
	   ipcbus_create_method(bus,SETTINGS_DEVICE_ROOT,"Firmware",mock_firmware,NULL)<0)goto done;
	if(!parent_services&&ipcbus_create_method(bus,SETTINGS_DEVICE_ROOT,"Blocks",mock_blocks,NULL)<0)goto done;
	if(!parent_services&&mock_notification_publish(bus)<0&&errno!=EEXIST)goto done;
	for(size_t index=0;index<sizeof(methods)/sizeof(methods[0]);index++){
		if(mock_on_desktop||(parent_services&&index>=2U))continue;
		methods[index] = index == 2 ? ipcbus_create_method_ex(
			bus, paths[index], names[index], IPCBUS_REG_SECRET,
			callbacks[index], NULL
		) : ipcbus_create_method(
			bus, paths[index], names[index], callbacks[index], NULL
		);
		if(methods[index]<0)goto done;
	}
	if(write(acknowledgement,&ready,1)!=1)goto done;
	(void)fcntl(command,F_SETFL,fcntl(command,F_GETFL)|O_NONBLOCK);
	for(;;){
		mock_owner_command next;
		ssize_t length=read(command,&next,sizeof(next));
		if(length==(ssize_t)sizeof(next)){
			if(next.kind==MOCK_OWNER_SECRET){
				service_owner.secret_error=next.secret_error;
				service_owner.secret_migrating=next.secret_migrating;
			}else if(next.kind==MOCK_OWNER_CONNECT){
				service_owner.connect_error=next.connect_error;
			}else if(next.kind==MOCK_OWNER_VIBRATION_REMOVE){
				mock_vibration_remove_objects();
			}else if(next.kind==MOCK_OWNER_VIBRATION_DENY||
			   next.kind==MOCK_OWNER_VIBRATION_ALLOW){
				mock_vibration_set_mode(
					next.kind==MOCK_OWNER_VIBRATION_DENY?0:0777U);
			}else if(next.kind==MOCK_OWNER_VIBRATION_SWITCH){
				mock_vibration_remove_objects();
				if(mock_vibration_publish_second(bus)<0)break;
			}else if(next.kind==MOCK_OWNER_VIBRATION_MANY){
				mock_vibration_remove_objects();
				if(mock_vibration_publish_many(bus)<0)break;
			}else if(next.kind==MOCK_OWNER_VIBRATION_DENY_EFFECTS||
			   next.kind==MOCK_OWNER_VIBRATION_ALLOW_EFFECTS){
				mock_vibration_set_effects_owner(
					next.kind==MOCK_OWNER_VIBRATION_ALLOW_EFFECTS
				);
			}else if(next.kind==MOCK_OWNER_VIBRATION_PUBLISH){
				mock_vibration_remove_objects();
				if(mock_vibration_publish(bus)<0)break;
			}else if(next.kind==MOCK_OWNER_VIBRATION_FAIL_LIST){
				mock_vibration_remove_objects();
				destroy_after_ack=true;
			}
			if(write(acknowledgement,&ready,1)!=1)break;
			if(destroy_after_ack){
				(void)ipcbus_destroy(bus);
				bus=-1;
				break;
			}
		}else if(length==0||(length<0&&errno!=EAGAIN))break;
		if(ipcbus_poll(bus,20)<0)break;
	}
	result=0;
done:
	mock_vibration_remove_objects();
	if (mock_notification_property >= 0)
		(void)ipcbus_close(mock_notification_property);
	mock_notification_property = -1;
	for(size_t index=0;index<sizeof(methods)/sizeof(methods[0]);index++)
		if(methods[index]>=0)(void)ipcbus_close(methods[index]);
	if(bus>=0)(void)ipcbus_destroy(bus);
	return result;
}

static bool mock_owner_start(void){
	int command[2],acknowledgement[2];
	char ready;
	if(pipe(command)<0||pipe(acknowledgement)<0)return false;
	fflush(stdout);
	if((service_owner.child=fork())==0){
		(void)close(command[1]);
		(void)close(acknowledgement[0]);
		_exit(mock_owner_run(command[0],acknowledgement[1]));
	}
	(void)close(command[0]);
	(void)close(acknowledgement[1]);
	service_owner.command_fd=command[1];
	service_owner.acknowledgement_fd=acknowledgement[0];
	if(service_owner.child<0||read(service_owner.acknowledgement_fd,&ready,1)!=1)return false;
	return true;
}

static bool mock_owner_send(const mock_owner_command*command){
	char ready;
	if(service_owner.command_fd<0)return false;
	if(write(service_owner.command_fd,command,sizeof(*command))!=(ssize_t)sizeof(*command))return false;
	return read(service_owner.acknowledgement_fd,&ready,1)==1;
}

static bool mock_connect_reply(int error){
	mock_owner_command command;
	memset(&command,0,sizeof(command));
	command.kind=MOCK_OWNER_CONNECT;
	command.connect_error=error;
	return mock_owner_send(&command);
}

static bool mock_vibration_remove(void){
	mock_owner_command command;
	memset(&command,0,sizeof(command));
	command.kind=MOCK_OWNER_VIBRATION_REMOVE;
	return mock_owner_send(&command);
}

static bool mock_vibration_switch_second(void){
	mock_owner_command command;
	memset(&command,0,sizeof(command));
	command.kind=MOCK_OWNER_VIBRATION_SWITCH;
	return mock_owner_send(&command);
}

static bool mock_vibration_many(void){
	mock_owner_command command;
	memset(&command,0,sizeof(command));
	command.kind=MOCK_OWNER_VIBRATION_MANY;
	return mock_owner_send(&command);
}

static bool mock_vibration_effects_mode(bool allow){
	mock_owner_command command;
	memset(&command,0,sizeof(command));
	command.kind=allow?MOCK_OWNER_VIBRATION_ALLOW_EFFECTS:
		MOCK_OWNER_VIBRATION_DENY_EFFECTS;
	return mock_owner_send(&command);
}

static bool mock_vibration_publish_all(void){
	mock_owner_command command;
	memset(&command,0,sizeof(command));
	command.kind=MOCK_OWNER_VIBRATION_PUBLISH;
	return mock_owner_send(&command);
}

#ifndef SETTINGS_VIBRATION_ROOT
#define SETTINGS_VIBRATION_ROOT "/kernel/input"
#endif

static bool mock_vibration_fail_list(void){
	mock_owner_command command;
	ipcbus_result reply={.timeout_ms=5000};
	ipcbus_writer request;
	int bus,result;
	memset(&command,0,sizeof(command));
	command.kind=MOCK_OWNER_VIBRATION_FAIL_LIST;
	if(!mock_owner_send(&command))return false;
	if((bus=ipcbus_create())<0)return false;
	ipcbus_writer_init(&request,NULL,0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request,"prefix");
	ipcbus_write_string(&request,SETTINGS_VIBRATION_ROOT);
	ipcbus_write_map_end(&request);
	result=request.error?-1:ipcbus_call_method_writer(
		bus,"/kernel/tests/ipcbus","FailNextListPage",&request,&reply
	);
	ipcbus_writer_fini(&request);
	if(!result&&reply.status<0){
		errno=-reply.status;
		result=-1;
	}
	ipcbus_result_release(bus,&reply);
	(void)ipcbus_destroy(bus);
	return result==0;
}

#define MOCK_VIBRATION_UNSUPPORTED SETTINGS_VIBRATION_ROOT "/0"
#define MOCK_VIBRATION_DEVICE SETTINGS_VIBRATION_ROOT "/1"
#define MOCK_VIBRATION_SESSION SETTINGS_VIBRATION_ROOT "/1/session/1"
#define MOCK_VIBRATION_SECOND SETTINGS_VIBRATION_ROOT "/2"
#define MOCK_VIBRATION_SECOND_SESSION SETTINGS_VIBRATION_ROOT "/2/session/1"
#define MOCK_VIBRATION_DENIED SETTINGS_VIBRATION_ROOT "/3"
#define MOCK_VIBRATION_MANY_SESSION SETTINGS_VIBRATION_ROOT "/many-16/session/1"
#define MOCK_VIBRATION_OBJECTS 96U
#define MOCK_VIBRATION_EFFECTS 32U

static int mock_vibration_objects[MOCK_VIBRATION_OBJECTS];
static size_t mock_vibration_object_count;
typedef struct mock_vibration_effect{
	char path[96];
	int handle;
	int64_t code;
}mock_vibration_effect;
static mock_vibration_effect mock_vibration_effects_list[MOCK_VIBRATION_EFFECTS];
static size_t mock_vibration_effects_count;

static void mock_vibration_keep(int handle){
	if(handle<0||mock_vibration_object_count>=MOCK_VIBRATION_OBJECTS)return;
	mock_vibration_objects[mock_vibration_object_count++]=handle;
}

static void mock_vibration_remove_objects(void){
	while(mock_vibration_object_count)
		(void)ipcbus_close(mock_vibration_objects[--mock_vibration_object_count]);
	mock_vibration_effects_count=0;
}

static void mock_vibration_set_mode(mode_t mode){
	for(size_t i=0;i<mock_vibration_object_count;i++)
		(void)ipcbus_chmod(mock_vibration_objects[i],mode);
}

static void mock_vibration_keep_effect(const char*path,int handle,int64_t code){
	if(handle<0||mock_vibration_effects_count>=MOCK_VIBRATION_EFFECTS)return;
	snprintf(mock_vibration_effects_list[mock_vibration_effects_count].path,
		sizeof(mock_vibration_effects_list[0].path),"%s",path);
	mock_vibration_effects_list[mock_vibration_effects_count].handle=handle;
	mock_vibration_effects_list[mock_vibration_effects_count].code=code;
	mock_vibration_effects_count++;
}

static void mock_vibration_set_effects_owner(bool allow){
	for(size_t index=0;index<mock_vibration_effects_count;index++){
		mock_vibration_effect*effect=&mock_vibration_effects_list[index];
		if(strcmp(effect->path,MOCK_VIBRATION_DEVICE))continue;
		ipcbus_value*value=ipcbus_value_map();
		ipcbus_value*supported=allow?ipcbus_value_array():NULL;
		if(!value||(!supported&&allow)){
			ipcbus_value_free(value);
			ipcbus_value_free(supported);
			continue;
		}
		if(mock_fixture_set(value,"maximum",ipcbus_value_int(4))||
		   (allow?mock_fixture_append(supported,
			ipcbus_value_int(effect->code)):
			mock_fixture_set(value,"supported",
				ipcbus_value_string("invalid")))){
			ipcbus_value_free(value);
			ipcbus_value_free(supported);
			continue;
		}
		if(allow){
			if(mock_fixture_set(value,"supported",supported)){
				ipcbus_value_free(value);
				continue;
			}
			supported=NULL;
		}
		(void)ipcbus_property_set(effect->handle,value);
		ipcbus_value_free(value);
		ipcbus_value_free(supported);
	}
}

static int mock_vibration_effects(int bus,const char*path,int64_t code,
	const char*name){
	ipcbus_value*effects=ipcbus_value_map(),*supported=ipcbus_value_array();
	ipcbus_value*info=ipcbus_value_map();
	int effect_property,info_property,error;
	if(!effects||!supported||!info){
		ipcbus_value_free(effects);
		ipcbus_value_free(supported);
		ipcbus_value_free(info);
		return -ENOMEM;
	}
	if((error=mock_fixture_set(
		effects,"maximum",ipcbus_value_int(4)
	))!=0||(error=mock_fixture_append(
		supported,ipcbus_value_int(code)
	))!=0){
		ipcbus_value_free(effects);
		ipcbus_value_free(supported);
		ipcbus_value_free(info);
		return -error;
	}
	if((error=mock_fixture_set(effects,"supported",supported))!=0){
		ipcbus_value_free(effects);
		ipcbus_value_free(info);
		return -error;
	}
	effect_property=ipcbus_create_property(bus,path,"Effects",0,effects,NULL,NULL);
	ipcbus_value_free(effects);
	if(effect_property<0){
		ipcbus_value_free(info);
		return -errno;
	}
	if((error=mock_fixture_set(
		info,"name",ipcbus_value_string(name)
	))!=0){
		(void)ipcbus_close(effect_property);
		ipcbus_value_free(info);
		return -error;
	}
	info_property=ipcbus_create_property(bus,path,"Info",0,info,NULL,NULL);
	ipcbus_value_free(info);
	if(info_property<0){
		(void)ipcbus_close(effect_property);
		return -errno;
	}
	mock_vibration_keep(effect_property);
	mock_vibration_keep_effect(path,effect_property,code);
	mock_vibration_keep(info_property);
	return 0;
}

static int32_t mock_vibration_open_reply(ipcbus_call*call,const char*session);

static int32_t mock_vibration_open_one(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	const char*session=opaque;
	int64_t error=0;
	(void)bus;(void)message;
	if(vibration_mock){
		vibration_mock->opens++;
		if(!strcmp(session,MOCK_VIBRATION_SESSION)){
			vibration_mock->opens_first++;
			error=vibration_mock->open_error_first;
			if(!error)vibration_mock->opened=1;
		}else{
			vibration_mock->opens_second++;
			error=vibration_mock->open_error_second;
			if(!error)vibration_mock->opened=2;
		}
		if(error)return -error;
	}
	return mock_vibration_open_reply(call,session);
}

static int32_t mock_vibration_open_reply(ipcbus_call*call,const char*session){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,session);
	ipcbus_write_key(&writer,"instance");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t mock_vibration_open_many(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	intptr_t index=(intptr_t)opaque;
	(void)bus;(void)message;
	if(vibration_mock&&vibration_mock->open_delay_us)
		usleep(vibration_mock->open_delay_us);
	if(vibration_mock)vibration_mock->opens++;
	if(index<16)return -EPERM;
	if(vibration_mock)vibration_mock->opened=17;
	return mock_vibration_open_reply(call,MOCK_VIBRATION_MANY_SESSION);
}

static int32_t mock_vibration_upload(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	ipcbus_view request=message->value,parameters,replay,value;
	ipcbus_writer writer;
	int64_t id=-1,type,direction,length=0,delay=0,strong,weak;
	int result;
	(void)bus;(void)opaque;
	if(vibration_mock)vibration_mock->uploads++;
	parameters=ipcbus_view_get(request,"parameters");
	replay=ipcbus_view_get(request,"replay");
	if(!replay.at||ipcbus_view_type(replay)!=IPCBUS_TYPE_MAP||
	   !ipcbus_view_int(ipcbus_view_get(request,"type"),&type)||
	   !ipcbus_view_int(ipcbus_view_get(request,"direction"),&direction)||
	   !ipcbus_view_int(ipcbus_view_get(parameters,"strong"),&strong)||
	   !ipcbus_view_int(ipcbus_view_get(parameters,"weak"),&weak))return -EINVAL;
	value=ipcbus_view_get(replay,"length_ms");
	if(!value.at||!ipcbus_view_int(value,&length))return -EINVAL;
	value=ipcbus_view_get(replay,"delay_ms");
	if(!value.at||!ipcbus_view_int(value,&delay))return -EINVAL;
	value=ipcbus_view_get(request,"id");
	if(value.at&&!ipcbus_view_int(value,&id))return -EINVAL;
	if(vibration_mock){
		vibration_mock->type=type;
		vibration_mock->direction=direction;
		vibration_mock->length=length;
		vibration_mock->delay=delay;
		vibration_mock->strong=strong;
		vibration_mock->weak=weak;
		vibration_mock->id=id;
		if(vibration_mock->upload_error)return -vibration_mock->upload_error;
	}
	if(type!=FF_RUMBLE)return -EINVAL;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,id<0?0:id);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t mock_vibration_play(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	ipcbus_writer writer;
	int64_t id,count;
	int result;
	(void)bus;(void)opaque;
	if(vibration_mock)vibration_mock->plays++;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id)||
	   !ipcbus_view_int(ipcbus_view_get(message->value,"count"),&count))return -EINVAL;
	if(vibration_mock){
		vibration_mock->id=id;
		vibration_mock->count=count;
		if(count==0){
			vibration_mock->stops++;
			vibration_mock->stop_seen=true;
		}
		if(vibration_mock->play_error)return -vibration_mock->play_error;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int32_t mock_vibration_erase(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	ipcbus_writer writer;
	int64_t id;
	int result;
	(void)bus;(void)opaque;
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id))return -EINVAL;
	if(vibration_mock){
		if(!vibration_mock->stop_seen)vibration_mock->erase_before_stop++;
		vibration_mock->erases++;
		vibration_mock->erased_id=id;
		if(vibration_mock->erase_error)return -vibration_mock->erase_error;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	result=ipcbus_reply_writer(call,writer.error?-EIO:0,&writer);
	ipcbus_writer_fini(&writer);
	return result<0?-errno:0;
}

static int mock_vibration_session_methods(
	int bus,const char*device,const char*session
){
	int method;
	if((method=ipcbus_create_method(
		bus,device,"Open",mock_vibration_open_one,(void*)session
	))<0)return -1;
	mock_vibration_keep(method);
	if((method=ipcbus_create_method(
		bus,session,"UploadEffect",mock_vibration_upload,NULL
	))<0)return -1;
	mock_vibration_keep(method);
	if((method=ipcbus_create_method(
		bus,session,"PlayEffect",mock_vibration_play,NULL
	))<0)return -1;
	mock_vibration_keep(method);
	if((method=ipcbus_create_method(
		bus,session,"EraseEffect",mock_vibration_erase,NULL
	))<0)return -1;
	mock_vibration_keep(method);
	return 0;
}

static int mock_vibration_publish(int bus){
	if(mock_vibration_effects(bus,MOCK_VIBRATION_UNSUPPORTED,FF_CONSTANT,
	   "Mock motor control")<0)return -1;
	if(mock_vibration_effects(bus,MOCK_VIBRATION_DEVICE,FF_RUMBLE,
	   "Mock haptic")<0)return -1;
	if(mock_vibration_effects(bus,MOCK_VIBRATION_SECOND,FF_RUMBLE,
	   "Mock haptic 2")<0)return -1;
	{
		ipcbus_value*effects=ipcbus_value_map(),*supported=ipcbus_value_array();
		int property,error;
		if(!effects||!supported){
			ipcbus_value_free(effects);
			ipcbus_value_free(supported);
			return -1;
		}
		if((error=mock_fixture_set(
			effects,"maximum",ipcbus_value_int(4)
		))!=0)goto fail;
		if((error=mock_fixture_append(
			supported,ipcbus_value_int(FF_CONSTANT)
		))!=0)goto fail;
		if((error=mock_fixture_set(
			effects,"supported",supported
		))!=0){
			supported=NULL;
			goto fail;
		}
		supported=NULL;
		property=ipcbus_create_property(
			bus,MOCK_VIBRATION_DENIED,"Effects",0,effects,NULL,NULL
		);
		ipcbus_value_free(effects);
		if(property<0)return -1;
		if(ipcbus_chown(property,1000,0)<0||ipcbus_chmod(property,0)<0){
			(void)ipcbus_close(property);
			return -1;
		}
		mock_vibration_keep(property);
		goto published;
fail:
		ipcbus_value_free(effects);
		ipcbus_value_free(supported);
		return -error;
published:
		;
	}
	if(mock_vibration_session_methods(
		bus,MOCK_VIBRATION_DEVICE,MOCK_VIBRATION_SESSION
	)<0)return -1;
	if(mock_vibration_session_methods(
		bus,MOCK_VIBRATION_SECOND,MOCK_VIBRATION_SECOND_SESSION
	)<0)return -1;
	return 0;
}

static int mock_vibration_publish_second(int bus){
	if(mock_vibration_effects(
		bus,MOCK_VIBRATION_SECOND,FF_RUMBLE,"Mock haptic 2"
	)<0)return -1;
	return mock_vibration_session_methods(
		bus,MOCK_VIBRATION_SECOND,MOCK_VIBRATION_SECOND_SESSION
	);
}

static int mock_vibration_publish_many(int bus){
	char device[96],name[64];
	int method;
	for(unsigned index=0;index<24U;index++){
		snprintf(device,sizeof(device),"%s/many-%02u",
			SETTINGS_VIBRATION_ROOT,index);
		snprintf(name,sizeof(name),"Many haptic %u",index+1U);
		if(mock_vibration_effects(bus,device,FF_RUMBLE,name)<0)return -1;
		if((method=ipcbus_create_method(
			bus,device,"Open",mock_vibration_open_many,
			(void*)(intptr_t)index
		))<0)return -1;
		mock_vibration_keep(method);
	}
	if((method=ipcbus_create_method(bus,MOCK_VIBRATION_MANY_SESSION,
	   "UploadEffect",mock_vibration_upload,NULL))<0)return -1;
	mock_vibration_keep(method);
	if((method=ipcbus_create_method(bus,MOCK_VIBRATION_MANY_SESSION,
	   "PlayEffect",mock_vibration_play,NULL))<0)return -1;
	mock_vibration_keep(method);
	if((method=ipcbus_create_method(bus,MOCK_VIBRATION_MANY_SESSION,
	   "EraseEffect",mock_vibration_erase,NULL))<0)return -1;
	mock_vibration_keep(method);
	return 0;
}

static void mock_owner_stop(void){
	int status;
	if(service_owner.command_fd>=0)(void)close(service_owner.command_fd);
	if(service_owner.acknowledgement_fd>=0)(void)close(service_owner.acknowledgement_fd);
	if(service_owner.child>0)(void)waitpid(service_owner.child,&status,0);
	memset(&service_owner,0,sizeof(service_owner));
	service_owner.command_fd=service_owner.acknowledgement_fd=-1;
	service_owner.child=-1;
}

static void test_wifi_connect(void){
	settings_wifi_ap psk={
		.ssid="Home network",.ssid_length=12,.security="psk",
	};
	settings_wifi_ap sae={
		.ssid="WPA3 network",.ssid_length=12,.security="sae",
	};
	settings_wifi_ap open={
		.ssid="Guest network",.ssid_length=13,.security="open",.open=true,
	};
	settings_wifi_ap tkip={
		.ssid="Legacy network",.ssid_length=14,.security="psk-tkip",
	};
	settings_wifi_ap invalid={.security="psk"};
	static connect_capture captures[CONNECT_CAPTURE_MAX];
	char psk7[8],psk8[9],psk63[64],psk64[65],psk64hex[65];
	char sae7[8],sae64[65],sae255[256],long_password[257];
	static char utf8_psk[65],utf8_sae254[255],utf8_sae256[257];
	int ready[2],result[2],status=0;
	ssize_t length=0;
	pid_t child=-1;
	memset(connect_captures,0,sizeof(connect_captures));
	connect_capture_count=0;
	memset(psk7,'f',sizeof(psk7)-1U),psk7[sizeof(psk7)-1U]=0;
	memset(psk8,'a',sizeof(psk8)-1U),psk8[sizeof(psk8)-1U]=0;
	memset(psk63,'b',sizeof(psk63)-1U),psk63[sizeof(psk63)-1U]=0;
	memset(psk64,'g',sizeof(psk64)-1U),psk64[sizeof(psk64)-1U]=0;
	for(size_t index=0;index<64U;index++)psk64hex[index]="0123456789abcdef"[index%16U];
	psk64hex[64]=0;
	memset(sae7,'c',sizeof(sae7)-1U),sae7[sizeof(sae7)-1U]=0;
	memset(sae64,'d',sizeof(sae64)-1U),sae64[sizeof(sae64)-1U]=0;
	memset(sae255,'e',sizeof(sae255)-1U),sae255[sizeof(sae255)-1U]=0;
	memset(long_password,'x',sizeof(long_password)-1U);
	long_password[sizeof(long_password)-1U]=0;
	for(size_t index=0;index<32U;index++)memcpy(utf8_psk+2U*index,"\xc3\xa9",2U);
	utf8_psk[64]=0;
	for(size_t index=0;index<127U;index++)memcpy(utf8_sae254+2U*index,"\xc3\xa9",2U);
	utf8_sae254[254]=0;
	for(size_t index=0;index<128U;index++)memcpy(utf8_sae256+2U*index,"\xc3\xa9",2U);
	utf8_sae256[256]=0;
	check(pipe(ready)==0&&pipe(result)==0,"Wi-Fi mock owner pipes open");
	fflush(stdout);
	if((child=fork())==0){
		(void)close(ready[0]);
		(void)close(result[0]);
		_exit(mock_connect_owner(ready[1],result[1]));
	}
	(void)close(ready[1]);
	(void)close(result[1]);
	check(child>0&&read(ready[0],&status,1)==1,
		"the Wi-Fi mock owner publishes its Connect method");
	(void)close(ready[0]);
	settings_services_refresh_wifi();
	check(settings_services_state()->wifi.present,
		"the settings client discovers the wireless owner");
	errno=0;
	check(settings_services_wifi_connect_ap(&invalid,"password1")<0&&errno==EINVAL,
		"a connection without an SSID is rejected");
	strcpy(invalid.ssid,"Home network");
	invalid.ssid_length=12;
	errno=0;
	check(settings_services_wifi_connect_ap(&invalid,"short")<0&&errno==EINVAL,
		"WPA2 passphrases shorter than eight bytes are rejected");
	errno=0;
	check(strlen(long_password)==256U,
		"the over-length passphrase is 256 bytes and terminated");
	errno=0;
	check(settings_services_wifi_connect_ap(&invalid,long_password)<0&&errno==EINVAL,
		"WPA2 passphrases longer than 63 bytes are rejected");
	check(settings_services_wifi_connect_ap(&invalid,psk7)<0&&errno==EINVAL,
		"a seven-byte WPA2 passphrase is rejected");
	check(settings_services_wifi_connect_ap(&invalid,psk64)<0&&errno==EINVAL,
		"a 64-byte non-hexadecimal WPA2 passphrase is rejected");
	check(!settings_services_wifi_password_valid("psk",NULL,8U)&&
		settings_services_wifi_password_valid("psk",psk64hex,64U)&&
		!settings_services_wifi_password_valid("psk",psk64,64U),
		"a 64-character hexadecimal WPA2 PSK is accepted as a PMK");
	errno=0;
	check(settings_services_wifi_connect_ap(&sae,"")<0&&errno==EINVAL,
		"empty WPA3 passwords are rejected");
	check(settings_services_wifi_connect_ap(&sae,long_password)<0&&errno==EINVAL,
		"WPA3 passwords longer than 255 bytes are rejected");
	check(!settings_services_wifi_password_valid("psk",utf8_psk,sizeof(utf8_psk)-1U)&&
		settings_services_wifi_password_valid("sae",utf8_sae254,sizeof(utf8_sae254)-1U)&&
		!settings_services_wifi_password_valid("sae",utf8_sae256,sizeof(utf8_sae256)-1U),
		"password limits count UTF-8 bytes rather than characters");
	errno=0;
	check(settings_services_wifi_connect_ap(&psk,"password1")==0,
		"a WPA2 connection carries its SSID and passphrase");
	check(settings_services_wifi_connect_ap(&sae,"x")==0,
		"WPA3 accepts the short passwords its owner allows");
	check(settings_services_wifi_connect_ap(&open,NULL)==0,
		"an open network connects without a credential");
	check(settings_services_wifi_connect_ap(&psk,psk8)==0&&
		settings_services_wifi_connect_ap(&psk,psk63)==0&&
		settings_services_wifi_connect_ap(&psk,psk64hex)==0&&
		settings_services_wifi_connect_ap(&sae,sae7)==0&&
		settings_services_wifi_connect_ap(&sae,sae64)==0&&
		settings_services_wifi_connect_ap(&sae,sae255)==0&&
		settings_services_wifi_connect_ap(&sae,utf8_sae254)==0,
		"WPA2 and WPA3 accept both password boundaries");
	check(settings_services_wifi_connect_ap(&tkip,"password1")==0,
		"a legacy TKIP network joins");
	if(child>0)length=read(result[0],captures,sizeof(captures));
	(void)close(result[0]);
	if(child>0)(void)waitpid(child,&status,0);
	check(length==(ssize_t)sizeof(captures)&&WIFEXITED(status)&&
		!WEXITSTATUS(status),"the Wi-Fi mock owner answers every call");
	check(!captures[0].has_bssid&&!captures[0].has_frequency&&
		captures[0].has_ssid&&captures[0].ssid_length==12&&
		!memcmp(captures[0].ssid,"Home network",12)&&
		!strcmp(captures[0].security,"psk")&&captures[0].reconnect,
		"WPA2 Connect names the SSID instead of a BSSID");
	check(captures[0].has_credential&&
		!strcmp(captures[0].credential_type,"passphrase")&&
		captures[0].credential_length==9&&
		!memcmp(captures[0].credential,"password1",9),
		"WPA2 Connect carries a passphrase credential");
	check(captures[1].has_credential&&
		!strcmp(captures[1].security,"sae")&&captures[1].credential_length==1&&
		captures[1].credential[0]=='x',"WPA3 Connect carries its password");
	check(!captures[2].has_credential&&!strcmp(captures[2].security,"open")&&
		captures[2].ssid_length==13&&!memcmp(captures[2].ssid,"Guest network",13),
		"open Connect carries no credential");
	check(captures[3].security[0]&&captures[3].credential_length==8&&
		captures[4].credential_length==63&&
		!strcmp(captures[5].credential_type,"pmk")&&
		captures[5].credential_length==32U&&captures[5].credential[0]==0x01U&&
		captures[5].credential[1]==0x23U&&captures[5].credential[31]==0xefU&&
		captures[6].credential_length==7&&
		captures[7].credential_length==64&&captures[8].credential_length==255&&
		captures[9].credential_length==254,
		"Connect keeps the credential length in bytes at each boundary");
	check(!strcmp(captures[10].security,"psk-tkip")&&captures[10].credential_length==9,
		"a legacy TKIP network joins as psk-tkip, not plain PSK");
}

/* Serves ScanResults until the parent closes its end of stop_fd. */
static int mock_scan_owner(int ready_fd,int stop_fd){
	int bus=-1,method=-1,result=1;
	char ready='1';
	if((bus=ipcbus_create())<0||
		(method=ipcbus_create_method(bus,SETTINGS_WIFI_ROOT "/wphy0","ScanResults",
			mock_wifi_results,NULL))<0||write(ready_fd,&ready,1)!=1)goto done;
	(void)fcntl(stop_fd,F_SETFL,fcntl(stop_fd,F_GETFL)|O_NONBLOCK);
	while(read(stop_fd,&ready,1)<0&&errno==EAGAIN)
		if(ipcbus_poll(bus,20)<0)goto done;
	result=0;
done:
	if(method>=0)(void)ipcbus_close(method);
	if(bus>=0)(void)ipcbus_destroy(bus);
	return result;
}

static const settings_wifi_ap*find_ap(const char*ssid){
	const settings_wifi*wifi=&settings_services_state()->wifi;
	for(size_t index=0;index<wifi->count;index++)
		if(!strcmp(wifi->aps[index].ssid,ssid))return &wifi->aps[index];
	return NULL;
}

/* A CCMP network with a TKIP group is offered only once the radio lists psk-tkip. */
static void test_wifi_tkip_capability(void){
	const settings_wifi_ap*legacy;
	ipcbus_value*info,*modes;
	int ready[2],stop[2],status=0,property=-1;
	char byte;
	pid_t child=-1;
	check(pipe(ready)==0&&pipe(stop)==0,"the scan owner pipes open");
	fflush(stdout);
	if((child=fork())==0){
		(void)close(ready[0]);
		(void)close(stop[1]);
		_exit(mock_scan_owner(ready[1],stop[0]));
	}
	(void)close(ready[1]);
	(void)close(stop[0]);
	check(child>0&&read(ready[0],&byte,1)==1,"the scan owner publishes ScanResults");
	(void)close(ready[0]);
	settings_services_refresh_wifi();
	legacy=find_ap("Legacy network");
	check(legacy&&!strcmp(legacy->security,"unsupported"),
		"a legacy TKIP network is unsupported while the radio does not list psk-tkip");
	info=ipcbus_value_map();
	modes=ipcbus_value_array();
	ipcbus_value_append(modes,ipcbus_value_string("psk"));
	ipcbus_value_append(modes,ipcbus_value_string("psk-tkip"));
	ipcbus_value_set(info,"security",modes);
	property=mock_property(services_mock_state.bus,SETTINGS_WIFI_ROOT "/wphy0","Info",info);
	settings_services_refresh_wifi();
	legacy=find_ap("Legacy network");
	check(property>=0&&legacy&&!strcmp(legacy->security,"psk-tkip"),
		"a radio that lists psk-tkip later offers the legacy TKIP network on the next scan");
	if(property>=0)(void)close(property);
	(void)close(stop[1]);
	if(child>0)(void)waitpid(child,&status,0);
	check(child>0&&WIFEXITED(status)&&!WEXITSTATUS(status),"the scan owner stops cleanly");
}

static void test_preferences_wm_socket(void){
	char path[UNIX_PATH_MAX],long_path[UNIX_PATH_MAX+1];
	check(settings_preferences_wm_socket(
		0,NULL,path,sizeof(path)
	)==0&&!strcmp(path,"/desktop/wm/0"),
		"default settings notifications target the primary output manager");
	check(settings_preferences_wm_socket(
		17,NULL,path,sizeof(path)
	)==0&&!strcmp(path,"/desktop/wm/17"),
		"nonzero outputs select their matching window manager");
	check(settings_preferences_wm_socket(
		17,"/test/settings-wm",path,sizeof(path)
	)==0&&!strcmp(path,"/test/settings-wm"),
		"an explicit manager path overrides output-derived routing");
	errno=0;
	check(settings_preferences_wm_socket(
		0,"",path,sizeof(path)
	)<0&&errno==EINVAL,"empty explicit settings sockets are rejected");
	memset(long_path,'x',sizeof(long_path)-1),long_path[sizeof(long_path)-1]=0;
	errno=0;
	check(settings_preferences_wm_socket(
		0,long_path,path,sizeof(path)
	)<0&&errno==ENAMETOOLONG,"settings socket paths cannot exceed the UNIX ABI limit");
}

static void menu_action(void*user){
	(void)user;
}

static void test_dynamic_menu(void){
	settings_menu menu;
	char label[32];
	settings_row_menu_init(&menu);
	for(size_t index=0;index<80U;index++){
		snprintf(label,sizeof(label),"Row %zu",index);
		check(settings_row_menu_add(
			&menu,label,index%3U?menu_action:NULL,(void*)index
		)==0,"settings menu accepts another dynamic row");
	}
	check(menu.count==80U&&menu.capacity>=menu.count&&!strcmp(menu.rows[79].text,"Row 79"),
		"settings menu grows beyond the former sixteen-row limit");
	check(settings_row_menu_normalize(&menu)&&menu.focused==1U,
		"settings menu focuses its first actionable row");
	check(settings_row_menu_edge(&menu,true)&&menu.focused==79U&&
		settings_row_menu_ensure_visible(&menu,8U)&&menu.first_visible==72U,
		"settings menu keeps the keyboard focus inside its visible viewport");
	check(settings_row_menu_scroll(&menu,-5,8U)&&menu.first_visible==67U,
		"settings menu scrolls backward without changing selection");
	settings_row_menu_reset(&menu);
	check(!menu.count&&menu.capacity>=80U&&!menu.rows[0].text,
		"settings menu reset retains allocation while releasing row labels");
	for(size_t index=0;index<80U;index++){
		snprintf(label,sizeof(label),"Again %zu",index);
		check(settings_row_menu_add(
			&menu,label,index%3U?menu_action:NULL,(void*)index
		)==0,"settings menu rebuild accepts another row");
	}
	check(menu.focused==79U&&!strcmp(menu.rows[79].text,"Again 79"),
		"settings menu restores focus by action identity after a rebuild");
	settings_row_menu_destroy(&menu);
	check(!menu.rows&&!menu.count&&!menu.capacity&&menu.focused==SETTINGS_MENU_NO_SELECTION,
		"settings menu destruction releases all dynamic storage");
}

static void test_dynamic_information_storage(void){
	settings_network_info info={0};
	check(settings_network_info_reserve(&info,80U)==0&&info.capacity>=80U,
		"settings network storage grows beyond the former sixteen-interface limit");
	info.count=80U;
	for(size_t index=0;index<info.count;index++)info.interfaces[index].index=(unsigned)index+1U;
	settings_network_info_reset(&info);
	check(!info.count&&info.capacity>=80U&&!info.interfaces[79].index,
		"settings network reset retains capacity and clears previous records");
	settings_network_info_destroy(&info);
	check(!info.interfaces&&!info.count&&!info.capacity,
		"settings network destruction releases dynamic records");
}

static void test_wifi_security(void){
	static const uint8_t rsn_psk[]={
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,
	};
	static const uint8_t rsn_sae[]={
		48,20,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x08,0x80,0x00,
	};
	static const uint8_t rsn_both[]={
		48,24,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		2,0,0x00,0x0f,0xac,0x02,0x00,0x0f,0xac,0x08,0x80,0x00,
	};
	static const uint8_t rsn_psk_then_sae[]={
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,
		48,20,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x08,0x80,0x00,
	};
	static const uint8_t rsn_sae_then_psk[]={
		48,20,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x08,0x80,0x00,
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,
	};
	static const uint8_t rsn_sae_no_mfpc[]={
		48,20,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x08,0x00,0x00,
	};
	static const uint8_t rsn_mfpr_without_mfpc[]={
		48,20,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,0x40,0x00,
	};
	static const uint8_t rsn_truncated_pmkid[]={
		48,22,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,0x00,0x00,1,0,
	};
	static const uint8_t rsn_unknown_group_mgmt[]={
		48,26,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,0x00,0x00,0,0,0x00,0x0f,0xac,0x04,
	};
	static const uint8_t rsn_valid_group_mgmt[]={
		48,26,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,0x00,0x00,0,0,0x00,0x0f,0xac,0x06,
	};
	static const uint8_t rsn_short[]={48,20,1,0};
	static const uint8_t rsn_vendor[]={
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x50,0xf2,0x08,
	};
	static const uint8_t rsn_tkip_pair[]={
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x02,
		1,0,0x00,0x0f,0xac,0x02,
	};
	static const uint8_t rsn_tkip_group[]={
		48,18,1,0,0x00,0x0f,0xac,0x02,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,
	};
	static const uint8_t rsn_version2[]={
		48,18,2,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,
	};
	static const uint8_t rsn_enterprise[]={
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x01,
	};
	static const uint8_t rsn_trailing[]={
		48,18,1,0,0x00,0x0f,0xac,0x04,1,0,0x00,0x0f,0xac,0x04,
		1,0,0x00,0x0f,0xac,0x02,48,9,0,0,
	};
	static const uint8_t wpa1[]={221,8,0,0x50,0xf2,1,1,0,0,0};
	static const uint8_t rsn_mixed[]={
		48,24,1,0,0x00,0x0f,0xac,0x02,2,0,0x00,0x0f,0xac,0x04,0x00,0x0f,0xac,0x02,
		1,0,0x00,0x0f,0xac,0x02,0,0,
	};
	static const uint8_t rsn_tkip[]={
		48,20,1,0,0x00,0x0f,0xac,0x02,1,0,0x00,0x0f,0xac,0x02,
		1,0,0x00,0x0f,0xac,0x02,0,0,
	};
	static const uint8_t rsn_mixed_pmf[]={
		48,24,1,0,0x00,0x0f,0xac,0x02,2,0,0x00,0x0f,0xac,0x04,0x00,0x0f,0xac,0x02,
		1,0,0x00,0x0f,0xac,0x02,0xc0,0,
	};
	char security[16];
	bool open;
	settings_services_parse_security(0x10,rsn_mixed,sizeof(rsn_mixed),security,
		sizeof(security),&open);
	check(!strcmp(security,"psk-tkip")&&!open,
		"a CCMP network with a TKIP group parses as legacy TKIP");
	settings_services_parse_security(0x10,rsn_tkip,sizeof(rsn_tkip),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"a TKIP-only network stays unsupported");
	settings_services_parse_security(0x10,rsn_mixed_pmf,sizeof(rsn_mixed_pmf),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"a TKIP group with required PMF stays unsupported");
	check(settings_services_wifi_password_valid("psk-tkip","password",8),
		"a legacy TKIP network takes a WPA2 passphrase");
	settings_services_parse_security(0,NULL,0,security,sizeof(security),&open);
	check(!strcmp(security,"open")&&open,
		"an open network with no security information parses as open");
	settings_services_parse_security(0x10,rsn_psk,sizeof(rsn_psk),security,
		sizeof(security),&open);
	check(!strcmp(security,"psk")&&!open,
		"an RSN PSK access point parses as WPA2");
	settings_services_parse_security(0x10,rsn_sae,sizeof(rsn_sae),security,
		sizeof(security),&open);
	check(!strcmp(security,"sae")&&!open,
		"an RSN SAE access point parses as WPA3");
	settings_services_parse_security(0x10,rsn_both,sizeof(rsn_both),security,
		sizeof(security),&open);
	check(!strcmp(security,"sae")&&!open,
		"a WPA2 and WPA3 transition access point uses its WPA3 AKM");
	settings_services_parse_security(0x10,rsn_psk_then_sae,sizeof(rsn_psk_then_sae),
		security,sizeof(security),&open);
	check(!strcmp(security,"psk")&&!open,
		"the first of two RSN elements selects the security mode");
	settings_services_parse_security(0x10,rsn_sae_then_psk,sizeof(rsn_sae_then_psk),
		security,sizeof(security),&open);
	check(!strcmp(security,"sae")&&!open,
		"a later RSN element does not override the first");
	settings_services_parse_security(0x10,rsn_short,sizeof(rsn_short),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"a truncated RSN element is not offered as a supported security mode");
	settings_services_parse_security(0,rsn_psk,sizeof(rsn_psk),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"an RSN profile without the Privacy capability is unsupported");
	settings_services_parse_security(0x10,rsn_sae_no_mfpc,sizeof(rsn_sae_no_mfpc),
		security,sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"SAE without management-frame protection is unsupported");
	settings_services_parse_security(0x10,rsn_mfpr_without_mfpc,
		sizeof(rsn_mfpr_without_mfpc),security,sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"required management-frame protection without its capability is unsupported");
	settings_services_parse_security(0x10,rsn_truncated_pmkid,
		sizeof(rsn_truncated_pmkid),security,sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"a PMKID list longer than its RSN element is unsupported");
	settings_services_parse_security(0x10,rsn_unknown_group_mgmt,
		sizeof(rsn_unknown_group_mgmt),security,sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"an unknown protected management-frame cipher is unsupported");
	settings_services_parse_security(0x10,rsn_valid_group_mgmt,
		sizeof(rsn_valid_group_mgmt),security,sizeof(security),&open);
	check(!strcmp(security,"psk")&&!open,
		"a standard protected management-frame cipher is accepted");
	settings_services_parse_security(0x10,rsn_vendor,sizeof(rsn_vendor),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"a vendor AKM does not select a standard WPA security mode");
	settings_services_parse_security(0x10,rsn_enterprise,sizeof(rsn_enterprise),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"enterprise authentication is not offered as a personal Wi-Fi mode");
	settings_services_parse_security(0x10,rsn_tkip_pair,sizeof(rsn_tkip_pair),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"an RSN profile without a CCMP pairwise cipher is unsupported");
	settings_services_parse_security(0x10,rsn_tkip_group,sizeof(rsn_tkip_group),security,
		sizeof(security),&open);
	check(!strcmp(security,"psk-tkip")&&!open,
		"an RSN profile with a TKIP group over CCMP pairwise is legacy TKIP");
	settings_services_parse_security(0x10,rsn_version2,sizeof(rsn_version2),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"an unknown RSN version is unsupported");
	settings_services_parse_security(0x10,rsn_trailing,sizeof(rsn_trailing),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"a malformed information element after RSN is unsupported");
	settings_services_parse_security(0x10,wpa1,sizeof(wpa1),security,
		sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"WPA1 is not offered as WPA2");
	settings_services_parse_security(0x10,NULL,0,security,sizeof(security),&open);
	check(!strcmp(security,"unsupported")&&!open,
		"privacy without a supported RSN profile is not treated as open");
}

static size_t append_smbios_record(
	uint8_t*table,size_t at,uint8_t type,size_t length,
	const char*const*strings,size_t count
){
	size_t offset=at+length;
	memset(table+at,0,length);
	table[at]=type;
	table[at+1]=(uint8_t)length;
	if(!count)table[offset++]=0;
	for(size_t index=0;index<count;index++){
		size_t size=strlen(strings[index]);
		memcpy(table+offset,strings[index],size);
		offset+=size;
		table[offset++]=0;
	}
	table[offset++]=0;
	return offset;
}

static void test_smbios(void){
	static const char*vendor[]={"Vendor X","Version Y"};
	static const char*one[]={"Only X"};
	static const char*system[]={"System X","Product Y","Version Z","Serial 7"};
	static const char*board[]={"Board X","Board Y"};
	uint8_t table[512],single[64],empty[64],unknown[64];
	uint8_t malformed[8]={0,4,0,0,0,0,0,0};
	uint8_t truncated[6]={0,20,0,0,0,0};
	settings_smbios info={0},other={0};
	size_t end=0,bios,system_at,board_at;
	memset(table,0,sizeof(table));
	bios=end;
	end=append_smbios_record(table,end,0,22,vendor,2);
	table[bios+4]=1,table[bios+5]=2,table[bios+20]=3,table[bios+21]=7;
	system_at=end;
	end=append_smbios_record(table,end,1,27,system,4);
	table[system_at+4]=1,table[system_at+5]=2;
	table[system_at+6]=3,table[system_at+7]=4;
	board_at=end;
	end=append_smbios_record(table,end,2,8,board,2);
	table[board_at+4]=1,table[board_at+5]=2;
	end=append_smbios_record(table,end,127,4,NULL,0);
	settings_services_parse_smbios(table,end,&info);
	check(info.valid&&info.table_size==end&&info.release_valid&&
		info.release_major==3&&info.release_minor==7,
		"SMBIOS reports its table size and BIOS release");
	check(!strcmp(info.bios_vendor,"Vendor X")&&!strcmp(info.bios_version,"Version Y"),
		"SMBIOS type 0 fills the BIOS fields");
	check(!strcmp(info.system_vendor,"System X")&&!strcmp(info.product,"Product Y")&&
		!strcmp(info.version,"Version Z")&&!strcmp(info.serial,"Serial 7"),
		"SMBIOS type 1 fills the system fields");
	check(!strcmp(info.board_vendor,"Board X")&&!strcmp(info.board_name,"Board Y"),
		"SMBIOS type 2 fills the board fields");
	end=append_smbios_record(single,0,0,22,one,1);
	single[4]=1;
	settings_services_parse_smbios(single,end,&other);
	check(!strcmp(other.bios_vendor,"Only X")&&!other.bios_version[0],
		"the last string in a one-string record is kept");
	end=append_smbios_record(empty,0,0,22,NULL,0);
	settings_services_parse_smbios(empty,end,&other);
	check(other.valid&&!other.bios_vendor[0]&&!other.bios_version[0],
		"a record with no strings leaves its fields empty");
	end=append_smbios_record(unknown,0,0,22,NULL,0);
	unknown[20]=unknown[21]=0xff;
	settings_services_parse_smbios(unknown,end,&other);
	check(!other.release_valid,"an unknown BIOS release of ff.ff is hidden");
	memset(&info,0,sizeof(info));
	settings_services_parse_smbios(malformed,sizeof(malformed),&info);
	check(info.valid&&!info.bios_vendor[0]&&!info.bios_version[0]&&!info.release_valid,
		"SMBIOS field reads stay inside short records");
	memset(&info,0,sizeof(info));
	settings_services_parse_smbios(truncated,sizeof(truncated),&info);
	check(info.valid&&!info.bios_vendor[0],"a truncated structure is not read past its end");
}

static int smbios_method(const char*name,const char*path){
	ipcbus_value*args=NULL;
	ipcbus_result result={0};
	int bus=settings_services_state()->bus;
	int status,error;
	if(path){
		args=ipcbus_value_map();
		if(args&&(error=mock_fixture_set(
			args,"path",ipcbus_value_string(path)
		))!=0){
			ipcbus_value_free(args);
			errno=error;
			return -1;
		}
	}
	result.timeout_ms=TEST_WAIT_MS;
	if(bus<0||ipcbus_call_method(bus,"/kernel/firmware/smbios",name,args,&result)<0)return -1;
	status=result.status;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	if(status<0){errno=-status;return -1;}
	return 0;
}

static void test_smbios_service(void){
	static const char path[]="/smbios-test.dtb";
	settings_smbios*info;
	char initial[64]="",loaded[64]="",cleared[64]="";
	if(!mock_owner_start()){
		check(false,"start the firmware summary owner");
		mock_owner_stop();
		return;
	}
	settings_services_init();
	settings_services_refresh_smbios();
	info=&settings_services_state()->smbios;
	snprintf(initial,sizeof(initial),"%s",info->source);
	check(info->present&&info->valid&&initial[0],
		"the firmware page reads the live SMBIOS owner");
	check(smbios_method("Load",path)==0,"the firmware owner accepts an external description");
	settings_services_refresh_smbios();
	snprintf(loaded,sizeof(loaded),"%s",info->source);
	check(info->present&&info->valid&&strcmp(loaded,initial),
		"an external firmware Load reaches the open page without another notification");
	check(smbios_method("Clear",NULL)==0,"the firmware owner clears the external description");
	settings_services_refresh_smbios();
	snprintf(cleared,sizeof(cleared),"%s",info->source);
	check(info->present&&info->valid&&!strcmp(cleared,initial),
		"an external firmware Clear refreshes the page back to the baseline");
	settings_services_destroy();
	mock_owner_stop();
}

static int test_fd_count(void){
	int count=0;
	for(int descriptor=0;descriptor<1024;descriptor++)
		if(fcntl(descriptor,F_GETFD)>=0)count++;
	return count;
}

static bool test_notification_lost(void){
	for(int attempt=0;attempt<200;attempt++){
		int dirty=settings_services_poll();
		if(dirty<0)return false;
		if(dirty&SETTINGS_DIRTY_NOTIFICATIONS)return true;
		usleep(1000);
	}
	return false;
}

static void test_notification_watch_reconnect(void){
	int before,after;
	mock_services_open();
	check(mock_owner_start(),"the notification service owner starts for watch reconnects");
	settings_services_init();
	settings_services_refresh_notifications();
	check(settings_services_state()->notifications_present,
		"the notification policy comes from the mock service");
	before=test_fd_count();
	check(before>0,"the test counts its own open descriptors");
	for(int round=0;round<4;round++){
		mock_owner_stop();
		check(test_notification_lost(),
			"the settings watch hears the notification service go");
		check(mock_owner_start(),
			"the notification service owner restarts for the next watch");
		settings_services_refresh_notifications();
	}
	after=test_fd_count();
	check(settings_services_state()->notifications_present&&after<=before+1,
		"a lost notification policy watch is closed before it is renewed");
	settings_services_destroy();
	mock_owner_stop();
	mock_services_close();
}

static void test_governor_iterator(void){
	settings_dvfs_policy policy={.available="performance powersave schedutil"};
	char name[24];
	check(settings_services_governor_at(&policy,0,name,sizeof(name))&&
		!strcmp(name,"performance"),"governor iterator returns the first name");
	check(settings_services_governor_at(&policy,2,name,sizeof(name))&&
		!strcmp(name,"schedutil"),"governor iterator returns a later name");
	check(!settings_services_governor_at(&policy,3,name,sizeof(name))&&!name[0],
		"governor iterator stops after the available names");
}

static void test_locales(void){
	static const char*const notifications[]={
		"Notifications","Off","Priority only","Total silence","Do not disturb","Channels",
		"Default","Importance","Bypass DND","Low","Normal","High","No","Yes","Notification",
		"Notification channel","Notification service unavailable","No notification channels",
		"Channels appear after an app sends a notification.","Notification channel unavailable",
		"It may have disappeared when the notification service changed.",
		"Allow during Do Not Disturb","Follow Do Not Disturb",
		"No notification service is published over ipcbus.",
	};
	bool en=false,simplified=false,traditional=false;
	gui_i18n_init("settings");
	for(size_t index=0;index<gui_i18n_locale_count();index++){
		const gui_i18n_locale_info*locale=gui_i18n_locale_at(index);
		if(!locale||!locale->code)continue;
		if(!strcmp(locale->code,"en"))en=true;
		if(!strcmp(locale->code,"zh-CN"))simplified=true;
		if(!strcmp(locale->code,"zh-TW"))traditional=true;
	}
	check(en&&simplified&&traditional,
		"settings offers English, Simplified Chinese and Traditional Chinese");
	check(!strcmp(gui_i18n_locale_label("zh-TW"),"繁體中文"),
		"Traditional Chinese has its own locale label");
	gui_i18n_set_locale("zh-CN");
	check(!strcmp(_("%zu bytes"),"%zu 字节"),
		"the firmware size format is translated in Simplified Chinese");
	check(!strcmp(_("8 to 63 characters or 64 hex digits"),"任选 8 到 63 个字符或 64 个十六进制数字"),
		"the Wi-Fi byte limit is translated in Simplified Chinese");
	for(size_t index=0;index<sizeof(notifications)/sizeof(notifications[0]);index++)
		check(strcmp(dgettext("settings",notifications[index]),notifications[index]),
			"the notification settings text is translated in Simplified Chinese");
	gui_i18n_set_locale("zh-TW");
	check(!strcmp(_("%zu bytes"),"%zu 位元組"),
		"the firmware size format is translated in Traditional Chinese");
	check(!strcmp(_("8 to 63 characters or 64 hex digits"),"任選 8 到 63 個字元或 64 個十六進位數字"),
		"the Wi-Fi byte limit is translated in Traditional Chinese");
	for(size_t index=0;index<sizeof(notifications)/sizeof(notifications[0]);index++)
		check(strcmp(dgettext("settings",notifications[index]),notifications[index]),
			"the notification settings text is translated in Traditional Chinese");
	{
		char message[192];
		settings_error_message(message,sizeof(message),_("Vibration"),EACCES);
		check(strstr(message,"震動")&&strstr(message,"權限不足")&&
			!strstr(message,"failed")&&!strstr(message,"Permission"),
			"the complete permission error sentence is localized");
		settings_error_text(message,sizeof(message),E2BIG);
		check(strstr(message,"7")&&!strstr(message,"Cannot"),
			"an unknown error keeps its numeric code without English strerror");
	}
	gui_i18n_set_locale("en");
	{
		char message[192];
		settings_error_message(message,sizeof(message),"Vibration",E2BIG);
		check(strstr(message,strerror(E2BIG))!=NULL,
			"an unknown status error falls back to strerror");
	}
}

static void test_preferences_commit(void){
	shell_prefs current,previous;
	char status[128];
	check(settings_preferences_step_dpi(75,false)==72&&
		settings_preferences_step_dpi(475,true)==480&&
		settings_preferences_step_dpi(72,false)==72&&
		settings_preferences_step_dpi(480,true)==480,
		"DPI steps clamp irregular and boundary values to the valid range");
	shell_prefs_init(&previous);
	current=previous,current.theme=SHELL_PREFS_THEME_LIGHT;
	memset(&preferences_mock,0,sizeof(preferences_mock));
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)==0&&current.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saved.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saves==1&&preferences_mock.notifications==1&&
		!strcmp(status,"Saved"),"preference commit saves and notifies once");
	current.theme=SHELL_PREFS_THEME_HIGH_CONTRAST;
	preferences_mock.save_error=EROFS;
	errno=0;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&current.theme==previous.theme&&
		preferences_mock.notifications==1&&strstr(status,"Save failed"),
		"preference save failure rolls the visible value back");
	current.theme=SHELL_PREFS_THEME_LIGHT;
	preferences_mock.save_error=0,preferences_mock.notify_error=ENOENT;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)==1&&current.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saved.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.notifications==2&&strstr(status,"reload failed"),
		"notification failure keeps the value already saved on disk");
}

static void test_idle_lock_preferences(void){
	static const struct{
		uint32_t seconds;
		const char*label;
	}expected[]={
		{0U,"Never"},
		{15U,"15 seconds"},
		{30U,"30 seconds"},
		{60U,"1 minute"},
		{300U,"5 minutes"},
		{900U,"15 minutes"},
	};
	shell_prefs current,previous;
	char status[128];
	check(settings_preferences_idle_lock_option_count()==
		sizeof(expected)/sizeof(expected[0]),
		"idle lock settings expose every supported timeout choice");
	for(size_t index=0;index<sizeof(expected)/sizeof(expected[0]);index++){
		const settings_idle_lock_option*option=
			settings_preferences_idle_lock_option_at(index);
		check(option&&option->seconds==expected[index].seconds&&
			!strcmp(option->label,expected[index].label)&&
			settings_preferences_idle_lock_option_for_seconds(option->seconds)==option,
			"idle lock timeout choices preserve their seconds and display labels");
	}
	check(!settings_preferences_idle_lock_option_at(
		settings_preferences_idle_lock_option_count()
	)&&!settings_preferences_idle_lock_option_for_seconds(61U),
		"idle lock timeout lookups reject unsupported choices");
	shell_prefs_init(&previous);
	current=previous,current.idle_lock_sec=300U;
	memset(&preferences_mock,0,sizeof(preferences_mock));
	preferences_mock.save_error=EROFS;
	errno=0;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&current.idle_lock_sec==previous.idle_lock_sec&&
		preferences_mock.saves==1&&!preferences_mock.notifications,
		"a failed idle lock timeout save restores the previous timeout");
}

static bool enter_pin_digits(settings_pin_entry*entry,const char*digits){
	for(;*digits;digits++)if(settings_pin_entry_digit(
		entry,(unsigned)(*digits-'0')
	)<0)return false;
	return true;
}

static void test_pin_entry(void){
	settings_pin_entry entry={0};
	shell_prefs current,previous;
	char confirmed[SETTINGS_PIN_MAX_LENGTH+1U]={0};
	char status[128];
	settings_pin_entry_begin(&entry);
	check(settings_pin_entry_active(&entry)&&entry.stage==SETTINGS_PIN_STAGE_ENTER,
		"starting PIN entry clears old state and requests the first PIN");
	check(settings_pin_entry_wants_ime(&entry,true,true)&&
		!settings_pin_entry_wants_ime(&entry,false,true)&&
		!settings_pin_entry_wants_ime(&entry,true,false),
		"PIN input requests the input method only for a focused live window");
	check(enter_pin_digits(&entry,"123")&&settings_pin_entry_submit(
		&entry,confirmed,sizeof(confirmed)
	)==SETTINGS_PIN_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_PIN_FEEDBACK_TOO_SHORT&&
		entry.stage==SETTINGS_PIN_STAGE_ENTER,
		"short PINs remain in the first entry stage");
	check(settings_pin_entry_digit(&entry,4)==1&&settings_pin_entry_submit(
		&entry,confirmed,sizeof(confirmed)
	)==SETTINGS_PIN_SUBMIT_CONFIRM&&entry.stage==SETTINGS_PIN_STAGE_CONFIRM&&
		!strcmp(entry.first,"1234")&&!entry.input[0],
		"valid first PIN entry advances to an empty confirmation stage");
	check(enter_pin_digits(&entry,"1243")&&settings_pin_entry_submit(
		&entry,confirmed,sizeof(confirmed)
	)==SETTINGS_PIN_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_PIN_FEEDBACK_MISMATCH&&
		entry.stage==SETTINGS_PIN_STAGE_CONFIRM&&!entry.input[0],
		"mismatched confirmation keeps the original PIN and clears only the retry");
	check(enter_pin_digits(&entry,"1234")&&settings_pin_entry_backspace(&entry)==1&&
		settings_pin_entry_digit(&entry,4)==1&&settings_pin_entry_submit(
			&entry,confirmed,sizeof(confirmed)
		)==SETTINGS_PIN_SUBMIT_COMPLETE&&!strcmp(confirmed,"1234")&&
		!settings_pin_entry_active(&entry)&&!entry.first[0]&&!entry.input[0],
		"matching confirmation returns the PIN and erases editor state");
	shell_prefs_init(&previous);
	current=previous;
	errno=0;
	check(settings_preferences_set_pin(&current,"12a4")<0&&errno==EINVAL&&
		!current.lock_enabled&&!current.lock_pin_hash[0],
		"PIN preferences reject non-digit input without changing settings");
	int pin_result=settings_preferences_set_pin(&current,confirmed);
	if(pin_result==0)check(current.lock_enabled&&shell_prefs_pin_matches(&current,confirmed),
		"a confirmed PIN is verified by the secret service");
	else{
		check(!current.lock_enabled&&!current.lock_pin_hash[0],
			"unavailable secret storage leaves PIN preferences unchanged");
		current.lock_enabled=true;strcpy(current.lock_pin_hash,"stored");
	}
	memset(&preferences_mock,0,sizeof(preferences_mock));
	preferences_mock.save_error=EROFS;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&!current.lock_enabled&&!current.lock_pin_hash[0]&&
		preferences_mock.saves==1&&!preferences_mock.notifications,
		"a failed PIN save restores the complete previous lock preference");
	settings_pin_entry_begin(&entry);
	settings_pin_entry_cancel(&entry);
	check(!settings_pin_entry_active(&entry)&&!entry.first[0]&&!entry.input[0],
		"cancelling PIN entry erases all staged digits");
	check(!settings_pin_entry_wants_ime(&entry,true,true),
		"completed or cancelled PIN input releases the input method");
	memset(confirmed,0,sizeof(confirmed));
}

static bool enter_cutout_digits(settings_cutout_entry*entry,const char*digits){
	for(;*digits;digits++)if(settings_cutout_entry_digit(
		entry,(unsigned)(*digits-'0')
	)<0)return false;
	return true;
}

static bool gadget_open_fails(const char*path,int chosen,bool read_only,int error){
	int fd=settings_gadget_open(path,chosen,read_only);
	if(fd>=0){close(fd);return false;}
	return errno==error;
}

static void test_usb_images(void){
	static const char path[]="/tmp/settings-gadget.img",other[]="/tmp/settings-gadget-other.img";
	static const char alias[]="/tmp/settings-gadget-link",node[]="/tmp/settings-gadget-block";
	int ro=-1,rw=-1,dir=-1,block=-1,fd=open(path,O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
	if(fd<0){check(false,"create the gadget image");return;}
	(void)close(fd);
	fd=open(other,O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC,0600);
	if(fd>=0)(void)close(fd);
	ro=open(path,O_RDONLY|O_CLOEXEC);
	check(fd>=0&&ro>=0&&settings_gadget_image(ro,true)==0,"a read-only descriptor backs a read-only LUN");
	check(settings_gadget_image(ro,false)<0&&errno==EACCES,
		"a read-only descriptor cannot back a writable LUN");
	rw=settings_gadget_open(path,ro,false);
	check(rw>=0&&settings_gadget_image(rw,false)==0,"the chosen image is reopened for a writable LUN");
	check(gadget_open_fails(other,ro,false,ESTALE),"another file at the chosen path is refused");
	check(symlink(path,alias)==0&&gadget_open_fails(alias,ro,true,ELOOP),"a link at the chosen path is refused");
	dir=open("/tmp",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	check(dir>=0&&settings_gadget_image(dir,true)<0&&errno==EINVAL&&
		gadget_open_fails("/tmp",dir,true,EINVAL),"a directory cannot back a LUN");
	if(mknod(node,S_IFBLK|0600,makedev(241,7))==0)block=open(node,O_PATH|O_CLOEXEC);
	check(block>=0&&settings_gadget_image(block,true)<0&&errno==EINVAL&&
		gadget_open_fails(node,block,true,EINVAL),"a block inode outside /dev cannot back a LUN");
	if(block>=0)close(block);
	if(dir>=0)close(dir);
	if(rw>=0)close(rw);
	if(ro>=0)close(ro);
	(void)unlink(node);(void)unlink(alias);(void)unlink(other);(void)unlink(path);
}

static void test_cutout_entry(void){
	settings_cutout_entry entry={0};
	shell_prefs prefs,original,applied;
	char status[128];
	shell_prefs_init(&prefs);
	prefs.cutout_x=-10,prefs.cutout_y=20,prefs.cutout_w=80,prefs.cutout_h=32;
	original=prefs;
	settings_cutout_entry_begin(&entry,&prefs);
	check(settings_cutout_entry_active(&entry)&&
		entry.stage==SETTINGS_CUTOUT_STAGE_X&&!strcmp(entry.input,"-10")&&
		entry.replace_input&&settings_cutout_entry_signed(&entry),
		"cutout editing begins with the current signed X value selected");
	check(settings_cutout_entry_wants_ime(&entry,true,true)&&
		!settings_cutout_entry_wants_ime(&entry,false,true)&&
		!settings_cutout_entry_wants_ime(&entry,true,false),
		"cutout editing requests the input method only for a focused live window");
	check(settings_cutout_entry_digit(&entry,1)==1&&!strcmp(entry.input,"1")&&
		settings_cutout_entry_toggle_sign(&entry)==1&&!strcmp(entry.input,"-1")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		entry.stage==SETTINGS_CUTOUT_STAGE_Y&&!strcmp(entry.input,"20")&&
		prefs.cutout_x==original.cutout_x,
		"the first digit replaces the selected value and intermediate fields stay staged");
	check(settings_cutout_entry_backspace(&entry)==1&&!entry.input[0]&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_CUTOUT_FEEDBACK_REQUIRED&&prefs.cutout_y==original.cutout_y,
		"empty cutout fields are rejected without changing preferences");
	check(enter_cutout_digits(&entry,"30")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		entry.stage==SETTINGS_CUTOUT_STAGE_WIDTH&&!strcmp(entry.input,"80"),
		"a valid Y coordinate advances to the width field");
	errno=0;
	check(settings_cutout_entry_toggle_sign(&entry)<0&&errno==EINVAL&&
		settings_cutout_entry_digit(&entry,9)==1&&!strcmp(entry.input,"9")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		entry.stage==SETTINGS_CUTOUT_STAGE_HEIGHT,
		"unsigned cutout sizes reject sign changes and accept replacement digits");
	check(settings_cutout_entry_digit(&entry,6)==1&&
		settings_cutout_entry_digit(&entry,4)==1&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_COMPLETE&&
		!settings_cutout_entry_active(&entry)&&prefs.cutout_x==-1&&
		prefs.cutout_y==30&&prefs.cutout_w==9&&prefs.cutout_h==64,
		"the final valid height atomically applies all four staged cutout fields");
	applied=prefs;
	settings_cutout_entry_begin(&entry,&prefs);
	check(settings_cutout_entry_backspace(&entry)==1&&
		enter_cutout_digits(&entry,"2147483648")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_CUTOUT_FEEDBACK_RANGE&&
		prefs.cutout_x==applied.cutout_x,
		"coordinates outside int32 remain staged and do not change preferences");
	settings_cutout_entry_cancel(&entry);
	settings_cutout_entry_begin(&entry,&prefs);
	check(settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		settings_cutout_entry_backspace(&entry)==1&&
		enter_cutout_digits(&entry,"100001")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_CUTOUT_FEEDBACK_RANGE&&
		prefs.cutout_h==applied.cutout_h,
		"cutout dimensions above the persisted format limit are rejected");
	settings_cutout_entry_cancel(&entry);
	check(!settings_cutout_entry_active(&entry)&&
		!settings_cutout_entry_wants_ime(&entry,true,true)&&!entry.input[0],
		"cancelling cutout editing releases the input method and clears staged text");
	memset(&preferences_mock,0,sizeof(preferences_mock));
	preferences_mock.save_error=EROFS;
	check(settings_preferences_commit(
		&prefs,&original,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&prefs.cutout_x==original.cutout_x&&
		prefs.cutout_y==original.cutout_y&&prefs.cutout_w==original.cutout_w&&
		prefs.cutout_h==original.cutout_h&&!preferences_mock.notifications,
		"a failed cutout save restores all four previous geometry fields");
}

static int mock_network(void*opaque,settings_network_info*info){
	settings_network_interface*item;
	(void)opaque;
	network_calls++;
	settings_network_info_reset(info);
	if(settings_network_info_reserve(info,1U)<0)return -1;
	item=&info->interfaces[info->count++];
	*item=(settings_network_interface){
		.index=2,
		.flags=IFF_UP|IFF_RUNNING,
		.mtu=1500,
		.name="eth0",
		.ipv4="10.0.2.15",
		.netmask="255.255.255.0",
		.mac={0x52,0x55,0x0a,0x00,0x02,0x0f},
		.address_valid=true,
		.mac_valid=true,
	};
	return 0;
}

static int mock_system(void*opaque,settings_system_info*info){
	(void)opaque;
	system_calls++;
	*info=(settings_system_info){
		.sysname="AuxiliaryOS",
		.nodename="settings-test",
		.release="1.0",
		.version="test",
		.machine="aarch64",
		.cpu_name="QEMU Virtual CPU",
		.memory_total_kib=6ULL*1024U*1024U,
		.memory_free_kib=2ULL*1024U*1024U,
		.memory_available_kib=3ULL*1024U*1024U,
		.cpu_count=4,
	};
	return 0;
}

static const settings_backend_ops mock_backend={
	.network=mock_network,
	.system=mock_system,
};

static void mock_live_reset(void*opaque){
	settings_row_menu_reset(opaque);
}

static void mock_live_back(void*opaque){
	(void)opaque;
}

static void test_live_information(void){
	settings_live_information information;
	settings_menu menu;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_EVENT_HAS_SOURCE,
		.type=WINDOW_EVENT_POINTER_MOTION,
		.input={
			.source_kind=WINDOW_INPUT_SOURCE_MOUSE,
			.source_bustype=3,
			.source_vendor=0x1234,
			.source_product=0x5678,
		},
	};
	settings_row_menu_init(&menu);
	check(settings_live_information_init(
		&information,&menu,&mock_backend,mock_live_reset,&menu,mock_live_back,NULL
	)==0,"live settings information initializes with an owned dynamic model");
	settings_live_information_show_network(&information);
	check(information.model.network_valid&&information.model.network.count==1&&
		menu.count==5U&&strstr(menu.rows[2].text,"eth0")&&strstr(menu.rows[3].text,"10.0.2.15")&&
		strstr(menu.rows[4].text,"52:55:0a:00:02:0f"),
		"published settings network page shows complete interface details");
	settings_live_information_show_system(&information);
	check(information.model.system_valid&&menu.count==9U&&
		information.model.system.memory_total_kib==6ULL*1024U*1024U&&
		information.model.system.memory_free_kib==2ULL*1024U*1024U&&
		information.model.system.memory_available_kib==3ULL*1024U*1024U&&
		strstr(menu.rows[2].text,"AuxiliaryOS")&&strstr(menu.rows[8].text,"Memory"),
		"published settings system page shows exact memory values and resources");
	settings_live_information_show_input(&information);
	check(menu.count==4U&&settings_live_information_observe(&information,&event)==1&&
		information.model.input_source_count==1U&&menu.count==5U&&
		strstr(menu.rows[3].text,"Mouse"),
		"published settings input page grows when a new directed source appears");
	settings_live_information_destroy(&information);
	settings_row_menu_destroy(&menu);
	check(!information.model.input_sources&&!menu.rows,
		"published settings information releases model and menu storage");
}

static void test_posix_memory_backend(void){
	settings_system_info info;
	memset(&info,0,sizeof(info));
	check(settings_posix_backend.system(NULL,&info)==0&&
		info.memory_total_kib==6ULL*1024U*1024U&&
		info.memory_free_kib==2ULL*1024U*1024U&&
		info.memory_available_kib==3ULL*1024U*1024U,
		"POSIX Settings backend reads exact memory values from IPCBUS");
}

static void test_model(void){
	settings_model model;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_EVENT_HAS_SOURCE,
		.type=WINDOW_EVENT_POINTER_MOTION,
		.input={
			.timestamp_ms=12,
			.sequence=3,
			.source_kind=WINDOW_INPUT_SOURCE_MOUSE,
			.source_bustype=3,
			.source_vendor=0x1234,
			.source_product=0x5678,
			.source_version=1,
		},
	};
	check(settings_model_init(
		&model,&mock_backend,NULL,SETTINGS_THEME_DARK,GUI_THEME_DESKTOP
	)==0,"settings model initializes");
	check(settings_model_set_theme(&model,SETTINGS_THEME_LIGHT)==1&&
		model.theme.background.red>200,"light theme updates session appearance");
	check(settings_model_set_density(&model,GUI_THEME_TOUCH)==1&&
		model.theme.control_height==44,"touch density updates control metrics");
	check(settings_model_refresh(&model,SETTINGS_PAGE_NETWORK)==0&&
		model.network_valid&&model.network.count==1&&network_calls==1,
		"network refresh uses the read-only backend");
	check(settings_model_refresh(&model,SETTINGS_PAGE_SYSTEM)==0&&
		model.system_valid&&model.system.cpu_count==4&&system_calls==1,
		"system refresh uses the read-only backend");
	check(settings_model_observe_input(&model,&event)==1&&
		model.input_source_count==1&&model.input_sources[0].events==1,
		"directed input source is recorded");
	event.input.sequence=4,event.input.timestamp_ms=18;
	check(settings_model_observe_input(&model,&event)==1&&
		model.input_source_count==1&&model.input_sources[0].events==2,
		"repeated source updates instead of duplicating");
	for(unsigned index=0;index<64U;index++){
		event.input.source_product=(uint16_t)(index+1U);
		check(settings_model_observe_input(&model,&event)==1,
			"settings model accepts another directed input source");
	}
	check(model.input_source_count==65U&&
		model.input_source_capacity>=model.input_source_count,
		"settings model grows beyond the former sixteen-source limit");
	event.version=WINDOW_ABI_VERSION+1;
	errno=0;
	check(settings_model_observe_input(&model,&event)<0&&errno==EINVAL,
		"foreign window ABI versions are rejected");
	settings_model_destroy(&model);
	check(!model.input_sources&&!model.input_source_count&&!model.network.interfaces,
		"settings model destruction releases dynamic source and network storage");
}

static bool wait_vibration_scan(void){
	for(unsigned waited=0;waited<2000U;waited++){
		if(!settings_vibration_scanning())return true;
		usleep(1000);
	}
	return !settings_vibration_scanning();
}

static int refresh_vibration_wait(void){
	if(settings_vibration_refresh()<0)return -1;
	if(!wait_vibration_scan()){
		errno=ETIMEDOUT;
		return -1;
	}
	return 0;
}

/* The vibration service can wake the window before that time is up. */
static bool settle_window(aux_lv_window*window){
	uint64_t now=settings_vibration_now_ms(),end=now+MOCK_SETTLE_MS;
	do if(aux_lv_window_poll(window,(int)(end-now))<0)return false;
	while((now=settings_vibration_now_ms())<end);
	return true;
}

/* Activates the button a screen reader knows by name, then lets the page it opens come up. */
static bool press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	if(aux_lv_window_dispatch_input(window)<0||
	   !settle_window(window))return false;
	if(!strcmp(name,"Retry")){
		if(!wait_vibration_scan())return false;
		aux_lv_tick(400);
		aux_lv_timer_handler();
		if(!settle_window(window))return false;
	}
	return true;
}

static bool press_no_wait(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0;
}

static bool press_prefix(aux_lv_window*window,const char*prefix){
	size_t length=strlen(prefix);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		if(node->role!=WINDOW_ACCESSIBILITY_ROLE_BUTTON||node->name_length<length||
			memcmp(window_mock.accessibility_text+node->name_offset,prefix,length))continue;
		window_fake_accessibility_action(&window_mock,node->id,
			WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		if(aux_lv_window_dispatch_input(window)<0||
		   !settle_window(window))return false;
		if(!strncmp(prefix,"Vibration test",strlen("Vibration test"))){
			if(!wait_vibration_scan())return false;
			aux_lv_tick(400);
			aux_lv_timer_handler();
			if(!settle_window(window))return false;
		}
		return true;
	}
	return false;
}

/* Dispatch an accessibility action without allowing the deferred page draw to run. */
static bool press_prefix_pending(aux_lv_window*window,const char*prefix){
	size_t length=strlen(prefix);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		if(node->role!=WINDOW_ACCESSIBILITY_ROLE_BUTTON||node->name_length<length||
			memcmp(window_mock.accessibility_text+node->name_offset,prefix,length))continue;
		window_fake_accessibility_action(&window_mock,node->id,
			WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		return aux_lv_window_dispatch_input(window)==0;
	}
	return false;
}

static bool accessible_contains(const char*needle){
	size_t length=strlen(needle);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		const char*name=window_mock.accessibility_text+node->name_offset;
		for(size_t at=0;at+length<=node->name_length;at++)
			if(!memcmp(name+at,needle,length))return true;
	}
	return false;
}

static const char*accessibility_value(const struct window_accessibility_node*node){
	if(!node||!node->value_length)return "";
	return window_mock.accessibility_text+node->value_offset;
}

/* True when the published tree marks a control with this prefix as focused. */
static bool focused_contains(const char*prefix){
	size_t length=strlen(prefix);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		if(!(node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)||
			node->name_length<length||
			memcmp(window_mock.accessibility_text+node->name_offset,prefix,length))continue;
		return true;
	}
	return false;
}

/* True when a published label holds text. */
static bool label_contains(const char*text){
	size_t length=strlen(text);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		const char*name=window_mock.accessibility_text+node->name_offset;
		if(node->role!=WINDOW_ACCESSIBILITY_ROLE_LABEL||node->name_length<length)continue;
		for(size_t at=0;at+length<=node->name_length;at++)
			if(!memcmp(name+at,text,length))return true;
	}
	return false;
}

static int window_event_type(uint32_t type,uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	return settings_event(&event,NULL);
}

static lv_obj_t*find_password_textarea(lv_obj_t*obj){
	uint32_t count=lv_obj_get_child_count(obj);
	if(lv_obj_check_type(obj,&lv_textarea_class)&&lv_textarea_get_password_mode(obj))return obj;
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*found=find_password_textarea(lv_obj_get_child(obj,(int32_t)index));
		if(found)return found;
	}
	return NULL;
}

/* Every byte the hidden password buffer owns, including unused capacity. */
static bool password_storage_zero(lv_obj_t*obj){
	lv_textarea_t*ta=(lv_textarea_t*)obj;
	if(!ta||!ta->pwd_tmp||!ta->pwd_tmp_size)return false;
	for(size_t index=0;index<ta->pwd_tmp_size;index++)
		if(ta->pwd_tmp[index])return false;
	return true;
}

static bool password_tail_zero(lv_obj_t*obj){
	lv_textarea_t*ta=(lv_textarea_t*)obj;
	size_t used;
	if(!ta||!ta->pwd_tmp||!ta->pwd_tmp_size)return false;
	used=strlen(ta->pwd_tmp)+1U;
	for(size_t index=used;index<ta->pwd_tmp_size;index++)
		if(ta->pwd_tmp[index])return false;
	return true;
}

static bool key_press(aux_lv_window*window,uint16_t code){
	struct window_event events[2]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=0}},
	};
	window_fake_events(&window_mock,events,2);
	return aux_lv_window_dispatch_input(window)==0;
}

static bool focus_by_tab(aux_lv_window*window,const char*name){
	for(unsigned count=0;count<40U;count++){
		if(focused_contains(name))return true;
		if(!key_press(window,KEY_TAB)||!settle_window(window))return false;
	}
	return focused_contains(name);
}

static bool focus_by_dpad(aux_lv_window*window,const char*name){
	for(unsigned count=0;count<40U;count++){
		if(focused_contains(name))return true;
		if(!key_press(window,KEY_DOWN)||!settle_window(window))return false;
	}
	return focused_contains(name);
}

static lv_obj_t*find_button(lv_obj_t*obj,const char*text){
	uint32_t count=lv_obj_get_child_count(obj);
	if(lv_obj_check_type(obj,&lv_button_class)){
		lv_obj_t*label=aux_m3_button_label(obj);
		if(label&&!strcmp(lv_label_get_text(label),text))return obj;
	}
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*found=find_button(lv_obj_get_child(obj,(int32_t)index),text);
		if(found)return found;
	}
	return NULL;
}

static bool click_button(lv_obj_t*screen,const char*text){
	lv_obj_t*button=find_button(screen,text);
	if(!button)return false;
	lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	return true;
}

static bool escape_to_home(aux_lv_window*window){
	if(window_event_type(WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC)!=AUX_LV_APP_EVENT_NONE||
	   !settle_window(window)||!wait_vibration_scan())
		return false;
	aux_lv_tick(400);
	aux_lv_timer_handler();
	return aux_lv_window_poll(window,MOCK_SETTLE_MS)==0;
}

static uint64_t selftest_timeval_ns(const struct timeval*value){
	return (uint64_t)value->tv_sec*UINT64_C(1000000000)+
		(uint64_t)value->tv_usec*1000U;
}

static void test_vibration_idle_cpu(void){
	struct rusage before,after;
	uint64_t cpu_before,cpu_after,cpu_ns;
	uint64_t wake_before,wake_after;
	long context_switches;
	if(getrusage(RUSAGE_SELF,&before)<0){
		printf("VIBRATION_IDLE_GETRUSAGE_ERRNO=%d\n",errno);
		check(false,"read process CPU usage before the vibration idle check");
		return;
	}
	wake_before=settings_vibration_worker_wakeups();
	// one wait, so only what the service does itself is counted
	sleep(2);
	if(getrusage(RUSAGE_SELF,&after)<0){
		check(false,"read process CPU usage after the vibration idle check");
		return;
	}
	cpu_before=selftest_timeval_ns(&before.ru_utime)+
		selftest_timeval_ns(&before.ru_stime);
	cpu_after=selftest_timeval_ns(&after.ru_utime)+
		selftest_timeval_ns(&after.ru_stime);
	cpu_ns=cpu_after-cpu_before;
	context_switches=after.ru_nvcsw-before.ru_nvcsw;
	wake_after=settings_vibration_worker_wakeups();
	printf("VIBRATION_IDLE_CPU_NS=%llu VOLUNTARY_CS=%ld\n",
		(unsigned long long)cpu_ns,context_switches);
	printf("VIBRATION_IDLE_WORKER_WAKEUPS=%llu\n",
		(unsigned long long)(wake_after-wake_before));
	check(cpu_ns<UINT64_C(10000000),
		"an idle vibration page keeps service CPU below half a percent");
	check(context_switches<=10,
		"an idle vibration page avoids periodic worker wakeups");
	check(wake_after==wake_before,
		"an idle vibration page does not rescan without an inventory event");
}

/* The descriptor of the vibration service, waited for as the window loop waits for it. */
static bool vibration_told(int timeout_ms){
	struct pollfd ready={.fd=settings_vibration_fd(),.events=POLLIN};
	return poll(&ready,1,timeout_ms)==1&&ready.revents==POLLIN;
}

/* What the open page shows follows the service with no timer to go and look. */
static void test_vibration_events(aux_lv_window*window){
	uint32_t next=aux_lv_timer_next_ms();
	printf("VIBRATION_IDLE_NEXT_TIMER_MS=%u\n",(unsigned)next);
	check(next==LV_NO_TIMER_READY,"no timer runs on an idle vibration page");
	check(!vibration_told(0),"the vibration service is quiet while nothing changes");
	check(mock_vibration_remove()&&vibration_told(5000),
		"a device that goes makes the vibration descriptor ready");
	check(wait_vibration_scan()&&aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&
		accessible_contains("No input device publishes FF_RUMBLE over ipcbus."),
		"the open vibration page shows that the device is gone");
	check(!vibration_told(0),"drawing the page makes the vibration descriptor quiet again");
	check(mock_vibration_publish_all()&&vibration_told(5000),
		"a device that comes makes the vibration descriptor ready");
	check(wait_vibration_scan()&&aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&
		accessible_contains("Device is ready. Retry to open it."),
		"the open vibration page shows the device that came");
	check(!vibration_told(0)&&aux_lv_timer_next_ms()==LV_NO_TIMER_READY,
		"the vibration page is idle again after the device came");
}

static void test_vibration_idle_page(aux_lv_window*window){
	if(!mock_vibration_publish_all()){
		check(false,"the mock haptics provider republishes for the idle CPU check");
		return;
	}
	if(!press_prefix(window,"Vibration test")||
	   !settings_vibration_available()||!settings_vibration_active()){
		check(false,"the idle CPU check opens the vibration page");
		return;
	}
	test_vibration_idle_cpu();
	test_vibration_events(window);
	check(escape_to_home(window),"the idle vibration page returns home");
	/* The closed page watches no device; what a scan publishes still reaches home. */
	check(!accessible_contains("Unavailable")&&mock_vibration_remove()&&
		refresh_vibration_wait()==0&&aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&
		accessible_contains("Unavailable"),"the home page is told that the device is gone");
	check(mock_vibration_publish_all()&&refresh_vibration_wait()==0&&
		aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&!accessible_contains("Unavailable"),
		"the home page is told that the device came back");
	{
		uint64_t before=settings_vibration_worker_wakeups();
		for(unsigned sample=0;sample<100U;sample++){
			usleep(20000U);
		}
		uint64_t after=settings_vibration_worker_wakeups();
		printf("VIBRATION_HOME_WORKER_WAKEUPS=%llu\n",
			(unsigned long long)(after-before));
		check(after==before,
			"a hidden vibration page does not wake its inventory worker");
	}
}

static void test_vibration_failed_scan(void){
	bool previous;
	unsigned retries=0;
	settings_vibration_suspend();
	for(unsigned waited=0;waited<2000U&&
	    (settings_vibration_active()||settings_vibration_scanning());waited++)
		usleep(1000U);
	check(mock_vibration_fail_list(),
		"the mock Effects provider fails the discovery read");
	if(settings_vibration_activate()<0){
		check(false,"schedule the failed ListPage open scan");
		return;
	}
	for(unsigned waited=0;settings_vibration_scanning()&&waited<2000U;waited++){
		usleep(1000U);
	}
	check(!settings_vibration_available(),
		"the failed discovery leaves the provider unavailable");
	check(settings_vibration_probe_error()!=0,
		"the failed ListPage records a provider error");
	previous=settings_vibration_scanning();
	for(unsigned elapsed=1;elapsed<=2000U;elapsed++){
		bool scanning;
		if(elapsed%400U==0U)(void)settings_vibration_poll();
		scanning=settings_vibration_scanning();
		if(scanning&&!previous)retries++;
		previous=scanning;
		usleep(1000U);
	}
	for(unsigned waited=0;settings_vibration_scanning()&&waited<2000U;waited++){
		usleep(1000U);
	}
	printf("VIBRATION_SCAN_RETRIES=%u\n",retries);
	check(retries==0,"a failed ListPage scan waits for hotplug instead of retrying");
	mock_owner_stop();
	check(mock_owner_start(),"restart the provider after a failed ListPage");
	check(mock_vibration_publish_all(),"the input provider publishes a hotplug change");
	for(unsigned waited=0;waited<2000U&&!settings_vibration_available();waited++){
		(void)settings_vibration_poll();
		usleep(1000U);
	}
	for(unsigned waited=0;settings_vibration_scanning()&&waited<2000U;waited++){
		usleep(1000U);
	}
	check(settings_vibration_available()&&settings_vibration_probe_error()==0,
		"a hotplug event retries the failed device scan");
	settings_vibration_suspend();
}

static bool escape_no_wait(void){
	return window_event_type(WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC)==AUX_LV_APP_EVENT_NONE;
}

static const char*const pin_key_names[]={
	"p_0","p_1","p_2","p_3","p_4","p_5","p_6","p_7","p_8","p_9","p_backspace","pin_submit",
};
#define PIN_KEY_COUNT (sizeof(pin_key_names)/sizeof(*pin_key_names))
static lv_obj_t*pin_key_widgets[PIN_KEY_COUNT];
static unsigned pin_key_clicks;

static lv_obj_t*find_pin_key(void*opaque,const char*name){
	(void)opaque;
	for(size_t i=0;i<PIN_KEY_COUNT;i++)
		if(!strcmp(pin_key_names[i],name))return pin_key_widgets[i];
	return NULL;
}

static void pin_key_clicked(lv_event_t*event){
	if(lv_event_get_user_data(event))pin_key_clicks++;
}

static void test_pin_keys(lv_obj_t*screen){
	lv_obj_t*page=lv_obj_create(screen);
	for(size_t i=0;i<PIN_KEY_COUNT;i++)pin_key_widgets[i]=lv_button_create(page);
	lv_obj_t*submit=pin_key_widgets[PIN_KEY_COUNT-1U];
	pin_key_widgets[PIN_KEY_COUNT-1U]=NULL;
	errno=0;
	check(settings_pin_keys_wire(find_pin_key,NULL,pin_key_clicked)<0&&errno==ENOENT,
		"a PIN page lacking a key is refused");
	(void)lv_obj_send_event(pin_key_widgets[0],LV_EVENT_CLICKED,NULL);
	check(!pin_key_clicks,"a refused PIN page answers no key");
	pin_key_widgets[PIN_KEY_COUNT-1U]=submit;
	check(!settings_pin_keys_wire(find_pin_key,NULL,pin_key_clicked)&&
		!settings_pin_keys_wire(find_pin_key,NULL,pin_key_clicked),
		"a complete PIN page is wired again without complaint");
	(void)lv_obj_send_event(pin_key_widgets[0],LV_EVENT_CLICKED,NULL);
	check(pin_key_clicks==1,"a wired PIN key answers once per click");
	lv_obj_delete(page);
}

/* The state the window is told, as its client has it by then. */
static void window_activity(aux_lv_window*window,enum window_activity_state state){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACTIVITY,.activity={.state=state},
	};
	aux_lv_window_client(window)->activity=state;
	(void)settings_event(&event,NULL);
}

/* A cover that takes no focus pauses the window, which stays visible and focused. */
static void test_vibration_covered(aux_lv_window*window){
	window_activity(window,WINDOW_ACTIVITY_RESUMED);
	check(wait_vibration_scan()&&settings_vibration_active(),
		"a resumed vibration page has its session");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press_no_wait(window,"Pattern test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1,"the page to cover starts one pattern pulse");
	window_activity(window,WINDOW_ACTIVITY_PAUSED);
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_RESET,0);
	check(window_mock.info.focused&&(window_mock.info.flags&WINDOW_CREATE_VISIBLE)&&
		wait_vibration_scan()&&!settings_vibration_active()&&
		vibration_mock->stops==1&&vibration_mock->erases==1&&!vibration_mock->opens,
		"a covered page that keeps the focus stops its effect and stays closed");
	window_activity(window,WINDOW_ACTIVITY_RESUMED);
	/* The stop is a PlayEffect too. */
	check(wait_vibration_scan()&&settings_vibration_active()&&
		vibration_mock->opens==1&&vibration_mock->uploads==1&&
		vibration_mock->stops==1&&vibration_mock->plays==2,
		"the uncovered page opens a session again without resuming the pattern");
	aux_lv_window_client(window)->activity=0;
}

/* The app host hands on what its window reads; the other tests hand it to the page themselves. */
static bool window_delivers;

static void window_observed(void*opaque,aux_lv_window*window,const struct window_event*event){
	(void)opaque,(void)window;
	if(window_delivers)(void)settings_event(event,NULL);
}

static int accept_activity(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	(void)fake,(void)args,(void)answer;
	return strcmp(method,"AcknowledgeActivity")?WINDOW_FAKE_UNHANDLED:0;
}

/* One step of the lifecycle through the window's own queue and acknowledgement. */
static bool deliver_activity(aux_lv_window*window,enum window_activity_state state){
	gui_window_client*client=aux_lv_window_client(window);
	uint64_t revision=client->activity_revision+1;
	window_fake_events(&window_mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACTIVITY,.window_id=client->activity_window,
		.activity={.client=client->id,.revision=revision,.state=state},
	},1);
	return aux_lv_window_poll(window,0)==0&&client->activity==state&&
		client->activity_revision==revision&&!client->activity_pending;
}

static bool deliver_focus(aux_lv_window*window,bool focused){
	window_mock.info.focused=focused;
	window_fake_events(&window_mock,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=focused?WINDOW_EVENT_KEYBOARD_FOCUS_IN:WINDOW_EVENT_KEYBOARD_FOCUS_OUT,
	},1);
	return aux_lv_window_poll(window,0)==0;
}

/* A rebuild of the page is a timer until it is drawn. */
static unsigned timers_waiting(void){
	unsigned count=0;
	for(lv_timer_t*timer=lv_timer_get_next(NULL);timer;timer=lv_timer_get_next(timer))count++;
	return count;
}

static void window_lifecycle_begin(aux_lv_window*window){
	gui_window_client*client=aux_lv_window_client(window);
	client->activity=WINDOW_ACTIVITY_RESUMED;
	client->activity_revision=1;
	window_mock.hook=accept_activity;
	window_delivers=true;
}

static void count_delete(lv_event_t*event){
	++*(unsigned*)lv_event_get_user_data(event);
}

/* Counts the page's rebuilds from here on: each one deletes what the page is made of. */
static bool count_rebuild(aux_lv_window*window,unsigned*rebuilds){
	lv_obj_t*page=lv_obj_get_child(aux_lv_window_screen(window),0);
	return page&&lv_obj_add_event_cb(page,count_delete,LV_EVENT_DELETE,rebuilds);
}

/* The pause queues a redraw, and the stop comes before it is drawn. */
static bool redraws_wait_for_sight(aux_lv_window*window){
	unsigned rebuilds=0,later=0;
	if(!wait_vibration_scan())return false;
	aux_lv_tick(400);
	aux_lv_timer_handler();
	if(!count_rebuild(window,&rebuilds)||!deliver_activity(window,WINDOW_ACTIVITY_PAUSED)||
		rebuilds||!deliver_activity(window,WINDOW_ACTIVITY_STOPPED)||!wait_vibration_scan())return false;
	for(unsigned turn=0;turn<3U;turn++){
		aux_lv_tick(400);
		aux_lv_timer_handler();
	}
	if(rebuilds||!deliver_activity(window,WINDOW_ACTIVITY_STARTED))return false;
	aux_lv_tick(400);
	aux_lv_timer_handler();
	if(rebuilds!=1||!count_rebuild(window,&later))return false;
	aux_lv_tick(400);
	aux_lv_timer_handler();
	return !later&&deliver_activity(window,WINDOW_ACTIVITY_RESUMED)&&
		wait_vibration_scan()&&settings_vibration_active();
}

/* Out of sight and back, the focus lost before the stop, after it, or not at all. */
static void test_vibration_stopped(aux_lv_window*window){
	enum{KEPT,BEFORE,AFTER,CASES};
	window_fake_hook hook=window_mock.hook;
	gui_window_client*client=aux_lv_window_client(window);
	window_lifecycle_begin(window);
	for(unsigned focus=KEPT;focus<CASES;focus++){
		unsigned timers;
		check(wait_vibration_scan()&&settings_vibration_active(),
			"the page to stop has its session");
		memset(vibration_mock,0,sizeof(*vibration_mock));
		if(focus==BEFORE)check(deliver_focus(window,false),"the page loses the focus first");
		check(deliver_activity(window,WINDOW_ACTIVITY_PAUSED)&&
			wait_vibration_scan()&&!settings_vibration_active(),
			"a paused page has no session");
		/* Draw what the pause changed, so that only the stop could ask for more. */
		aux_lv_tick(400);
		aux_lv_timer_handler();
		timers=timers_waiting();
		check(deliver_activity(window,WINDOW_ACTIVITY_STOPPED)&&!client->mapping,
			"a stopped window gives its surface back");
		if(focus==AFTER)check(deliver_focus(window,false),"the stopped page loses the focus");
		check(aux_lv_window_poll(window,1)==0&&timers_waiting()==timers&&
			!settings_vibration_active()&&!vibration_mock->opens,
			"a stopped page neither redraws nor opens a session");
		check(deliver_activity(window,WINDOW_ACTIVITY_STARTED)&&client->mapping&&
			!settings_vibration_active()&&!vibration_mock->opens,
			"a started page shows again and waits to resume");
		window_mock.info.focused=true;
		check(deliver_activity(window,WINDOW_ACTIVITY_RESUMED)&&wait_vibration_scan()&&
			(focus==KEPT||deliver_focus(window,true))&&
			wait_vibration_scan()&&settings_vibration_active()&&vibration_mock->opens==1,
			"the resumed page opens one session");
	}
	check(redraws_wait_for_sight(window),
		"a redraw queued in sight waits out the time out of sight and then comes once");
	window_delivers=false;
	window_mock.hook=hook;
	client->activity=0,client->activity_revision=0;
}

/* The end of a window: its page lets go of the vibrator and draws no more. */
static void test_vibration_destroyed(aux_lv_window*window){
	window_fake_hook hook=window_mock.hook;
	unsigned timers;
	window_mock.info.focused=true;
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(wait_vibration_scan()&&settings_vibration_active(),
		"the page of the window to end has its session");
	window_lifecycle_begin(window);
	check(deliver_activity(window,WINDOW_ACTIVITY_PAUSED),"the window to end is paused");
	aux_lv_tick(400);
	aux_lv_timer_handler();
	timers=timers_waiting();
	check(deliver_activity(window,WINDOW_ACTIVITY_STOPPED)&&
		deliver_activity(window,WINDOW_ACTIVITY_DESTROYED)&&!aux_lv_window_alive(window)&&
		wait_vibration_scan()&&!settings_vibration_active()&&timers_waiting()==timers,
		"an ended page has no session and draws no more");
	window_delivers=false;
	window_mock.hook=hook;
}

/* The LVGL window over a mock backend and preference store: pages, choices and going back. */
static void test_window(void){
	struct aux_lv_window_create options={
		.width=MOCK_WIDTH,
		.height=MOCK_HEIGHT,
		.title="Settings",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
		.event_observer=window_observed,
	};
	static shell_prefs prefs;
	settings_ui_config config={
		.backend=&mock_backend,
		.preferences=&mock_preferences_ops,
		.preferences_opaque=&preferences_mock,
		.prefs=&prefs,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	shell_prefs_init(&prefs);
	prefs.theme=SHELL_PREFS_THEME_DARK;
	prefs.brightness=30;
	memset(&preferences_mock,0,sizeof(preferences_mock));
	memset(&services_mock_state,0,sizeof(services_mock_state));
	services_mock_state.bus=-1;
	mock_panel_level=200U;
	mock_panel_gets=mock_panel_sets=0;
	vibration_mock=mmap(NULL,sizeof(*vibration_mock),PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(vibration_mock==MAP_FAILED){
		vibration_mock=NULL;
		check(false,"the vibration mock shares its captures");
		return;
	}
	mock_fixture_reset(0);
	mock_services_open();
	{
		static const char path[]=SETTINGS_VIBRATION_ROOT "/fixture-fail";
		ipcbus_result result={.timeout_ms=1000};
		int read;
		mock_fixture_reset(1);
		check(mock_vibration_effects(services_mock_state.bus,path,FF_RUMBLE,
			"Fixture failure")==-ENOMEM,
			"a fixture set failure is reported instead of publishing");
		read=ipcbus_read_property(services_mock_state.bus,path,"Effects",&result);
		ipcbus_result_release(services_mock_state.bus,&result);
		check(read<0,"a failed fixture set publishes no partial Effects");
		mock_fixture_reset(2);
		check(mock_vibration_effects(services_mock_state.bus,path,FF_RUMBLE,
			"Fixture failure")==-ENOMEM,
			"a fixture append failure is reported instead of publishing");
		memset(&result,0,sizeof(result));
		result.timeout_ms=1000;
		read=ipcbus_read_property(services_mock_state.bus,path,"Effects",&result);
		ipcbus_result_release(services_mock_state.bus,&result);
		check(read<0,"a failed fixture append publishes no partial Effects");
		mock_fixture_reset(0);
	}
	service_owner.secret_error=ENOKEY;
	window_fake_init(&window_mock,MOCK_WIDTH,MOCK_HEIGHT);
	/* Keep this fixture desktop while exercising a short viewport. */
	window_mock.caps.width = 800U;
	window_mock.caps.form_factor = WINDOW_FORM_FACTOR_DESKTOP;
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	window_mock.hook=mock_panel_window;
	check(gui_window_output_set_transport(&window_fake_ops,&window_mock)==0,
		"the output brightness mock publishes its transport");
	check(settings_ui_init(&config)==0,"the settings pages initialize over a mock backend");
	check(settings_ui_prefs()->brightness==30&&mock_panel_gets>=1&&
		mock_panel_sets>=1&&mock_panel_level==60,
		"startup preserves the saved brightness and applies it to the output");
	test_posix_memory_backend();
	test_wifi_connect();
	test_wifi_tkip_capability();
	check(mock_owner_start(),"the live service owner starts for page refreshes");
	{
			settings_wifi*wifi=&settings_services_state()->wifi;
			memset(wifi->aps,0,sizeof(wifi->aps));
			wifi->count=2;
			wifi->results_valid=true;
			strcpy(wifi->aps[0].ssid,"Home network");
			wifi->aps[0].ssid_length=12;
			strcpy(wifi->aps[0].security,"psk");
			wifi->aps[0].bssid[0]=0x02,wifi->aps[0].bssid[5]=1;
			wifi->aps[0].frequency=2412;
			wifi->aps[0].signal_mbm=-4500;
			strcpy(wifi->aps[1].ssid,"WPA3 network");
			wifi->aps[1].ssid_length=12;
			strcpy(wifi->aps[1].security,"sae");
			wifi->aps[1].bssid[0]=0x02,wifi->aps[1].bssid[5]=2;
			wifi->aps[1].frequency=5180;
			wifi->aps[1].signal_mbm=-5000;
	}
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a settings window");
	if(!window){
		settings_ui_destroy();
		window_fake_fini(&window_mock);
		mock_owner_stop();
		if(vibration_mock)munmap(vibration_mock,sizeof(*vibration_mock));
		vibration_mock=NULL;
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	test_pin_keys(screen);
	settings_build(screen,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&window_mock.accessibility_sets==1&&
		window_fake_accessibility_find(
			&window_mock,"Theme Material 3 Dark",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		)&&
		window_fake_accessibility_find(&window_mock,"Wi-Fi",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		focused_contains("Wi-Fi")&&
		window_fake_accessibility_find(&window_mock,"Performance",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Network",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Logging",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"About",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(
			&window_mock,"Backlight 30%",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		)&&
		window_fake_accessibility_find(
			&window_mock,"Pointer 100%",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		),
		"the home page publishes its rows, each named by its headline and value");
	{
		lv_obj_t*home;
		lv_obj_t*restored;
		int32_t before;
		lv_obj_update_layout(screen);
		home=lv_obj_get_child(screen,1);
		check(home!=NULL,"the home page has a scrollable content object");
		if(!home){
			before=0;
		}else{
			lv_obj_scroll_to_y(home,INT32_MAX,LV_ANIM_OFF);
			before=lv_obj_get_scroll_y(home);
		}
		check(before>0,"the home page can be scrolled before opening a submenu");
		check(focus_by_tab(window,"About"),
			"the last visible home row can receive focus before navigation");
		check(press(window,"About"),
			"opening a submenu saves the home scroll position");
		check(settings_back_step(NULL)==AUX_LV_APP_BACK_HANDLED&&
			aux_lv_window_poll(window,MOCK_SETTLE_MS)==0,
			"back navigation completes after assigning focus");
		lv_obj_update_layout(screen);
		restored=lv_obj_get_child(screen,1);
		check(restored&&lv_obj_get_scroll_y(restored)>=before-8&&
			lv_obj_get_scroll_y(restored)<=before+8&&focused_contains("About"),
			"back restores home scroll and the previously focused row");
		check(key_press(window,KEY_UP)&&aux_lv_window_poll(window,MOCK_SETTLE_MS)==0,
			"moving focus after Back completes without a rebuild");
		lv_obj_update_layout(screen);
		check(restored&&lv_obj_get_scroll_y(restored)>=before-8&&
			lv_obj_get_scroll_y(restored)<=before+8&&focused_contains("System"),
			"moving focus after Back keeps the restored scroll position");
	}
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(!settings_vibration_available()&&settings_vibration_error()==ENODEV&&
		accessible_contains("Vibration test")&&accessible_contains("Unavailable"),
		"the home page marks vibration unavailable without an FF_RUMBLE device");
	errno=0;
	check(settings_vibration_play_single()<0&&errno==ENODEV,
		"a test refuses to run without a vibration device");
	errno=0;
	check(settings_vibration_set_intensity(0)<0&&errno==EACCES&&
		settings_vibration_intensity()==SETTINGS_VIBRATION_INTENSITY_DEFAULT,
		"an unauthorized caller cannot change vibration intensity");
	check(press_prefix(window,"Vibration test")&&
		accessible_contains("No input device publishes FF_RUMBLE over ipcbus."),
		"the vibration page explains why it is unavailable");
	uint64_t wakeups_before=settings_vibration_worker_wakeups();
	check(mock_vibration_publish_all(),
		"the live input provider publishes on the open vibration page");
	for(unsigned wait=0;wait<10U&&!settings_vibration_available();wait++){
		aux_lv_tick(100);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
	}
	if(settings_vibration_available()){
		aux_lv_tick(400);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
	}
	printf("VIBRATION_INSERT_STATE available=%d active=%d scanning=%d error=%d probe=%d worker_wakeups=%llu\n",
		settings_vibration_available(),settings_vibration_active(),
		settings_vibration_scanning(),settings_vibration_error(),
		settings_vibration_probe_error(),
		(unsigned long long)(settings_vibration_worker_wakeups()-wakeups_before));
	printf("VIBRATION_INSERT_UI available_label=%d name_label=%d name=%s\n",
		accessible_contains("Available"),
		accessible_contains("Mock haptic"),
		settings_vibration_device_name());
	check(settings_vibration_available()&&!settings_vibration_active()&&
		settings_vibration_error()==0&&accessible_contains("Available")&&
		accessible_contains("Mock haptic"),
		"a device inserted into the open page becomes available without reopening");
	check(press(window,"Retry")&&settings_vibration_active()&&
		accessible_contains("Mock haptic"),
		"the explicit Retry opens a fresh foreground vibration session");
	check(escape_to_home(window),"the recovered vibration page goes back home");
	check(press(window,"Theme Material 3 Dark")&&
		window_fake_accessibility_find(&window_mock,"Material 3 Light",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(
			&window_mock,"Back",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		focused_contains("Back"),
		"a row opens its page of choices with Back focused");
	check(press(window,"Material 3 Light")&&settings_ui_prefs()->theme==SHELL_PREFS_THEME_LIGHT&&
		!strcmp(settings_ui_prefs()->theme_pack,"material3-light")&&
		preferences_mock.saves==1&&preferences_mock.notifications==1&&
		preferences_mock.saved.theme==SHELL_PREFS_THEME_LIGHT&&
		!strcmp(preferences_mock.saved.theme_pack,"material3-light"),
		"a choice is saved and announced");
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(escape_to_home(window)&&
		window_fake_accessibility_find(
			&window_mock,"Theme Material 3 Light",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		),
		"escape goes back home, where the row shows the new choice");
	check(press(window,"Backlight 30%")&&label_contains("30%"),
		"the backlight page shows the stored brightness");
	check(press(window,"Remove")&&settings_ui_prefs()->brightness==25&&
		mock_panel_level==50&&mock_panel_sets>=2,
		"the backlight page steps the brightness down");
	check(preferences_mock.saved.brightness==25&&label_contains("25%"),
		"the backlight page saves and redraws the stepped brightness");
	check(press(window,"Add")&&settings_ui_prefs()->brightness==30&&
		mock_panel_level==60&&mock_panel_sets>=3,
		"the backlight page steps the brightness up");
	check(escape_to_home(window),"the backlight page returns home");
	check(press(window,"Pointer 100%")&&label_contains("100%"),
		"the pointer page shows the stored speed");
	check(press(window,"Add")&&settings_ui_prefs()->pointer_speed==110,
		"the pointer page steps the speed up");
	check(preferences_mock.saved.pointer_speed==110&&label_contains("110%"),
		"the pointer page saves and redraws the stepped speed");
	check(escape_to_home(window)&&window_fake_accessibility_find(
			&window_mock,"Pointer 110%",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		),
		"the pointer page returns home with its value");
	check(press(window,"Language English")&&
		window_fake_accessibility_find(
			&window_mock,"繁體中文",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		),
		"the language page offers every locale");
	check(press(window,"繁體中文")&&settings_ui_prefs()->language[0]&&
		!strcmp(settings_ui_prefs()->language,"zh-TW")&&
		!strcmp(preferences_mock.saved.language,"zh-TW"),
		"the language page switches to Traditional Chinese and saves it");
	check(press(window,"English")&&!strcmp(settings_ui_prefs()->language,"en"),
		"the language page switches back to English and saves it");
	check(escape_to_home(window),"the language page returns home");
	check(press(window,"Network")&&label_contains("10.0.2.15")&&label_contains("eth0"),
		"the network page shows what the backend reports");
	check(escape_to_home(window),"the network page goes back home");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press_prefix(window,"Vibration test")&&accessible_contains("Mock haptic")&&
		accessible_contains("Single test")&&accessible_contains("Pattern test")&&
		accessible_contains("Medium")&&settings_vibration_available()&&
		settings_vibration_active()&&settings_vibration_error()==0,
		"the vibration page discovers the FF_RUMBLE input device over ipcbus");
	check(vibration_mock&&vibration_mock->opens==1&&
		vibration_mock->opens_first==1&&vibration_mock->opened==1,
		"the vibration page opens the supported input session once");
	check(focus_by_dpad(window,"High"),
		"TV D-pad focus reaches the vibration intensity choices");
	check(settings_vibration_set_intensity(0)<0&&errno==EINVAL&&
		settings_vibration_set_intensity(101)<0&&errno==EINVAL&&
		settings_vibration_set_intensity(UINT_MAX)<0&&errno==EINVAL&&
		settings_vibration_intensity()==SETTINGS_VIBRATION_INTENSITY_DEFAULT,
		"an authorized setter still rejects zero, 101 and UINT_MAX without changing the value");
	check(press(window,"Low")&&settings_vibration_intensity()==30U,
		"the vibration page selects the 30 percent intensity");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press(window,"Single test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1&&vibration_mock->strong==19660&&
		vibration_mock->weak==19660,
		"a 30 percent test uses a scaled FF_RUMBLE magnitude");
	check(press(window,"Medium")&&settings_vibration_intensity()==60U,
		"the vibration page selects the 60 percent intensity");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press(window,"Single test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1&&vibration_mock->strong==39321&&
		vibration_mock->weak==39321,
		"a 60 percent test uses a scaled FF_RUMBLE magnitude");
	check(press(window,"High")&&settings_vibration_intensity()==100U,
		"the vibration page selects the requested intensity");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press(window,"Single test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1&&vibration_mock->type==FF_RUMBLE&&
		vibration_mock->direction==0&&vibration_mock->length==180&&
		vibration_mock->delay==0&&vibration_mock->strong==UINT16_MAX&&
		vibration_mock->weak==UINT16_MAX&&vibration_mock->count==1,
		"a single test sends a bounded full-strength FF_RUMBLE playback");
	vibration_mock->upload_error=EIO;
	check(press(window,"Single test")&&accessible_contains("Vibration failed")&&
		accessible_contains("I/O error")&&!settings_vibration_active()&&
		settings_vibration_available(),
		"an upload failure is localized, stops the session and is reported");
	vibration_mock->upload_error=0;
	check(escape_to_home(window)&&press_prefix(window,"Vibration test")&&
		settings_vibration_active(),"the vibration page reopens after an upload failure");
	vibration_mock->play_error=EPERM;
	check(press(window,"Single test")&&accessible_contains("Vibration failed")&&
		accessible_contains("Permission denied")&&!settings_vibration_active()&&
		settings_vibration_available(),
		"a playback permission failure is localized and cleans up");
	vibration_mock->play_error=0;
	check(escape_to_home(window)&&press_prefix(window,"Vibration test")&&
		settings_vibration_active()&&!accessible_contains("Vibration failed"),
		"a successful reopen clears the previous localized error");
	check(press(window,"High")&&settings_vibration_intensity()==100U,
		"the reopened page restores the selected intensity");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(settings_vibration_play_pattern(1000)==1&&vibration_mock->uploads==1&&
		vibration_mock->plays==1&&vibration_mock->length==120&&
		vibration_mock->strong==UINT16_MAX,
		"a pattern starts with its first full-strength pulse");
	check(settings_vibration_tick(1000)==1&&vibration_mock->uploads==1,
		"a pattern stays scheduled during the gap after its first pulse");
	check(settings_vibration_tick(1500)==1&&vibration_mock->uploads==2&&
		vibration_mock->length==60&&vibration_mock->strong==36044,
		"a pattern sends its shorter scaled second pulse");
	check(settings_vibration_tick(2500)==0&&vibration_mock->uploads==3&&
		vibration_mock->length==120&&vibration_mock->strong==UINT16_MAX,
		"a pattern sends its final pulse and clears the timer schedule");
	check(settings_vibration_tick(4000)==0&&vibration_mock->uploads==3,
		"a completed pattern sends no further pulse");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	vibration_mock->play_error=EIO;
	errno=0;
	check(settings_vibration_play_pattern(5000)<0&&errno==EIO&&
		settings_vibration_tick(6000)==0,
		"a failed pattern playback stops the sequence with its error");
	vibration_mock->play_error=0;
	check(escape_to_home(window)&&press_prefix(window,"Vibration test")&&
		settings_vibration_active(),"the vibration page reopens after a pattern failure");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	{
		bool clicked=press_no_wait(window,"Pattern test");
		check(clicked&&vibration_mock->uploads==1&&vibration_mock->plays==1,
			"a pattern button starts with one force-feedback pulse");
		check(escape_no_wait()&&wait_vibration_scan()&&
			vibration_mock->stops==1&&
			vibration_mock->erases==1&&vibration_mock->erase_before_stop==0&&
			!settings_vibration_active(),
			"leaving the page stops and erases the active effect");
	}
	aux_lv_tick(400);
	aux_lv_timer_handler();
	check(aux_lv_window_poll(window,MOCK_SETTLE_MS)==0,
		"the home page redraws before the vibration page reopens");
	check(press_prefix(window,"Vibration test")&&settings_vibration_active(),
		"the vibration page reopens for focus lifecycle checks");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press_no_wait(window,"Pattern test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1,"focus-out starts one active pattern pulse");
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_OUT,0);
		check(wait_vibration_scan()&&vibration_mock->stops==1&&
			vibration_mock->erases==1&&
		vibration_mock->erase_before_stop==0&&!settings_vibration_active(),
		"focus loss stops and erases the active effect");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(wait_vibration_scan(),"focus return finishes opening a fresh session");
	check(settings_vibration_active()&&vibration_mock->uploads==0&&
		vibration_mock->erases==0,
		"focus return opens a session without resuming the old pattern");
	window_mock.info.flags&=~WINDOW_CREATE_VISIBLE;
	aux_lv_tick(400);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
		check(wait_vibration_scan()&&!settings_vibration_active()&&
			vibration_mock->stops==0&&
		vibration_mock->erases==0,
		"a hidden page closes its fresh session without resuming playback");
	window_mock.info.flags|=WINDOW_CREATE_VISIBLE;
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(wait_vibration_scan()&&settings_vibration_active(),
		"showing the foreground page opens a fresh vibration session");
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(escape_to_home(window),"the vibration page returns home before Open tests");
	check(accessible_contains("Vibration test"),
		"the home page keeps the vibration action before watch and permission tests");
	vibration_mock->open_error_first=ENODEV;
	vibration_mock->open_error_second=ENODEV;
	check(press_prefix(window,"Vibration test")&&!settings_vibration_active()&&
		settings_vibration_available()&&settings_vibration_error()==ENODEV&&
		window_fake_accessibility_find(&window_mock,"Retry",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a candidate that refuses Open keeps a Retry action");
	check(refresh_vibration_wait()==0&&settings_vibration_available()&&
		settings_vibration_open_error()==ENODEV&&
		settings_vibration_error()==ENODEV,
		"a passive scan does not erase an Open failure");
	vibration_mock->open_error_first=0;
	vibration_mock->open_error_second=0;
	check(press(window,"Retry")&&settings_vibration_active(),
		"Retry opens a candidate after Open ENODEV");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	window_mock.info.focused=false;
	check(press_no_wait(window,"Pattern test")&&vibration_mock->uploads==0,
		"a visible page with live Info focus false refuses playback");
	window_mock.info.focused=true;
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(wait_vibration_scan()&&settings_vibration_active(),
		"focus return restarts a fresh session");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press_no_wait(window,"Single test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1&&settings_vibration_active(),
		"a focused single test uploads and plays an effect");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	check(press_no_wait(window,"Pattern test")&&vibration_mock->uploads==1&&
		vibration_mock->plays==1,"reset begins with one pattern pulse");
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_RESET,0);
	check(wait_vibration_scan()&&settings_vibration_active()&&
		vibration_mock->stops==1&&
		vibration_mock->erases==1,
		"reset stops and erases the old effect before reopening");
	test_vibration_covered(window);
	test_vibration_stopped(window);
	check(mock_vibration_effects_mode(false),
		"the first candidate's Effects response becomes malformed");
	{
		int refresh=refresh_vibration_wait();
		check(refresh==0&&settings_vibration_available()&&
		settings_vibration_probe_error()==EBADMSG&&
		settings_vibration_error()==EBADMSG&&!settings_vibration_active(),
		"an active probe parse error is retained beside a later usable device");
	}
	check(mock_vibration_effects_mode(true),
		"the first candidate's Effects response becomes valid");
	check(refresh_vibration_wait()==0&&settings_vibration_available()&&
		settings_vibration_error()==0&&settings_vibration_probe_error()==0,
		"a successful refresh clears the old probe error");
	check(escape_to_home(window),"mixed probe errors are tested from home");
	check(mock_vibration_effects_mode(false),
		"the first candidate's Effects response becomes malformed again");
	vibration_mock->open_error_second=ENODEV;
	{
		bool opened=press_prefix(window,"Vibration test");
		check(opened&&!settings_vibration_active()&&
		settings_vibration_available()&&settings_vibration_probe_error()==EBADMSG&&
		settings_vibration_open_error()==ENODEV&&
		settings_vibration_error()==ENODEV&&accessible_contains("Device unavailable")&&
		window_fake_accessibility_find(&window_mock,"Retry",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"mixed probe and Open errors preserve both reasons");
	}
	check(refresh_vibration_wait()==0&&settings_vibration_probe_error()==EBADMSG&&
		settings_vibration_open_error()==ENODEV&&
		settings_vibration_error()==ENODEV,
		"a passive scan does not erase a probe failure or retained Open error");
	vibration_mock->open_error_second=0;
	check(mock_vibration_effects_mode(true),
		"the first candidate's Effects response becomes valid again");
	check(press(window,"Retry")&&settings_vibration_active(),
		"Retry opens after mixed probe and Open errors");
	vibration_mock->upload_error=EAGAIN;
	check(press_no_wait(window,"Single test")&&settings_vibration_active()&&
		settings_vibration_operation_error()==0&&
		!accessible_contains("Resource temporarily unavailable"),
		"an Upload EAGAIN keeps the session and stays out of page status");
	vibration_mock->upload_error=0;
	vibration_mock->play_error=EAGAIN;
	check(press_no_wait(window,"Pattern test")&&settings_vibration_active()&&
		settings_vibration_operation_error()==0&&
		!accessible_contains("Resource temporarily unavailable"),
		"a Play EAGAIN keeps the session and retries the scheduled pulse");
	vibration_mock->play_error=0;
	check(escape_to_home(window)&&press_prefix(window,"Vibration test")&&
		settings_vibration_active(),
		"the vibration session reopens after transient rate limiting");
	vibration_mock->play_error=ENODEV;
	check(press(window,"Single test")&&!settings_vibration_active()&&
		settings_vibration_available()&&settings_vibration_error()==ENODEV&&
		accessible_contains("Device unavailable")&&
		window_fake_accessibility_find(&window_mock,"Retry",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a Play ENODEV keeps a Retry action and drops the timer");
	check(refresh_vibration_wait()==0&&settings_vibration_available()&&
		settings_vibration_operation_error()==ENODEV&&
		settings_vibration_error()==ENODEV,
		"a passive scan does not erase a Play failure");
	vibration_mock->play_error=0;
	check(press(window,"Retry")&&settings_vibration_active(),
		"Retry opens after Play ENODEV");
	check(escape_to_home(window),"the error-injection tests return home");
	settings_vibration_destroy();
	settings_vibration_init();
	vibration_mock->open_error_first=EPERM;
	check(press_prefix(window,"Vibration test")&&settings_vibration_active()&&
		vibration_mock->opened==2&&accessible_contains("Mock haptic 2"),
		"an Open permission failure falls through to the next candidate");
	vibration_mock->open_error_first=0;
	check(escape_to_home(window),"the fallback vibration session leaves cleanly");
	vibration_mock->open_error_first=EPERM;
	vibration_mock->open_error_second=ENODEV;
	check(press_prefix(window,"Vibration test")&&!settings_vibration_active()&&
		settings_vibration_error()==EPERM&&accessible_contains("Permission denied")&&
		!accessible_contains("No input device publishes FF_RUMBLE"),
		"mixed Open errors keep the permission failure instead of no-device");
	check(escape_to_home(window),"the mixed-error page goes back home");
	vibration_mock->open_error_first=EACCES;
	vibration_mock->open_error_second=EACCES;
	check(press_prefix(window,"Vibration test")&&!settings_vibration_active()&&
		accessible_contains("Permission denied")&&accessible_contains("Unavailable"),
		"all candidates denied shows a localized permission failure");
	vibration_mock->open_error_first=0;
	vibration_mock->open_error_second=0;
	check(escape_to_home(window)&&press_prefix(window,"Vibration test")&&
		settings_vibration_active(),
		"the page reopens after all Open candidates were denied");
	check(mock_vibration_switch_second(),
		"the provider replaces the selected motor with another one");
	for(unsigned wait=0;wait<10U;wait++){
		aux_lv_tick(100);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
		if(settings_vibration_available()&&!settings_vibration_active()&&
		   !strcmp(settings_vibration_device_name(),"Mock haptic 2")&&
		   accessible_contains("Available")&&accessible_contains("Mock haptic 2"))break;
	}
	check(settings_vibration_available()&&!settings_vibration_active()&&
		!strcmp(settings_vibration_device_name(),"Mock haptic 2")&&
		accessible_contains("Available")&&accessible_contains("Mock haptic 2"),
		"removing the selected motor shows the remaining one without reopening");
	check(press(window,"Retry")&&settings_vibration_active()&&
		!strcmp(settings_vibration_device_name(),"Mock haptic 2"),
		"Retry reopens the remaining motor");
	memset(vibration_mock,0,sizeof(*vibration_mock));
	{
		bool clicked=press(window,"Single test");
		unsigned pulses=vibration_mock->uploads;
		check(clicked&&pulses,"removal starts from a completed single pulse");
		check(mock_vibration_remove(),"the mock input provider removes its objects");
		bool removed=false;
		for(unsigned wait=0;wait<20&&!removed;wait++){
			aux_lv_tick(100);
			aux_lv_timer_handler();
			(void)aux_lv_window_poll(window,MOCK_SETTLE_MS);
			removed=!settings_vibration_active()&&accessible_contains("Unavailable");
		}
		check(removed,
			"removing the input provider refreshes the open page without a click");
		aux_lv_tick(500);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
		check(vibration_mock->uploads==pulses,
			"a removed provider receives no later pulse");
	}
	check(escape_to_home(window)&&accessible_contains("Vibration test")&&
		accessible_contains("Unavailable"),
		"the home page also refreshes after the provider is removed");
	check(press(window,"Wi-Fi")&&accessible_contains("wlan0")&&
			accessible_contains("Home network")&&accessible_contains("WPA2")&&
			accessible_contains("Disconnect")&&accessible_contains("-45 dBm"),
			"the Wi-Fi page shows the interface and scan results");
	mock_publish_wifi("reconnecting",EKEYREJECTED);
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(accessible_contains("Connection error")&&accessible_contains("Key was rejected"),
		"an asynchronous rejected key reaches the open Wi-Fi page");
	mock_publish_wifi("idle",ETIMEDOUT);
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(accessible_contains("Connection timed out"),
		"a later connection timeout replaces the previous error");
	mock_publish_wifi("connected",0);
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(!accessible_contains("Connection error"),
		"a recovered connection clears the error row");
	mock_wifi_scanning=true;
	mock_publish_wifi("connected",0);
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(accessible_contains("Scanning...")&&accessible_contains("WPA3 network"),
		"earlier results stay listed while a scan runs");
	mock_wifi_scanning=false;
	strcpy(settings_services_state()->wifi.aps[1].security,"unsupported");
	mock_publish_wifi("connected",0);
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(press_prefix(window,"WPA3 network")&&
		accessible_contains("This network uses a security type that is not supported."),
		"an unsupported network says so in plain words");
	strcpy(settings_services_state()->wifi.aps[1].security,"sae");
	mock_publish_wifi("connected",0);
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(press_prefix(window,"WPA3 network")&&
		window_fake_accessibility_find(&window_mock,"1 to 255 bytes",
			WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD)&&escape_to_home(window),
		"a WPA3 network accepts the owner's password length");
	check(press_prefix(window,"Home network")&&
		window_fake_accessibility_find(&window_mock,"8 to 63 characters or 64 hex digits",
			WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD)&&
		window_fake_accessibility_find(&window_mock,"Connect",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a secured network opens the passphrase page");
	check((window_mock.info.flags&WINDOW_CREATE_SECURE_INPUT)!=0,"the passphrase page refuses injected input");
	{
		lv_obj_t*password=find_password_textarea(aux_lv_window_screen(window));
		lv_textarea_t*storage=(lv_textarea_t*)password;
		ipcbus_value*value;
		check(password!=NULL,"the passphrase page has a hidden password field");
		check(password&&lv_group_get_focused(lv_obj_get_group(password))==password,
			"the passphrase page opens with its field focused");
		lv_textarea_set_text(password,"secret123");
		lv_textarea_set_cursor_pos(password,3);
		check(storage->pwd_tmp_size>10U&&!strncmp(storage->pwd_tmp,"secret123",9U),
			"the password field stores the hidden passphrase");
		check(!strstr(lv_label_get_text(lv_obj_get_child(password,0)),"secret123"),
			"the password field label never holds the clear passphrase");
		lv_textarea_set_text(password,lv_textarea_get_text(password));
		check(!strcmp(lv_textarea_get_text(password),"secret123"),
			"setting a password field from its own hidden buffer keeps the passphrase");
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
		{
			const struct window_accessibility_node*field=window_fake_accessibility_find(
				&window_mock,"8 to 63 characters or 64 hex digits",
				WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD
			);
			check(field&&(field->state&WINDOW_ACCESSIBILITY_STATE_PROTECTED)&&
				field->value_length>0U&&!strstr(accessibility_value(field),"secret123")&&
				!strstr(window_mock.accessibility_text,"secret123"),
				"the accessibility tree publishes a protected, masked passphrase field");
			lv_textarea_set_password_bullet(password,"X");
			aux_lv_tick(250);
			aux_lv_timer_handler();
			aux_lv_window_poll(window,MOCK_SETTLE_MS);
			field=window_fake_accessibility_find(
				&window_mock,"8 to 63 characters or 64 hex digits",
				WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD
			);
			check(field&&strstr(accessibility_value(field),"*")&&
				!strstr(accessibility_value(field),"X"),
				"a password bullet chosen by the app never becomes the accessibility mask");
		}
		lv_textarea_delete_char(password);
		check(password_tail_zero(password),
			"deleting a password character scrubs the released bytes");
	lv_textarea_set_text(password,"tiny");
	check(!strcmp(lv_textarea_get_text(password),"tiny")&&password_tail_zero(password),
		"replacing a passphrase scrubs the old buffer");
	check(click_button(aux_lv_window_screen(window),"Connect")&&
		aux_lv_window_poll(window,MOCK_SETTLE_MS)==0,
		"an invalid passphrase rebuilds the passphrase page");
	password=find_password_textarea(aux_lv_window_screen(window));
	check(password!=NULL&&!strcmp(lv_textarea_get_text(password),"tiny"),
		"a page rebuild keeps the passphrase the user typed");
	if(password){
		lv_obj_t*focused=password;
		lv_group_focus_obj(password);
		for(unsigned count=0;count<6U&&!lv_obj_check_type(focused,&lv_keyboard_class);count++){
			(void)key_press(window,KEY_DOWN);
			focused=lv_group_get_focused(lv_obj_get_group(password));
		}
		check(lv_obj_check_type(focused,&lv_keyboard_class)&&key_press(window,KEY_RIGHT)&&
			key_press(window,KEY_ENTER)&&strlen(lv_textarea_get_text(password))==5U&&
			strchr(lv_textarea_get_text(password),'q'),
			"a remote types the passphrase on the page's own keyboard");
		lv_textarea_set_text(password,"tiny");
	}
	check(focus_by_tab(window,"Cancel"),
			"Tab gives the passphrase Cancel button focus");
		value=ipcbus_value_int(2);
		check(ipcbus_property_set(services_mock_state.log_level,value)==0,
			"an unrelated log property changes while the passphrase page is open");
		ipcbus_value_free(value);
		aux_lv_tick(600);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
		check(focused_contains("Cancel")&&accessible_contains("Passphrase"),
			"an unrelated service notification keeps passphrase focus");
		check(mock_connect_reply(EKEYREJECTED),
			"the mock owner is told to reject the next connection");
		lv_textarea_set_text(password,"password1");
		check(!strcmp(lv_textarea_get_text(password),"password1"),
			"the test passphrase is in the hidden field");
		check(click_button(aux_lv_window_screen(window),"Connect"),
			"the passphrase Connect button handles a click");
		check(password_storage_zero(password),
			"a failed Connect wipes the hidden passphrase");
		check(aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&
			accessible_contains("Key was rejected")&&accessible_contains("Passphrase"),
			"a failed Connect reports the error on the passphrase page");
		check(mock_connect_reply(0),
			"the mock owner is told to accept the next connection");
		password=find_password_textarea(aux_lv_window_screen(window));
		check(password!=NULL,"the passphrase page is ready after a failed Connect");
		lv_textarea_set_text(password,"password1");
		check(click_button(aux_lv_window_screen(window),"Connect")&&password_storage_zero(password),
			"a successful Connect wipes the hidden passphrase");
		check(aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&accessible_contains("wlan0")&&
			!accessible_contains("Connect failed"),
			"a successful Connect returns to the Wi-Fi page");
		check(press_prefix(window,"Home network"),
			"the secured network opens again for cancellation");
		password=find_password_textarea(aux_lv_window_screen(window));
		check(password&&lv_group_get_focused(lv_obj_get_group(password))==password,
			"the reopened passphrase page has its field focused");
		lv_textarea_set_text(password,"cancel-me");
		check(click_button(aux_lv_window_screen(window),"Cancel")&&password_storage_zero(password),
			"cancelling wipes the hidden passphrase");
		check(aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&accessible_contains("wlan0"),
			"cancelling returns to the Wi-Fi page");
		check(press_prefix_pending(window,"Home network")&&
			settings_back_step(NULL)==AUX_LV_APP_BACK_HANDLED&&
			aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&accessible_contains("wlan0"),
			"Back uses the active Wi-Fi password parent before its redraw runs");
		check(press_prefix(window,"Home network"),
			"the passphrase page opens again after the pending Back check");
	}
	check(escape_to_home(window)&&escape_to_home(window),
		"the passphrase page goes back through Wi-Fi to home");
	check(press(window,"Performance")&&accessible_contains("policy0")&&
		accessible_contains("performance"),
		"the performance page lists DVFS policies");
	check(press_prefix(window,"CPU policy policy0")&&accessible_contains("schedutil"),
		"a DVFS policy opens its governor choices");
	{
		ipcbus_value*value;
		check(focus_by_tab(window,"schedutil"),
			"Tab reaches the governor choices");
		value=ipcbus_value_int(3);
		check(ipcbus_property_set(services_mock_state.log_level,value)==0,
			"the log level changes while the governor page is open");
		ipcbus_value_free(value);
		aux_lv_tick(600);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
		check(focused_contains("schedutil"),
			"an unrelated log notification keeps governor focus");
		value=ipcbus_value_string("powersave");
		check(ipcbus_property_set(services_mock_state.governor,value)==0&&
			ipcbus_send_channel(services_mock_state.power_event,NULL)==0,
			"the governor changes while its page is open");
		ipcbus_value_free(value);
		aux_lv_tick(600);
		aux_lv_timer_handler();
		aux_lv_window_poll(window,MOCK_SETTLE_MS);
		check(accessible_contains("powersave")&&focused_contains("schedutil"),
			"a relevant update rebuilds the choices and keeps their focus");
	}
	check(escape_to_home(window)&&escape_to_home(window),
		"the governor page goes back through performance to home");
	check(press(window,"Logging")&&accessible_contains("System log level")&&
		accessible_contains("Warning"),
		"the logging page shows levels and capacity");
	check(press_prefix(window,"System log level")&&
		window_fake_accessibility_find(&window_mock,"Verbose",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the log level page offers every system level");
	check(escape_to_home(window),"the log level page goes back to logging");
	{
		ipcbus_value*value=ipcbus_value_int(7);
		int result=ipcbus_property_set(services_mock_state.log_level,value);
		ipcbus_value_free(value);
		check(result==0,"the mock log owner publishes a new level");
	}
	aux_lv_tick(600);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(accessible_contains("Debug"),
		"a log property change reaches the open page without leaving it");
	check(escape_to_home(window),"the logging page goes back home");
	check(press(window,"Boot entries")&&accessible_contains("Test entry")&&
		accessible_contains("Mock boot target"),
		"the boot page lists entries from the boot manager");
	services_mock_state.boot_rescan_error=ENOENT;
	check(press(window,"Rescan")&&accessible_contains(strerror(ENOENT))&&
		!accessible_contains("Device removed"),
		"the shared Settings status keeps strerror as its unknown-error fallback");
	services_mock_state.boot_rescan_error=0;
	check(escape_to_home(window),"the boot page goes back home");
	check(press(window,"Firmware")&&accessible_contains("Source")&&
		accessible_contains("baseline"),
		"the firmware page reads the SMBIOS table service");
	check(escape_to_home(window),"the firmware page goes back home");
	check(press(window,"Security")&&accessible_contains("Secret service")&&
		accessible_contains("Not configured")&&accessible_contains("Locked"),
		"the security page shows lock, PIN and secret service state");
	{
		static mock_owner_command command;
		memset(&command,0,sizeof(command));
		command.kind=MOCK_OWNER_SECRET,command.secret_migrating=true;
		check(mock_owner_send(&command),"the secret owner unlocks and starts migration");
	}
	aux_lv_tick(1100);
	aux_lv_timer_handler();
	aux_lv_window_poll(window,MOCK_SETTLE_MS);
	check(accessible_contains("Ready")&&accessible_contains("Secret migration pending"),
		"an unlocked secret store and migration reach the idle security page");
	check(escape_to_home(window),"the security page goes back home");
	check(press(window,"Storage")&&accessible_contains("Block device generation"),
		"the storage page shows the block device generation");
	check(escape_to_home(window),"the storage page goes back home");
	check(press(window,"Notifications")&&accessible_contains("chat / messages")&&
		accessible_contains("Importance: High")&&accessible_contains("Priority only"),
		"the notifications page shows DND modes and discovered channels");
	check(press_prefix(window,"chat / messages")&&accessible_contains("Low")&&
		accessible_contains("Allow during Do Not Disturb"),
		"a notification channel opens its importance and DND controls");
	check(press(window,"Low"),
		"a channel importance change is persisted by the service");
	check(escape_to_home(window)&&accessible_contains("Importance: Low"),
		"the notifications page shows the saved channel importance");
	check(press_prefix(window,"chat / messages")&&press(window,"Allow during Do Not Disturb")&&
		escape_to_home(window)&&accessible_contains("Bypass DND: Yes"),
		"a channel can be allowed through DND");
	check(press(window,"Priority only")&&accessible_contains("Do not disturb: Priority only"),
		"the DND priority mode is persisted by the service");
	check(escape_to_home(window),"the notifications page goes back home");
	{
		settings_gadget gadget={.bus=-1,.subscription=-1};
		settings_gadget_refresh(&gadget);
		bool managed=ipcbus_view_type(settings_gadget_property(&gadget,GADGET_LUNS))==IPCBUS_TYPE_ARRAY;
		settings_gadget_close(&gadget);
		check(press(window,"USB Gadget")&&accessible_contains("Composition")&&
			accessible_contains("Connection speed"),"USB Gadget shows the active link");
		check(accessible_contains("Choose image")==managed&&
			accessible_contains("Only an administrator")!=managed,
			"USB controls appear only for a caller that may list the images");
		check(!(window_mock.info.flags&WINDOW_CREATE_SECURE_INPUT),
			"a page with nothing to confirm keeps taking the injected Back key");
		check(escape_to_home(window),"USB Gadget goes back home");
	}
	test_vibration_idle_page(window);
	check(window_event_type(WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC)==AUX_LV_APP_EVENT_QUIT,
		"escape on the home page quits");
	check(press(window,"Wi-Fi")&&press_prefix(window,"Home network"),
		"the passphrase page opens before the window closes");
	{
		lv_obj_t*password=find_password_textarea(aux_lv_window_screen(window));
		check(password!=NULL,"the closing window has a password field");
		lv_textarea_set_text(password,"close-me");
		check(!strcmp(lv_textarea_get_text(password),"close-me"),
			"the closing window holds its passphrase before teardown");
		settings_ui_destroy();
		check(password_storage_zero(password),
			"app cleanup before window destruction wipes the hidden passphrase");
		aux_lv_window_destroy(window);
	}
	check(window_mock.closes==1,
		"app cleanup before window destruction leaves no textarea to destroy twice");
	window_fake_fini(&window_mock);
	mock_owner_stop();
	mock_services_close();
	(void)gui_window_output_set_transport(NULL,NULL);
	if(vibration_mock)munmap(vibration_mock,sizeof(*vibration_mock));
	vibration_mock=NULL;
}

static void test_backlight(void){
	const char*root="/tmp/settings-selftest-backlight";
	char path[512],text[32];
	int fd;
	mkdir("/tmp/settings-selftest-backlight",0755);
	mkdir("/tmp/settings-selftest-backlight/panel0",0755);
	snprintf(path,sizeof(path),"%s/panel0/max_brightness",root);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	if(fd>=0){write(fd,"200\n",4);close(fd);}
	snprintf(path,sizeof(path),"%s/panel0/brightness",root);
	fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	if(fd>=0){write(fd,"0\n",2);close(fd);}
	check(settings_backlight_apply(root,50)==0,"half brightness is written to the panel");
	snprintf(path,sizeof(path),"%s/panel0/brightness",root);
	fd=open(path,O_RDONLY|O_CLOEXEC);
	text[0]=0;
	if(fd>=0){
		ssize_t n=read(fd,text,sizeof(text)-1);
		if(n>0)text[n]=0;
		close(fd);
	}
	check(!strcmp(text,"100\n"),"the value is half of the 200-step maximum");
	check(settings_backlight_apply(root,100)==0,"full brightness applies");
	snprintf(path,sizeof(path),"%s/panel0/brightness",root);
	fd=open(path,O_RDONLY|O_CLOEXEC);
	text[0]=0;
	if(fd>=0){
		ssize_t n=read(fd,text,sizeof(text)-1);
		if(n>0)text[n]=0;
		close(fd);
	}
	check(!strcmp(text,"200\n"),"full brightness maps to the maximum");
	check(settings_backlight_apply("/nonexistent-path",50)<0&&errno==ENOENT,
		"a missing backlight directory reports the error");
	settings_backlight_label(80,text,sizeof(text));
	check(!strcmp(text,"80%"),"the home row shows the percentage");
	(void)snprintf(path,sizeof(path),"%s/panel0",root);
	rmdir(path);
	rmdir(root);
}

static void test_pref_steps(void){
	check(settings_preferences_step_brightness(80,true)==85,"brightness steps up by five");
	check(settings_preferences_step_brightness(100,true)==100,"brightness clamps at the maximum");
	check(settings_preferences_step_brightness(1,false)==1,"brightness clamps at the minimum");
	check(settings_preferences_step_pointer_speed(100,true)==110,"pointer speed steps up by ten");
	check(settings_preferences_step_pointer_speed(200,true)==200,"pointer speed clamps at the maximum");
	check(settings_preferences_step_pointer_speed(20,false)==20,"pointer speed clamps at the minimum");
}

static void test_vibration_layouts(void){
	static const unsigned widths[]={480,720,960};
	static const unsigned insets[]={32,40,48};
	static shell_prefs prefs;
	struct aux_lv_window_create options={
		.height=720,
		.title="Settings",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
		.event_observer=window_observed,
	};
	settings_ui_config config={
		.backend=&mock_backend,
		.preferences=&mock_preferences_ops,
		.preferences_opaque=&preferences_mock,
		.prefs=&prefs,
	};
	aux_lv_window*window=NULL;
	lv_obj_t*screen;
	bool fake_ready=false,ui_ready=false;
	vibration_mock=mmap(NULL,sizeof(*vibration_mock),PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(vibration_mock==MAP_FAILED){
		vibration_mock=NULL;
		check(false,"the vibration layout mock shares its captures");
		return;
	}
	memset(&preferences_mock,0,sizeof(preferences_mock));
	memset(&services_mock_state,0,sizeof(services_mock_state));
	services_mock_state.bus=-1;
	mock_fixture_reset(0);
	mock_services_open();
	service_owner.secret_error=ENOKEY;
	check(aux_lv_init()==0,"LVGL initializes for vibration layouts");
	check(mock_owner_start(),"the layout provider starts");
	check(mock_vibration_publish_all(),
		"the layout provider publishes its vibration candidates");
	for(size_t index=0;index<sizeof(widths)/sizeof(widths[0]);index++){
		const struct window_accessibility_node*low,*medium,*high,*pattern;
		shell_prefs_init(&prefs);
		prefs.dpi=160;
		prefs.theme=SHELL_PREFS_THEME_DARK;
		memset(&preferences_mock,0,sizeof(preferences_mock));
		window_fake_init(&window_mock,widths[index],720);
		window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
		fake_ready=true;
		if(settings_ui_init(&config)<0){
			check(false,"vibration layout settings initialize");
			goto next;
		}
		ui_ready=true;
		options.width=widths[index];
		window=aux_lv_window_create(&options);
		check(window!=NULL,"open a vibration layout window");
		if(!window)goto next;
		screen=aux_lv_window_screen(window);
		(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
		aux_lv_fonts_apply(lv_obj_get_display(screen));
		settings_build(screen,NULL);
		aux_lv_tick(33);
		aux_lv_timer_handler();
		check(aux_lv_window_present(window)==0,
			"the vibration layout window presents its home page");
			(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
		check(press_prefix(window,"Vibration test")&&settings_vibration_active(),
			"the layout window opens the vibration page");
		low=window_fake_accessibility_find(
			&window_mock,"Low",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
		medium=window_fake_accessibility_find(
			&window_mock,"Medium",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
		high=window_fake_accessibility_find(
			&window_mock,"High",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
		pattern=window_fake_accessibility_find(
			&window_mock,"Pattern test",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
		check(low&&medium&&high&&pattern,
			"the vibration layout publishes intensity and action controls");
		if(low&&medium&&high&&pattern){
			if(widths[index]<600U){
				check(pattern->y>low->y+(int64_t)low->height,
					"a compact window stacks intensity and tests vertically");
			}else{
				check(pattern->x>low->x+(int64_t)low->width,
					"a wide window places intensity and tests in two columns");
			}
			check(low->x>=insets[index]&&
				pattern->x+(int64_t)pattern->width<=
					(int64_t)widths[index]-insets[index],
				"vibration controls stay inside the overscan safe area");
		}
		check(focus_by_dpad(window,"High"),
			"D-pad focus reaches vibration controls in every width class");
		if(index+1U==sizeof(widths)/sizeof(widths[0])){
			unsigned pulses;
			bool clicked;
			memset(vibration_mock,0,sizeof(*vibration_mock));
			clicked=press(window,"Pattern test");
			pulses=vibration_mock->uploads;
			settings_ui_destroy();
			ui_ready=false;
			check(clicked&&pulses&&!settings_vibration_active()&&
				vibration_mock->erases>=1,
				"App cleanup erases an active pattern and releases its session");
		}else if(!index)test_vibration_destroyed(window);
next:
		if(ui_ready){
			settings_ui_destroy();
			ui_ready=false;
		}
		if(window){
			aux_lv_window_destroy(window);
			window=NULL;
		}
		if(fake_ready){
			window_fake_fini(&window_mock);
			fake_ready=false;
		}
	}
	mock_owner_stop();
	mock_services_close();
	munmap(vibration_mock,sizeof(*vibration_mock));
	vibration_mock=NULL;
}

static void test_vibration_candidates(void){
	vibration_mock=mmap(NULL,sizeof(*vibration_mock),PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(vibration_mock==MAP_FAILED){
		vibration_mock=NULL;
		check(false,"the candidate mock shares its captures");
		return;
	}
	memset(vibration_mock,0,sizeof(*vibration_mock));
	mock_fixture_reset(0);
	settings_vibration_destroy();
	check(mock_owner_start(),"the seventeen-candidate owner starts");
	check(mock_vibration_many(),"the owner publishes seventeen candidates");
	settings_vibration_init();
	check(refresh_vibration_wait()==0,
		"the candidate inventory scan completes before the open test");
	vibration_mock->open_delay_us=30000U;
	if(settings_vibration_activate()<0){
		check(false,"open the seventeenth candidate");
		goto out;
	}
	check(settings_vibration_scanning()&&vibration_mock->opens==0,
		"opening candidates returns while the background scan is pending");
	if(!wait_vibration_scan()){
		check(false,"the asynchronous candidate open completes");
		goto out;
	}
	vibration_mock->open_delay_us=0;
	check(settings_vibration_active()&&settings_vibration_available()&&
		settings_vibration_error()==0&&vibration_mock->opens==17U&&
		vibration_mock->opened==17&&
		!strcmp(settings_vibration_device_name(),"Many haptic 17"),
		"all seventeen candidates are attempted and the last usable one opens");
	settings_vibration_suspend();
	test_vibration_failed_scan();
out:
	settings_vibration_destroy();
	mock_owner_stop();
	munmap(vibration_mock,sizeof(*vibration_mock));
	vibration_mock=NULL;
}

static void test_datetime(void){
	char text[32];
	bool sorted=true,utc=false;
	int fd;
	ssize_t length;
	check(settings_datetime_zone_tz(480,text,sizeof(text))==0&&!strcmp(text,"<+08>-8"),
		"a zone east of UTC is west-negative in TZ");
	check(settings_datetime_zone_tz(-210,text,sizeof(text))==0&&!strcmp(text,"<-0330>+3:30"),
		"a half-hour zone keeps its minutes");
	check(settings_datetime_zone_tz(0,text,sizeof(text))==0&&!strcmp(text,"UTC0"),"UTC is named UTC");
	check(settings_datetime_zone_tz(25*60,text,sizeof(text))<0&&errno==EINVAL,"an offset past a day is rejected");
	settings_datetime_zone_label(345,text,sizeof(text));
	check(!strcmp(text,"UTC+05:45"),"the label shows hours and minutes");
	settings_datetime_zone_label(-600,text,sizeof(text));
	check(!strcmp(text,"UTC-10:00"),"the label shows a zone west of UTC");
	for(size_t index=0;index<settings_datetime_zone_count();index++){
		if(index&&settings_datetime_zone_at(index)<=settings_datetime_zone_at(index-1))sorted=false;
		if(!settings_datetime_zone_at(index))utc=true;
	}
	check(sorted&&utc,"the zones run west to east and include UTC");
	unlink("/tmp/settings-selftest-TZ");
	check(settings_datetime_set_zone("/tmp/settings-selftest-TZ",330)==0,"a zone is stored");
	fd=open("/tmp/settings-selftest-TZ",O_RDONLY|O_CLOEXEC);
	length=fd>=0?read(fd,text,sizeof(text)-1):-1;
	if(fd>=0)close(fd);
	if(length>=0)text[length]=0;
	check(length>0&&!strcmp(text,"<+0530>-5:30\n"),"the stored zone is one TZ line");
	unlink("/tmp/settings-selftest-TZ");
}

static volatile sig_atomic_t owner_stopping;

static void owner_signal(int signal_number){
	(void)signal_number;
	owner_stopping=1;
}

static int mock_owner_main(void){
	if(signal(SIGINT,owner_signal)==SIG_ERR||signal(SIGTERM,owner_signal)==SIG_ERR)
		return 1;
	mock_on_desktop=true;
	mock_services_open();
	mock_service_methods_open();
	service_owner.secret_error=ENOKEY;
	if(services_mock_state.bus<0||!mock_owner_start()){
		printf("settings mock owner: failed\n");
		return 1;
	}
	printf("settings mock owner: ready\n");
	fflush(stdout);
	while(!owner_stopping&&ipcbus_poll(services_mock_state.bus,250)>=0);
	mock_owner_stop();
	mock_services_close();
	return 0;
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"mock-owner"))return mock_owner_main();
	if(argc!=1&&!(argc==2&&!strcmp(argv[1],"--test")))return 2;
	test_datetime();
	test_preferences_wm_socket();
	test_dynamic_menu();
	test_dynamic_information_storage();
	test_wifi_security();
	test_smbios();
	test_smbios_service();
	test_notification_watch_reconnect();
	test_governor_iterator();
	test_locales();
	test_preferences_commit();
	test_idle_lock_preferences();
	test_pin_entry();
	test_cutout_entry();
	test_usb_images();
	test_model();
	test_live_information();
	test_window();
	test_backlight();
	test_pref_steps();
	test_vibration_layouts();
	test_vibration_candidates();
	if(failures){
		printf("settings selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("settings selftest: all checks passed\n");
	return 0;
}
