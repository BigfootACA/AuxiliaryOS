/*
 * SPDX-License-Identifier: ISC
 *
 * Small NTPv4 client/server for the nettools applet container. The clock
 * filter follows the same four-timestamp model used by BusyBox/OpenNTPD.
 */
#include"nettools.h"
#include<netdb.h>
#include<poll.h>
#include<signal.h>
#include<sys/resource.h>
#include<sys/timex.h>
#include<sys/wait.h>
#include<time.h>
#include<strings.h>
#include<aux-log.h>
#include<ipcbus.h>
#include<ipcbus-value.h>
#include<generated/build-info.h>
#include<mbedtls/md5.h>
#include<mbedtls/sha1.h>
#ifdef CONFIG_SELFTEST
#include"tests/tests.h"
#endif

#define NTP_PORT "123"
#define NTP_BUS_PATH "/system/time"
#define NTP_NETWORK_BUS "/system/network"
#define NTP_PACKET_SIZE 48
#define NTP_UNIX_EPOCH UINT64_C(2208988800)
#define NTP_QUERY_TIMEOUT_MS 3000U
#define NTP_RETRY_INTERVAL_MS 8000U
#define NTP_POLL_INTERVAL_MS 64000U
#define NTP_MAX_PEERS 32U
#define NTP_MAX_KEYS 64U
#define NTP_MD5_DIGEST_SIZE 16U
#define NTP_SHA1_DIGEST_SIZE 20U
#define NTP_MAX_KEY_SIZE 20U
#define NTP_STEP_THRESHOLD_NS INT64_C(500000000)
#define NTP_MAX_OFFSET_NS INT64_C(86400000000000)
#define NTP_AGREEMENT_NS INT64_C(1000000000)
#define NTP_SYNCED_MAX_NS INT64_C(500000000)
#define NTP_BUILD_WINDOW_BEFORE_NS (INT64_C(86400)*INT64_C(1000000000))
#define NTP_BUILD_WINDOW_AFTER_NS \
	(INT64_C(20)*INT64_C(365)*INT64_C(86400)*INT64_C(1000000000))
#define NTP_RTC_ANCHOR_NS (INT64_C(86400)*INT64_C(1000000000))
#define NTP_RESTEP_ROUNDS 3U
#define NTP_SERVICE_RETRY_MS 2000U
#define NTP_NETWORK_RETRY_MS 2000U

static const char*const ntp_default_service_peers[]={
	"0.pool.ntp.org",
	"1.pool.ntp.org",
	"2.pool.ntp.org",
	"3.pool.ntp.org",
};

typedef struct ntp_timestamp{
	uint32_t seconds;
	uint32_t fraction;
}cdecl_attr_packed ntp_timestamp;

typedef struct ntp_packet{
	uint8_t status;
	uint8_t stratum;
	int8_t poll;
	int8_t precision;
	uint32_t root_delay;
	uint32_t root_dispersion;
	uint32_t reference_id;
	ntp_timestamp reference;
	ntp_timestamp originate;
	ntp_timestamp receive;
	ntp_timestamp transmit;
}cdecl_attr_packed ntp_packet;

static_assert(sizeof(ntp_packet)==NTP_PACKET_SIZE,"NTP packet ABI mismatch");

typedef enum ntp_key_type{
	NTP_KEY_MD5,
	NTP_KEY_SHA1,
}ntp_key_type;

typedef struct ntp_key{
	uint32_t id;
	ntp_key_type type;
	uint8_t length;
	uint8_t value[NTP_MAX_KEY_SIZE];
}ntp_key;

typedef struct ntp_wire_packet{
	ntp_packet packet;
	uint32_t key_id;
	uint8_t digest[NTP_SHA1_DIGEST_SIZE];
}ntp_wire_packet;

static_assert(sizeof(ntp_wire_packet)==NTP_PACKET_SIZE+4+NTP_SHA1_DIGEST_SIZE,
	"authenticated NTP packet ABI mismatch");

typedef struct ntp_peer{
	char*name;
	uint32_t key_id;
}ntp_peer;

typedef struct ntp_sample{
	int64_t offset_ns;
	int64_t delay_ns;
	uint8_t stratum;
	uint32_t reference_id;
	const char*peer;
	char address[INET6_ADDRSTRLEN];
}ntp_sample;

typedef enum ntp_offset_action{
	NTP_OFFSET_REJECT,
	NTP_OFFSET_SLEW,
	NTP_OFFSET_STEP,
}ntp_offset_action;

typedef struct ntp_policy{
	bool service_mode;
	bool synchronized;
	bool verified;
	bool rtc_valid;
	bool allow_restep;
	time_t now;
	time_t build;
	time_t rtc;
}ntp_policy;

typedef struct ntp_server_state{
	int sockets[2];
	unsigned socket_count;
	bool synchronized;
	uint8_t stratum;
	int64_t root_delay_ns;
	ntp_timestamp reference;
	const ntp_key*keys;
	unsigned key_count;
}ntp_server_state;

typedef struct ntp_service{
	int bus;
	int state_prop;
	int network_watch;
	const char*state_path;
	const char*network_path;
	uint64_t retry_at;
	uint64_t network_retry_at;
	bool online;
	bool network_known;
	bool network_changed;
	bool synchronized;
	bool verified;
	bool ready;
	bool have_sample;
	unsigned verified_large_rounds;
	bool rtc_anchor_loaded;
	bool rtc_anchor_valid;
	time_t rtc_anchor;
	bool rtc_pending;
	unsigned rtc_confirm_rounds;
	ntp_sample sample;
	char last_error[128];
}ntp_service;

typedef struct ntp_options{
	ntp_peer peers[NTP_MAX_PEERS];
	unsigned peer_count;
	ntp_key keys[NTP_MAX_KEYS];
	unsigned key_count;
	const char*interface;
	const char*script;
	const char*key_file;
	char*owned_key_file;
	unsigned verbose;
	bool foreground;
	bool quit;
	bool high_priority;
	bool query_only;
	bool listen;
	bool service_mode;
	ntp_service service;
}ntp_options;

static char*ntp_next_word(char**cursor);

static void ntp_log(int level,const char*fmt,...){
	va_list ap,copy;
	int saved=errno;
	va_start(ap,fmt);
	va_copy(copy,ap);
	if(aux_vlog(level,net_program,fmt,ap)<0){
		FILE*stream=level<=AUX_LOG_WARN?stderr:stdout;
		fprintf(stream,"%s: ",net_program);
		vfprintf(stream,fmt,copy);
		fputc('\n',stream);
	}
	va_end(copy);
	va_end(ap);
	errno=saved;
}

static void ntpd_help(void){
	puts("Usage: ntpd [OPTION...] [-p PEER]...\n\n"
	     "Synchronize the system clock with NTP peers and optionally serve NTP.\n\n"
	     "  -d, --debug             increase diagnostic output (repeatable)\n"
	     "  -n, --foreground        do not detach\n"
	     "  -q, --quit              set the clock once and exit\n"
	     "  -N, --high-priority     request high scheduling priority\n"
	     "  -w, --query-only        query peers without changing the clock\n"
	     "  -S, --script PROG       run PROG after a clock update\n"
	     "  -k, --keyfile FILE      read symmetric keys from FILE\n"
	     "  -p, --peer PEER         use PEER (may be repeated); keyno:ID:HOST\n"
	     "  -l, --listen            also serve NTP on UDP port 123\n"
	     "  -I, --interface IFACE   bind server sockets to IFACE\n"
	     "  -s, --service           wait for the network and publish time state\n"
	     "  -V, --version           display version information and exit\n"
	     "  -h, --help              display this help and exit\n\n"
	     "Without -p, server and pool entries are read from /etc/ntp.conf.\n"
	     "With -l and no configured peers, serve the local clock at stratum 1.");
}

static unsigned ntp_digest_size(const ntp_key*key){
	return key->type==NTP_KEY_MD5?NTP_MD5_DIGEST_SIZE:NTP_SHA1_DIGEST_SIZE;
}

static const ntp_key*ntp_find_key(
	const ntp_key*keys,unsigned count,uint32_t id
){
	for(unsigned i=0;i<count;i++)if(keys[i].id==id)return &keys[i];
	return NULL;
}

static bool ntp_digest_equal(const uint8_t*left,const uint8_t*right,size_t length){
	uint8_t difference=0;
	for(size_t i=0;i<length;i++)difference|=left[i]^right[i];
	return difference==0;
}

static int ntp_digest(
	const ntp_key*key,const ntp_packet*packet,uint8_t digest[NTP_SHA1_DIGEST_SIZE]
){
	uint8_t material[NTP_MAX_KEY_SIZE+NTP_PACKET_SIZE];
	int result;
	memcpy(material,key->value,key->length);
	memcpy(material+key->length,packet,sizeof(*packet));
	if(key->type==NTP_KEY_MD5)
		result=mbedtls_md5(material,key->length+sizeof(*packet),digest);
	else result=mbedtls_sha1(material,key->length+sizeof(*packet),digest);
	memzero(material,sizeof(material));
	return result;
}

static int ntp_parse_key_id(const char*text,uint32_t*id){
	uint32_t value;
	if(!net_parse_u32(text,&value,10)||!value||value>65535){errno=EINVAL;return -1;}
	*id=value;
	return 0;
}

static int ntp_hex_digit(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int ntp_decode_sha1_key(const char*text,uint8_t value[NTP_MAX_KEY_SIZE]){
	if(strlen(text)!=NTP_SHA1_DIGEST_SIZE*2){errno=EINVAL;return -1;}
	for(unsigned i=0;i<NTP_SHA1_DIGEST_SIZE;i++){
		int high=ntp_hex_digit(text[i*2]),low=ntp_hex_digit(text[i*2+1]);
		if(high<0||low<0){errno=EINVAL;return -1;}
		value[i]=(uint8_t)((high<<4)|low);
	}
	return 0;
}

static int ntp_add_key(
	ntp_options*options,const char*id_text,const char*type,const char*secret
){
	ntp_key*key;
	uint32_t id;
	if(!id_text||!type||!secret||ntp_parse_key_id(id_text,&id)<0)return -1;
	if(options->key_count>=NTP_MAX_KEYS){errno=E2BIG;return -1;}
	if(ntp_find_key(options->keys,options->key_count,id)){errno=EEXIST;return -1;}
	key=&options->keys[options->key_count];
	memzero(key,sizeof(*key));
	key->id=id;
	if(!strcasecmp(type,"M")||!strcasecmp(type,"MD5")){
		size_t length=strlen(secret);
		if(!length||length>16){errno=EINVAL;return -1;}
		key->type=NTP_KEY_MD5;
		key->length=(uint8_t)length;
		memcpy(key->value,secret,length);
	}else if(!strcasecmp(type,"SHA")||!strcasecmp(type,"SHA1")){
		key->type=NTP_KEY_SHA1;
		key->length=NTP_SHA1_DIGEST_SIZE;
		if(ntp_decode_sha1_key(secret,key->value)<0)return -1;
	}else{errno=EPROTONOSUPPORT;return -1;}
	options->key_count++;
	return 0;
}

static int ntp_load_keys(ntp_options*options,const char*path){
	const size_t capacity=16384;
	char*buffer=malloc(capacity),*line;
	size_t length;
	unsigned line_number=0;
	if(!buffer)return -1;
	if(net_read_file(path,buffer,capacity,&length)<0){
		memzero(buffer,capacity);free(buffer);return -1;
	}
	if(length+1==capacity){
		memzero(buffer,capacity);free(buffer);errno=EFBIG;return -1;
	}
	line=buffer;
	while(line&&*line){
		char*next=strchr(line,'\n'),*cursor=line;
		char*id_text,*type,*secret,*extra;
		line_number++;
		if(next)*next++=0;
		id_text=ntp_next_word(&cursor);
		type=ntp_next_word(&cursor);
		secret=ntp_next_word(&cursor);
		extra=ntp_next_word(&cursor);
		if(id_text&&(!type||!secret||extra||
		   ntp_add_key(options,id_text,type,secret)<0)){
			int saved=(!type||!secret||extra)?EINVAL:errno;
			net_error("%s:%u: invalid symmetric key: %s",path,line_number,strerror(saved));
			memzero(buffer,capacity);free(buffer);errno=saved;return -1;
		}
		line=next;
	}
	memzero(buffer,capacity);
	free(buffer);
	return 0;
}

static uint64_t ntp_now_ms(void){
	timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000ULL+(uint64_t)now.tv_nsec/1000000ULL;
}

static int64_t timespec_to_ns(const timespec*value){
	int64_t seconds;
	if(value->tv_sec>INT64_MAX/INT64_C(1000000000))return INT64_MAX;
	if(value->tv_sec<INT64_MIN/INT64_C(1000000000))return INT64_MIN;
	seconds=value->tv_sec*INT64_C(1000000000);
	if(value->tv_nsec>0&&seconds>INT64_MAX-value->tv_nsec)return INT64_MAX;
	if(value->tv_nsec<0&&seconds<INT64_MIN-value->tv_nsec)return INT64_MIN;
	return seconds+value->tv_nsec;
}

static int64_t ntp_add_i64(int64_t left,int64_t right){
	if(right>0&&left>INT64_MAX-right)return INT64_MAX;
	if(right<0&&left<INT64_MIN-right)return INT64_MIN;
	return left+right;
}

static int64_t ntp_sub_i64(int64_t left,int64_t right){
	if(right>0&&left<INT64_MIN+right)return INT64_MIN;
	if(right<0&&left>INT64_MAX+right)return INT64_MAX;
	return left-right;
}

static bool ntp_sample_metrics(
	int64_t t1,int64_t t2,int64_t t3,int64_t t4,
	int64_t*delay,int64_t*offset
){
	int64_t round_trip=ntp_sub_i64(t4,t1);
	int64_t processing=ntp_sub_i64(t3,t2);
	int64_t difference=ntp_sub_i64(round_trip,processing);
	if(t4<t1||t3<t2||difference<0)return false;
	*delay=difference;
	*offset=ntp_add_i64(ntp_sub_i64(t2,t1),ntp_sub_i64(t3,t4))/2;
	return true;
}

static bool ntp_sync_verified(
	bool query_only,bool quorum,bool unverified
){
	return !query_only&&quorum&&!unverified;
}

static bool ntp_sync_latched(
	bool synchronized,bool query_only,bool quorum,bool unverified
){
	return synchronized||ntp_sync_verified(query_only,quorum,unverified);
}

static uint64_t ntp_magnitude_i64(int64_t value){
	return value<0?(uint64_t)(-(value+1))+1:(uint64_t)value;
}

static int64_t ntp_seconds_to_ns(int64_t seconds){
	if(seconds>INT64_MAX/INT64_C(1000000000))return INT64_MAX;
	if(seconds<INT64_MIN/INT64_C(1000000000))return INT64_MIN;
	return seconds*INT64_C(1000000000);
}

static bool ntp_build_window_contains(int64_t value,time_t build){
	int64_t base=ntp_seconds_to_ns((int64_t)build);
	return value>=ntp_sub_i64(base,NTP_BUILD_WINDOW_BEFORE_NS)&&
		value<=ntp_add_i64(base,NTP_BUILD_WINDOW_AFTER_NS);
}

static bool ntp_verified_target_ok(int64_t offset,const ntp_policy*policy){
	int64_t target=ntp_add_i64(
		ntp_seconds_to_ns((int64_t)policy->now),offset);
	int64_t rtc;
	if(!ntp_build_window_contains(target,policy->build))return false;
	if(!policy->rtc_valid)return true;
	rtc=ntp_seconds_to_ns((int64_t)policy->rtc);
	return ntp_magnitude_i64(ntp_sub_i64(target,rtc))<=
		(uint64_t)NTP_RTC_ANCHOR_NS;
}

static bool ntp_restep_ready(unsigned*rounds){
	if(++*rounds<NTP_RESTEP_ROUNDS)return false;
	*rounds=0;
	return true;
}

#ifdef CONFIG_SELFTEST
static bool ntpd_test_rtc_override;
static time_t ntpd_test_rtc_override_value;
#endif

static bool ntp_read_rtc(time_t*value){
#ifdef CONFIG_SELFTEST
	if(ntpd_test_rtc_override){
		*value=ntpd_test_rtc_override_value;
		return true;
	}
#endif
	int bus=ipcbus_create();
	ipcbus_list_cursor cursor={0};
	bool found=false;
	if(bus<0)return false;
	while(!cursor.done&&!found){
		ipcbus_result listing={0};
		if(ipcbus_list_page(bus,"/kernel/rtc",&cursor,&listing)<0)break;
		for(size_t i=0;i<ipcbus_view_count(listing.value)&&!found;i++){
			ipcbus_view row=ipcbus_view_at(listing.value,i);
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			ipcbus_result result={0};
			int64_t seconds;
			bool valid=false;
			if(!path||ipcbus_read_property(bus,path,"Time",&result)<0)continue;
			if(ipcbus_view_bool(ipcbus_view_get(result.value,"valid"),&valid)&&valid&&
			   ipcbus_view_int(ipcbus_view_get(result.value,"unix_sec"),&seconds)&&
			   seconds>0){
				*value=(time_t)seconds;
				found=(long long)*value==seconds;
			}
			ipcbus_result_release(bus,&result);
		}
		ipcbus_result_release(bus,&listing);
	}
	ipcbus_destroy(bus);
	return found;
}

static void ntp_service_load_rtc_anchor(ntp_service*service,time_t build){
	time_t value=0;
	if(service->rtc_anchor_loaded)return;
	service->rtc_anchor_loaded=true;
	if(ntp_read_rtc(&value)&&
	   ntp_build_window_contains(ntp_seconds_to_ns((int64_t)value),build)){
		service->rtc_anchor_valid=true;
		service->rtc_anchor=value;
	}
}

static bool ntp_service_confirm(ntp_service*service,bool verified){
	if(!service->rtc_pending)return false;
	if(!verified){
		service->rtc_confirm_rounds=0;
		return false;
	}
	return ++service->rtc_confirm_rounds>=NTP_RESTEP_ROUNDS;
}

static ntp_offset_action ntp_offset_decision(
	int64_t offset,const ntp_policy*policy,bool*unverified
){
	uint64_t magnitude=ntp_magnitude_i64(offset);
	if(unverified)*unverified=false;
	if(!policy->service_mode){
		if(magnitude>(uint64_t)NTP_MAX_OFFSET_NS)return NTP_OFFSET_REJECT;
		return magnitude>=(uint64_t)NTP_STEP_THRESHOLD_NS?
			NTP_OFFSET_STEP:NTP_OFFSET_SLEW;
	}
	if(!policy->synchronized){
		if(policy->verified){
			if(!ntp_verified_target_ok(offset,policy))
				return NTP_OFFSET_REJECT;
			return magnitude>=(uint64_t)NTP_STEP_THRESHOLD_NS?
				NTP_OFFSET_STEP:NTP_OFFSET_SLEW;
		}
		if(magnitude>(uint64_t)NTP_SYNCED_MAX_NS)return NTP_OFFSET_REJECT;
		if(unverified)*unverified=true;
		return NTP_OFFSET_SLEW;
	}
	if(magnitude>(uint64_t)NTP_SYNCED_MAX_NS){
		if(policy->verified&&policy->allow_restep&&
		   ntp_verified_target_ok(offset,policy))return NTP_OFFSET_STEP;
		return NTP_OFFSET_REJECT;
	}
	return NTP_OFFSET_SLEW;
}

static timespec ns_to_timespec(int64_t value){
	timespec result={
		.tv_sec=value/INT64_C(1000000000),
		.tv_nsec=value%INT64_C(1000000000),
	};
	if(result.tv_nsec<0){result.tv_sec--;result.tv_nsec+=INT64_C(1000000000);}
	return result;
}

static ntp_timestamp ntp_timestamp_from_timespec(const timespec*value){
	uint64_t seconds=(uint64_t)(value->tv_sec+(time_t)NTP_UNIX_EPOCH);
	uint64_t fraction=(uint64_t)value->tv_nsec*UINT64_C(0x100000000)/1000000000ULL;
	ntp_timestamp result={
		.seconds=htonl((uint32_t)seconds),
		.fraction=htonl((uint32_t)fraction),
	};
	return result;
}

static int ntp_timestamp_to_ns(
	const ntp_timestamp*stamp,const timespec*local,int64_t*result
){
	uint64_t local_ntp=(uint64_t)(local->tv_sec+(time_t)NTP_UNIX_EPOCH);
	uint64_t era=local_ntp>>32;
	uint64_t candidate=(era<<32)|ntohl(stamp->seconds);
	uint32_t fraction=ntohl(stamp->fraction);
	uint64_t unix_seconds,nanoseconds;
	if(candidate+UINT64_C(0x80000000)<local_ntp)candidate+=UINT64_C(0x100000000);
	else if(candidate>local_ntp+UINT64_C(0x80000000)&&candidate>=UINT64_C(0x100000000))
		candidate-=UINT64_C(0x100000000);
	if(candidate<NTP_UNIX_EPOCH)return -1;
	unix_seconds=candidate-NTP_UNIX_EPOCH;
	if(unix_seconds>(uint64_t)INT64_MAX/1000000000ULL)return -1;
	nanoseconds=unix_seconds*1000000000ULL+
		(uint64_t)fraction*1000000000ULL/UINT64_C(0x100000000);
	if(nanoseconds>(uint64_t)INT64_MAX)return -1;
	*result=(int64_t)nanoseconds;
	return 0;
}

static bool ntp_timestamp_equal(const ntp_timestamp*a,const ntp_timestamp*b){
	return a->seconds==b->seconds&&a->fraction==b->fraction;
}

static bool ntp_timestamp_zero(const ntp_timestamp*value){
	return !value->seconds&&!value->fraction;
}

static void ntp_format_interval(int64_t nanoseconds,char*buffer,size_t length){
	uint64_t magnitude;
	const char*sign="";
	if(nanoseconds<0){
		sign="-";
		magnitude=(uint64_t)(-(nanoseconds+1))+1;
	}else magnitude=(uint64_t)nanoseconds;
	snprintf(buffer,length,"%s%"FMT_U64".%06"FMT_U64,
		sign,magnitude/1000000000ULL,(magnitude%1000000000ULL)/1000ULL);
}

static int ntp_add_peer(ntp_options*options,const char*name,uint32_t key_id){
	char*copy;
	if(!name||!*name||options->peer_count>=NTP_MAX_PEERS){errno=EINVAL;return -1;}
	copy=malloc(strlen(name)+1);
	if(!copy)return -1;
	strcpy(copy,name);
	options->peers[options->peer_count].name=copy;
	options->peers[options->peer_count++].key_id=key_id;
	return 0;
}

static int ntp_add_peer_argument(ntp_options*options,const char*argument){
	const char*host=argument;
	uint32_t key_id=0;
	if(argument&&!strncmp(argument,"keyno:",6)){
		const char*separator=strchr(argument+6,':');
		char id_text[16];
		size_t length=separator?(size_t)(separator-(argument+6)):0;
		if(!separator||!length||length>=sizeof(id_text)){errno=EINVAL;return -1;}
		memcpy(id_text,argument+6,length);
		id_text[length]=0;
		if(ntp_parse_key_id(id_text,&key_id)<0)return -1;
		host=separator+1;
	}
	return ntp_add_peer(options,host,key_id);
}

static void ntp_free_peers(ntp_options*options){
	for(unsigned i=0;i<options->peer_count;i++)free(options->peers[i].name);
	options->peer_count=0;
}

static bool ntp_loopback_peer(const ntp_peer*peer){
	struct in_addr v4;
	struct in6_addr v6;
	if(inet_pton(AF_INET,peer->name,&v4)==1)
		return ntohl(v4.s_addr)==INADDR_LOOPBACK;
	if(inet_pton(AF_INET6,peer->name,&v6)==1)
		return IN6_IS_ADDR_LOOPBACK(&v6);
	return false;
}

static bool ntp_has_loopback_peer(const ntp_options*options){
	for(unsigned i=0;i<options->peer_count;i++)
		if(ntp_loopback_peer(&options->peers[i]))return true;
	return false;
}

static int ntp_validate_peer_keys(const ntp_options*options){
	for(unsigned i=0;i<options->peer_count;i++){
		const ntp_peer*peer=&options->peers[i];
		if(peer->key_id&&!ntp_find_key(options->keys,options->key_count,peer->key_id)){
			net_error("peer '%s': symmetric key %u was not found",
				peer->name,(unsigned)peer->key_id);
			errno=ENOENT;
			return -1;
		}
	}
	return 0;
}

static char*ntp_next_word(char**cursor){
	char*start=*cursor;
	while(*start&&isspace((unsigned char)*start))start++;
	if(!*start||*start=='#'){*cursor=start+strlen(start);return NULL;}
	char*end=start;
	while(*end&&!isspace((unsigned char)*end)&&*end!='#')end++;
	if(*end){
		char separator=*end;
		*end++=0;
		if(separator=='#')end--;
	}
	*cursor=end;
	return start;
}

static int ntp_load_config(ntp_options*options){
	char*buffer,*line,*save;
	size_t length;
	if(!(buffer=malloc(8192)))return -1;
	if(net_read_file("/etc/ntp.conf",buffer,8192,&length)<0){
		free(buffer);
		if(errno==ENOENT)return 0;
		return -1;
	}
	if(length+1==8192){free(buffer);errno=EFBIG;return -1;}
	line=buffer;
	while(line&&*line){
		char*next=strchr(line,'\n');
		char*kind,*host,*modifier;
		uint32_t key_id=0;
		if(next)*next++=0;
		save=line;
		kind=ntp_next_word(&save);
		host=ntp_next_word(&save);
		if(kind&&host&&!strcmp(kind,"keys")){
			if(!options->key_file){
				options->owned_key_file=malloc(strlen(host)+1);
				if(!options->owned_key_file){free(buffer);return -1;}
				strcpy(options->owned_key_file,host);
				options->key_file=options->owned_key_file;
			}
		}else if(kind&&host&&(!strcmp(kind,"server")||!strcmp(kind,"pool"))){
			while((modifier=ntp_next_word(&save))){
				if(!strcmp(modifier,"key")){
					char*id_text=ntp_next_word(&save);
					if(!id_text||ntp_parse_key_id(id_text,&key_id)<0){
						free(buffer);return -1;
					}
				}
			}
			if(ntp_add_peer(options,host,key_id)<0){free(buffer);return -1;}
		}
		line=next;
	}
	free(buffer);
	return 0;
}

static int ntp_wait_readable(int fd,uint32_t milliseconds){
	uint64_t deadline=ntp_now_ms()+milliseconds;
	for(;;){
		struct pollfd ready={.fd=fd,.events=POLLIN};
		uint64_t now=ntp_now_ms();
		int timeout,result;
		if(now>=deadline)return 0;
		timeout=(int)MIN(deadline-now,(uint64_t)INT_MAX);
		result=poll(&ready,1,timeout?:1);
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return result;
		if(ready.revents&POLLNVAL){errno=EBADF;return -1;}
		if(ready.revents&(POLLIN|POLLERR|POLLHUP))return 1;
	}
}

static void ntp_address_text(
	const struct addrinfo*address,char*text,size_t size
){
	if(address->ai_family==AF_INET)
		(void)inet_ntop(AF_INET,
			&((const struct sockaddr_in*)address->ai_addr)->sin_addr,
			text,(socklen_t)size);
	else if(address->ai_family==AF_INET6)
		(void)inet_ntop(AF_INET6,
			&((const struct sockaddr_in6*)address->ai_addr)->sin6_addr,
			text,(socklen_t)size);
	else if(size)text[0]=0;
}

static int ntp_query_address(
	const ntp_peer*peer,const ntp_key*key,
	const struct addrinfo*address,ntp_sample*sample
){
	ntp_wire_packet request={0},response={0};
	ntp_packet*request_packet=&request.packet,*response_packet=&response.packet;
	timespec t1_time,t4_time;
	int64_t t1,t2,t3,t4,delay,offset;
	size_t request_length=sizeof(request.packet),expected_length;
	int fd,ready;
	ssize_t length;
	fd=socket(address->ai_family,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	if(fd<0)return -1;
	if(connect(fd,address->ai_addr,address->ai_addrlen)<0){close(fd);return -1;}
	request_packet->status=(uint8_t)((4U<<3)|3U);
	request_packet->poll=6;
	request_packet->precision=-20;
	if(clock_gettime(CLOCK_REALTIME,&t1_time)<0){close(fd);return -1;}
	request_packet->transmit=ntp_timestamp_from_timespec(&t1_time);
	if(key){
		request.key_id=htonl(key->id);
		if(ntp_digest(key,request_packet,request.digest)<0){close(fd);errno=EIO;return -1;}
		request_length+=sizeof(request.key_id)+ntp_digest_size(key);
	}
	if(send(fd,&request,request_length,0)!=(ssize_t)request_length){
		close(fd);return -1;
	}
	ready=ntp_wait_readable(fd,NTP_QUERY_TIMEOUT_MS);
	if(ready<=0){if(!ready)errno=ETIMEDOUT;close(fd);return -1;}
	length=recv(fd,&response,sizeof(response),MSG_TRUNC);
	if(clock_gettime(CLOCK_REALTIME,&t4_time)<0){close(fd);return -1;}
	close(fd);
	if(length<(ssize_t)sizeof(response.packet)){errno=EPROTO;return -1;}
	if(key){
		uint8_t digest[NTP_SHA1_DIGEST_SIZE];
		expected_length=sizeof(response.packet)+sizeof(response.key_id)+ntp_digest_size(key);
		if((size_t)length!=expected_length||ntohl(response.key_id)!=key->id||
		   ntp_digest(key,response_packet,digest)<0||
		   !ntp_digest_equal(digest,response.digest,ntp_digest_size(key))){
			errno=EACCES;return -1;
		}
	}else if((size_t)length!=sizeof(response.packet)){
		errno=EPROTO;return -1;
	}
	if((response_packet->status&7U)!=4U||((response_packet->status>>3)&7U)<3U||
	   ((response_packet->status>>3)&7U)>4U||
	   (response_packet->status>>6)==3U||response_packet->stratum==0||
	   response_packet->stratum>15||
	   !ntp_timestamp_equal(&response_packet->originate,&request_packet->transmit)||
	   ntp_timestamp_zero(&response_packet->receive)||
	   ntp_timestamp_zero(&response_packet->transmit)){
		errno=EPROTO;
		return -1;
	}
	t1=timespec_to_ns(&t1_time);
	t4=timespec_to_ns(&t4_time);
	if(ntp_timestamp_to_ns(&response_packet->receive,&t4_time,&t2)<0||
	   ntp_timestamp_to_ns(&response_packet->transmit,&t4_time,&t3)<0){
		errno=ERANGE;
		return -1;
	}
	if(!ntp_sample_metrics(t1,t2,t3,t4,&delay,&offset)){
		errno=EPROTO;
		return -1;
	}
	if(delay>INT64_C(10000000000)){
		errno=ERANGE;
		return -1;
	}
	sample->offset_ns=offset;
	sample->delay_ns=delay;
	sample->stratum=response_packet->stratum;
	sample->reference_id=ntohl(response_packet->reference_id);
	sample->peer=peer->name;
	ntp_address_text(address,sample->address,sizeof(sample->address));
	return 0;
}

static int ntp_query_peer(
	const ntp_options*options,const ntp_peer*peer,ntp_sample*sample
){
	struct addrinfo hints={
		.ai_family=AF_UNSPEC,
		.ai_socktype=SOCK_DGRAM,
		.ai_protocol=IPPROTO_UDP,
	},*addresses=NULL;
	const ntp_key*key=peer->key_id?
		ntp_find_key(options->keys,options->key_count,peer->key_id):NULL;
	int error=getaddrinfo(peer->name,NTP_PORT,&hints,&addresses),saved=EHOSTUNREACH;
	if(error){
		net_error("%s: %s",peer->name,gai_strerror(error));
		if(error==EAI_AGAIN)errno=EAGAIN;
		else if(error==EAI_MEMORY)errno=ENOMEM;
		else if(error==EAI_FAMILY)errno=EAFNOSUPPORT;
		else if(error==EAI_SYSTEM){if(!errno)errno=EIO;}
		else errno=EHOSTUNREACH;
		return -1;
	}
	for(struct addrinfo*at=addresses;at;at=at->ai_next){
		if(at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)continue;
		if(ntp_query_address(peer,key,at,sample)==0){freeaddrinfo(addresses);return 0;}
		saved=errno;
	}
	freeaddrinfo(addresses);
	errno=saved;
	return -1;
}

static int ntp_compare_offset(const ntp_sample*a,const ntp_sample*b){
	return a->offset_ns<b->offset_ns?-1:a->offset_ns>b->offset_ns?1:0;
}

static void ntp_sort_samples(ntp_sample*samples,unsigned count){
	for(unsigned i=1;i<count;i++){
		ntp_sample value=samples[i];
		unsigned j=i;
		while(j&&ntp_compare_offset(&value,&samples[j-1])<0){
			samples[j]=samples[j-1];j--;
		}
		samples[j]=value;
	}
}

static bool ntp_same_address(const ntp_sample*a,const ntp_sample*b){
	return a->address[0]&&b->address[0]&&!strcmp(a->address,b->address);
}

static bool ntp_independent_address(const ntp_sample*a,const ntp_sample*b){
	return a->address[0]&&b->address[0]&&
		strcmp(a->address,b->address)!=0;
}

static unsigned ntp_cluster_addresses(
	const ntp_sample*samples,const unsigned*indices,unsigned count
){
	unsigned distinct=0;
	for(unsigned i=0;i<count;i++){
		bool seen=false;
		if(!samples[indices[i]].address[0])continue;
		for(unsigned j=0;j<i&&!seen;j++)
			if(ntp_same_address(&samples[indices[i]],
			   &samples[indices[j]]))seen=true;
		if(!seen)distinct++;
	}
	return distinct;
}

static unsigned ntp_cluster_refids(
	const ntp_sample*samples,const unsigned*indices,unsigned count
){
	unsigned distinct=0;
	for(unsigned i=0;i<count;i++){
		bool seen=false;
		for(unsigned j=0;j<i&&!seen;j++)
			if(samples[indices[i]].reference_id==
			   samples[indices[j]].reference_id)seen=true;
		if(!seen)distinct++;
	}
	return distinct;
}

static bool ntp_samples_agree(const ntp_sample*a,const ntp_sample*b){
	uint64_t difference=ntp_magnitude_i64(
		ntp_sub_i64(a->offset_ns,b->offset_ns));
	int64_t sum=ntp_add_i64(a->delay_ns,b->delay_ns);
	uint64_t delay;
	if(a->delay_ns<0||b->delay_ns<0||sum<0)return false;
	delay=(uint64_t)sum/2;
	return difference<=(uint64_t)NTP_AGREEMENT_NS+delay;
}

static bool ntp_samples_independent(const ntp_sample*a,const ntp_sample*b){
	return ntp_independent_address(a,b)&&a->reference_id!=b->reference_id;
}

static int ntp_select_sample(
	ntp_sample*samples,unsigned count,ntp_sample*selected,bool*verified
){
	int64_t minimum_delay=INT64_MAX;
	int64_t best_delay=INT64_MAX;
	unsigned best_indices[NTP_MAX_PEERS];
	unsigned best_count=0;
	unsigned survivors=0;
	if(!count)return -1;
	ntp_sort_samples(samples,count);
	for(unsigned i=0;i<count;i++)for(unsigned j=i+1;j<count;j++){
		unsigned cluster[NTP_MAX_PEERS],cluster_count=0;
		int64_t delay=INT64_MAX;
		if(!ntp_samples_agree(&samples[i],&samples[j])||
		   !ntp_samples_independent(&samples[i],&samples[j]))continue;
		for(unsigned k=0;k<count;k++)if(k==i||k==j||
		   (ntp_samples_agree(&samples[k],&samples[i])&&
		    ntp_samples_agree(&samples[k],&samples[j]))){
			cluster[cluster_count++]=k;
			if(samples[k].delay_ns<delay)delay=samples[k].delay_ns;
		}
		if(ntp_cluster_addresses(samples,cluster,cluster_count)<2||
		   ntp_cluster_refids(samples,cluster,cluster_count)<2)continue;
		if(cluster_count>best_count||
		   (cluster_count==best_count&&delay<best_delay)){
			memcpy(best_indices,cluster,cluster_count*sizeof(*cluster));
			best_count=cluster_count;
			best_delay=delay;
		}
	}
	if(best_count){
		*selected=samples[best_indices[best_count/2]];
		selected->delay_ns=best_delay;
		if(verified)*verified=true;
		return 0;
	}
	for(unsigned i=0;i<count;i++)if(samples[i].delay_ns<minimum_delay)
		minimum_delay=samples[i].delay_ns;
	for(unsigned i=0;i<count;i++)if(
		samples[i].delay_ns<=minimum_delay+INT64_C(100000000)
	)samples[survivors++]=samples[i];
	ntp_sort_samples(samples,survivors);
	*selected=samples[survivors/2];
	selected->delay_ns=minimum_delay;
	if(verified)*verified=false;
	return 0;
}

static int ntp_run_script(const char*program){
	pid_t child;
	int status;
	char*const argv[]={"sh","-c",(char*)program,NULL};
	if(!program)return 0;
	child=fork();
	if(child<0)return -1;
	if(!child){execv("/bin/sh",argv);exit(127);}
	while(waitpid(child,&status,0)<0)if(errno!=EINTR)return -1;
	return WIFEXITED(status)?WEXITSTATUS(status):1;
}

#ifdef CONFIG_SELFTEST
static unsigned ntpd_test_clock_steps;
#endif

static int ntp_set_realtime(const timespec*target){
#ifdef CONFIG_SELFTEST
	ntpd_test_clock_steps++;
#endif
	return clock_settime(CLOCK_REALTIME,target);
}

static int ntp_step_realtime(int64_t offset){
	int64_t seconds=offset/INT64_C(1000000000);
	int64_t nanoseconds=offset%INT64_C(1000000000);
	struct timex adjustment;
	if(nanoseconds<0){seconds--;nanoseconds+=INT64_C(1000000000);}
	if(seconds>LONG_MAX||seconds<LONG_MIN)return errno=ERANGE,-1;
	memset(&adjustment,0,sizeof(adjustment));
	adjustment.modes=ADJ_SETOFFSET|ADJ_NANO;
	adjustment.time.tv_sec=(time_t)seconds;
	adjustment.time.tv_usec=nanoseconds;
	return adjtimex(&adjustment)<0?-1:0;
}

static int ntp_persist_rtc(void){
	timespec now;
	if(clock_gettime(CLOCK_REALTIME,&now)<0)return -1;
	return ntp_set_realtime(&now);
}

static int ntp_adjust_clock(
	const ntp_sample*sample,ntp_options*options,bool verified,
	bool*unverified
){
	timespec now;
	char offset[48],delay[48];
	ntp_policy policy;
	bool local_unverified=false;
	bool restep=false;
	bool stepped=false;
	time_t build=(time_t)CONFIG_BUILD_TIMESTAMP;
	time_t rtc=options->service.rtc_anchor;
	bool rtc_valid=options->service.rtc_anchor_valid;
	ntp_offset_action action;
	ntp_format_interval(sample->offset_ns,offset,sizeof(offset));
	ntp_format_interval(sample->delay_ns,delay,sizeof(delay));
	if(options->verbose||options->query_only)
		printf("ntpd: reply from %s: offset %s sec, delay %s sec, stratum %u\n",
			sample->peer,offset,delay,(unsigned)sample->stratum);
	if(clock_gettime(CLOCK_REALTIME,&now)<0)return -1;
	if(!options->query_only&&options->service_mode&&
	   options->service.synchronized&&verified&&
	   ntp_magnitude_i64(sample->offset_ns)>(uint64_t)NTP_SYNCED_MAX_NS)
		restep=ntp_restep_ready(&options->service.verified_large_rounds);
	else options->service.verified_large_rounds=0;
	policy=(ntp_policy){
		.service_mode=options->service_mode,
		.synchronized=options->service.synchronized,
		.verified=verified,
		.rtc_valid=rtc_valid,
		.allow_restep=restep,
		.now=now.tv_sec,
		.build=build,
		.rtc=rtc,
	};
	action=ntp_offset_decision(sample->offset_ns,&policy,&local_unverified);
	if(unverified)*unverified=local_unverified;
	if(options->query_only)return 0;
	if(action==NTP_OFFSET_REJECT){
		net_error("refusing clock offset %s seconds",offset);
		options->service.rtc_confirm_rounds=0;
		errno=ERANGE;
		return -1;
	}
	if(action==NTP_OFFSET_STEP){
		if(restep)
			ntp_log(AUX_LOG_WARN,
				"verified quorum re-stepping clock by %s seconds",
				offset);
		ntp_log(AUX_LOG_NOTICE,"stepping clock by %s seconds",offset);
		if(options->service_mode){
			if(ntp_step_realtime(sample->offset_ns)<0)return -1;
			stepped=true;
			options->service.rtc_pending=true;
			options->service.rtc_confirm_rounds=0;
		}else{
			timespec target=ns_to_timespec(ntp_add_i64(
				timespec_to_ns(&now),sample->offset_ns));
			if(ntp_set_realtime(&target)<0)return -1;
		}
	}else{
		struct timex adjustment={
			.modes=ADJ_NANO|ADJ_OFFSET|ADJ_STATUS|ADJ_TIMECONST|
				ADJ_MAXERROR|ADJ_ESTERROR,
			.offset=(long)sample->offset_ns,
			.maxerror=(long)MIN(sample->delay_ns/1000,(int64_t)LONG_MAX),
			.esterror=(long)MIN(sample->delay_ns/2000,(int64_t)LONG_MAX),
			.status=STA_PLL,
			.constant=4,
		};
		if(adjtimex(&adjustment)<0)return -1;
	}
	if(!options->query_only&&options->service_mode&&!stepped&&
	   options->service.rtc_pending){
		if(ntp_service_confirm(&options->service,verified)){
			if(ntp_persist_rtc()<0)net_perror("persist RTC");
			else{
				options->service.rtc_pending=false;
				options->service.rtc_confirm_rounds=0;
			}
		}
	}
	if(options->script&&ntp_run_script(options->script)!=0)
		net_error("script '%s' failed",options->script);
	return 0;
}

static int ntp_service_publish(
	ntp_service*service,const char*state,const char*error
){
	ipcbus_writer writer;
	int result;
	if(service->state_prop<0)return 0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"state");
	ipcbus_write_string(&writer,state);
	ipcbus_write_key(&writer,"online");
	ipcbus_write_bool(&writer,service->online);
	ipcbus_write_key(&writer,"synchronized");
	ipcbus_write_bool(&writer,service->synchronized);
	ipcbus_write_key(&writer,"verified");
	ipcbus_write_bool(&writer,service->verified);
	if(service->have_sample){
		ipcbus_write_key(&writer,"stratum");
		ipcbus_write_int(&writer,service->sample.stratum);
		ipcbus_write_key(&writer,"peer");
		ipcbus_write_string(&writer,service->sample.peer);
		ipcbus_write_key(&writer,"offset_ns");
		ipcbus_write_int(&writer,service->sample.offset_ns);
		ipcbus_write_key(&writer,"delay_ns");
		ipcbus_write_int(&writer,service->sample.delay_ns);
	}
	if(error&&*error){
		ipcbus_write_key(&writer,"last_error");
		ipcbus_write_string(&writer,error);
	}
	ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;result=-1;}
	else result=ipcbus_property_set_writer(service->state_prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static void ntp_service_network_set(ntp_service*service,bool online){
	if(!service->network_known||service->online!=online)
		service->network_changed=true;
	service->online=online;
	service->network_known=true;
	service->network_retry_at=0;
}

static void ntp_service_network_unknown(ntp_service*service){
	if(service->network_known||service->online)service->network_changed=true;
	service->online=false;
	service->network_known=false;
	service->network_retry_at=ntp_now_ms()+NTP_NETWORK_RETRY_MS;
}

static void ntp_service_network_view(ntp_service*service,ipcbus_view value){
	bool online4=false,online6=false,known;
	known=ipcbus_view_bool(ipcbus_view_get(value,"online4"),&online4);
	if(ipcbus_view_bool(ipcbus_view_get(value,"online6"),&online6))
		known=true;
	if(known)ntp_service_network_set(service,online4||online6);
	else ntp_service_network_unknown(service);
}

static void ntp_service_network_refresh(ntp_service*service){
	ipcbus_result res={0};
	if(service->bus<0||!service->network_path){
		ntp_service_network_unknown(service);
		return;
	}
	if(ipcbus_read_property(service->bus,service->network_path,"State",&res)<0||
	   res.status<0){
		ipcbus_result_release(service->bus,&res);
		ntp_service_network_unknown(service);
		return;
	}
	ntp_service_network_view(service,res.value);
	ipcbus_result_release(service->bus,&res);
}

static void ntp_service_network_event(
	int bus,int subscription,const ipcbus_message*message,void*data
){
	ntp_service*service=data;
	(void)bus;(void)subscription;
	if(message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_HANGUP){
		ntp_service_network_refresh(service);
		return;
	}
	if(message->type!=IPCBUS_MSG_UP&&message->type!=IPCBUS_MSG_CHANGED)return;
	ntp_service_network_view(service,message->value);
}

#ifdef CONFIG_SELFTEST
static unsigned ntpd_test_open_failures;
#endif

static void ntp_service_error(ntp_options*options,int error){
	ntp_service*service=&options->service;
	if(service->state_prop<0)return;
	strlcpy(service->last_error,strerror(error?:EIO),
		sizeof(service->last_error));
	(void)ntp_service_publish(service,"error",service->last_error);
}

static int ntp_service_open(ntp_options*options){
	ntp_service*service=&options->service;
	int error;
	if(!service->state_path)service->state_path=NTP_BUS_PATH;
	if(!service->network_path)service->network_path=NTP_NETWORK_BUS;
	if(service->bus<0&&(service->bus=ipcbus_create())<0)return -1;
	if(service->state_prop<0){
		service->state_prop=ipcbus_create_property(service->bus,
			service->state_path,"State",IPCBUS_PROP_READONLY,NULL,NULL,NULL);
		if(service->state_prop<0){
			error=errno;
			ntp_service_error(options,error);
			errno=error;
			return -1;
		}
	}
	if(ipcbus_chmod(service->state_prop,0444)<0){
		error=errno;
		ntp_service_error(options,error);
		errno=error;
		return -1;
	}
	ntp_service_load_rtc_anchor(service,(time_t)CONFIG_BUILD_TIMESTAMP);
#ifdef CONFIG_SELFTEST
	if(ntpd_test_open_failures){
		ntpd_test_open_failures--;
		ntp_service_error(options,EIO);
		errno=EIO;
		return -1;
	}
#endif
	if(service->network_watch<0){
		service->network_watch=ipcbus_watch_property(service->bus,
			service->network_path,"State",ntp_service_network_event,
			service);
		if(service->network_watch<0){
			error=errno;
			ntp_service_error(options,error);
			errno=error;
			return -1;
		}
	}
	ntp_service_network_refresh(service);
	if(ntp_service_publish(service,"starting",NULL)<0){
		error=errno;
		ntp_service_error(options,error);
		errno=error;
		return -1;
	}
	service->ready=true;
	return 0;
}

static void ntp_service_close(ntp_service*service){
	if(service->state_prop>=0)ipcbus_close(service->state_prop);
	if(service->network_watch>=0)ipcbus_close(service->network_watch);
	if(service->bus>=0)ipcbus_destroy(service->bus);
	service->state_prop=service->network_watch=service->bus=-1;
	service->ready=false;
}

static int ntp_service_publish_checked(
	ntp_options*options,const char*state,const char*error
){
	ntp_service*service=&options->service;
	int saved;
	if(ntp_service_publish(service,state,error)==0)return 0;
	saved=errno?:EIO;
	net_error("publish time state: %s",strerror(saved));
	strlcpy(service->last_error,strerror(saved),
		sizeof(service->last_error));
	ntp_service_close(service);
	service->retry_at=ntp_now_ms()+NTP_SERVICE_RETRY_MS;
	errno=saved;
	return -1;
}

static int ntp_startup_fd(int*fd){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long value;
	if(!text||!*text)return 0;
	errno=0;value=strtol(text,&end,10);
	if(errno||*end||value<0||value>INT_MAX)return -1;
	*fd=(int)value;
	return 0;
}

static void ntp_startup_ready(int*fd){
	if(*fd<0)return;
	if(write(*fd,"OK\n",3)!=3)net_perror("startup pipe");
	close(*fd);*fd=-1;
}

#ifdef CONFIG_SELFTEST
static void ntpd_test_open_retry(struct test_result*r){
	char state_path[64],network_path[64];
	ntp_options*options=calloc(1,sizeof(*options));
	ipcbus_result res={0};
	const char*state=NULL;
	int result;
	if(!options||snprintf(state_path,sizeof(state_path),
	   "/test/ntpd-open-state-%d",(int)getpid())<0||
	   snprintf(network_path,sizeof(network_path),
	   "/test/ntpd-open-network-%d",(int)getpid())<0){
		free(options);
		test_check(r,false,"allocate the service open fixture");
		return;
	}
	options->service.bus=options->service.state_prop=-1;
	options->service.network_watch=-1;
	options->service.state_path=state_path;
	options->service.network_path=network_path;
	ntpd_test_open_failures=1;
	result=ntp_service_open(options);
	test_check(r,result<0,"a failed service open returns -1");
	if(options->service.bus>=0&&
	   ipcbus_read_property(options->service.bus,state_path,"State",&res)==0&&
	   res.status>=0)state=ipcbus_view_string(
		ipcbus_view_get(res.value,"state"),NULL);
	test_check(r,state&&!strcmp(state,"error"),
		"a failed service open publishes an error state");
	ipcbus_result_release(options->service.bus,&res);
	result=ntp_service_open(options);
	test_check(r,result==0&&options->service.state_prop>=0&&
		options->service.network_watch>=0,
		"a service open retries after a transient failure");
	ntp_service_close(&options->service);
	free(options);
}

static void ntpd_test_network_events(struct test_result*r){
	char state_path[64],network_path[64];
	ntp_options*options=calloc(1,sizeof(*options));
	ipcbus_writer writer;
	ipcbus_message lost={.type=IPCBUS_MSG_LOST};
	int owner_bus=-1,property=-1,result;
	if(!options||snprintf(state_path,sizeof(state_path),
	   "/test/ntpd-event-state-%d",(int)getpid())<0||
	   snprintf(network_path,sizeof(network_path),
	   "/test/ntpd-event-network-%d",(int)getpid())<0){
		free(options);
		test_check(r,false,"allocate the service network fixture");
		return;
	}
	options->service.bus=options->service.state_prop=-1;
	options->service.network_watch=-1;
	options->service.state_path=state_path;
	options->service.network_path=network_path;
	owner_bus=ipcbus_create();
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"online4");
	ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"online6");
	ipcbus_write_bool(&writer,false);
	ipcbus_write_map_end(&writer);
	if(owner_bus>=0)property=ipcbus_create_property_writer(owner_bus,
		network_path,"State",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	test_check(r,owner_bus>=0&&property>=0,
		"create the service network fixture");
	if(owner_bus<0||property<0)goto done;
	result=ntp_service_open(options);
	test_check(r,result==0,"open a service around a live network state");
	ipcbus_poll(options->service.bus,100);
	test_check(r,options->service.network_known&&options->service.online,
		"the service observes the initial network state");
	options->service.online=false;
	ntp_service_network_event(options->service.bus,0,&lost,&options->service);
	test_check(r,options->service.network_known&&options->service.online,
		"a lost subscription rereads the current network state");
	ipcbus_close(property);property=-1;
	for(int i=0;i<50&&options->service.network_known;i++)
		ipcbus_poll(options->service.bus,10);
	test_check(r,!options->service.network_known,
		"a network HANGUP clears the cached state");
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"online4");
	ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"online6");
	ipcbus_write_bool(&writer,false);
	ipcbus_write_map_end(&writer);
	property=ipcbus_create_property_writer(owner_bus,network_path,
		"State",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	for(int i=0;i<50&&!options->service.network_known;i++)
		ipcbus_poll(options->service.bus,10);
	test_check(r,property>=0&&options->service.network_known&&
		options->service.online,
		"a returning network state resumes synchronization");
	done:
	if(property>=0)ipcbus_close(property);
	if(owner_bus>=0)ipcbus_destroy(owner_bus);
	ntp_service_close(&options->service);
	free(options);
}

static ntp_offset_action ntpd_test_decision(
	int64_t offset,bool service_mode,bool synchronized,bool verified,
	bool rtc_valid,time_t rtc,time_t now,time_t build,bool allow_restep,
	bool*unverified
){
	ntp_policy policy={
		.service_mode=service_mode,
		.synchronized=synchronized,
		.verified=verified,
		.rtc_valid=rtc_valid,
		.allow_restep=allow_restep,
		.now=now,
		.build=build,
		.rtc=rtc,
	};
	return ntp_offset_decision(offset,&policy,unverified);
}

static ntp_offset_action ntpd_test_decision_simple(
	int64_t offset,bool service_mode,bool synchronized,bool verified,
	time_t now,time_t build,bool*unverified
){
	return ntpd_test_decision(offset,service_mode,synchronized,verified,
		false,0,now,build,false,unverified);
}

static void ntpd_test_offset_policy(struct test_result*r){
	time_t build=1700000000;
	int64_t ten_years=INT64_C(315360000000000000);
	int64_t one_hour=INT64_C(3600000000000);
	int64_t one_day=INT64_C(86400000000000);
	int64_t over=INT64_C(900000000);
	int64_t tiny=INT64_C(400000000);
	int64_t epoch_to_build=INT64_C(1700000000000000000);
	int64_t far_future=NTP_BUILD_WINDOW_AFTER_NS+one_day;
	ntp_sample samples[2],selected;
	bool verified=false,unverified=false;
	unsigned rounds=0;
	test_check(r,!ntp_build_window_contains(0,build),
		"an epoch RTC is outside the build window");
	test_check(r,ntp_build_window_contains(ntp_seconds_to_ns(build),build),
		"the build time is inside the build window");
	samples[0]=(ntp_sample){.offset_ns=one_hour,.delay_ns=1000000,
		.stratum=2,.reference_id=1,.peer="a",.address="192.0.2.1"};
	samples[1]=(ntp_sample){.offset_ns=one_hour+INT64_C(100000000),
		.delay_ns=1000000,.stratum=2,.reference_id=2,
		.peer="b",.address="192.0.2.2"};
	test_check(r,ntp_select_sample(samples,2,&selected,&verified)==0&&verified,
		"two independent agreeing sources verify a large step");
	test_check(r,ntpd_test_decision_simple(selected.offset_ns,true,false,
		verified,build,build,&unverified)==NTP_OFFSET_STEP,
		"the first verified large sample is stepped");
	samples[0].offset_ns=one_hour;
	samples[1].offset_ns=one_hour+INT64_C(100000000);
	samples[1].reference_id=samples[0].reference_id;
	test_check(r,ntp_select_sample(samples,2,&selected,&verified)==0&&!verified,
		"two addresses with the same reference id are not independent");
	samples[1].reference_id=2;
	strlcpy(samples[1].address,samples[0].address,
		sizeof(samples[1].address));
	test_check(r,ntp_select_sample(samples,2,&selected,&verified)==0&&!verified,
		"the same address is not an independent source");
	strlcpy(samples[1].address,"192.0.2.2",sizeof(samples[1].address));
	samples[0].offset_ns=0;
	samples[1].offset_ns=INT64_C(1200000000);
	samples[0].delay_ns=samples[1].delay_ns=INT64_C(800000000);
	test_check(r,ntp_select_sample(samples,2,&selected,&verified)==0&&verified,
		"delay-adjusted residual verifies independent sources");
	samples[0].delay_ns=samples[1].delay_ns=1000000;
	test_check(r,ntpd_test_decision(ten_years,true,false,true,true,build,
		build,build,false,&unverified)==NTP_OFFSET_REJECT,
		"a ten-year verified target conflicts with a valid RTC anchor");
	test_check(r,ntpd_test_decision(one_hour,true,false,true,true,
		build+3600,build,build,false,&unverified)==NTP_OFFSET_STEP,
		"a verified target inside the build and RTC window is accepted");
	test_check(r,ntpd_test_decision(epoch_to_build,true,false,true,
		false,0,0,build,false,&unverified)==NTP_OFFSET_STEP,
		"an epoch clock can recover to the build era");
	test_check(r,ntpd_test_decision(-epoch_to_build,true,false,true,
		false,0,build,build,false,&unverified)==NTP_OFFSET_REJECT,
		"a verified target at 1970 is rejected");
	test_check(r,ntpd_test_decision(far_future,true,false,true,
		false,0,build,build,false,&unverified)==NTP_OFFSET_REJECT,
		"a verified target beyond the build window is rejected");
	test_check(r,ntpd_test_decision(2*one_day,true,false,true,
		true,build,build,build,false,&unverified)==NTP_OFFSET_REJECT,
		"an RTC anchor conflict rejects a verified step");
	test_check(r,ntpd_test_decision(one_day,true,false,true,
		true,build,build,build,false,&unverified)==NTP_OFFSET_STEP,
		"a verified target one day from the RTC anchor is accepted");
	test_check(r,ntpd_test_decision(one_hour,true,true,true,
		false,0,build,build,false,&unverified)==NTP_OFFSET_REJECT,
		"a synchronized verified large offset needs sustained quorum");
	test_check(r,ntpd_test_decision(one_hour,true,true,true,
		false,0,build,build,true,&unverified)==NTP_OFFSET_STEP,
		"a sustained verified quorum may re-step inside the window");
	test_check(r,ntpd_test_decision(2*one_day,true,true,true,
		true,build,build,build,true,&unverified)==NTP_OFFSET_REJECT,
		"a sustained quorum still respects the RTC anchor");
	test_check(r,!ntp_restep_ready(&rounds),
		"the first verified large round does not re-step");
	test_check(r,!ntp_restep_ready(&rounds),
		"the second verified large round does not re-step");
	test_check(r,ntp_restep_ready(&rounds)&&rounds==0,
		"the third consecutive verified large round allows a re-step");
	samples[0].offset_ns=one_hour;
	samples[1].offset_ns=-one_hour;
	test_check(r,ntp_select_sample(samples,2,&selected,&verified)==0&&!verified,
		"two disagreeing sources do not verify a large step");
	test_check(r,ntpd_test_decision_simple(selected.offset_ns,true,false,
		verified,build,build,&unverified)==NTP_OFFSET_REJECT,
		"a disagreeing large first sample is rejected");
	test_check(r,ntpd_test_decision_simple(one_hour,true,true,true,
		build,build,&unverified)==NTP_OFFSET_REJECT,
		"a synchronized service rejects a large offset without a re-step");
	test_check(r,ntpd_test_decision_simple(over,true,true,true,
		build,build,&unverified)==NTP_OFFSET_REJECT,
		"a synchronized service rejects an offset above the slew limit");
	test_check(r,ntpd_test_decision_simple(tiny,true,true,true,
		build,build,&unverified)==NTP_OFFSET_SLEW,
		"a synchronized service slews an offset within the slew limit");
	test_check(r,ntpd_test_decision_simple(one_hour,true,false,false,
		build,build,&unverified)==NTP_OFFSET_REJECT,
		"a single large source is rejected on the first sync");
	test_check(r,ntpd_test_decision_simple(over,true,false,false,
		build,build,&unverified)==NTP_OFFSET_REJECT,
		"an unverified 0.9 second offset cannot step or write the RTC");
	test_check(r,ntpd_test_decision_simple(tiny,true,false,false,
		build,build,&unverified)==NTP_OFFSET_SLEW&&unverified,
		"an unverified 0.4 second offset is slew-only");
	{
		bool never_step=true;
		for(unsigned i=0;i<8;i++)
			if(ntpd_test_decision_simple(over,true,false,false,
			   build,build,&unverified)==NTP_OFFSET_STEP)
				never_step=false;
		test_check(r,never_step,
			"repeated unverified samples never accumulate into a step");
	}
	test_check(r,ntpd_test_decision_simple(ten_years,true,true,true,
		build-1,build,&unverified)==NTP_OFFSET_REJECT,
		"a synchronized clock cannot use the build-time exception");
	{
		bool latched=ntp_sync_latched(false,false,false,true);
		test_check(r,!latched&&ntpd_test_decision_simple(one_hour,
			true,latched,true,build,build,
		&unverified)==NTP_OFFSET_STEP,
			"an unverified sample does not block a later verified step");
	}
}

static void ntpd_test_metrics(struct test_result*r){
	int64_t delay=0,offset=0;
	test_check(r,!ntp_sample_metrics(0,100,90,200,&delay,&offset),
		"reject a reply whose transmit precedes its receive time");
	test_check(r,!ntp_sample_metrics(0,10,190,100,&delay,&offset),
		"reject a reply with negative round-trip time");
	test_check(r,!ntp_sample_metrics(100,110,120,90,&delay,&offset),
		"reject a reply whose local receive precedes its send time");
	test_check(r,ntp_sample_metrics(0,100,110,210,&delay,&offset)&&
		delay==INT64_C(200)&&offset==0,
		"accept ordered timestamps and compute metrics");
}

static void ntpd_test_no_rtc_write(struct test_result*r){
	ntp_options options={.service_mode=true};
	ntp_sample sample={
		.offset_ns=INT64_C(900000000),
		.delay_ns=1000000,
		.stratum=2,
		.peer="local",
	};
	bool unverified=false;
	int result;
	ntpd_test_clock_steps=0;
	result=ntp_adjust_clock(&sample,&options,false,&unverified);
	test_check(r,result<0&&ntpd_test_clock_steps==0,
		"an unverified correction never calls clock_settime");
}

static void ntpd_test_rtc_anchor(struct test_result*r){
	time_t build=1700000000;
	int64_t ten_years=INT64_C(315360000000000000);
	int64_t one_day=INT64_C(86400000000000);
	ntp_options options={.service_mode=true};
	ntp_policy policy;
	bool unverified=false;
	ntpd_test_rtc_override=true;

	ntpd_test_rtc_override_value=0;
	ntp_service_load_rtc_anchor(&options.service,build);
	test_check(r,!options.service.rtc_anchor_valid,
		"an invalid boot RTC is not used as an anchor");
	ntpd_test_rtc_override_value=build+ten_years/INT64_C(1000000000);
	ntp_service_load_rtc_anchor(&options.service,build);
	test_check(r,!options.service.rtc_anchor_valid,
		"a later RTC write does not replace an invalid boot anchor");
	policy=(ntp_policy){
		.service_mode=true,.synchronized=true,.verified=true,
		.allow_restep=true,.now=build+ten_years/INT64_C(1000000000),
		.build=build,.rtc_valid=options.service.rtc_anchor_valid,
		.rtc=options.service.rtc_anchor,
	};
	test_check(r,ntp_offset_decision(-ten_years,&policy,&unverified)==
		NTP_OFFSET_STEP,
		"an invalid boot anchor lets a persistent quorum correct the step");

	options=(ntp_options){.service_mode=true};
	ntpd_test_rtc_override_value=build;
	ntp_service_load_rtc_anchor(&options.service,build);
	test_check(r,options.service.rtc_anchor_valid&&
		options.service.rtc_anchor==build,
		"a valid boot RTC is captured once");
	ntpd_test_rtc_override_value=build+86400;
	ntp_service_load_rtc_anchor(&options.service,build);
	test_check(r,options.service.rtc_anchor==build,
		"a later RTC write does not move the boot anchor");
	policy=(ntp_policy){
		.service_mode=true,.synchronized=true,.verified=true,
		.allow_restep=true,.rtc_valid=options.service.rtc_anchor_valid,
		.rtc=options.service.rtc_anchor,
		.now=build+86400,.build=build,
	};
	test_check(r,ntp_offset_decision(-one_day,&policy,&unverified)==
		NTP_OFFSET_STEP,
		"honest quorum can return a stepped clock to the boot anchor");
	test_check(r,ntp_offset_decision(one_day,&policy,&unverified)==
		NTP_OFFSET_REJECT,
		"a restep cannot leave the boot anchor by more than one day");

	{
		ntp_service service={.rtc_pending=true};
		test_check(r,!ntp_service_confirm(&service,true)&&
			!ntp_service_confirm(&service,true)&&
			ntp_service_confirm(&service,true),
			"three consecutive verified rounds confirm an RTC write");
	}
	ntpd_test_rtc_override=false;
}

static void ntpd_test_sync_latch(struct test_result*r){
	test_check(r,!ntp_sync_verified(false,false,true),
		"an unverified correction does not latch synchronized");
	test_check(r,!ntp_sync_verified(true,true,false),
		"query-only mode does not latch synchronized");
	test_check(r,ntp_sync_verified(false,true,false),
		"a verified correction latches synchronized");
	test_check(r,ntp_sync_latched(true,false,false,false),
		"a later unverified sample keeps synchronization");
	test_check(r,!ntp_sync_latched(false,false,false,true),
		"an unverified first sample stays unlatched");
}

int ntpd_selftest(void){
	struct test_result r={0};
	ntpd_test_open_retry(&r);
	ntpd_test_network_events(&r);
	ntpd_test_offset_policy(&r);
	ntpd_test_metrics(&r);
	ntpd_test_no_rtc_write(&r);
	ntpd_test_rtc_anchor(&r);
	ntpd_test_sync_latch(&r);
	printf("ntpd service self test: %u passed, %u failed\n",
		r.passed,r.failed);
	return (int)r.failed;
}
#endif

static int ntp_query_round(
	const ntp_options*options,ntp_sample*selected,bool*verified
){
	ntp_sample samples[NTP_MAX_PEERS];
	unsigned count=0;
	for(unsigned i=0;i<options->peer_count;i++){
		if(ntp_query_peer(options,&options->peers[i],&samples[count])==0){
			count++;
		}else if(options->verbose){
			net_perror(options->peers[i].name);
		}
	}
	return ntp_select_sample(samples,count,selected,verified);
}

static int ntp_open_server_socket(int family,const char*interface){
	int fd=socket(family,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP),one=1;
	if(fd<0)return -1;
	(void)setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
	if(family==AF_INET6&&setsockopt(
		fd,IPPROTO_IPV6,IPV6_V6ONLY,&one,sizeof(one)
	)<0){close(fd);return -1;}
	if(interface&&setsockopt(
		fd,SOL_SOCKET,SO_BINDTODEVICE,interface,(socklen_t)strlen(interface)+1
	)<0){close(fd);return -1;}
	if(family==AF_INET){
		struct sockaddr_in address={
			.sin_family=AF_INET,.sin_port=htons(123),
			.sin_addr={.s_addr=htonl(INADDR_ANY)},
		};
		if(bind(fd,(const struct sockaddr*)&address,sizeof(address))<0){close(fd);return -1;}
	}else{
		struct sockaddr_in6 address={
			.sin6_family=AF_INET6,.sin6_port=htons(123),.sin6_addr=IN6ADDR_ANY_INIT,
		};
		if(bind(fd,(const struct sockaddr*)&address,sizeof(address))<0){close(fd);return -1;}
	}
	return fd;
}

static int ntp_server_open(ntp_server_state*server,const char*interface){
	int saved=EAFNOSUPPORT;
	server->sockets[server->socket_count]=ntp_open_server_socket(AF_INET,interface);
	if(server->sockets[server->socket_count]>=0)server->socket_count++;
	else saved=errno;
	server->sockets[server->socket_count]=ntp_open_server_socket(AF_INET6,interface);
	if(server->sockets[server->socket_count]>=0)server->socket_count++;
	else if(!server->socket_count)saved=errno;
	if(!server->socket_count){errno=saved;return -1;}
	return 0;
}

static void ntp_server_update(ntp_server_state*server,const ntp_sample*sample){
	timespec now;
	server->synchronized=true;
	server->stratum=(uint8_t)MIN((unsigned)sample->stratum+1U,15U);
	server->root_delay_ns=sample->delay_ns;
	if(clock_gettime(CLOCK_REALTIME,&now)==0)
		server->reference=ntp_timestamp_from_timespec(&now);
}

static void ntp_server_use_local_clock(ntp_server_state*server){
	timespec now;
	server->synchronized=true;
	server->stratum=1;
	server->root_delay_ns=0;
	if(clock_gettime(CLOCK_REALTIME,&now)==0)
		server->reference=ntp_timestamp_from_timespec(&now);
}

static void ntp_server_respond(int fd,ntp_server_state*server){
	struct sockaddr_storage source;
	socklen_t source_length=sizeof(source);
	ntp_wire_packet request={0},response={0};
	ntp_packet*request_packet=&request.packet,*response_packet=&response.packet;
	const ntp_key*key=NULL;
	size_t response_length=sizeof(response.packet);
	timespec receive,transmit;
	ssize_t length=recvfrom(
		fd,&request,sizeof(request),MSG_DONTWAIT|MSG_TRUNC,
		(struct sockaddr*)&source,&source_length
	);
	if(length<(ssize_t)sizeof(request.packet)||(request_packet->status&7U)!=3U||
	   ((request_packet->status>>3)&7U)<3U||
	   ((request_packet->status>>3)&7U)>4U)return;
	if((size_t)length!=sizeof(request.packet)){
		uint8_t digest[NTP_SHA1_DIGEST_SIZE];
		size_t expected;
		if(length<(ssize_t)(sizeof(request.packet)+sizeof(request.key_id)))return;
		key=ntp_find_key(server->keys,server->key_count,ntohl(request.key_id));
		if(!key)return;
		expected=sizeof(request.packet)+sizeof(request.key_id)+ntp_digest_size(key);
		if((size_t)length!=expected||ntp_digest(key,request_packet,digest)<0||
		   !ntp_digest_equal(digest,request.digest,ntp_digest_size(key)))return;
	}
	if(clock_gettime(CLOCK_REALTIME,&receive)<0)return;
	response_packet->status=(uint8_t)((server->synchronized?0U:3U)<<6)|
		(uint8_t)(((request_packet->status>>3)&7U)<<3)|4U;
	response_packet->stratum=server->synchronized?server->stratum:16;
	response_packet->poll=request_packet->poll;
	response_packet->precision=-20;
	response_packet->root_delay=htonl((uint32_t)((uint64_t)server->root_delay_ns*65536/
		1000000000ULL));
	response_packet->root_dispersion=htonl(
		server->synchronized?655:UINT32_C(0x00100000));
	response_packet->reference_id=htonl(
		server->synchronized?UINT32_C(0x4c4f434c):UINT32_C(0x494e4954));
	response_packet->reference=server->reference;
	response_packet->originate=request_packet->transmit;
	response_packet->receive=ntp_timestamp_from_timespec(&receive);
	if(clock_gettime(CLOCK_REALTIME,&transmit)<0)return;
	response_packet->transmit=ntp_timestamp_from_timespec(&transmit);
	if(key){
		response.key_id=htonl(key->id);
		if(ntp_digest(key,response_packet,response.digest)<0)return;
		response_length+=sizeof(response.key_id)+ntp_digest_size(key);
	}
	(void)sendto(fd,&response,response_length,0,
		(const struct sockaddr*)&source,source_length);
}

static int ntp_service_poll(
	ntp_options*options,ntp_server_state*server,int timeout
){
	struct pollfd descriptors[3];
	unsigned count=0;
	int bus=-1,result;
	if(options->service_mode&&options->service.bus>=0){
		bus=(int)count;
		descriptors[count++]=(struct pollfd){
			.fd=options->service.bus,.events=POLLIN
		};
	}
	for(unsigned i=0;i<server->socket_count;i++){
		descriptors[count++]=(struct pollfd){
			.fd=server->sockets[i],.events=POLLIN
		};
	}
	do result=poll(descriptors,count,timeout);
	while(result<0&&errno==EINTR);
	if(result<=0)return result;
	if(bus>=0&&descriptors[bus].revents&(POLLIN|POLLERR|POLLHUP)){
		if(ipcbus_poll(options->service.bus,0)<0&&errno!=EINTR)return -1;
		if(options->verbose)net_error("service: bus event, online=%d",
			options->service.online);
	}
	for(unsigned i=0;i<server->socket_count;i++)if(
		descriptors[bus>=0?i+1:i].revents&POLLIN
	)ntp_server_respond(descriptors[bus>=0?i+1:i].fd,server);
	return result;
}

static int ntp_detach(void){
	pid_t child=fork();
	int nullfd;
	if(child<0)return -1;
	if(child>0)return 1;
	if(setsid()<0)return -1;
	nullfd=open("/dev/null",O_RDWR);
	if(nullfd>=0){
		if(nullfd!=STDIN_FILENO)(void)dup2(nullfd,STDIN_FILENO);
		if(nullfd!=STDOUT_FILENO)(void)dup2(nullfd,STDOUT_FILENO);
		if(nullfd!=STDERR_FILENO)(void)dup2(nullfd,STDERR_FILENO);
		if(nullfd>STDERR_FILENO)close(nullfd);
	}
	return 0;
}

int ntpd_main(int argc,char**argv){
	static const struct option long_options[]={
		{"debug",no_argument,NULL,'d'},
		{"foreground",no_argument,NULL,'n'},
		{"quit",no_argument,NULL,'q'},
		{"high-priority",no_argument,NULL,'N'},
		{"query-only",no_argument,NULL,'w'},
		{"script",required_argument,NULL,'S'},
		{"keyfile",required_argument,NULL,'k'},
		{"peer",required_argument,NULL,'p'},
		{"listen",no_argument,NULL,'l'},
		{"interface",required_argument,NULL,'I'},
		{"service",no_argument,NULL,'s'},
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	ntp_options*options=zalloc(sizeof(*options));
	ntp_server_state*server=zalloc(sizeof(*server));
	uint64_t next_query=0;
	int option,status=1,startup_fd=-1;
	if(unlikely(!options||!server)){
		free(options);
		free(server);
		return 1;
	}
	server->sockets[0]=server->sockets[1]=-1;
	options->service.bus=options->service.state_prop=-1;
	options->service.network_watch=-1;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"dnqNwsS:k:p:lI:Vh",long_options,NULL))!=-1){
		switch(option){
			case 'd':options->verbose++,options->foreground=true;break;
			case 'n':options->foreground=true;break;
			case 'q':options->quit=true,options->foreground=true;break;
			case 'N':options->high_priority=true;break;
			case 'w':options->query_only=true,options->foreground=true;break;
			case 'S':options->script=optarg;break;
			case 'k':options->key_file=optarg;break;
			case 'p':if(ntp_add_peer_argument(options,optarg)<0){
				net_perror("peer");goto done;
			}break;
			case 'l':options->listen=true;break;
			case 'I':options->interface=optarg,options->listen=true;break;
			case 's':options->service_mode=true,options->foreground=true;break;
			case 'V':puts("ntpd (AuxiliaryOS nettools) 1.0");status=0;goto done;
			case 'h':ntpd_help();status=0;goto done;
			default:ntpd_help();status=2;goto done;
		}
	}
	if(optind<argc){net_error("unexpected operand '%s'",argv[optind]);status=2;goto done;}
	if(!options->peer_count&&ntp_load_config(options)<0){net_perror("/etc/ntp.conf");goto done;}
	if(!options->peer_count){
		if(options->listen)ntp_server_use_local_clock(server);
		else if(options->service_mode){
			for(size_t i=0;i<NET_ARRAY_SIZE(ntp_default_service_peers);i++)
				if(ntp_add_peer(options,ntp_default_service_peers[i],0)<0)
					goto done;
		}else if(ntp_add_peer(options,"pool.ntp.org",0)<0)goto done;
	}
	if(options->key_file&&ntp_load_keys(options,options->key_file)<0){
		net_perror(options->key_file);goto done;
	}
	if(ntp_validate_peer_keys(options)<0)goto done;
	server->keys=options->keys;
	server->key_count=options->key_count;
	if(options->high_priority&&setpriority(PRIO_PROCESS,0,-10)<0){
		net_perror("setpriority");
		goto done;
	}
	if(options->listen&&ntp_server_open(server,options->interface)<0){
		net_perror("bind UDP port 123");goto done;
	}
	if(options->service_mode){
		if(options->verbose)net_error("service: publishing time state");
		if(ntp_startup_fd(&startup_fd)<0){
			net_perror("startup pipe");goto done;
		}
		if(ntp_service_open(options)<0){
			int error=errno?:EIO;
			net_perror("IPCBUS time service");
			ntp_service_error(options,error);
			options->service.retry_at=
				ntp_now_ms()+NTP_SERVICE_RETRY_MS;
		}else{
			ntp_startup_ready(&startup_fd);
			if(options->verbose)net_error("service: ready");
		}
	}
	if(!options->foreground){
		int detached=ntp_detach();
		if(detached<0){net_perror("detach");goto done;}
		if(detached>0){status=0;goto done;}
	}
	for(;;){
		uint64_t now=ntp_now_ms();
		bool online;
		if(options->service_mode&&!options->service.ready&&
		   now>=options->service.retry_at){
			if(ntp_service_open(options)<0){
				int error=errno?:EIO;
				net_perror("IPCBUS time service");
				ntp_service_error(options,error);
				options->service.retry_at=now+NTP_SERVICE_RETRY_MS;
			}else{
				ntp_startup_ready(&startup_fd);
				options->service.retry_at=0;
				if(options->verbose)net_error("service: ready");
			}
		}
		if(options->service_mode&&options->service.ready&&
		   !options->service.network_known&&
		   now>=options->service.network_retry_at)
			ntp_service_network_refresh(&options->service);
		now=ntp_now_ms();
		online=!options->service_mode||(options->service.ready&&
			options->service.network_known&&options->service.online);
		if(options->service_mode&&options->service.ready&&!online&&
		   ntp_has_loopback_peer(options))online=true;
		if(options->verbose&&options->service_mode&&options->service.network_changed)
			net_error("service: network changed, online=%d",
				options->service.online);
		if(options->service_mode&&options->service.ready&&
		   options->service.network_changed){
			options->service.network_changed=false;
			if(ntp_service_publish_checked(options,
				options->service.online?(options->service.synchronized?
					"synchronized":"polling"):
					(options->service.synchronized?"offline":"waiting"),
				options->service.last_error)<0){
				next_query=ntp_now_ms()+NTP_SERVICE_RETRY_MS;
				continue;
			}
		}
		if(options->peer_count&&online&&now>=next_query){
			ntp_sample selected;
			bool verified=false;
			if(options->service_mode&&options->verbose)net_error("service: querying %u peers",
				options->peer_count);
			if(options->service_mode&&ntp_service_publish_checked(options,
			   options->service.synchronized?"synchronized":"polling",NULL)<0)
				next_query=ntp_now_ms()+NTP_SERVICE_RETRY_MS;
			else if(ntp_query_round(options,&selected,&verified)==0){
				bool unverified=false;
				if(ntp_adjust_clock(&selected,options,verified,
				   &unverified)<0){
					int error=errno?:EIO;
					net_perror("adjust clock");
					if(options->service_mode){
						strlcpy(options->service.last_error,
							strerror(error),
							sizeof(options->service.last_error));
						ntp_service_publish_checked(options,"error",
							options->service.last_error);
					}
					if(options->service_mode&&
					   (error==EPERM||error==EACCES))goto done;
					if(options->quit)goto done;
				}else{
					ntp_server_update(server,&selected);
					if(options->service_mode){
						options->service.have_sample=true;
						options->service.sample=selected;
						options->service.synchronized=ntp_sync_latched(
							options->service.synchronized,
							options->query_only,verified,unverified);
						options->service.verified=
							options->service.synchronized;
						options->service.last_error[0]=0;
						ntp_service_publish_checked(options,
							options->service.synchronized?"synchronized":
							unverified?"unverified":"polling",NULL);
					}
					if(options->quit){status=0;goto done;}
				}
				next_query=ntp_now_ms()+NTP_POLL_INTERVAL_MS;
			}else{
				int error=errno?:EIO;
				if(options->quit){net_error("no valid NTP reply");goto done;}
				if(options->service_mode)
					options->service.verified_large_rounds=0;
				if(options->service_mode)
					options->service.rtc_confirm_rounds=0;
				if(options->service_mode){
					strlcpy(options->service.last_error,strerror(error),
						sizeof(options->service.last_error));
					ntp_service_publish_checked(options,"error",
						options->service.last_error);
				}
				next_query=ntp_now_ms()+NTP_RETRY_INTERVAL_MS;
			}
		}
		now=ntp_now_ms();
		{
			uint64_t wait=UINT64_MAX;
			int timeout=-1;
			if(options->service_mode&&!options->service.ready)
				wait=options->service.retry_at>now?
					options->service.retry_at-now:0;
			else if(options->service_mode&&options->service.ready&&
				!options->service.network_known)
				wait=options->service.network_retry_at>now?
					options->service.network_retry_at-now:0;
			else if(options->peer_count&&online)
				wait=next_query>now?next_query-now:0;
			if(wait!=UINT64_MAX)
				timeout=(int)MIN(wait,(uint64_t)INT_MAX);
			if(ntp_service_poll(options,server,timeout)<0){
				net_perror("poll");goto done;
			}
		}
	}
	done:
	if(startup_fd>=0)close(startup_fd);
	if(options->service_mode){
		if(!status)ntp_service_publish(&options->service,"stopped",NULL);
		ntp_service_close(&options->service);
	}
	for(unsigned i=0;i<server->socket_count;i++)if(server->sockets[i]>=0)
		close(server->sockets[i]);
	ntp_free_peers(options);
	free(options->owned_key_file);
	memzero(options->keys,sizeof(options->keys));
	free(server);
	free(options);
	return status;
}
