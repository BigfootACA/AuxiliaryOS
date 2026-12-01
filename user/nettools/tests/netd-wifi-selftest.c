/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * netd's radio handling against a /kernel/wireless the test plays: the radio
 * list, each phy's Info and the interface the radio drives. netd's own bus
 * objects are real.
 */
#include<ipcbus.h>
#include"../netd/netd.h"

static int fake_read_property(int bus,const char*path,const char*name,ipcbus_result*result);
static int fake_call_method(int bus,const char*path,const char*name,const ipcbus_value*args,
	ipcbus_result*result);
static int fake_call_method_writer(int bus,const char*path,const char*name,ipcbus_writer*w,
	ipcbus_result*result);
static void fake_result_release(int bus,ipcbus_result*result);
#define ipcbus_read_property fake_read_property
#define ipcbus_call_method fake_call_method
#define ipcbus_call_method_writer fake_call_method_writer
#define ipcbus_result_release fake_result_release
#include"../netd/wifi.c"
#undef ipcbus_read_property
#undef ipcbus_call_method
#undef ipcbus_call_method_writer
#undef ipcbus_result_release

#include<stdio.h>

#define WIRELESS "/kernel/wireless"

static unsigned checks,failures;
static bool radio_listed=true,radio_tkip;
static unsigned rfkill_mode;
static char scanned_at[NETD_PATH_MAX];

static void check(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	printf("FAIL: %s\n",message);
}

/* A writer's bytes as a result the fake release frees. */
static int fake_answer(ipcbus_writer*w,ipcbus_result*result){
	const void*data=NULL;
	size_t length=0;
	void*copy;
	if(ipcbus_writer_finish(w,&data,&length)||!(copy=malloc(length?length:1))){
		ipcbus_writer_fini(w);
		errno=ENOMEM;
		return -1;
	}
	memcpy(copy,data,length);
	ipcbus_writer_fini(w);
	memset(result,0,sizeof(*result));
	result->value=ipcbus_view_root(copy,length,NULL);
	result->flags=0x80000000U;
	return 0;
}

static int fake_read_property(int bus,const char*path,const char*name,ipcbus_result*result){
	ipcbus_writer w;
	if(!strncmp(path,"/kernel/radio/rfkill/",sizeof("/kernel/radio/rfkill/")-1)){
		if((rfkill_mode==1&&!strcmp(name,"SoftBlocked"))||
		   (rfkill_mode==2&&!strcmp(name,"HardBlocked"))){
			errno=EIO;
			return -1;
		}
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_bool(&w,false);
		return fake_answer(&w,result);
	}
	if(strncmp(path,WIRELESS "/",sizeof(WIRELESS)))
		return ipcbus_read_property(bus,path,name,result);
	ipcbus_writer_init(&w,NULL,0);
	if(!strcmp(path,WIRELESS "/phy0")&&!strcmp(name,"Info")){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"interface");ipcbus_write_string(&w,"wlan0");
		ipcbus_write_key(&w,"mfp");ipcbus_write_bool(&w,true);
		ipcbus_write_key(&w,"auth_types");ipcbus_write_array_begin(&w);
		ipcbus_write_int(&w,1);ipcbus_write_int(&w,3);ipcbus_write_array_end(&w);
		ipcbus_write_key(&w,"ciphers");ipcbus_write_array_begin(&w);
		ipcbus_write_int(&w,0x000fac04);
		if(radio_tkip)ipcbus_write_int(&w,0x000fac02);
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
		return fake_answer(&w,result);
	}
	if(!strcmp(path,WIRELESS "/phy0")&&!strcmp(name,"Rfkill")){
		if(rfkill_mode)ipcbus_write_string(&w,"/kernel/radio/rfkill/wlan0");
		else ipcbus_write_null(&w);
		return fake_answer(&w,result);
	}
	if(!strcmp(path,WIRELESS "/wlan0")&&!strcmp(name,"State")){
		ipcbus_write_map_begin(&w);
		ipcbus_write_map_end(&w);
		return fake_answer(&w,result);
	}
	ipcbus_writer_fini(&w);
	errno=ENOENT;
	return -1;
}

static int fake_call_method(int bus,const char*path,const char*name,const ipcbus_value*args,
	ipcbus_result*result){
	ipcbus_writer w;
	if(strncmp(path,WIRELESS,sizeof(WIRELESS)-1))
		return ipcbus_call_method(bus,path,name,args,result);
	if(!strcmp(path,WIRELESS)&&!strcmp(name,"Phys")){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_array_begin(&w);
		if(radio_listed)ipcbus_write_string(&w,"phy0");
		ipcbus_write_array_end(&w);
		return fake_answer(&w,result);
	}
	strlcpy(scanned_at,path,sizeof(scanned_at));
	memset(result,0,sizeof(*result));
	errno=ENODATA;
	return -1;
}

static int fake_call_method_writer(int bus,const char*path,const char*name,ipcbus_writer*w,
	ipcbus_result*result){
	if(strncmp(path,WIRELESS,sizeof(WIRELESS)-1))
		return ipcbus_call_method_writer(bus,path,name,w,result);
	strlcpy(scanned_at,path,sizeof(scanned_at));
	memset(result,0,sizeof(*result));
	errno=ENODATA;
	return -1;
}

static void fake_result_release(int bus,ipcbus_result*result){
	if(result->flags==0x80000000U){
		free((void*)result->value.at);
		memset(result,0,sizeof(*result));
		return;
	}
	ipcbus_result_release(bus,result);
}

static bool offers(const netd_wifi*w,const char*security){
	for(size_t i=0;i<w->nsecurity;i++)
		if(!strcmp(w->security[i],security))return true;
	return false;
}

int main(void){
	static netd n;
	netd_wifi*w;
	n.bus=ipcbus_create();
	check(n.bus>=0&&!netd_wifi_init(&n),"netd publishes its radio list");
	check(!netd_wifi_poll(&n)&&!n.nwifi,"a radio waits until its link is imported");
	n.links[0].present=true;
	strlcpy(n.links[0].id,"l1",sizeof(n.links[0].id));
	strlcpy(n.links[0].name,"wlan0",sizeof(n.links[0].name));
	strlcpy(n.links[0].kind,"ethernet",sizeof(n.links[0].kind));
	n.nlinks=1;

	check(!netd_wifi_poll(&n)&&n.nwifi==1&&n.wifi[0].present,"a listed radio is taken up");
	check(!n.wifi[0].blocked_soft&&!n.wifi[0].blocked_hard,
		"a radio with a null Rfkill link remains unblocked");
	check(!netd_wifi_poll(&n)&&n.wifi[0].present&&n.wifi[0].info_prop>=0,
		"a radio the kernel still lists is kept on the next poll");
	rfkill_mode=1;
	check(netd_wifi_blocked(&n,&n.wifi[0])==EACCES&&
		!n.wifi[0].blocked_soft&&!n.wifi[0].blocked_hard,
		"a SoftBlocked read failure keeps the cache and rejects WiFi");
	rfkill_mode=2;
	check(netd_wifi_blocked(&n,&n.wifi[0])==EACCES&&
		!n.wifi[0].blocked_soft&&!n.wifi[0].blocked_hard,
		"a HardBlocked read failure keeps the cache and rejects WiFi");
	rfkill_mode=0;
	w=&n.wifi[0];
	check(!strcmp(w->phy,WIRELESS "/phy0")&&!strcmp(w->path,WIRELESS "/wlan0"),
		"a radio keeps its phy and interface object paths");
	check(offers(w,"sae"),"auth types read from an array select SAE");
	check(!offers(w,"psk-tkip"),"a radio without TKIP offers no psk-tkip");

	radio_tkip=true;
	check(!netd_wifi_poll(&n)&&offers(&n.wifi[0],"psk-tkip"),"a radio listing TKIP offers psk-tkip");

	cJSON*profile=cJSON_Parse("{\"wifi\":{\"ssid_hex\":\"74657374\"}}");
	scanned_at[0]=0;
	(void)netd_wifi_profile_signal(&n,&n.wifi[0],profile);
	check(!strcmp(scanned_at,WIRELESS "/wlan0"),"scan results are read from the interface object");
	cJSON_Delete(profile);

	radio_listed=false;
	check(!netd_wifi_poll(&n)&&!n.wifi[0].present,"a radio the kernel no longer lists goes");
	ipcbus_destroy(n.bus);
	printf("netd wifi selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
