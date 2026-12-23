/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Behaviour of the XML settings' native library: what it scrubs, turns down and
 * keeps. The window, the output and the services it calls are stand-ins.
 */
#include<gui/file-chooser.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/window-client.h>
#include<gui/wm-client.h>
#include<script/script.h>
#include<backlight.h>
#include<bluetooth.h>
#include<preferences.h>
#include<services.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define FAKE_CALL_MAX 4U

static int failures;
static gui_window_client fake_client;
static settings_services fake_services;
static lv_obj_t*password_field,*passkey_field;
static uint64_t fake_generation;
static uint32_t fake_dpi;
static int backlight_applied,connect_error,bluetooth_error,reply_error,refresh_error;
static ipcbus_value*service_state;
static char ime_shown[64],ime_hidden[64];
static gui_file_chooser_done_fn chooser_done;
static bool chooser_writable;
static struct{char method[32];int64_t handle;bool accept;}calls[FAKE_CALL_MAX];
static size_t call_count;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static aux_lv_window*fake_window_for_display(void*display){
	(void)display;
	return (aux_lv_window*)&fake_client;
}

static gui_window_client*fake_window_client(aux_lv_window*window){
	(void)window;
	return &fake_client;
}

static int fake_secure_input(aux_lv_window*window,bool secure){
	(void)window;
	(void)secure;
	return 0;
}

static lv_obj_t*fake_text_field_input(lv_obj_t*field){return field;}

static int fake_output_caps(unsigned output,gui_window_caps*caps){
	*caps=(gui_window_caps){.output_index=output,.output_generation=fake_generation};
	return 0;
}

static int fake_output_dpi(unsigned output,uint32_t*dpi){
	(void)output;
	*dpi=fake_dpi;
	return 0;
}

static int fake_backlight_output(unsigned output,uint32_t percentage){
	(void)output;
	(void)percentage;
	backlight_applied++;
	return 0;
}

static int fake_wm_socket(unsigned output,const char*override_path,char*path,size_t size){
	(void)override_path;
	(void)snprintf(path,size,"/run/test-wm-%u",output);
	return 0;
}

static settings_services*fake_services_state(void){return &fake_services;}

static void fake_refresh_wifi(void){}

static int fake_connect_ap(const settings_wifi_ap*ap,const char*password){
	(void)ap;
	(void)password;
	if(!connect_error)return 0;
	errno=connect_error;
	return -1;
}

static int fake_bluetooth_refresh(settings_bluetooth*bt){
	if(refresh_error){
		errno=refresh_error;
		return -1;
	}
	if(service_state){
		ipcbus_value_free(bt->state);
		bt->state=script_tree_clone(service_state);
	}
	return 0;
}

static int fake_bluetooth_call(settings_bluetooth*bt,const char*adapter,const char*method,
	const ipcbus_value*args){
	(void)bt;
	(void)adapter;
	if(call_count<FAKE_CALL_MAX){
		bool accept=false;
		int64_t handle=0;
		(void)ipcbus_value_as_int(ipcbus_value_get(args,"Handle"),&handle);
		(void)ipcbus_value_as_bool(ipcbus_value_get(args,"Accept"),&accept);
		strlcpy(calls[call_count].method,method,sizeof(calls[call_count].method));
		calls[call_count].handle=handle;
		calls[call_count].accept=accept;
		call_count++;
	}
	int error=reply_error&&!strcmp(method,"UserConfirmReply")?reply_error:bluetooth_error;
	if(!error)return 0;
	errno=error;
	return -1;
}

static int fake_ime_show(const char*path,uint32_t window_id){
	(void)window_id;
	strlcpy(ime_shown,path,sizeof(ime_shown));
	return 0;
}

static int fake_ime_hide(const char*path,uint32_t window_id){
	(void)window_id;
	strlcpy(ime_hidden,path,sizeof(ime_hidden));
	return 0;
}

static gui_file_chooser_call*fake_chooser_request(int bus,
	const struct gui_file_chooser_options*options,gui_file_chooser_done_fn done,void*opaque){
	(void)bus;
	(void)opaque;
	chooser_writable=options->writable;
	chooser_done=done;
	return (gui_file_chooser_call*)&chooser_done;
}

#define aux_lv_window_for_display fake_window_for_display
#define aux_lv_window_client fake_window_client
#define aux_lv_window_set_secure_input fake_secure_input
#define aux_m3_text_field_input fake_text_field_input
#define gui_window_output_caps fake_output_caps
#define gui_window_output_dpi fake_output_dpi
#define settings_backlight_apply_output fake_backlight_output
#define settings_preferences_wm_socket fake_wm_socket
#define settings_services_state fake_services_state
#define settings_services_refresh_wifi fake_refresh_wifi
#define settings_services_wifi_connect_ap fake_connect_ap
#define settings_bluetooth_refresh fake_bluetooth_refresh
#define settings_bluetooth_call fake_bluetooth_call
#define gui_wm_client_ime_show fake_ime_show
#define gui_wm_client_ime_hide fake_ime_hide
#define gui_file_chooser_request fake_chooser_request

#include"../../../apps/settings/native.c"

static lv_obj_t*fake_screen(void*ctx){
	(void)ctx;
	return lv_screen_active();
}

static lv_obj_t*fake_find_widget(void*ctx,const char*name){
	(void)ctx;
	if(!strcmp(name,"password"))return password_field;
	if(!strcmp(name,"passkey"))return passkey_field;
	return NULL;
}

/* Work runs at once, so that its effect can be looked at. */
static int fake_submit_work(void*ctx,aux_app_native_work_fn work,void*opaque,const char*callback,
	uint64_t*id){
	char*result=NULL;
	size_t length=0;
	(void)ctx;
	(void)callback;
	*id=1;
	(void)work(opaque,&result,&length);
	return 0;
}

static const struct aux_app_native_host fake_host={
	.screen=fake_screen,
	.find_widget=fake_find_widget,
	.submit_work=fake_submit_work,
};

static void reset(struct settings_state*state,enum settings_view view){
	*state=(struct settings_state){
		.host=&fake_host,.view=view,.image_fd=-1,.window_id=WINDOW_UAPI_ID_AUTO,
		.bluetooth={.bus=-1},.usb={.bus=-1,.subscription=-1},.bluetooth_subscription=-1,
	};
	shell_prefs_init(&state->prefs);
	connect_error=bluetooth_error=reply_error=refresh_error=0;
	call_count=0;
	chooser_done=NULL;
}

static bool field_is(lv_obj_t*field,const char*text){
	return !strcmp(lv_textarea_get_text(field),text);
}

static void test_passphrase(struct settings_state*state){
	const char*next="";
	reset(state,VIEW_WIFI_PASSWORD);
	strlcpy(state->selected_ap.security,"psk",sizeof(state->selected_ap.security));
	strlcpy(state->selected_ap.ssid,"Home",sizeof(state->selected_ap.ssid));
	state->selected_ap.ssid_length=4;
	fake_services.wifi.aps[0]=state->selected_ap;
	fake_services.wifi.count=1;

	lv_textarea_set_text(password_field,"short");
	wifi_connect(state,&next);
	check(field_is(password_field,"short")&&state->status[0]&&!next[0],
		"a passphrase of the wrong form is kept to be corrected");
	hide_secrets(state);
	check(field_is(password_field,"")&&state->view==VIEW_OTHER&&!state->selected_ap.ssid_length,
		"hiding the window leaves the passphrase page and scrubs it");

	state->view=VIEW_WIFI_PASSWORD;
	state->selected_ap=fake_services.wifi.aps[0];
	connect_error=EACCES;
	lv_textarea_set_text(password_field,"long enough");
	wifi_connect(state,&next);
	check(field_is(password_field,"")&&state->status[0]&&!next[0],
		"a passphrase the service refuses is scrubbed");
}

static void test_passkey(struct settings_state*state){
	ipcbus_value*args=new_map();
	put_s(args,"adapter","hci0");
	put_i(args,"handle",7);
	put_i(args,"connection",1);
	reset(state,VIEW_BLUETOOTH);

	lv_textarea_set_text(passkey_field,"12");
	bluetooth_passkey(state,args);
	check(field_is(passkey_field,"12")&&!call_count,"an incomplete passkey is kept and not sent");

	bluetooth_error=EACCES;
	lv_textarea_set_text(passkey_field,"123456");
	bluetooth_passkey(state,args);
	check(field_is(passkey_field,"")&&call_count==1&&state->status[0],
		"a passkey the service refuses is scrubbed");

	lv_textarea_set_text(passkey_field,"12");
	bluetooth_passkey(state,NULL);
	check(field_is(passkey_field,""),"a request without its pairing scrubs the passkey");
	ipcbus_value_free(args);
}

static void add_device(ipcbus_value*devices,int64_t handle,const char*prompt){
	ipcbus_value*device=new_map();
	put_s(device,"Adapter","hci0");
	put_s(device,"Prompt",prompt);
	put_i(device,"Handle",handle);
	put_i(device,"Connection",1);
	append(devices,device);
}

/* The Bluetooth page with three devices, two of them waiting for an answer. */
static void pairing_page(struct settings_state*state){
	ipcbus_value*devices=new_array();
	reset(state,VIEW_BLUETOOTH);
	add_device(devices,1,"UserPasskeyRequest");
	add_device(devices,2,"");
	add_device(devices,3,"PasskeyNotify");
	service_state=new_map();
	set_field(service_state,"Devices",devices);
	state->bluetooth.state=script_tree_clone(service_state);
}

static void service_gone(void){
	ipcbus_value_free(service_state);
	service_state=NULL;
}

static void test_hide_pairing(struct settings_state*state){
	pairing_page(state);
	lv_textarea_set_text(passkey_field,"123");
	check(hide_secrets(state),"ending pairings is waited for");
	check(call_count==2&&!strcmp(calls[0].method,"UserConfirmReply")&&calls[0].handle==1&&
		!calls[0].accept&&!strcmp(calls[1].method,"Disconnect")&&calls[1].handle==3,
		"hiding the window turns down the pairings that wait for an answer");
	check(field_is(passkey_field,"")&&state->view==VIEW_OTHER&&!state->cancel_error,
		"hiding the window leaves the Bluetooth page and scrubs the passkey");
	service_gone();

	pairing_page(state);
	reply_error=EACCES;
	(void)hide_secrets(state);
	check(call_count==3&&!strcmp(calls[1].method,"Disconnect")&&calls[1].handle==1&&
		!state->cancel_error,"a refused answer drops the link instead");
	service_gone();

	pairing_page(state);
	reply_error=bluetooth_error=EIO;
	(void)hide_secrets(state);
	check(state->cancel_error==EIO,"a pairing that cannot be ended is remembered");
	pairing_report(state);
	check(state->status[0]&&!state->cancel_error,"and is told once");
	service_gone();

	pairing_page(state);
	refresh_error=ETIMEDOUT;
	(void)hide_secrets(state);
	check(call_count==2&&!strcmp(calls[0].method,"Disconnect")&&
		!strcmp(calls[1].method,"Disconnect")&&!state->cancel_error,
		"without a fresh state the known links are dropped");
	service_gone();

	reset(state,VIEW_USB);
	check(!hide_secrets(state)&&state->view==VIEW_USB,"hiding keeps a page without a secret");
}

static void test_output(struct settings_state*state){
	reset(state,VIEW_OTHER);
	fake_client.caps_valid=true;
	fake_client.caps.output_index=0;
	fake_generation=1;
	fake_dpi=160;
	backlight_applied=0;
	check(!output_sync(state)&&state->output_dpi==160&&backlight_applied==1&&
		!strcmp(state->socket_path,"/run/test-wm-0"),"the window's output is looked up");
	fake_dpi=240;
	check(!output_sync(state)&&state->output_dpi==160&&backlight_applied==1,
		"an unchanged output is not looked up again");
	fake_client.caps.output_index=1;
	check(!output_sync(state)&&state->output==1&&state->output_dpi==240&&backlight_applied==2&&
		!strcmp(state->socket_path,"/run/test-wm-1"),"a window on another output follows it");
	fake_generation=2;
	fake_dpi=320;
	check(!output_sync(state)&&state->output_dpi==320&&backlight_applied==3,
		"a new generation of the output is looked up again");
	state->ime_visible=true;
	fake_client.caps.output_index=0;
	check(!output_sync(state)&&state->ime_visible&&!strcmp(ime_hidden,"/run/test-wm-1")&&
		!strcmp(ime_shown,"/run/test-wm-0"),"an open keyboard moves to the new output");
}

static void test_image_mode(struct settings_state*state,const char*directory){
	static char path[512],moved[520];
	(void)snprintf(path,sizeof(path),"%s/settings-image-XXXXXX",directory);
	int writable=mkstemp(path),readonly=writable<0?-1:open(path,O_RDONLY|O_CLOEXEC);
	if(readonly<0){
		check(false,"a disk image for the test");
		return;
	}
	reset(state,VIEW_USB);
	state->read_only=true;
	state->image_fd=readonly;
	/* A name alone, as a package gets it from the chooser. */
	strlcpy(state->image_path,"disk.img",sizeof(state->image_path));
	do_usb(state,"usb.read_only",NULL);
	check(state->read_only&&state->image_fd==readonly&&!strcmp(state->image_path,"disk.img")&&
		state->status[0],"a refused mode keeps the image and says why");
	check(chooser_done&&chooser_writable,"and a writable image is asked for");
	if(chooser_done)chooser_done(state,EACCES,NULL);
	check(state->read_only&&state->image_fd==readonly&&state->status[0],
		"a refused writable image keeps the one chosen");

	do_usb(state,"usb.read_only",NULL);
	static gui_file_chooser_file file={.path="disk.img"};
	gui_file_chooser_result result={.files=&file,.count=1};
	file.fd=dup(writable);
	if(chooser_done)chooser_done(state,0,&result);
	check(!state->read_only&&!state->status[0],"a writable image chosen then takes the mode");
	close(state->image_fd);

	/* A full path is opened again for the mode, and only for the same file. */
	state->read_only=true;
	state->image_fd=open(path,O_RDONLY|O_CLOEXEC);
	strlcpy(state->image_path,path,sizeof(state->image_path));
	do_usb(state,"usb.read_only",NULL);
	check(!state->read_only&&state->image_fd>=0&&!state->status[0],
		"an image known by its path is reopened for writing");
	(void)snprintf(moved,sizeof(moved),"%s.old",path);
	chooser_done=NULL;
	if(!rename(path,moved)){
		int other=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
		if(other>=0)close(other);
		do_usb(state,"usb.read_only",NULL);
		check(!state->read_only&&state->status[0]&&!chooser_done,
			"another file at the path is refused and nothing else is asked for");
		(void)unlink(moved);
	}
	(void)unlink(path);
	close(state->image_fd);
	close(writable);
}

/* settings-native-selftest [/DIRECTORY]: its image files go there, else where it runs. */
int main(int argc,char**argv){
	static struct settings_state state;
	static char cwd[256];
	const char*directory=argc>1?argv[1]:getcwd(cwd,sizeof(cwd));
	if(!directory||directory[0]!='/')return 2;
	lv_init();
	if(!lv_display_create(320,240))return 2;
	password_field=lv_textarea_create(lv_screen_active());
	lv_textarea_set_password_mode(password_field,true);
	passkey_field=lv_textarea_create(lv_screen_active());
	test_passphrase(&state);
	test_passkey(&state);
	test_hide_pairing(&state);
	test_output(&state);
	test_image_mode(&state,directory);
	printf("settings native selftest: %d failures\n",failures);
	return failures?1:0;
}
