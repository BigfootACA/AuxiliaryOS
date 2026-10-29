/* SPDX-License-Identifier: GPL-2.0-only */
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<errno.h>
#include<unistd.h>
#include<time.h>
#include<sys/wait.h>
#include<termios.h>
#include<ipcbus.h>

static const char*path="/kernel/wireless/wlan0";
static bool scanned,associated,bad;
static bool connected,rejected,disconnected;
static int connection_status;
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
	if(!strcmp(type,"ConnectFailed")){rejected=true;connection_status=status;}
	if(!strcmp(type,"Disconnected"))disconnected=true;
}

static bool wait_event(int bus,bool*ready){
	uint64_t deadline=now_ms()+5000;
	while(!*ready&&!bad&&now_ms()<deadline){
		uint64_t left=deadline-now_ms();
		if(ipcbus_poll(bus,left>INT_MAX?INT_MAX:(int)left)<0&&
		   errno!=EINTR)return false;
	}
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
	ipcbus_value*args=NULL;
	ipcbus_result res={0};
	bool have_res=false;
	CHECK((bus=ipcbus_create())>=0);
	CHECK(ipcbus_subscribe(bus,path,"Events",on_event,NULL)>=0);
	CHECK((args=ipcbus_value_map()));
	ipcbus_value_set(args,"ssid",ipcbus_value_blob("aux-hwsim",9));
	ipcbus_value_set(args,"security",ipcbus_value_string(security));
	ipcbus_value_set(args,"reconnect",ipcbus_value_bool(reconnect));
	if(h2e)ipcbus_value_set(args,"h2e",ipcbus_value_bool(true));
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
	uint64_t deadline=now_ms()+15000;
	while(!connected&&!rejected&&now_ms()<deadline){
		CHECK(!ipcbus_read_property(bus,path,"State",&res));have_res=true;
		const char*state=ipcbus_view_string(ipcbus_view_get(res.value,"authentication"),NULL);
		int64_t error=0;
		if(state&&!strcmp(state,"connected"))connected=true;
		if(ipcbus_view_int(ipcbus_view_get(res.value,"error"),&error)&&error)rejected=true;
		ipcbus_result_release(bus,&res);have_res=false;
		if(!connected&&!rejected){
			uint64_t left=deadline-now_ms();
			CHECK(ipcbus_poll(bus,left>INT_MAX?INT_MAX:(int)left)>=0||
				errno==EINTR);
		}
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
	printf("RSN %s: kernel authentication passed\n",security);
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
		call(bus,"Disconnect",NULL);ipcbus_destroy(bus);
	}
	ipcbus_value_free(args);
	printf("RSN control: %u checks, %u failures\n",checks,result);
	return result;
}

static unsigned get_le16(const uint8_t*p){return p[0]|(unsigned)p[1]<<8;}

static void print_suite(const uint8_t*p,bool akm){
	static const char*const ciphers[]={
		[1]="WEP40",[2]="TKIP",[4]="CCMP128",[5]="WEP104",[6]="BIP-CMAC128",
		[8]="GCMP128",[9]="GCMP256",[10]="CCMP256",[11]="BIP-GMAC128",
		[12]="BIP-GMAC256",[13]="BIP-CMAC256",
	};
	static const char*const akms[]={
		[1]="802.1X",[2]="PSK",[3]="FT-802.1X",[4]="FT-PSK",[5]="802.1X-SHA256",
		[6]="PSK-SHA256",[8]="SAE",[9]="FT-SAE",[11]="SuiteB",[12]="SuiteB192",[18]="OWE",
	};
	const char*name=NULL;
	if(!memcmp(p,"\x00\x0f\xac",3)||!memcmp(p,"\x00\x50\xf2",3)){
		if(akm&&p[3]<sizeof(akms)/sizeof(*akms))name=akms[p[3]];
		if(!akm&&p[3]<sizeof(ciphers)/sizeof(*ciphers))name=ciphers[p[3]];
	}
	if(name)fputs(name,stdout);
	else printf("%02x:%02x:%02x:%u",p[0],p[1],p[2],p[3]);
}

static void print_security(const uint8_t*ies,size_t length,bool privacy){
	bool found=false;
	while(length>=2&&ies[1]<=length-2){
		size_t n=ies[1],step=n+2;
		const uint8_t*p=ies+2;
		bool rsn=ies[0]==48,wpa=ies[0]==221&&n>=4&&!memcmp(p,"\x00\x50\xf2\x01",4);
		if(!rsn&&!wpa)goto next;
		if(found)putchar('+');
		found=true;
		printf("%s[",rsn?"RSN":"WPA");
		if(wpa)p+=4,n-=4;
		if(n<8||get_le16(p)!=1)goto malformed;
		fputs("group=",stdout);print_suite(p+2,false);
		p+=6,n-=6;
		for(unsigned kind=0;kind<2;kind++){
			if(n<2)goto malformed;
			unsigned count=get_le16(p);
			p+=2,n-=2;
			if(!count||count>n/4)goto malformed;
			fputs(kind?";AKM=":";pairwise=",stdout);
			for(unsigned i=0;i<count;i++,p+=4,n-=4){
				if(i)putchar(',');
				print_suite(p,kind!=0);
			}
		}
		if(rsn&&n>=2)printf(";MFPC=%u;MFPR=%u",!!(get_le16(p)&128),!!(get_le16(p)&64));
		putchar(']');
		goto next;
malformed:
		fputs("malformed]",stdout);
next:
		ies+=step,length-=step;
	}
	if(!found)fputs(privacy?"WEP/privacy":"open",stdout);
}

static bool print_bss(ipcbus_view bss){
	size_t address_len=0,ssid_len=0,ie_len=0;
	const uint8_t*address=ipcbus_view_blob(ipcbus_view_get(bss,"bssid"),&address_len);
	const uint8_t*ssid=ipcbus_view_blob(ipcbus_view_get(bss,"ssid"),&ssid_len);
	const uint8_t*ies=ipcbus_view_blob(ipcbus_view_get(bss,"ies"),&ie_len);
	int64_t freq,signal,capability,age=0;
	if(!address||address_len!=6||!ssid||ssid_len>32||(!ies&&ie_len))return false;
	if(!ipcbus_view_int(ipcbus_view_get(bss,"frequency"),&freq)||
		!ipcbus_view_int(ipcbus_view_get(bss,"signal_mbm"),&signal)||
		!ipcbus_view_int(ipcbus_view_get(bss,"capability"),&capability))return false;
	unsigned channel=freq==2484?14:freq>=2412&&freq<=2472?(freq-2407)/5:
		freq>=4910&&freq<=4980?(freq-4000)/5:freq>=5000&&freq<5935?(freq-5000)/5:
		freq==5935?2:freq>=5955&&freq<=7115?(freq-5950)/5:0;
	int64_t power=signal<0?-signal:signal;
	printf("%02x:%02x:%02x:%02x:%02x:%02x channel=%u %lld MHz %s%lld.%02lld dBm SSID=\"",
		address[0],address[1],address[2],address[3],address[4],address[5],channel,
		(long long)freq,signal<0?"-":"",(long long)(power/100),(long long)(power%100));
	for(size_t n=0;n<ssid_len;n++){
		unsigned c=ssid[n];
		if(c>=32&&c<=126&&c!='\\'&&c!='"')putchar(c);
		else printf("\\x%02x",c);
	}
	fputs("\" security=",stdout);
	print_security(ies,ie_len,capability&16);
	if(ipcbus_view_int(ipcbus_view_get(bss,"age_ms"),&age))
		printf(" age_ms=%lld",(long long)age);
	putchar('\n');
	return true;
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
	for(size_t i=0;i<ipcbus_view_count(list);i++)CHECK(print_bss(ipcbus_view_at(list,i)));
	result=0;
out:
	if(have_res)ipcbus_result_release(bus,&res);
	if(map)ipcbus_shm_unmap(&shared,map);
	if(shared.fd>=0)close(shared.fd);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static int scan_test(int argc,char**argv){
	int bus=-1,result=1;
	ipcbus_result reply={0};
	ipcbus_shm_ref shared={.fd=-1};
	ipcbus_writer w;
	void*map=NULL;
	bool have_reply=false,passive=false,band2=false;
	const char*ssid=NULL;
	for(int i=2;i<argc;i++){
		if(!strcmp(argv[i],"--ssid")&&!ssid&&i+1<argc){
			ssid=argv[++i];
			if(!*ssid||strlen(ssid)>32)return 2;
		}else if(!strcmp(argv[i],"--passive")&&!passive)passive=true;
		else if(!strcmp(argv[i],"--band-2ghz")&&!band2)band2=true;
		else return 2;
	}
	ipcbus_writer_init(&w,NULL,0);
	CHECK((bus=ipcbus_create())>=0);
	CHECK(ipcbus_subscribe(bus,path,"Events",on_event,NULL)>=0);
	CHECK(!call(bus,"Claim",NULL));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"active");ipcbus_write_bool(&w,!passive);
	if(ssid){ipcbus_write_key(&w,"ssid");ipcbus_write_string(&w,ssid);}
	if(band2){
		CHECK(!ipcbus_read_property(bus,"/kernel/wireless/phy0","Regulatory",&reply));
		have_reply=true;
		CHECK(!reply.status&&ipcbus_view_type(reply.value)==IPCBUS_TYPE_ARRAY);
		unsigned channels=0;
		ipcbus_write_key(&w,"frequencies");ipcbus_write_array_begin(&w);
		for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
			ipcbus_view ch=ipcbus_view_at(reply.value,i);
			int64_t freq,flags;
			CHECK(ipcbus_view_int(ipcbus_view_get(ch,"frequency"),&freq));
			CHECK(ipcbus_view_int(ipcbus_view_get(ch,"flags"),&flags));
			/* Regulatory bit 0 excludes disabled channels. */
			if(freq<2412||freq>2484||(flags&1))continue;
			ipcbus_write_int(&w,freq);channels++;
		}
		ipcbus_write_array_end(&w);
		ipcbus_result_release(bus,&reply),have_reply=false;
		CHECK(channels);
		printf("wireless scan: %u allowed 2.4 GHz channels\n",channels);
	}
	ipcbus_write_map_end(&w);
	printf("wireless scan request: active=%u ssid_length=%zu band=%s\n",!passive,
		ssid?strlen(ssid):0,band2?"2.4GHz":"all");
	CHECK(!ipcbus_call_method_writer(bus,path,"Scan",&w,&reply));
	have_reply=true;
	CHECK(!reply.status);
	ipcbus_result_release(bus,&reply),have_reply=false;
	uint64_t deadline=now_ms()+30000;
	while(!scanned&&!bad&&now_ms()<deadline)CHECK(ipcbus_poll(bus,100)>=0);
	CHECK(scanned&&!bad);
	CHECK(!ipcbus_call_method(bus,path,"ScanResults",NULL,&reply));
	have_reply=true;
	CHECK(!reply.status);
	CHECK(ipcbus_view_take_shm(ipcbus_view_get(reply.value,"results"),&shared)>=0&&!shared.writable);
	ipcbus_result_release(bus,&reply),have_reply=false;
	CHECK(!ipcbus_shm_map(&shared,false,&map));
	CHECK(!ipcbus_value_check(map,shared.size,NULL));
	ipcbus_view list=ipcbus_view_root(map,shared.size,NULL);
	CHECK(ipcbus_view_type(list)==IPCBUS_TYPE_ARRAY);
	printf("wireless scan: %zu BSS records\n",ipcbus_view_count(list));
	for(size_t i=0;i<ipcbus_view_count(list);i++)CHECK(print_bss(ipcbus_view_at(list,i)));
	result=0;
out:
	if(have_reply)ipcbus_result_release(bus,&reply);
	if(map)ipcbus_shm_unmap(&shared,map);
	if(shared.fd>=0)close(shared.fd);
	if(bus>=0)ipcbus_destroy(bus);
	ipcbus_writer_fini(&w);
	return result;
}

static int connect_request(int bus,const char*ssid,const char*security,unsigned frequency,
	const char*password,size_t len){
	uint64_t storage[128]={0};
	ipcbus_writer w;
	ipcbus_result res={0};
	int r;
	ipcbus_writer_init(&w,storage,sizeof(storage));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ssid");ipcbus_write_string(&w,ssid);
	ipcbus_write_key(&w,"security");ipcbus_write_string(&w,security);
	ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,frequency);
	ipcbus_write_key(&w,"reconnect");ipcbus_write_bool(&w,false);
	ipcbus_write_key(&w,"credential");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"passphrase");
	ipcbus_write_key(&w,"value");ipcbus_write_blob(&w,password,len);
	ipcbus_write_map_end(&w);ipcbus_write_map_end(&w);
	if(ipcbus_call_method_writer(bus,path,"Connect",&w,&res))r=errno;
	else{r=res.status;ipcbus_result_release(bus,&res);}
	explicit_bzero(storage,sizeof(storage));
	ipcbus_writer_fini(&w);
	return r;
}

static __attribute__((noinline)) int connect_file(int argc,char**argv){
	char ssid[33]={0},password[65]={0},line[128]={0},*end;
	bool valid=true,have_ssid=false,have_password=false;
	int bus=-1,result=1;
	if(argc!=4)return 2;
	unsigned long frequency=strtoul(argv[3],&end,10);
	if(!*argv[3]||*end||!frequency||frequency>UINT32_MAX)return 2;
	FILE*f=fopen(argv[2],"r");
	if(!f)return 1;
	while(fgets(line,sizeof(line),f)){
		size_t n=strcspn(line,"\r\n");
		line[n]=0;
		if(!strncmp(line,"ssid=",5)&&n>5&&n<=37&&!have_ssid){
			memcpy(ssid,line+5,n-5);have_ssid=true;
		}else if(!strncmp(line,"psk=",4)&&n>=12&&n<=67&&!have_password){
			memcpy(password,line+4,n-4);have_password=true;
		}else valid=false;
		explicit_bzero(line,sizeof(line));
	}
	valid=valid&&!ferror(f)&&have_ssid&&have_password;
	fclose(f);
	if(unlink(argv[2]))valid=false;
	if(!valid)goto out;
	if((bus=ipcbus_create())<0)goto out;
	if(ipcbus_subscribe(bus,path,"Events",on_event,NULL)<0)goto out;
	for(unsigned attempt=0;attempt<2;attempt++){
		const char*security=attempt?"psk":"sae";
		connected=rejected=false;connection_status=0;
		int r=connect_request(bus,ssid,security,frequency,password,strlen(password));
		uint64_t deadline=now_ms()+45000;
		while(!r&&!connected&&!rejected&&!bad&&now_ms()<deadline)
			if(ipcbus_poll(bus,100)<0)r=errno;
		if(!r&&connected&&!bad){
			ipcbus_result res={0};
			bool authorized=false;
			if(!ipcbus_read_property(bus,path,"State",&res)){
				ipcbus_view_bool(ipcbus_view_get(res.value,"authorized"),&authorized);
				ipcbus_result_release(bus,&res);
			}
			if(authorized){printf("%s: associated, four-way handshake complete\n",security);result=0;break;}
		}
		int status=r?:connection_status?:ETIMEDOUT;
		fprintf(stderr,"%s connection failed: %s (%d)\n",security,strerror(status),status);
		call(bus,"Disconnect",NULL);
		if(bad)break;
	}
out:
	explicit_bzero(ssid,sizeof(ssid));
	explicit_bzero(password,sizeof(password));
	explicit_bzero(line,sizeof(line));
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

static __attribute__((noinline)) int connect_ap(int argc,char**argv){
	if(argc!=4||!strlen(argv[2])||strlen(argv[2])>32)return 2;
	char*end;
	unsigned long frequency=strtoul(argv[3],&end,10);
	if(*end||!frequency||frequency>UINT32_MAX)return 2;
	struct termios saved,quiet;
	char password[65]={0};
	uint64_t storage[128]={0};
	ipcbus_writer w;
	ipcbus_result res={0};
	int bus=-1,result=1;
	if(tcgetattr(0,&saved))return 1;
	quiet=saved;
	quiet.c_lflag=(quiet.c_lflag|ICANON)&~(ECHO|ECHONL);
	if(tcsetattr(0,TCSAFLUSH,&quiet))return 1;
	fputs("Passphrase (echo disabled): ",stdout);fflush(stdout);
	bool read_ok=fgets(password,sizeof(password),stdin)!=NULL;
	int restored=tcsetattr(0,TCSAFLUSH,&saved);
	putchar('\n');
	ipcbus_writer_init(&w,storage,sizeof(storage));
	if(!read_ok||restored)goto out;
	size_t len=strcspn(password,"\r\n");
	if(len<8||len>63||!password[len])goto out;
	if((bus=ipcbus_create())<0)goto out;
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ssid");ipcbus_write_string(&w,argv[2]);
	ipcbus_write_key(&w,"security");ipcbus_write_string(&w,"psk");
	ipcbus_write_key(&w,"frequency");ipcbus_write_int(&w,frequency);
	ipcbus_write_key(&w,"reconnect");ipcbus_write_bool(&w,false);
	ipcbus_write_key(&w,"credential");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"passphrase");
	ipcbus_write_key(&w,"value");ipcbus_write_blob(&w,password,len);
	ipcbus_write_map_end(&w);ipcbus_write_map_end(&w);
	if(!ipcbus_call_method_writer(bus,path,"Connect",&w,&res)){
		result=res.status?1:0;
		if(res.status)fprintf(stderr,"Connect: %s\n",strerror(res.status));
		ipcbus_result_release(bus,&res);
	}
out:
	explicit_bzero(password,sizeof(password));
	explicit_bzero(storage,sizeof(storage));
	ipcbus_writer_fini(&w);
	if(bus>=0)ipcbus_destroy(bus);
	return result;
}

int wifi_test_main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--scan-results"))return scan_results();
	if(argc>1&&!strcmp(argv[1],"--connect-file"))return connect_file(argc,argv);
	if(argc>1&&!strcmp(argv[1],"--connect"))return connect_ap(argc,argv);
	if(argc>1&&!strcmp(argv[1],"--scan"))return scan_test(argc,argv);
	if(argc>1)return connect_test(argc,argv);
	int bus=-1,other=-1,result=1;
	ipcbus_value*args=NULL;
	ipcbus_result res={0};
	bool have_res=false;
	ipcbus_shm_ref shared={.fd=-1};
	void*map=NULL;
	uint8_t bssid[6];
	ipcbus_value*bss_args=NULL;
	CHECK((bus=ipcbus_create())>=0);
	CHECK((other=ipcbus_create())>=0);
	CHECK(ipcbus_subscribe(bus,path,"Events",on_event,NULL)>=0);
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
	if(bus>=0)ipcbus_destroy(bus);
	if(other>=0)ipcbus_destroy(other);
	printf("wireless userspace: %u checks, %u failures\n",checks,result);
	return result;
}
