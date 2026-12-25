/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"services.h"
#include"../powerd/client.h"
#include<aux-log.h>
#include<conf.h>
#include<gui/window-client.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define WIRELESS_ROOT SETTINGS_WIFI_ROOT
#define CPUFREQ_ROOT SETTINGS_KERNEL_ROOT "/cpufreq"
#define DEVFREQ_ROOT SETTINGS_KERNEL_ROOT "/devfreq"
#define BOOTMGR_PATH "/system/bootmgr"
#define BOOTMGR_ENTRIES "Entries"
#define DEVICES_PATH SETTINGS_DEVICE_ROOT
#define DEVICES_BLOCKS "Blocks"

static settings_services services={.bus=-1,.wifi_subscription=-1};
static int notifications_subscription=-1;
static char configured_root[SETTINGS_SERVICE_ROOT_MAX];
static bool service_root_configured;

settings_services*settings_services_state(void){
	return &services;
}

int settings_services_set_root(const char*root){
	size_t length;
	if(services.bus>=0){errno=EBUSY;return -1;}
	if(!root||root[0]!='/'||!root[1]){errno=EINVAL;return -1;}
	length=strlen(root);
	if(length>=sizeof(configured_root)){errno=ENAMETOOLONG;return -1;}
	if(root[length-1]=='/'){errno=EINVAL;return -1;}
	memcpy(configured_root,root,length+1U);
	service_root_configured=true;
	return 0;
}

static int service_path(char*out,size_t size,const char*suffix){
	int length=snprintf(out,size,"%s%s",configured_root,suffix);
	return length>=0&&(size_t)length<size?0:-1;
}

static void copy_text(char*out,size_t size,const char*text,size_t length){
	if(!size)return;
	if(length>=size)length=size-1U;
	if(length&&text)memcpy(out,text,length);
	out[length]=0;
}

static void copy_view_string(ipcbus_view value,char*out,size_t size){
	size_t length=0;
	const char*text=ipcbus_view_string(value,&length);
	copy_text(out,size,text,text?length:0);
}

#define WIFI_REQUEST_SIZE 1024U

typedef struct wifi_request{
	ipcbus_writer writer;
	uint64_t bytes[WIFI_REQUEST_SIZE/sizeof(uint64_t)];
}wifi_request;

static int read_property(const char*path,const char*name,ipcbus_result*result){
	if(services.bus<0){errno=ENOENT;return -1;}
	result->timeout_ms=1000;
	return ipcbus_read_property(services.bus,path,name,result);
}

static int read_int(const char*path,const char*name,int64_t*out){
	ipcbus_result result={0};
	bool valid;
	if(read_property(path,name,&result)<0)return -1;
	if(result.status<0){
		errno=-result.status;
		ipcbus_result_release(services.bus,&result);
		return -1;
	}
	valid=ipcbus_view_int(result.value,out);
	ipcbus_result_release(services.bus,&result);
	if(!valid){errno=EPROTO;return -1;}
	return 0;
}

static void service_changed(int bus,int subscription,const ipcbus_message*message,void*userdata){
	unsigned dirty=(unsigned)(uintptr_t)userdata;
	const char*name=message?message->name:NULL;
	(void)bus;(void)subscription;
	if(name&&(dirty&SETTINGS_DIRTY_DVFS)&&!strcmp(name,"CurFreq"))
		dirty=(dirty&~SETTINGS_DIRTY_DVFS)|SETTINGS_DIRTY_RATE;
	else if(name&&(dirty&SETTINGS_DIRTY_LOG_LEVEL)&&!strcmp(name,"Size"))
		dirty=(dirty&~SETTINGS_DIRTY_LOG_LEVEL)|SETTINGS_DIRTY_LOG_SIZE;
	services.dirty|=dirty;
	/* It may have run inside a call, with the loop about to sleep. */
	gui_window_interrupt();
}

static void notification_policy_changed(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	(void)bus;(void)subscription;(void)userdata;
	if(message->type==IPCBUS_MSG_HANGUP||message->type==IPCBUS_MSG_LOST){
		if(notifications_subscription==subscription)notifications_subscription=-1;
		if(subscription>=0)(void)ipcbus_close(subscription);
	}
	if(message->value.at&&notification_policy_read(
		message->value,&services.notifications
	)==0){
		services.notifications_present=true;
		services.notification_error=0;
	}else{
		services.notifications_present=false;
		services.notification_error=ENOENT;
	}
	services.dirty|=SETTINGS_DIRTY_NOTIFICATIONS;
}

static int list_path(
	const char*prefix,const char*name,size_t wanted,char*paths,size_t stride
){
	ipcbus_result result={0};
	int found=0;
	if(services.bus<0){errno=ENOENT;return -1;}
	if(ipcbus_list(services.bus,prefix,&result)<0)return -1;
	if(result.status<0){
		int error=-result.status;
		ipcbus_result_release(services.bus,&result);
		errno=error;
		return -1;
	}
	for(size_t index=0;index<ipcbus_view_count(result.value);index++){
		ipcbus_view item=ipcbus_view_at(result.value,index);
		const char*path=ipcbus_view_string(ipcbus_view_get(item,"path"),NULL);
		const char*entry=ipcbus_view_string(ipcbus_view_get(item,"name"),NULL);
		if(!path||!entry||strcmp(entry,name))continue;
		bool seen=false;
		for(size_t at=0;at<found;at++)if(!strcmp(paths+at*stride,path)){
			seen=true;
			break;
		}
		if(seen)continue;
		if(found>=wanted)break;
		copy_text(paths+found*stride,stride,path,strlen(path));
		found++;
	}
	ipcbus_result_release(services.bus,&result);
	return found;
}

void settings_services_init(void){
	memset(&services,0,sizeof(services));
	services.bus=-1;
	if(service_root_configured){
		if(service_path(services.wireless_root,sizeof(services.wireless_root),"/wifi")<0||
			service_path(services.cpufreq_root,sizeof(services.cpufreq_root),"/cpufreq")<0||
			service_path(services.devfreq_root,sizeof(services.devfreq_root),"/devfreq")<0||
			service_path(services.device_root,sizeof(services.device_root),"/device")<0||
			service_path(services.power_root,sizeof(services.power_root),"/power")<0){
			errno=ENAMETOOLONG;
			return;
		}
	}else{
		copy_text(services.wireless_root,sizeof(services.wireless_root),
			WIRELESS_ROOT,strlen(WIRELESS_ROOT));
		copy_text(services.cpufreq_root,sizeof(services.cpufreq_root),
			CPUFREQ_ROOT,strlen(CPUFREQ_ROOT));
		copy_text(services.devfreq_root,sizeof(services.devfreq_root),
			DEVFREQ_ROOT,strlen(DEVFREQ_ROOT));
		copy_text(services.device_root,sizeof(services.device_root),
			DEVICES_PATH,strlen(DEVICES_PATH));
		copy_text(services.power_root,sizeof(services.power_root),
			SETTINGS_POWER_ROOT,strlen(SETTINGS_POWER_ROOT));
	}
	services.bus=ipcbus_create();
	services.wifi_subscription=-1;
	notifications_subscription=-1;
	services.notification_error=ENOENT;
	if(services.bus<0)return;
	(void)ipcbus_watch_properties(services.bus,services.wireless_root,service_changed,
		(void*)(uintptr_t)SETTINGS_DIRTY_WIFI);
	(void)ipcbus_subscribe(services.bus,services.power_root,"Changed",service_changed,
		(void*)(uintptr_t)SETTINGS_DIRTY_DVFS);
	(void)ipcbus_watch_properties(services.bus,"/system/log",service_changed,
		(void*)(uintptr_t)SETTINGS_DIRTY_LOG_LEVEL);
	(void)ipcbus_watch_properties(services.bus,BOOTMGR_PATH,service_changed,
		(void*)(uintptr_t)SETTINGS_DIRTY_BOOT);
	(void)ipcbus_subscribe(services.bus,services.device_root,"Events",service_changed,
		(void*)(uintptr_t)(SETTINGS_DIRTY_DEVICES|SETTINGS_DIRTY_SMBIOS));
	(void)ipcbus_watch_properties(services.bus,CONF_SECRET_BUS_PATH,service_changed,
		(void*)(uintptr_t)SETTINGS_DIRTY_SECRET);
	notifications_subscription=notification_client_watch_policy(
		services.bus,NOTIFICATION_BUS_PATH,notification_policy_changed,NULL
	);
}

void settings_services_destroy(void){
	if(services.bus>=0)(void)ipcbus_destroy(services.bus);
	memset(&services,0,sizeof(services));
	services.bus=services.wifi_subscription=-1;
	notifications_subscription=-1;
}

int settings_services_poll(void){
	unsigned dirty;
	if(services.bus<0)return 0;
	if(ipcbus_poll(services.bus,0)<0&&errno!=EINTR)return -1;
	dirty=services.dirty;
	services.dirty=0;
	return (int)dirty;
}

/* Whether the radio lists a security mode in its Info. */
static bool wifi_offers(const char*security){
	ipcbus_result result={0};
	bool found=false;
	if(read_property(services.wifi.path,"Info",&result)<0)
		return false;
	if(result.status>=0){
		ipcbus_view list=ipcbus_view_get(result.value,"security");
		for(size_t index=0;index<ipcbus_view_count(list);index++){
			const char*mode=ipcbus_view_string(ipcbus_view_at(list,index),NULL);
			if(mode&&!strcmp(mode,security))
				found=true;
		}
	}
	ipcbus_result_release(services.bus,&result);
	return found;
}

static bool wifi_discover(void){
	char paths[1][SETTINGS_WIFI_PATH_MAX];
	int found=list_path(services.wireless_root,"State",1,paths[0],sizeof(paths[0]));
	if(found<0){
		if(errno!=ENOENT)services.refresh_error=errno;
		return false;
	}
	if(!found)return false;
	if(strcmp(services.wifi.path,paths[0])){
		if(services.wifi_subscription>=0)(void)ipcbus_close(services.wifi_subscription);
		services.wifi_subscription=-1;
		copy_text(services.wifi.path,sizeof(services.wifi.path),paths[0],strlen(paths[0]));
		services.wifi.tkip=wifi_offers("psk-tkip");
		services.wifi_subscription=ipcbus_subscribe(
			services.bus,services.wifi.path,"Events",service_changed,
			(void*)(uintptr_t)SETTINGS_DIRTY_WIFI
		);
	}
	return true;
}

static uint16_t get_le16(const uint8_t*data){
	return (uint16_t)(data[0]|(uint16_t)data[1]<<8);
}

static bool rsn_suite(const uint8_t*data,uint8_t type){
	return data[0]==0U&&data[1]==0x0fU&&data[2]==0xacU&&data[3]==type;
}

void settings_services_parse_security(
	uint16_t capability,const uint8_t*ies,size_t size,char*security,size_t string_size,
	bool*open
){
	const uint8_t*rsn=NULL,*wpa=NULL;
	size_t rsn_size=0,at;
	bool privacy=!!(capability&0x10U),sae=false,psk_sha256=false,psk=false;
	bool malformed=false;
	if(!security||!string_size){if(open)*open=false;return;}
	security[0]=0;
	for(at=0;ies&&at+2U<=size;){
		size_t length=ies[at+1U];
		if(length>size-at-2U){malformed=true;break;}
		if(ies[at]==48U&&!rsn){rsn=ies+at+2U;rsn_size=length;}
		else if(ies[at]==221U&&length>=4U&&ies[at+2U]==0x00U&&
			ies[at+3U]==0x50U&&ies[at+4U]==0xf2U&&ies[at+5U]==0x01U){
			wpa=ies+at+6U;
		}
		at+=length+2U;
	}
	/* A legacy TKIP group is usable under CCMP pairwise, as the kernel allows. */
	bool tkip_group=rsn&&rsn_size>=18U&&rsn_suite(rsn+2U,2U);
	bool tkip_psk=false;
	if(rsn&&privacy&&rsn_size>=18U&&get_le16(rsn)==1U&&(rsn_suite(rsn+2U,4U)||tkip_group)){
		const uint8_t*p=rsn+8U,*end=rsn+rsn_size;
		size_t count=get_le16(rsn+6U);
		bool ccmp=false;
		if(count&&count<=(size_t)(end-p)/4U)
			for(size_t index=0;index<count;index++,p+=4U)
				ccmp|=rsn_suite(p,4U);
		if(ccmp&&p+2U<=end){
			bool has_sae=false,has_sha256=false,has_psk=false;
			count=get_le16(p);
			p+=2U;
			if(count&&count<=(size_t)(end-p)/4U){
				for(size_t index=0;index<count;index++,p+=4U){
					if(p[0]||p[1U]!=0x0fU||p[2U]!=0xacU)continue;
					switch(p[3U]){
					case 8:has_sae=true;break;
					case 6:has_sha256=true;break;
					case 2:has_psk=true;break;
					default:break;
					}
				}
				uint32_t caps=p+2U<=end?get_le16(p):0U;
				bool mfp_capable=!!(caps&0x80U),pmf_required=!!(caps&0x40U);
				if(p+2U<=end)p+=2U;
				if(!(pmf_required&&!mfp_capable)){
					bool valid=true;
					if(p<end){
						if((size_t)(end-p)<2U)valid=false;
						else{
							count=get_le16(p);
							p+=2U;
							if(count>(size_t)(end-p)/16U)valid=false;
							else{
								p+=count*16U;
								if(p<end&&((size_t)(end-p)!=4U||!rsn_suite(p,6U)))
									valid=false;
							}
						}
					}
					if(valid&&tkip_group){
						tkip_psk=has_psk&&!pmf_required;
					}else if(valid){
						sae=has_sae&&mfp_capable;
						psk_sha256=has_sha256;
						psk=has_psk;
					}
				}
			}
		}
	}
	if(malformed)copy_text(security,string_size,"unsupported",11U);
	else if(sae)copy_text(security,string_size,"sae",3U);
	else if(psk_sha256)copy_text(security,string_size,"psk-sha256",10U);
	else if(tkip_psk)
		copy_text(security,string_size,"psk-tkip",8U);
	else if(psk)copy_text(security,string_size,"psk",3U);
	else if(rsn||wpa||privacy)copy_text(security,string_size,"unsupported",11U);
	else copy_text(security,string_size,"open",4U);
	if(open)*open=!strcmp(security,"open");
}

static void wifi_scan_results(void){
	ipcbus_result result={0};
	ipcbus_shm_ref shared={.fd=-1};
	void*map=NULL;
	size_t count=0;
	/* Info may not have been readable when the radio appeared. */
	if(!services.wifi.tkip)
		services.wifi.tkip=wifi_offers("psk-tkip");
	result.timeout_ms=2000;
	if(ipcbus_call_method(services.bus,services.wifi.path,"ScanResults",NULL,&result)<0)
		return;
	if(result.status>=0&&ipcbus_view_take_shm(
		ipcbus_view_get(result.value,"results"),&shared
	)>=0&&ipcbus_shm_map(&shared,false,&map)==0){
		ipcbus_view root=ipcbus_view_root(map,shared.size,NULL);
		count=ipcbus_view_count(root);
		if(count>SETTINGS_WIFI_MAX)count=SETTINGS_WIFI_MAX;
		services.wifi.count=0;
		for(size_t index=0;index<count;index++){
			ipcbus_view item=ipcbus_view_at(root,index);
			settings_wifi_ap*ap=&services.wifi.aps[services.wifi.count];
			size_t bssid_length=0,length=0;
			const uint8_t*bssid=ipcbus_view_blob(
				ipcbus_view_get(item,"bssid"),&bssid_length
			);
			size_t ssid_length=0;
			const void*ssid=ipcbus_view_blob(
				ipcbus_view_get(item,"ssid"),&ssid_length
			);
			if(!ssid)ssid=ipcbus_view_string(
				ipcbus_view_get(item,"ssid"),&ssid_length
			);
			if(!bssid||bssid_length!=6U||
				ssid_length>SETTINGS_WIFI_SSID_MAX||!ssid)continue;
			memset(ap,0,sizeof(*ap));
			copy_text(ap->ssid,sizeof(ap->ssid),ssid,ssid_length);
			ap->ssid_length=ssid_length;
			memcpy(ap->bssid,bssid,6U);
			(void)ipcbus_view_int(ipcbus_view_get(item,"frequency"),&ap->frequency);
			(void)ipcbus_view_int(ipcbus_view_get(item,"signal_mbm"),&ap->signal_mbm);
			const uint8_t*ies=ipcbus_view_blob(ipcbus_view_get(item,"ies"),&length);
			int64_t capability=0;
			(void)ipcbus_view_int(ipcbus_view_get(item,"capability"),&capability);
			settings_services_parse_security(
				(uint16_t)capability,ies,ies?length:0,ap->security,sizeof(ap->security),&ap->open
			);
			if(!strcmp(ap->security,"psk-tkip")&&!services.wifi.tkip)
				copy_text(ap->security,sizeof(ap->security),"unsupported",11U);
			services.wifi.count++;
		}
		services.wifi.results_valid=true;
	}
	if(map)ipcbus_shm_unmap(&shared,map);
	if(shared.fd>=0)close(shared.fd);
	ipcbus_result_release(services.bus,&result);
}

static int hex_digit(char c);

void settings_services_refresh_wifi(void){
	ipcbus_result result={0};
	services.wifi.present=wifi_discover();
	services.wifi.valid=false;
	if(!services.wifi.present)return;
	if(read_property(services.wifi.path,"State",&result)<0)return;
	if(result.status<0){
		ipcbus_result_release(services.bus,&result);
		return;
	}
	{
		ipcbus_view value=result.value;
		size_t length=0;
		int64_t number=0;
		bool flag=false;
		copy_view_string(ipcbus_view_get(value,"state"),services.wifi.state,sizeof(services.wifi.state));
		copy_view_string(ipcbus_view_get(value,"authentication"),services.wifi.authentication,
			sizeof(services.wifi.authentication));
		copy_view_string(ipcbus_view_get(value,"ifname"),services.wifi.interface,
			sizeof(services.wifi.interface));
		services.wifi.scanning=ipcbus_view_bool(ipcbus_view_get(value,"scanning"),&flag)&&flag;
		flag=false;
		services.wifi.claimed=ipcbus_view_string(ipcbus_view_get(value,"connection"),NULL)!=NULL;
		flag=false;
		services.wifi.authorized=ipcbus_view_bool(ipcbus_view_get(value,"authorized"),&flag)&&flag;
		(void)ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(value,"last_error"),"code"),&number);
		services.wifi.error=number;
		const char*ssid=ipcbus_view_string(ipcbus_view_get(value,"ssid_hex"),&length);
		size_t used=0;
		if(ssid&&!(length%2)&&length/2<sizeof(services.wifi.ssid)){
			for(;used<length/2;used++){
				int hi=hex_digit(ssid[2*used]),lo=hex_digit(ssid[2*used+1]);
				if(hi<0||lo<0){used=0;break;}
				services.wifi.ssid[used]=(char)(hi*16+lo);
			}
		}
		services.wifi.ssid[used]=0;
		services.wifi.valid=true;
	}
	ipcbus_result_release(services.bus,&result);
	wifi_scan_results();
}

int settings_services_wifi_scan(void){
	ipcbus_result result={0};
	int status;
	if(services.bus<0||!services.wifi.present){errno=ENOENT;return -1;}
	result.timeout_ms=1000;
	if(ipcbus_call_method(services.bus,services.wifi.path,"Scan",NULL,&result)<0)return -1;
	status=result.status;
	ipcbus_result_release(services.bus,&result);
	if(status<0){errno=-status;return -1;}
	services.wifi.scanning=true;
	services.wifi.error=0;
	services.dirty|=SETTINGS_DIRTY_WIFI;
	return 0;
}

static int hex_digit(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

static bool hex_psk(const char*text,size_t length,uint8_t*out){
	if(length!=64U)return false;
	for(size_t index=0;index<32U;index++){
		int high=hex_digit(text[index*2U]),low=hex_digit(text[index*2U+1U]);
		if(high<0||low<0)return false;
		if(out)out[index]=(uint8_t)((unsigned)high<<4|(unsigned)low);
	}
	return true;
}

bool settings_services_wifi_password_valid(
	const char*security,const char*password,size_t length
){
	if(!security)return false;
	if(length&&!password)return false;
	if(!strcmp(security,"open"))return !length;
	if(!strcmp(security,"sae"))return length>=1U&&length<=255U;
	if(!strcmp(security,"psk")||!strcmp(security,"psk-sha256")||!strcmp(security,"psk-tkip"))
		return (length>=8U&&length<=63U)||hex_psk(password,length,NULL);
	return false;
}

int settings_services_wifi_connect_ap(const settings_wifi_ap*ap,const char*password){
	wifi_request request;
	ipcbus_result result={0};
	uint8_t pmk[32]={0};
	const char*credential_type="passphrase";
	const void*credential=password;
	size_t credential_length;
	size_t length;
	int call,status,saved;
	if(services.bus<0||!services.wifi.present||!ap){
		errno=EINVAL;
		return -1;
	}
	length=password?strlen(password):0;
	if(!ap->ssid_length||ap->ssid_length>SETTINGS_WIFI_SSID_MAX){
		errno=EINVAL;
		return -1;
	}
	if(!settings_services_wifi_password_valid(ap->security,password,length)){
		errno=strcmp(ap->security,"open")&&strcmp(ap->security,"sae")&&
			strcmp(ap->security,"psk")&&strcmp(ap->security,"psk-sha256")&&
			strcmp(ap->security,"psk-tkip")?EOPNOTSUPP:EINVAL;
		return -1;
	}
	memset(&request,0,sizeof(request));
	ipcbus_writer_init(&request.writer,request.bytes,sizeof(request.bytes));
	ipcbus_write_map_begin(&request.writer);
	ipcbus_write_key(&request.writer,"ssid");
	ipcbus_write_blob(&request.writer,ap->ssid,ap->ssid_length);
	ipcbus_write_key(&request.writer,"security");
	ipcbus_write_string(&request.writer,ap->security);
	ipcbus_write_key(&request.writer,"reconnect");
	ipcbus_write_bool(&request.writer,true);
	if(strcmp(ap->security,"open")){
		credential_length=length;
		if(strcmp(ap->security,"sae")&&hex_psk(password,length,pmk)){
			credential_type="pmk";
			credential=pmk;
			credential_length=sizeof(pmk);
		}
		ipcbus_write_key(&request.writer,"credential");
		ipcbus_write_map_begin(&request.writer);
		ipcbus_write_key(&request.writer,"type");
		ipcbus_write_string(&request.writer,credential_type);
		ipcbus_write_key(&request.writer,"value");
		ipcbus_write_blob(&request.writer,credential,credential_length);
		ipcbus_write_map_end(&request.writer);
	}
	ipcbus_write_map_end(&request.writer);
	explicit_bzero(pmk,sizeof(pmk));
	if(request.writer.error){errno=request.writer.error;goto fail;}
	result.timeout_ms=5000;
	call=ipcbus_call_method_writer(
		services.bus,services.wifi.path,"Join",&request.writer,&result
	);
	saved=errno;
	status=result.status;
	ipcbus_result_release(services.bus,&result);
	ipcbus_writer_fini(&request.writer);
	explicit_bzero(&request,sizeof(request));
	if(call<0){errno=saved;return -1;}
	if(status<0){errno=-status;return -1;}
	services.dirty|=SETTINGS_DIRTY_WIFI;
	services.wifi.error=0;
	return 0;
fail:
	saved=errno;
	ipcbus_writer_fini(&request.writer);
	explicit_bzero(&request,sizeof(request));
	errno=saved;
	return -1;
}

int settings_services_wifi_connect(size_t index,const char*password){
	if(index>=services.wifi.count){errno=EINVAL;return -1;}
	return settings_services_wifi_connect_ap(&services.wifi.aps[index],password);
}

int settings_services_wifi_disconnect(void){
	ipcbus_result result={0};
	int status;
	if(services.bus<0||!services.wifi.present){errno=ENOENT;return -1;}
	result.timeout_ms=1000;
	if(ipcbus_call_method(services.bus,services.wifi.path,"Disconnect",NULL,&result)<0)return -1;
	status=result.status;
	ipcbus_result_release(services.bus,&result);
	if(status<0){errno=-status;return -1;}
	services.wifi.error=0;
	services.dirty|=SETTINGS_DIRTY_WIFI;
	return 0;
}

size_t settings_services_governor_at(
	const settings_dvfs_policy*policy,size_t index,char*name,size_t size
){
	const char*at;
	if(!policy||!name||!size)return 0;
	name[0]=0;
	if(!(at=policy->available))return 0;
	while(*at){
		const char*end=strchr(at,' ');
		size_t length=end?(size_t)(end-at):strlen(at);
		if(!index){
			copy_text(name,size,at,length);
			return length+1U;
		}
		index--;
		if(!end)break;
		at=end+1;
	}
	return 0;
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int read_string(const char*path,const char*name,char*out,size_t size){
	ipcbus_result result={0};
	if(read_property(path,name,&result)<0)return -1;
	if(result.status<0){
		errno=-result.status;
		ipcbus_result_release(services.bus,&result);
		return -1;
	}
	if(!ipcbus_view_string(result.value,NULL)){
		ipcbus_result_release(services.bus,&result);
		errno=EPROTO;
		return -1;
	}
	copy_view_string(result.value,out,size);
	ipcbus_result_release(services.bus,&result);
	return 0;
}

static void dvfs_read_fixture(const char*root,bool devfreq,size_t*count){
	char paths[SETTINGS_DVFS_MAX][SETTINGS_DVFS_PATH_MAX];
	int found;
	if(services.bus<0||*count>=SETTINGS_DVFS_MAX)return;
	found=list_path(root,"Governor",SETTINGS_DVFS_MAX,paths[0],sizeof(paths[0]));
	if(found<0){
		if(errno!=ENOENT)services.refresh_error=errno;
		return;
	}
	for(size_t index=0;index<found&&*count<SETTINGS_DVFS_MAX;index++){
		settings_dvfs_policy*policy=&services.dvfs[*count];
		const char*name=strrchr(paths[index],'/');
		memset(policy,0,sizeof(*policy));
		copy_text(policy->path,sizeof(policy->path),paths[index],strlen(paths[index]));
		copy_text(policy->device,sizeof(policy->device),name?name+1:paths[index],
			strlen(name?name+1:paths[index]));
		policy->devfreq=devfreq;
		if(read_string(policy->path,"Governor",policy->governor,sizeof(policy->governor))<0||
			read_string(policy->path,"AvailableGovernors",policy->available,
				sizeof(policy->available))<0||
			read_int(policy->path,"MinFreq",&policy->min)<0||
			read_int(policy->path,"MaxFreq",&policy->max)<0||
			read_int(policy->path,"CurFreq",&policy->current)<0){
			if(errno!=ENOENT)services.refresh_error=errno;
			continue;
		}
		(*count)++;
	}
}
#endif

static void dvfs_read(bool devfreq,size_t*count){
	ipcbus_result result={0};
	if(services.bus<0||*count>=SETTINGS_DVFS_MAX)return;
	int e=power_list(services.bus,services.power_root,devfreq,&result);
	if(e){
		if(e!=ENOENT)services.refresh_error=e;
		ipcbus_result_release(services.bus,&result);
		return;
	}
	for(size_t index=0;index<ipcbus_view_count(result.value)&&*count<SETTINGS_DVFS_MAX;index++){
		settings_dvfs_policy*policy=&services.dvfs[*count];
		ipcbus_view row=ipcbus_view_at(result.value,index);
		memset(policy,0,sizeof(*policy));
		copy_view_string(ipcbus_view_get(row,"id"),policy->device,sizeof(policy->device));
		copy_view_string(ipcbus_view_get(row,"Governor"),policy->governor,sizeof(policy->governor));
		copy_view_string(ipcbus_view_get(row,"AvailableGovernors"),policy->available,sizeof(policy->available));
		policy->devfreq=devfreq;
		if(!policy->device[0]||!policy->governor[0]||
		   !ipcbus_view_int(ipcbus_view_get(row,"MinFreq"),&policy->min)||
		   !ipcbus_view_int(ipcbus_view_get(row,"MaxFreq"),&policy->max)||
		   !ipcbus_view_int(ipcbus_view_get(row,"CurFreq"),&policy->current))continue;
		(*count)++;
	}
	ipcbus_result_release(services.bus,&result);
}

void settings_services_refresh_dvfs(void){
	services.dvfs_count=0;
	services.refresh_error=0;
#if defined(AUXILIARYOS_APP_E2E_TEST)
	{
		const char*fixture=getenv("AUXILIARYOS_APP_E2E_DVFS_ROOT");
		if(fixture&&fixture[0]){
			dvfs_read_fixture(fixture,false,&services.dvfs_count);
			return;
		}
	}
#endif
	dvfs_read(false,&services.dvfs_count);
	dvfs_read(true,&services.dvfs_count);
}

int settings_services_set_governor(size_t index,const char*governor){
	if(services.bus<0||index>=services.dvfs_count||!governor){errno=EINVAL;return -1;}
	int e=power_set(services.bus,services.power_root,services.dvfs[index].devfreq,
		services.dvfs[index].device,governor,0,0);
	if(e){errno=e;return -1;}
	services.dirty|=SETTINGS_DIRTY_DVFS;
	return 0;
}

static int read_log_ints(void){
	int64_t level,console,capacity,size;
	if(read_int("/system/log","Level",&level)<0||
		read_int("/system/log","ConsoleLevel",&console)<0||
		read_int("/system/log","Capacity",&capacity)<0||
		read_int("/system/log","Size",&size)<0)return -1;
	services.level=level;
	services.console_level=console;
	services.log_capacity=capacity;
	services.log_size=size;
	return 0;
}

void settings_services_refresh_log(void){
	services.refresh_error=0;
	services.log_present=services.bus>=0&&read_log_ints()==0;
	if(!services.log_present&&errno!=ENOENT)services.refresh_error=errno;
}

int settings_services_set_level(bool console,int level){
	ipcbus_value*value;
	int r;
	if(services.bus<0||!services.log_present||level<0||
		level>(console?AUX_LOG_WARN:AUX_LOG_VERBOSE)){
		errno=EINVAL;
		return -1;
	}
	if(!(value=ipcbus_value_int(level)))return -1;
	r=ipcbus_write_property(services.bus,"/system/log",console?"ConsoleLevel":"Level",value);
	ipcbus_value_free(value);
	if(r==0)services.dirty|=SETTINGS_DIRTY_LOG_LEVEL;
	return r;
}

void settings_services_refresh_boot(void){
	ipcbus_result result={0};
	ipcbus_view entries;
	int64_t generation=0;
	services.boot_present=false;
	services.boot_count=0;
	services.boot_generation=0;
	if(services.bus<0||read_property(BOOTMGR_PATH,BOOTMGR_ENTRIES,&result)<0)return;
	services.boot_present=true;
	if(result.status<0)goto done;
	entries=ipcbus_view_get(result.value,"entries");
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_MAP||
		ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY)goto done;
	(void)ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&generation);
	services.boot_generation=generation>0?(uint64_t)generation:0;
	for(size_t index=0;index<ipcbus_view_count(entries)&&
		services.boot_count<SETTINGS_BOOT_MAX;index++){
		ipcbus_view item=ipcbus_view_at(entries,index);
		settings_boot_entry*entry=&services.boot[services.boot_count];
		bool flag=false;
		if(ipcbus_view_type(item)!=IPCBUS_TYPE_MAP)continue;
		copy_view_string(ipcbus_view_get(item,"id"),entry->id,sizeof(entry->id));
		if(!entry->id[0])continue;
		copy_view_string(ipcbus_view_get(item,"title"),entry->title,sizeof(entry->title));
		copy_view_string(ipcbus_view_get(item,"detail"),entry->detail,sizeof(entry->detail));
		copy_view_string(ipcbus_view_get(item,"version"),entry->version,sizeof(entry->version));
		copy_view_string(ipcbus_view_get(item,"backend"),entry->backend,sizeof(entry->backend));
		entry->efi=ipcbus_view_bool(ipcbus_view_get(item,"efi"),&flag)&&flag;
		flag=false;
		entry->bad=ipcbus_view_bool(ipcbus_view_get(item,"bad"),&flag)&&flag;
		services.boot_count++;
	}
done:
	ipcbus_result_release(services.bus,&result);
}

int settings_services_rescan_boot(void){
	ipcbus_result result={0};
	int status;
	if(services.bus<0||!services.boot_present){errno=ENOENT;return -1;}
	result.timeout_ms=1000;
	if(ipcbus_call_method(services.bus,BOOTMGR_PATH,"Rescan",NULL,&result)<0)return -1;
	status=result.status;
	ipcbus_result_release(services.bus,&result);
	if(status<0){errno=-status;return -1;}
	services.dirty|=SETTINGS_DIRTY_BOOT;
	return 0;
}

void settings_services_refresh_blocks(void){
	ipcbus_result result={0};
	services.blocks_present=services.bus>=0&&
		ipcbus_call_method(services.bus,services.device_root,DEVICES_BLOCKS,NULL,&result)==0&&
		result.status==0&&ipcbus_view_int(result.value,&services.blocks);
	if(services.bus>=0)ipcbus_result_release(services.bus,&result);
}

void settings_services_refresh_secrets(void){
	int error=ENOENT;
	bool pending=false;
	bool present=services.bus>=0&&conf_secret_status(services.bus,&error)==0;
	bool migrating=present&&conf_secret_migration_pending(services.bus,&pending)==0&&pending;
	if(services.secret_present!=present||services.secret_error!=error||
		services.secret_migrating!=migrating){
		services.secret_present=present;
		services.secret_error=error;
		services.secret_migrating=migrating;
		services.dirty|=SETTINGS_DIRTY_SECRET;
	}
}

void settings_services_refresh_notifications(void){
	static notification_policy policy;
	services.notifications_present=false;
	services.notification_error=ENOENT;
	if(services.bus<0)return;
	if(notification_client_read_policy(
		services.bus,NOTIFICATION_BUS_PATH,&policy
	)<0){
		services.notification_error=errno?:EIO;
		return;
	}
	services.notifications=policy;
	services.notifications_present=true;
	services.notification_error=0;
	if(notifications_subscription<0)notifications_subscription=
		notification_client_watch_policy(
			services.bus,NOTIFICATION_BUS_PATH,notification_policy_changed,NULL
		);
}

static void smbios_copy_string(
	const uint8_t*table,size_t start,size_t end,unsigned index,char*out,size_t size
){
	const uint8_t*at=table+start;
	const uint8_t*limit=table+end+1U;
	if(size)out[0]=0;
	if(!index)return;
	for(unsigned number=1;number<=index;number++){
		const uint8_t*zero=memchr(at,0,(size_t)(limit-at));
		if(!zero)return;
		if(number==index){copy_text(out,size,(const char*)at,(size_t)(zero-at));return;}
		if(zero+1>=limit)return;
		at=zero+1;
	}
}

void settings_services_parse_smbios(
	const uint8_t*table,size_t size,settings_smbios*info
){
	if(!info)return;
	info->table_size=size;
	if(!table||size<4U){info->valid=true;return;}
	for(size_t at=0;at+4U<=size;){
		const uint8_t*record=table+at;
		size_t length=record[1],start,text_end;
		if(length<4U||length>size-at)break;
		if(record[0]==127U)break;
		start=at+length;
		text_end=start;
		while(text_end+1U<size&&(table[text_end]||table[text_end+1U]))text_end++;
		if(text_end+1U>=size)break;
		if(record[0]==0){
			if(length>4U)smbios_copy_string(table,start,text_end,record[4],
				info->bios_vendor,sizeof(info->bios_vendor));
			if(length>5U)smbios_copy_string(table,start,text_end,record[5],
				info->bios_version,sizeof(info->bios_version));
			if(length>21U){
				info->release_major=record[20];
				info->release_minor=record[21];
				info->release_valid=record[20]!=0xffU||record[21]!=0xffU;
			}
		}else if(record[0]==1){
			if(length>4U)smbios_copy_string(table,start,text_end,record[4],
				info->system_vendor,sizeof(info->system_vendor));
			if(length>5U)smbios_copy_string(table,start,text_end,record[5],
				info->product,sizeof(info->product));
			if(length>6U)smbios_copy_string(table,start,text_end,record[6],
				info->version,sizeof(info->version));
			if(length>7U)smbios_copy_string(table,start,text_end,record[7],
				info->serial,sizeof(info->serial));
		}else if(record[0]==2){
			if(length>4U)smbios_copy_string(table,start,text_end,record[4],
				info->board_vendor,sizeof(info->board_vendor));
			if(length>5U)smbios_copy_string(table,start,text_end,record[5],
				info->board_name,sizeof(info->board_name));
		}
		at=text_end+2U;
	}
	info->valid=true;
}

static bool smbios_same(const settings_smbios*a,const settings_smbios*b){
	return a->present==b->present&&a->valid==b->valid&&
		a->release_valid==b->release_valid&&a->table_size==b->table_size&&
		a->release_major==b->release_major&&a->release_minor==b->release_minor&&
		!strcmp(a->source,b->source)&&!strcmp(a->bios_vendor,b->bios_vendor)&&
		!strcmp(a->bios_version,b->bios_version)&&
		!strcmp(a->system_vendor,b->system_vendor)&&!strcmp(a->product,b->product)&&
		!strcmp(a->version,b->version)&&!strcmp(a->serial,b->serial)&&
		!strcmp(a->board_vendor,b->board_vendor)&&!strcmp(a->board_name,b->board_name);
}

void settings_services_refresh_smbios(void){
	ipcbus_result result={0};
	settings_smbios next={0};
	int64_t reported=0,major=0,minor=0;
	if(services.bus<0)goto update;
	result.timeout_ms=1000;
	if(ipcbus_call_method(services.bus,services.device_root,"Firmware",NULL,&result)<0)goto update;
	if(result.status>=0){
		next.present=true;
		copy_view_string(ipcbus_view_get(result.value,"source"),next.source,
			sizeof(next.source));
		next.valid=ipcbus_view_int(ipcbus_view_get(result.value,"size"),&reported)&&reported>=0;
		next.table_size=reported>0?(size_t)reported:0;
#define FIELD(key) copy_view_string(ipcbus_view_get(result.value,#key),next.key,sizeof(next.key))
		FIELD(bios_vendor);FIELD(bios_version);FIELD(system_vendor);FIELD(product);
		FIELD(version);FIELD(serial);FIELD(board_vendor);FIELD(board_name);
#undef FIELD
		next.release_valid=ipcbus_view_int(ipcbus_view_get(result.value,"release_major"),&major)&&
			ipcbus_view_int(ipcbus_view_get(result.value,"release_minor"),&minor);
		next.release_major=major;next.release_minor=minor;
	}
	ipcbus_result_release(services.bus,&result);
update:
	if(!smbios_same(&next,&services.smbios)){
		services.smbios=next;
		services.dirty|=SETTINGS_DIRTY_SMBIOS;
	}
}
