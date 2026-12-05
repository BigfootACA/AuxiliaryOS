/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include"shared/network.h"
#include<ipcbus.h>
#include<limits.h>

#define IW_MAX 32U
#define IW_SCAN_TIMEOUT_MS 15000U

typedef struct iw_scan_wait{
	bool done;
	int64_t cookie;
	int status;
	int error;
}iw_scan_wait;

static void iw_scan_event(int bus,int sub,const ipcbus_message*msg,void*data){
	iw_scan_wait*wait=data;
	int64_t status=0,cookie;
	bool scanning;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST){
		wait->error=msg->error?:ENOTCONN;
		wait->done=true;
		return;
	}
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"scan_cookie"),&cookie)||cookie!=wait->cookie)return;
	if(!ipcbus_view_bool(ipcbus_view_get(msg->value,"scanning"),&scanning)||scanning)return;
	if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(msg->value,"last_error"),"code"),&status))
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

static int iw_radios(int bus,unsigned*ids,size_t*count){
	ipcbus_result res={0};
	if(ipcbus_read_property(bus,NETD_BUS_PATH "/Wifi","Items",&res)<0)return errno;
	ipcbus_view rows=ipcbus_view_get(res.value,"Items");
	int e=0;
	*count=0;
	if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY)e=EPROTO;
	for(size_t i=0;!e&&i<ipcbus_view_count(rows);i++){
		const char*id=iw_string(ipcbus_view_at(rows,i),"id");
		if(!id||strncmp(id,"wphy",4)||!id[4]||id[4+strspn(id+4,"0123456789")]){e=EPROTO;break;}
		errno=0;
		unsigned long n=strtoul(id+4,NULL,10);
		if(errno||n>UINT_MAX){e=ERANGE;break;}
		if(*count==IW_MAX){e=EOVERFLOW;break;}
		ids[(*count)++]=(unsigned)n;
	}
	ipcbus_result_release(bus,&res);
	return e;
}

static int iw_find_interface(int bus,const char*name,unsigned*number,char*path,size_t size){
	unsigned ids[IW_MAX];
	size_t count=0;
	int err=iw_radios(bus,ids,&count);
	if(err)return err;
	for(size_t index=0;index<count;index++){
		unsigned i=ids[index];
		ipcbus_result state={0};
		const char*ifname;
		int used=snprintf(path,size,NETD_BUS_PATH "/Wifi/wphy%u",i);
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
	unsigned ids[IW_MAX];
	size_t count;
	int err=iw_radios(bus,ids,&count);
	if(err)return err;
	for(size_t index=0;index<count;index++){
		unsigned i=ids[index];
		char path[64];
		ipcbus_result state={0};
		snprintf(path,sizeof(path),NETD_BUS_PATH "/Wifi/wphy%u",i);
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
	const char*mac=iw_string(state.value,"address");
	uint8_t bytes[6];
	if(mac&&!net_parse_hardware(mac,bytes,sizeof(bytes))){
		address=bytes;length=6;
		char text[18];
		net_mac(address,length,text,sizeof(text));
		puts(text);
	}else puts("unknown");
	printf("\ttype station\n");
	printf("\twiphy %u\n",number);
	ipcbus_result_release(bus,&state);
	return 0;
}

static int iw_link(int bus,const char*name){
	char path[64];
	ipcbus_result state={0};
	unsigned number;
	const uint8_t*bssid;
	size_t length=0;
	int r;
	bool connected;
	if((r=iw_find_interface(bus,name,&number,path,sizeof(path)))!=0)return r;
	if(!iw_state(bus,path,&state))return errno;
	const char*mac=iw_string(state.value,"bssid");
	uint8_t bytes[6];
	if(mac&&!net_parse_hardware(mac,bytes,sizeof(bytes)))length=6;
	bssid=bytes;
	connected=bssid&&length==6;
	if(!ipcbus_view_bool(ipcbus_view_get(state.value,"authorized"),&connected))connected=false;
	if(!connected||length!=6){
		puts("Not connected.");
		ipcbus_result_release(bus,&state);
		return 0;
	}
	char text[18];
	net_mac(bssid,6,text,sizeof(text));
	printf("Connected to %s (on %s)\n",text,name);
	uint8_t ssid[32];
	size_t ssid_length=0;
	const char*hex=iw_string(state.value,"ssid_hex");
	if(hex&&!net_hex_decode(hex,ssid,sizeof(ssid),&ssid_length)&&ssid_length){
		fputs("\tSSID: ",stdout);
		iw_escape((const char*)ssid,ssid_length);putchar('\n');
	}
	printf("\tfreq: %lld\n",(long long)iw_int(state.value,"frequency"));
	printf("\tauthentication: %s\n",iw_string(state.value,"authentication")?:"unknown");
	ipcbus_result_release(bus,&state);
	return 0;
}

/* The scan may finish before Scan returns its cookie, so its event went unmatched. */
static void iw_scan_settled(int bus,const char*path,iw_scan_wait*wait){
	ipcbus_result state;
	bool scanning=true;
	int64_t cookie=0,status=0;
	if(!iw_state(bus,path,&state))
		return;
	if(state.status>=0&&ipcbus_view_int(ipcbus_view_get(state.value,"scan_cookie"),&cookie)&&
		cookie==wait->cookie&&ipcbus_view_bool(ipcbus_view_get(state.value,"scanning"),&scanning)&&
		!scanning){
		if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_get(state.value,"last_error"),"code"),&status))
			wait->status=(int)status;
		wait->done=true;
	}
	ipcbus_result_release(bus,&state);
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
	snprintf(phy_path,sizeof(phy_path),NETD_BUS_PATH "/Wifi/wphy%u",number);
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
	if(result.status>=0&&!ipcbus_view_int(ipcbus_view_get(result.value,"scan_cookie"),&wait.cookie))result.status=-EPROTO;
	if(result.status<0){r=-result.status;ipcbus_result_release(bus,&result);ipcbus_close(subscription);return r;}
	ipcbus_result_release(bus,&result);
	iw_scan_settled(bus,path,&wait);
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
	unsigned ids[IW_MAX];
	size_t count;
	int err=iw_radios(bus,ids,&count);
	if(err)return err;
	for(size_t index=0;index<count;index++){
		unsigned i=ids[index];
		char path[64];
		ipcbus_result result={0};
		snprintf(path,sizeof(path),NETD_BUS_PATH "/Wifi/wphy%u",i);
		if(ipcbus_read_property(bus,path,"Info",&result)<0)continue;
		printf("Wiphy phy%u\n",i);
		{
			ipcbus_view regulatory=ipcbus_view_get(result.value,"regulatory");
			for(size_t j=0;j<ipcbus_view_count(regulatory);j++){
				ipcbus_view channel=ipcbus_view_at(regulatory,j);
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
