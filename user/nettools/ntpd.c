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
#include<mbedtls/md5.h>
#include<mbedtls/sha1.h>

#define NTP_PORT "123"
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
	const char*peer;
}ntp_sample;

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
}ntp_options;

static char*ntp_next_word(char**cursor);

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
	delay=(t4-t1)-(t3-t2);
	offset=((t2-t1)+(t3-t4))/2;
	if(delay<0)delay=0;
	if(delay>INT64_C(10000000000)||offset>INT64_C(86400000000000)||
	   offset<-INT64_C(86400000000000)){
		errno=ERANGE;
		return -1;
	}
	sample->offset_ns=offset;
	sample->delay_ns=delay;
	sample->stratum=response_packet->stratum;
	sample->peer=peer->name;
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

static int ntp_select_sample(ntp_sample*samples,unsigned count,ntp_sample*selected){
	int64_t minimum_delay=INT64_MAX;
	unsigned survivors=0;
	if(!count)return -1;
	for(unsigned i=0;i<count;i++)if(samples[i].delay_ns<minimum_delay)
		minimum_delay=samples[i].delay_ns;
	for(unsigned i=0;i<count;i++)if(
		samples[i].delay_ns<=minimum_delay+INT64_C(100000000)
	)samples[survivors++]=samples[i];
	ntp_sort_samples(samples,survivors);
	*selected=samples[survivors/2];
	selected->delay_ns=minimum_delay;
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

static int ntp_adjust_clock(const ntp_sample*sample,const ntp_options*options){
	timespec now,target;
	char offset[48],delay[48];
	int64_t absolute=sample->offset_ns<0?
		-(sample->offset_ns+1)+1:sample->offset_ns;
	ntp_format_interval(sample->offset_ns,offset,sizeof(offset));
	ntp_format_interval(sample->delay_ns,delay,sizeof(delay));
	if(options->verbose||options->query_only)
		printf("ntpd: reply from %s: offset %s sec, delay %s sec, stratum %u\n",
			sample->peer,offset,delay,(unsigned)sample->stratum);
	if(options->query_only)return 0;
	if(absolute>=NTP_STEP_THRESHOLD_NS){
		if(clock_gettime(CLOCK_REALTIME,&now)<0)return -1;
		target=ns_to_timespec(ntp_add_i64(timespec_to_ns(&now),sample->offset_ns));
		if(clock_settime(CLOCK_REALTIME,&target)<0)return -1;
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
	if(options->script&&ntp_run_script(options->script)!=0)
		net_error("script '%s' failed",options->script);
	return 0;
}

static int ntp_query_round(
	const ntp_options*options,ntp_sample*selected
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
	return ntp_select_sample(samples,count,selected);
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

static int ntp_server_poll(ntp_server_state*server,int timeout){
	struct pollfd descriptors[2];
	int result;
	for(unsigned i=0;i<server->socket_count;i++){
		descriptors[i].fd=server->sockets[i];
		descriptors[i].events=POLLIN;
		descriptors[i].revents=0;
	}
	do result=poll(descriptors,server->socket_count,timeout);
	while(result<0&&errno==EINTR);
	if(result<=0)return result;
	for(unsigned i=0;i<server->socket_count;i++)if(descriptors[i].revents&POLLIN)
		ntp_server_respond(descriptors[i].fd,server);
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
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	ntp_options*options=zalloc(sizeof(*options));
	ntp_server_state*server=zalloc(sizeof(*server));
	uint64_t next_query=0;
	int option,status=1;
	if(unlikely(!options||!server)){
		free(options);
		free(server);
		return 1;
	}
	server->sockets[0]=server->sockets[1]=-1;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"dnqNwS:k:p:lI:Vh",long_options,NULL))!=-1){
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
			case 'V':puts("ntpd (AuxiliaryOS nettools) 1.0");status=0;goto done;
			case 'h':ntpd_help();status=0;goto done;
			default:ntpd_help();status=2;goto done;
		}
	}
	if(optind<argc){net_error("unexpected operand '%s'",argv[optind]);status=2;goto done;}
	if(!options->peer_count&&ntp_load_config(options)<0){net_perror("/etc/ntp.conf");goto done;}
	if(!options->peer_count){
		if(options->listen)ntp_server_use_local_clock(server);
		else if(ntp_add_peer(options,"pool.ntp.org",0)<0)goto done;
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
	if(!options->foreground){
		int detached=ntp_detach();
		if(detached<0){net_perror("detach");goto done;}
		if(detached>0){status=0;goto done;}
	}
	for(;;){
		uint64_t now=ntp_now_ms();
		if(options->peer_count&&now>=next_query){
			ntp_sample selected;
			if(ntp_query_round(options,&selected)==0){
				if(ntp_adjust_clock(&selected,options)<0){
					net_perror("adjust clock");
					if(options->quit)goto done;
				}else{
					ntp_server_update(server,&selected);
					if(options->quit){status=0;goto done;}
				}
				next_query=ntp_now_ms()+NTP_POLL_INTERVAL_MS;
			}else{
				if(options->quit){net_error("no valid NTP reply");goto done;}
				next_query=ntp_now_ms()+NTP_RETRY_INTERVAL_MS;
			}
		}
		now=ntp_now_ms();
		{
			uint64_t wait=options->peer_count&&next_query>now?next_query-now:0;
			int timeout=options->peer_count?
				(int)MIN(wait,(uint64_t)INT_MAX):-1;
			if(ntp_server_poll(server,timeout)<0){net_perror("poll");goto done;}
		}
	}
	done:
	for(unsigned i=0;i<server->socket_count;i++)if(server->sockets[i]>=0)
		close(server->sockets[i]);
	ntp_free_peers(options);
	free(options->owned_key_file);
	memzero(options->keys,sizeof(options->keys));
	free(server);
	free(options);
	return status;
}
