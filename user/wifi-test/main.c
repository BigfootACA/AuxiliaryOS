/* SPDX-License-Identifier: GPL-2.0-only */
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<stdbool.h>
#include<errno.h>
#include<unistd.h>
#include<time.h>
#include<sys/wait.h>
#include<ipcbus.h>

static const char*path="/kernel/wireless/wlan0";
static bool scanned,associated,leased,bad;
static bool connected,rejected,disconnected;
static uint64_t sequence;
static unsigned checks;
#define CHECK(_expr) do{checks++;if(!(_expr)){printf("FAIL wireless userspace line %u: %s (%s)\n",__LINE__,#_expr,strerror(errno));goto out;}}while(0)

static uint64_t now_ms(void){
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC,&ts);
	return (uint64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}

static void on_event(int bus,int sub,const ipcbus_message*msg,void*priv){
	(void)bus;(void)sub;(void)priv;
	if(msg->type==IPCBUS_MSG_LOST){bad=true;return;}
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	const char*type=ipcbus_view_string(ipcbus_view_get(msg->value,"type"),NULL);
	int64_t seq,status;
	if(!type||!ipcbus_view_int(ipcbus_view_get(msg->value,"sequence"),&seq)||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"status"),&status)||seq<=0||(uint64_t)seq<=sequence){bad=true;return;}
	sequence=seq;
	if(!strcmp(type,"ScanDone"))scanned=!status;
	if(!strcmp(type,"Associate"))associated=!status;
	if(!strcmp(type,"Connected"))connected=!status;
	if(!strcmp(type,"ConnectFailed"))rejected=true;
	if(!strcmp(type,"Disconnected"))disconnected=true;
}

static void on_dhcp(int bus,int sub,const ipcbus_message*msg,void*priv){
	(void)bus;(void)sub;(void)priv;
	const char*state=ipcbus_view_string(ipcbus_view_get(msg->value,"state"),NULL);
	const char*iface=ipcbus_view_string(ipcbus_view_get(msg->value,"interface"),NULL);
	if(state&&iface&&!strcmp(state,"bound")&&!strcmp(iface,"wlan0"))leased=true;
}

static bool wait_event(int bus,bool*ready){
	uint64_t deadline=now_ms()+5000;
	while(!*ready&&!bad&&now_ms()<deadline)
		if(ipcbus_poll(bus,100)<0)return false;
	return *ready&&!bad;
}

static int call_at(int bus,const char*obj,const char*method,ipcbus_value*args){
	ipcbus_result result={0};
	if(ipcbus_call_method(bus,obj,method,args,&result))return errno;
	int r=result.status;
	ipcbus_result_release(bus,&result);
	return r;
}

static int call(int bus,const char*method,ipcbus_value*args){return call_at(bus,path,method,args);}

static bool run_ping(void){
	int status;
	pid_t pid=fork();
	if(pid<0)return false;
	if(!pid){
		char*const args[]={"ping","-c","1","-W","2","-I","wlan0","10.77.0.1",NULL};
		execv("/usr/bin/ping",args);
		_exit(127);
	}
	while(waitpid(pid,&status,0)<0)if(errno!=EINTR)return false;
	return WIFEXITED(status)&&!WEXITSTATUS(status);
}

static int connect_test(int argc,char**argv){
	const char*security="open",*password="password";
	bool reject=false,h2e=false,reconnect=false,protocol_failure=false,raw=false;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--psk"))security="psk";
		else if(!strcmp(argv[i],"--sha256"))security="psk-sha256";
		else if(!strcmp(argv[i],"--pmk")){security="psk";raw=true;}
		else if(!strcmp(argv[i],"--sae"))security="sae";
		else if(!strcmp(argv[i],"--h2e")){security="sae";h2e=true;}
		else if(!strcmp(argv[i],"--reject")){reject=true;password="badpassword";}
		else if(!strcmp(argv[i],"--reconnect"))reconnect=true;
		else if(!strcmp(argv[i],"--protocol-reject")){reject=true;protocol_failure=true;}
		else if(strcmp(argv[i],"--open"))return 2;
	}
	int bus=-1,result=1;
	ipcbus_value*args=NULL,*dhcp=NULL;
	ipcbus_result res={0};
	bool have_res=false;
	CHECK((bus=ipcbus_create())>=0);
	CHECK(ipcbus_subscribe(bus,path,"Events",on_event,NULL)>=0);
	CHECK(ipcbus_subscribe(bus,"/kernel/network","DhcpChanged",on_dhcp,NULL)>=0);
	CHECK((args=ipcbus_value_map()));
	ipcbus_value_set(args,"ssid",ipcbus_value_blob("aux-hwsim",9));
	ipcbus_value_set(args,"security",ipcbus_value_string(security));
	ipcbus_value_set(args,"reconnect",ipcbus_value_bool(reconnect));
	ipcbus_value_set(args,"h2e",ipcbus_value_bool(h2e));
	if(strcmp(security,"open")){
		static const uint8_t pmk[]={0x99,0x0a,0xca,0xec,0xdc,0xb5,0x79,0xb8,
			0x93,0xfc,0x85,0xc4,0xcd,0x11,0x16,0x08,0x18,0x3c,0xc2,0x7e,
			0x0c,0xf8,0xd8,0xa2,0x2b,0x88,0xdd,0x3c,0xb4,0xa7,0x41,0xbc};
		ipcbus_value*cred=ipcbus_value_map();
		CHECK(cred);
		ipcbus_value_set(cred,"type",ipcbus_value_string(raw?"pmk":"passphrase"));
		uint8_t key[32];memcpy(key,pmk,32);if(reject)key[0]^=1;
		ipcbus_value_set(cred,"value",ipcbus_value_blob(raw?(const void*)key:password,raw?32:strlen(password)));
		memset(key,0,sizeof(key));
		ipcbus_value_set(args,"credential",cred);
	}
	CHECK(!call(bus,"Connect",args));
	/* Closing the controller must leave the kernel exchange alive. */
	ipcbus_destroy(bus);
	CHECK((bus=ipcbus_create())>=0);
	CHECK(ipcbus_subscribe(bus,path,"Events",on_event,NULL)>=0);
	CHECK(ipcbus_subscribe(bus,"/kernel/network","DhcpChanged",on_dhcp,NULL)>=0);
	uint64_t deadline=now_ms()+15000;
	while(!connected&&!rejected&&now_ms()<deadline){
		CHECK(!ipcbus_read_property(bus,path,"State",&res));have_res=true;
		const char*state=ipcbus_view_string(ipcbus_view_get(res.value,"authentication"),NULL);
		int64_t error=0;
		if(state&&!strcmp(state,"connected"))connected=true;
		if(ipcbus_view_int(ipcbus_view_get(res.value,"error"),&error)&&error)rejected=true;
		ipcbus_result_release(bus,&res);have_res=false;
		if(!connected&&!rejected)CHECK(ipcbus_poll(bus,100)>=0);
	}
	if(reject){
		CHECK(rejected&&!connected);
		CHECK(!ipcbus_read_property(bus,path,"State",&res));have_res=true;
		bool authorized=true;
		CHECK(ipcbus_view_bool(ipcbus_view_get(res.value,"authorized"),&authorized)&&!authorized);
		printf("RSN %s: %s rejected\n",security,protocol_failure?"invalid token":"wrong password");
		result=0;goto out;
	}
	CHECK(connected&&!rejected);
	CHECK((dhcp=ipcbus_value_map()));
	ipcbus_value_set(dhcp,"interface",ipcbus_value_string("wlan0"));
	CHECK(!call_at(bus,"/kernel/network","DhcpStart",dhcp));
	CHECK(wait_event(bus,&leased));
	CHECK(run_ping());
	printf("RSN %s: kernel authentication, DHCP and ping passed\n",security);
	if(!strcmp(security,"sae")){
		CHECK(wait_event(bus,&disconnected));
		printf("RSN sae: authenticated BIP disconnect received\n");
		if(reconnect){
			connected=false;
			CHECK(wait_event(bus,&connected));
			printf("RSN sae: reconnect passed\n");
		}
	}
	result=0;
out:
	if(have_res)ipcbus_result_release(bus,&res);
	if(bus>=0){
		if(dhcp)call_at(bus,"/kernel/network","DhcpStop",dhcp);
		call(bus,"Disconnect",NULL);ipcbus_destroy(bus);
	}
	ipcbus_value_free(args);ipcbus_value_free(dhcp);
	printf("RSN control: %u checks, %u failures\n",checks,result);
	return result;
}

static int scan_results(void){
	int bus=-1,result=1;
	ipcbus_result res={0};
	ipcbus_shm_ref shared={.fd=-1};
	void*map=NULL;
	bool have_res=false;
	CHECK((bus=ipcbus_create())>=0);
	CHECK(!ipcbus_call_method(bus,path,"ScanResults",NULL,&res));
	have_res=true;
	CHECK(!res.status);
	CHECK(ipcbus_view_take_shm(ipcbus_view_get(res.value,"results"),&shared)>=0&&!shared.writable);
	ipcbus_result_release(bus,&res);have_res=false;
	CHECK(!ipcbus_shm_map(&shared,false,&map)&&!ipcbus_value_check(map,shared.size,NULL));
	ipcbus_view list=ipcbus_view_root(map,shared.size,NULL);
	CHECK(ipcbus_view_type(list)==IPCBUS_TYPE_ARRAY&&ipcbus_view_count(list)<=64);
	printf("%zu BSS results\n",ipcbus_view_count(list));
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view bss=ipcbus_view_at(list,i),name=ipcbus_view_get(bss,"ssid");
		size_t n_addr=0,n_ssid=0;
		const uint8_t*addr=ipcbus_view_blob(ipcbus_view_get(bss,"bssid"),&n_addr);
		const uint8_t*ssid=ipcbus_view_blob(name,&n_ssid);
		int64_t frequency,signal;
		CHECK(addr&&n_addr==6&&ipcbus_view_type(name)==IPCBUS_TYPE_BLOB&&n_ssid<=32);
		CHECK(ipcbus_view_int(ipcbus_view_get(bss,"frequency"),&frequency));
		CHECK(ipcbus_view_int(ipcbus_view_get(bss,"signal_mbm"),&signal));
		printf("BSS %02x:%02x:%02x:%02x:%02x:%02x frequency=%lld signal=%lld ssid-hex=",
			addr[0],addr[1],addr[2],addr[3],addr[4],addr[5],(long long)frequency,(long long)signal);
		for(size_t j=0;j<n_ssid;j++)printf("%02x",ssid[j]);
		putchar('\n');
	}
	result=0;
out:
	if(have_res)ipcbus_result_release(bus,&res);
	if(map)ipcbus_shm_unmap(&shared,map);
	if(shared.fd>=0)close(shared.fd);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--scan-results"))return scan_results();
	if(argc>1)return connect_test(argc,argv);
	int bus=-1,other=-1,result=1;
	ipcbus_value*args=NULL,*dhcp=NULL;
	ipcbus_result res={0};
	bool have_res=false;
	ipcbus_shm_ref shared={.fd=-1};
	void*map=NULL;
	uint8_t bssid[6];
	ipcbus_value*bss_args=NULL;
	CHECK((bus=ipcbus_create())>=0);
	CHECK((other=ipcbus_create())>=0);
	CHECK(ipcbus_subscribe(bus,path,"Events",on_event,NULL)>=0);
	CHECK(ipcbus_subscribe(bus,"/kernel/network","DhcpChanged",on_dhcp,NULL)>=0);
	CHECK(!call(bus,"Claim",NULL));
	CHECK(call(other,"Claim",NULL)==EBUSY);
	CHECK(!call(bus,"Scan",NULL));
	CHECK(wait_event(bus,&scanned));
	CHECK(!ipcbus_call_method(bus,path,"ScanResults",NULL,&res));
	have_res=true;
	CHECK(!res.status);
	CHECK(ipcbus_view_take_shm(ipcbus_view_get(res.value,"results"),&shared)>=0&&!shared.writable);
	ipcbus_result_release(bus,&res);have_res=false;
	CHECK(!ipcbus_shm_map(&shared,false,&map));
	CHECK(!ipcbus_value_check(map,shared.size,NULL));
	ipcbus_view list=ipcbus_view_root(map,shared.size,NULL);
	CHECK(ipcbus_view_count(list)==1);
	ipcbus_view bss=ipcbus_view_at(list,0);
	size_t len=0;
	const uint8_t*ssid=ipcbus_view_blob(ipcbus_view_get(bss,"ssid"),&len);
	CHECK(ssid&&len==9&&!memcmp(ssid,"aux-hwsim",9));
	const uint8_t*addr=ipcbus_view_blob(ipcbus_view_get(bss,"bssid"),&len);
	CHECK(addr&&len==6);memcpy(bssid,addr,6);
	void*writable=NULL;
	CHECK(ipcbus_shm_map(&shared,true,&writable)<0&&errno==EACCES);
	CHECK(write(shared.fd,"x",1)<0);
	printf("wireless scan: aux-hwsim at 2412 MHz, immutable SHM snapshot\n");
	CHECK((bss_args=ipcbus_value_map()));
	ipcbus_value_set(bss_args,"bssid",ipcbus_value_blob(bssid,6));
	ipcbus_value_set(bss_args,"frequency",ipcbus_value_int(2412));
	CHECK(!call(bus,"Connect",bss_args));
	CHECK(wait_event(bus,&associated));
	CHECK(!ipcbus_read_property(bus,path,"State",&res));have_res=true;
	bool authorized=false;
	CHECK(ipcbus_view_bool(ipcbus_view_get(res.value,"authorized"),&authorized)&&authorized);
	ipcbus_result_release(bus,&res);have_res=false;
	CHECK((dhcp=ipcbus_value_map()));
	ipcbus_value_set(dhcp,"interface",ipcbus_value_string("wlan0"));
	CHECK(!call_at(bus,"/kernel/network","DhcpStart",dhcp));
	CHECK(wait_event(bus,&leased));
	CHECK(run_ping());
	CHECK(!call_at(bus,"/kernel/network","DhcpStop",dhcp));
	CHECK(!call(bus,"Disconnect",NULL));
	scanned=false;
	CHECK(!call(bus,"Scan",NULL));
	CHECK(wait_event(bus,&scanned));
	CHECK(!ipcbus_value_check(map,shared.size,NULL)&&!memcmp(ssid,"aux-hwsim",9));
	ipcbus_destroy(bus);bus=-1;
	CHECK(!call(other,"Claim",NULL));
	CHECK(!ipcbus_read_property(other,path,"State",&res));have_res=true;
	const char*state=ipcbus_view_string(ipcbus_view_get(res.value,"state"),NULL);
	CHECK(state&&!strcmp(state,"idle"));
	ipcbus_result_release(other,&res);have_res=false;
	CHECK(!call(other,"Release",NULL));
	result=0;
out:
	if(have_res)ipcbus_result_release(bus>=0?bus:other,&res);
	if(map)ipcbus_shm_unmap(&shared,map);
	if(shared.fd>=0)close(shared.fd);
	ipcbus_value_free(args);
	ipcbus_value_free(bss_args);
	if(bus>=0&&dhcp)call_at(bus,"/kernel/network","DhcpStop",dhcp);
	ipcbus_value_free(dhcp);
	if(bus>=0)ipcbus_destroy(bus);
	if(other>=0)ipcbus_destroy(other);
	printf("wireless userspace: %u checks, %u failures\n",checks,result);
	return result;
}
