/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"
#include<ipcbus.h>
#include<limits.h>

#define IW_MAX 32U
#define IW_SCAN_TIMEOUT_MS 15000U

typedef struct iw_scan_wait{
	bool done;
	int status;
	int error;
}iw_scan_wait;

static void iw_scan_event(int bus,int sub,const ipcbus_message*msg,void*data){
	iw_scan_wait*wait=data;
	int64_t status;
	const char*type;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST){
		wait->error=msg->error?:ENOTCONN;
		wait->done=true;
		return;
	}
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	type=ipcbus_view_string(ipcbus_view_get(msg->value,"type"),NULL);
	if(!type||strcmp(type,"ScanDone"))return;
	if(ipcbus_view_int(ipcbus_view_get(msg->value,"status"),&status))
		wait->status=(int)status;
	wait->done=true;
}

static void iw_usage(void){
	puts("Usage: iw [dev|phy|list]\n"
	     "       iw dev [INTERFACE]\n"
	     "       iw dev INTERFACE info|link|scan [SSID]\n\n"
	     "Inspect interfaces and PHYs over the wireless ipcbus interface.");
}

static bool iw_state(int bus,const char*path,ipcbus_result*result){
	memset(result,0,sizeof(*result));
	return ipcbus_read_property(bus,path,"State",result)>=0;
}

static const char*iw_string(ipcbus_view state,const char*name){
	return ipcbus_view_string(ipcbus_view_get(state,name),NULL);
}

static int64_t iw_int(ipcbus_view state,const char*name){
	int64_t value=0;
	(void)ipcbus_view_int(ipcbus_view_get(state,name),&value);
	return value;
}

static void iw_escape(const char*text,size_t length){
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		if(c>=0x20&&c<0x7f&&c!='\\')putchar(c);
		else if(c=='\\')fputs("\\\\",stdout);
		else printf("\\x%02x",c);
	}
}

static unsigned iw_frequency_channel(int64_t frequency){
	if(frequency==2484)return 14;
	if(frequency>=2412&&frequency<=2472)return (unsigned)((frequency-2407)/5);
	if(frequency>=5000&&frequency<=5900)return (unsigned)((frequency-5000)/5);
	if(frequency>=5955)return (unsigned)((frequency-5950)/5);
	return 0;
}

static int iw_find_interface(int bus,const char*name,unsigned*number,char*path,size_t size){
	for(unsigned i=0;i<IW_MAX;i++){
		ipcbus_result state={0};
		const char*ifname;
		int used=snprintf(path,size,"/kernel/wireless/wlan%u",i);
		if(used<0||(size_t)used>=size)return ENAMETOOLONG;
		if(!iw_state(bus,path,&state))continue;
		ifname=iw_string(state.value,"ifname");
		if(ifname&&!strcmp(ifname,name)){
			*number=i;
			ipcbus_result_release(bus,&state);
			return 0;
		}
		ipcbus_result_release(bus,&state);
	}
	return ENODEV;
}

static void iw_interface_line(ipcbus_view state,unsigned number){
	const char*ifname=iw_string(state,"ifname");
	int64_t frequency=iw_int(state,"frequency");
	unsigned channel=iw_frequency_channel(frequency);
	printf("phy#%u\n\tInterface %s\n",number,ifname?:"?");
	if(frequency>0){
		printf("\t\tchannel %u (%lld MHz)",channel,(long long)frequency);
		if(frequency>=5955)printf(", width: 20 MHz");
		putchar('\n');
	}
}

static int iw_list_devices(int bus){
	for(unsigned i=0;i<IW_MAX;i++){
		char path[64];
		ipcbus_result state={0};
		snprintf(path,sizeof(path),"/kernel/wireless/wlan%u",i);
		if(!iw_state(bus,path,&state))continue;
		iw_interface_line(state.value,i);
		ipcbus_result_release(bus,&state);
	}
	return 0;
}

static int iw_interface_info(int bus,const char*name){
	char path[64];
	ipcbus_result state={0};
	unsigned number;
	const uint8_t*address;
	size_t length=0;
	int r;
	if((r=iw_find_interface(bus,name,&number,path,sizeof(path)))!=0)return r;
	if(!iw_state(bus,path,&state))return errno;
	printf("Interface %s\n",name);
	printf("\tifindex %u\n",if_nametoindex(name));
	printf("\taddr ");
	if((address=ipcbus_view_blob(ipcbus_view_get(state.value,"address"),&length))&&length==6){
		char text[18];
		net_mac(address,length,text,sizeof(text));
		puts(text);
	}else puts("unknown");
	printf("\ttype station\n");
	printf("\twiphy %u\n",number);
	ipcbus_result_release(bus,&state);
	return 0;
}

static bool iw_scan_find_ssid(int bus,const char*phy_path,const uint8_t bssid[6],
	int64_t frequency,char*out,size_t size){
	ipcbus_result result={0};
	ipcbus_shm_ref ref;
	bool found=false;
	void*address=NULL;
	if(ipcbus_call_method(bus,phy_path,"ScanResults",NULL,&result)<0)return false;
	if(!ipcbus_view_shm(ipcbus_view_get(result.value,"results"),&ref)||
	   ipcbus_shm_map(&ref,false,&address)<0)goto done;
	ipcbus_view list=ipcbus_view_root(address,ref.size,NULL);
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view bss=ipcbus_view_at(list,i);
		const uint8_t*found_bssid;
		const char*ssid;
		size_t bssid_length=0,ssid_length=0;
		int64_t found_frequency=0;
		found_bssid=ipcbus_view_blob(ipcbus_view_get(bss,"bssid"),&bssid_length);
		ssid=ipcbus_view_blob(ipcbus_view_get(bss,"ssid"),&ssid_length);
		(void)ipcbus_view_int(ipcbus_view_get(bss,"frequency"),&found_frequency);
		if(!found_bssid||bssid_length!=6||found_frequency!=frequency||
		   memcmp(found_bssid,bssid,6)||!ssid||ssid_length>=size)continue;
		memcpy(out,ssid,ssid_length),out[ssid_length]=0;
		found=true;
		break;
	}
	ipcbus_shm_unmap(&ref,address);
done:
	ipcbus_result_release(bus,&result);
	return found;
}

static int iw_link(int bus,const char*name){
	char path[64],phy_path[64],ssid[64];
	ipcbus_result state={0};
	unsigned number;
	const uint8_t*bssid;
	size_t length=0;
	int r;
	bool connected;
	if((r=iw_find_interface(bus,name,&number,path,sizeof(path)))!=0)return r;
	if(!iw_state(bus,path,&state))return errno;
	bssid=ipcbus_view_blob(ipcbus_view_get(state.value,"bssid"),&length);
	connected=bssid&&length==6;
	if(!ipcbus_view_bool(ipcbus_view_get(state.value,"authorized"),&connected))connected=false;
	if(!connected){
		puts("Not connected.");
		ipcbus_result_release(bus,&state);
		return 0;
	}
	char text[18];
	net_mac(bssid,6,text,sizeof(text));
	snprintf(phy_path,sizeof(phy_path),"/kernel/wireless/phy%u",number);
	printf("Connected to %s (on %s)\n",text,name);
	if(iw_scan_find_ssid(bus,phy_path,bssid,iw_int(state.value,"frequency"),ssid,sizeof(ssid)))
		printf("\tSSID: %s\n",ssid);
	printf("\tfreq: %lld\n",(long long)iw_int(state.value,"frequency"));
	printf("\tauthentication: %s\n",iw_string(state.value,"authentication")?:"unknown");
	ipcbus_result_release(bus,&state);
	return 0;
}

static int iw_scan(int bus,const char*name,const char*ssid){
	char path[64],phy_path[64];
	ipcbus_result result={0},shm={0};
	unsigned number;
	ipcbus_writer writer;
	ipcbus_shm_ref ref;
	iw_scan_wait wait={0};
	int subscription;
	void*address=NULL;
	int r=0;
	if((r=iw_find_interface(bus,name,&number,path,sizeof(path)))!=0)return r;
	snprintf(phy_path,sizeof(phy_path),"/kernel/wireless/phy%u",number);
	if((subscription=ipcbus_subscribe(bus,path,"Events",iw_scan_event,
		&wait))<0)return errno;
	(void)subscription;
	ipcbus_writer_init(&writer,NULL,0);
	if(ssid){
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"ssid");
		ipcbus_write_string(&writer,ssid);
		ipcbus_write_map_end(&writer);
	}
	r=ipcbus_call_method_writer(bus,phy_path,"Scan",&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0){r=errno;ipcbus_close(subscription);return r;}
	if(result.status<0){r=-result.status;ipcbus_result_release(bus,&result);ipcbus_close(subscription);return r;}
	ipcbus_result_release(bus,&result);
	{
		uint64_t deadline=net_now_ms()+IW_SCAN_TIMEOUT_MS;
		while(!wait.done&&net_now_ms()<deadline){
			uint64_t now=net_now_ms(),left=deadline>now?deadline-now:0;
			if(ipcbus_poll(bus,left>INT_MAX?INT_MAX:(int)left)<0&&
			   errno!=EINTR){r=errno;break;}
		}
	}
	ipcbus_close(subscription);
	if(r)return r;
	if(!wait.done)return ETIMEDOUT;
	if(wait.error)return wait.error;
	if(wait.status)return wait.status<0?-wait.status:wait.status;
	if(ipcbus_call_method(bus,phy_path,"ScanResults",NULL,&shm)<0)return errno;
	if(!ipcbus_view_shm(ipcbus_view_get(shm.value,"results"),&ref)||
	   ipcbus_shm_map(&ref,false,&address)<0){r=errno;goto done;}
	ipcbus_view list=ipcbus_view_root(address,ref.size,NULL);
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view bss=ipcbus_view_at(list,i);
		size_t bssid_length=0,ssid_length=0;
		const uint8_t*bssid=ipcbus_view_blob(ipcbus_view_get(bss,"bssid"),&bssid_length);
		const char*name_value=ipcbus_view_blob(ipcbus_view_get(bss,"ssid"),&ssid_length);
		int64_t frequency=0,signal=0,capability=0;
		(void)ipcbus_view_int(ipcbus_view_get(bss,"frequency"),&frequency);
		(void)ipcbus_view_int(ipcbus_view_get(bss,"signal_mbm"),&signal);
		(void)ipcbus_view_int(ipcbus_view_get(bss,"capability"),&capability);
		if(!bssid||bssid_length!=6||!name_value)continue;
		printf("BSS %02x:%02x:%02x:%02x:%02x:%02x (on %s)\n",
			bssid[0],bssid[1],bssid[2],bssid[3],bssid[4],bssid[5],name);
		printf("\tlast seen: %lld ms ago\n",(long long)iw_int(bss,"age_ms"));
		printf("\tfreq: %lld\n",(long long)frequency);
		printf("\tsignal: %.2f dBm\n",(double)signal/100.0);
		printf("\tcapability: %s%s\n",(capability&1)?"ESS ":"",(capability&16)?"Privacy":"");
		printf("\tSSID: ");{
			size_t name_length;
			const char*value=ipcbus_view_blob(ipcbus_view_get(bss,"ssid"),&name_length);
			iw_escape(value,name_length);
		}
		putchar('\n');
	}
	ipcbus_shm_unmap(&ref,address);
	r=0;
done:
	ipcbus_result_release(bus,&shm);
	return r;
}

static int iw_list_phys(int bus){
	for(unsigned i=0;i<IW_MAX;i++){
		char path[64];
		ipcbus_result result={0};
		snprintf(path,sizeof(path),"/kernel/wireless/phy%u",i);
		if(ipcbus_read_property(bus,path,"Info",&result)<0)continue;
		printf("Wiphy phy%u\n",i);
		ipcbus_result_release(bus,&result);
		if(ipcbus_read_property(bus,path,"Regulatory",&result)==0){
			for(size_t j=0;j<ipcbus_view_count(result.value);j++){
				ipcbus_view channel=ipcbus_view_at(result.value,j);
				int64_t frequency=0,power=0,flags=0;
				(void)ipcbus_view_int(ipcbus_view_get(channel,"frequency"),&frequency);
				(void)ipcbus_view_int(ipcbus_view_get(channel,"max_power_dbm"),&power);
				(void)ipcbus_view_int(ipcbus_view_get(channel,"flags"),&flags);
				printf("\t* %lld MHz [%u] (%.1f dBm)%s\n",(long long)frequency,
					iw_frequency_channel(frequency),(double)power/100.0,
					(flags&1)?" (disabled)":"");
			}
			ipcbus_result_release(bus,&result);
		}
	}
	return 0;
}

int iw_main(int argc,char**argv){
	int argument=1,bus,r=0;
	const char*command,*object=NULL,*ssid=NULL;
	if(argc>1&&(!strcmp(argv[1],"-h")||!strcmp(argv[1],"--help"))){iw_usage();return 0;}
	if(argument<argc&&!strcmp(argv[argument],"dev")){
		argument++;
		if(argument>=argc){if((bus=ipcbus_create())<0)return net_perror("ipcbus"),1;r=iw_list_devices(bus),ipcbus_destroy(bus);return r?1:0;}
		object=argv[argument++];
		command=argument<argc?argv[argument++]:"info";
		if(argument<argc)ssid=argv[argument++];
		if(argument!=argc){iw_usage();return 1;}
		if(strcmp(command,"info")&&strcmp(command,"link")&&strcmp(command,"scan")){
			iw_usage();return 1;
		}
		if((bus=ipcbus_create())<0)return net_perror("ipcbus"),1;
		if(!strcmp(command,"info"))r=iw_interface_info(bus,object);
		else if(!strcmp(command,"link"))r=iw_link(bus,object);
		else r=iw_scan(bus,object,ssid);
		ipcbus_destroy(bus);
	}else if(argument<argc&&!strcmp(argv[argument],"phy")){
		if(argument+1!=argc){iw_usage();return 1;}
		if((bus=ipcbus_create())<0)return net_perror("ipcbus"),1;
		r=iw_list_phys(bus),ipcbus_destroy(bus);
	}else if(argument<argc&&!strcmp(argv[argument],"list")){
		if(argument+1!=argc){iw_usage();return 1;}
		if((bus=ipcbus_create())<0)return net_perror("ipcbus"),1;
		r=iw_list_phys(bus),ipcbus_destroy(bus);
	}else{
		iw_usage();return 1;
	}
	if(r)net_error("%s: %s",object?object:"wireless",strerror(r));
	return r?1:0;
}
