/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Local time comes from a POSIX TZ string in TZ or /etc/TZ, a zoneinfo
 * file named by TZ, or /etc/localtime. Zoneinfo names search TZDIR, else
 * the signed package overlay, and use the TZif transitions and tail rule.
 * Privileged processes ignore caller TZ and TZDIR and never take a path.
 */

#include<defines.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/auxv.h>
#include<sys/stat.h>
#include<time.h>
#include<tzdata.h>
#include<unistd.h>

#define TZ_FILE "/etc/TZ"
#define TZ_LOCALTIME "/etc/localtime"
#define TZ_SOURCE_MAX 128U
#define TZ_PATH_MAX 256U
#define TZ_NAME_MAX 15U
#define TZ_DEFAULT_TIME (2*3600)
#define TZIF_DATA_MAX (64U*1024U)
#define TZIF_TRANSITION_MAX 4096U
#define TZIF_TYPE_MAX 128U
#define TZIF_CHAR_MAX 1024U
#define TZIF_LEAP_MAX 256U

typedef struct tz_rule{
	char kind;
	int month,week,day;
	int32_t time;
}tz_rule;

typedef struct tz_posix{
	char std_name[TZ_NAME_MAX+1];
	char dst_name[TZ_NAME_MAX+1];
	/* Seconds east of UTC. */
	int32_t std_offset,dst_offset;
	bool has_dst;
	tz_rule start,end;
}tz_posix;

typedef struct tz_file_type{
	int32_t offset;
	bool dst;
	char name[TZ_NAME_MAX+1];
}tz_file_type;

typedef struct tz_zone{
	bool file;
	tz_posix posix;
	time_t transitions[TZIF_TRANSITION_MAX];
	uint8_t transition_types[TZIF_TRANSITION_MAX];
	tz_file_type types[TZIF_TYPE_MAX];
	size_t transition_count,type_count;
	bool has_tail;
	tz_posix tail;
}tz_zone;

static tz_zone tz_current;
static char tz_source[TZ_SOURCE_MAX];
static char tz_path[TZ_PATH_MAX];
static struct stat tz_path_stat;
static bool tz_loaded,tz_loaded_file,tz_loaded_explicit;
char*tzname[2]={tz_current.posix.std_name,tz_current.posix.dst_name};

static bool tz_secure_process(void){
	return getauxval(AT_SECURE)!=0||getuid()!=geteuid()||getgid()!=getegid();
}

static void tz_set_utc(tz_zone*zone){
	memset(zone,0,sizeof(*zone));
	strlcpy(zone->posix.std_name,"UTC",sizeof(zone->posix.std_name));
	strlcpy(zone->posix.dst_name,"UTC",sizeof(zone->posix.dst_name));
}

static bool tz_leap(int64_t year){
	return year%4==0&&(year%100!=0||year%400==0);
}

static int64_t tz_days_from_civil(int64_t year,unsigned month,unsigned day){
	int64_t era,yoe,doy,doe;
	year-=month<=2;
	era=(year>=0?year:year-399)/400;
	yoe=year-era*400;
	doy=(153*(month+(month>2?-3:9))+2)/5+day-1;
	doe=yoe*365+yoe/4-yoe/100+doy;
	return era*146097+doe-719468;
}

static const char*tz_parse_name(const char*text,char*name){
	size_t length=0;
	if(*text=='<'){
		for(text++;*text&&*text!='>';text++){
			if(length>=TZ_NAME_MAX)return NULL;
			name[length++]=*text;
		}
		if(*text++!='>')return NULL;
	}else for(;isalpha((unsigned char)*text);text++){
		if(length>=TZ_NAME_MAX)return NULL;
		name[length++]=*text;
	}
	if(length<3)return NULL;
	name[length]=0;
	return text;
}

/* [+-]hh[:mm[:ss]], as seconds; the caller decides which way is east. */
static const char*tz_parse_time(const char*text,int32_t*seconds,unsigned max_hours){
	int sign=1;
	unsigned part[3]={0,0,0};
	if(*text=='+'||*text=='-')sign=*text++=='-'?-1:1;
	for(unsigned index=0;index<3;index++){
		unsigned digits=0;
		if(index&&*text!=':')break;
		if(index)text++;
		while(isdigit((unsigned char)*text)&&digits<3){
			part[index]=part[index]*10+(unsigned)(*text++-'0');
			digits++;
		}
		if(!digits||(index&&part[index]>59)||(!index&&part[index]>max_hours))return NULL;
	}
	*seconds=sign*(int32_t)(part[0]*3600+part[1]*60+part[2]);
	return text;
}

static const char*tz_parse_number(const char*text,int minimum,int maximum,int*value){
	int result=0;
	if(!isdigit((unsigned char)*text))return NULL;
	while(isdigit((unsigned char)*text)){
		result=result*10+(*text++-'0');
		if(result>maximum)return NULL;
	}
	if(result<minimum)return NULL;
	*value=result;
	return text;
}

static const char*tz_parse_rule(const char*text,tz_rule*rule){
	*rule=(tz_rule){.time=TZ_DEFAULT_TIME};
	if(*text=='M'){
		rule->kind='M';
		if(!(text=tz_parse_number(text+1,1,12,&rule->month))||*text++!='.')return NULL;
		if(!(text=tz_parse_number(text,1,5,&rule->week))||*text++!='.')return NULL;
		if(!(text=tz_parse_number(text,0,6,&rule->day)))return NULL;
	}else if(*text=='J'){
		rule->kind='J';
		if(!(text=tz_parse_number(text+1,1,365,&rule->day)))return NULL;
	}else{
		rule->kind='D';
		if(!(text=tz_parse_number(text,0,365,&rule->day)))return NULL;
	}
	if(*text=='/'&&!(text=tz_parse_time(text+1,&rule->time,167)))return NULL;
	return text;
}

static bool tz_parse(const char*text,tz_posix*zone){
	int32_t offset;
	*zone=(tz_posix){0};
	if(!text||!*text||*text==':')return false;
	if(!(text=tz_parse_name(text,zone->std_name)))return false;
	if(!(text=tz_parse_time(text,&offset,24)))return false;
	zone->std_offset=-offset;
	strlcpy(zone->dst_name,zone->std_name,sizeof(zone->dst_name));
	if(!*text)return true;
	if(!(text=tz_parse_name(text,zone->dst_name)))return false;
	zone->has_dst=true;
	zone->dst_offset=zone->std_offset+3600;
	if(*text&&*text!=','){
		if(!(text=tz_parse_time(text,&offset,24)))return false;
		zone->dst_offset=-offset;
	}
	/* Without rules, the ones POSIX leaves to the implementation: US since 2007. */
	if(!*text)text=",M3.2.0,M11.1.0";
	if(*text++!=','||!(text=tz_parse_rule(text,&zone->start)))return false;
	if(*text++!=','||!(text=tz_parse_rule(text,&zone->end)))return false;
	return !*text;
}

static void tz_read_conf(char*buffer,size_t size){
	ssize_t length;
	int fd=open(TZ_FILE,O_RDONLY|O_CLOEXEC);
	buffer[0]=0;
	if(fd<0)return;
	do length=read(fd,buffer,size-1);
	while(length<0&&errno==EINTR);
	close(fd);
	if(length<=0)return;
	buffer[length]=0;
	buffer[strcspn(buffer,"\r\n")]=0;
}

static uint32_t tz_be32(const unsigned char*data){
	return (uint32_t)data[0]<<24|(uint32_t)data[1]<<16|(uint32_t)data[2]<<8|data[3];
}

static uint64_t tz_be64(const unsigned char*data){
	return (uint64_t)tz_be32(data)<<32|tz_be32(data+4);
}

static bool tz_if_counts(const unsigned char*data,size_t length,size_t header,
	uint32_t counts[6],size_t time_size,size_t*start,size_t*block
){
	size_t used;
	if(header+44U>length||memcmp(data+header,"TZif",4))return false;
	if(data[header+4]!=0&&data[header+4]!='2'&&data[header+4]!='3'&&data[header+4]!='4')
		return false;
	for(size_t i=0;i<6;i++)counts[i]=tz_be32(data+header+20+i*4);
	if(!counts[5]||!counts[4]||counts[5]>TZIF_CHAR_MAX||counts[4]>TZIF_TYPE_MAX||
	   counts[3]>TZIF_TRANSITION_MAX||counts[2]>TZIF_LEAP_MAX||
	   counts[1]>counts[4]||counts[0]>counts[4])return false;
	used=(size_t)counts[3]*time_size+(size_t)counts[3]+(size_t)counts[4]*6+
		(size_t)counts[5]+(size_t)counts[2]*8+counts[1]+counts[0];
	*start=header+44;
	*block=used;
	return used<=length-*start;
}

static void tz_if_summary(tz_zone*zone){
	const tz_file_type*standard=NULL,*daylight=NULL;
	for(size_t i=0;i<zone->type_count;i++){
		const tz_file_type*type=zone->types+i;
		if(type->dst){if(!daylight)daylight=type;}
		else if(!standard)standard=type;
	}
	if(!standard)standard=zone->types;
	strlcpy(zone->posix.std_name,standard->name,sizeof(zone->posix.std_name));
	zone->posix.std_offset=standard->offset;
	if(daylight){
		strlcpy(zone->posix.dst_name,daylight->name,sizeof(zone->posix.dst_name));
		zone->posix.dst_offset=daylight->offset;
		zone->posix.has_dst=true;
	}else{
		strlcpy(zone->posix.dst_name,standard->name,sizeof(zone->posix.dst_name));
		zone->posix.dst_offset=standard->offset;
	}
}

static bool tz_if_parse(const unsigned char*data,size_t length,tz_zone*zone){
	uint32_t first[6],counts[6],time_count,type_count,char_count;
	size_t start=0,block=0,header=44,time_size=4;
	const unsigned char*transitions,*indices,*types,*abbreviations;
	if(length<44||memcmp(data,"TZif",4))return false;
	if(data[4]!=0&&data[4]!='2'&&data[4]!='3'&&data[4]!='4')return false;
	if(!tz_if_counts(data,length,0,first,4,&start,&block))return false;
	if(data[4]!='2'&&data[4]!='3'&&data[4]!='4'){
		memcpy(counts,first,sizeof(counts));
	}else{
		header=start+block;
		if(!tz_if_counts(data,length,header,counts,8,&start,&block))return false;
		time_size=8;
	}
	time_count=counts[3];
	type_count=counts[4];
	char_count=counts[5];
	transitions=data+start;
	indices=transitions+(size_t)time_count*time_size;
	types=indices+time_count;
	abbreviations=types+(size_t)type_count*6;
	tz_set_utc(zone);
	zone->file=true;
	zone->transition_count=time_count;
	zone->type_count=type_count;
	for(size_t i=0;i<time_count;i++){
		int64_t value;
		if(time_size==4)value=(int32_t)tz_be32(transitions+i*4);
		else value=(int64_t)tz_be64(transitions+i*8);
		zone->transitions[i]=(time_t)value;
		if((int64_t)zone->transitions[i]!=value||
		   (i&&zone->transitions[i]<=zone->transitions[i-1]))return false;
		if(indices[i]>=type_count)return false;
		zone->transition_types[i]=indices[i];
	}
	for(size_t i=0;i<type_count;i++){
		const unsigned char*entry=types+i*6;
		const char*name=(const char*)abbreviations+entry[5];
		const char*end;
		size_t name_length;
		if(entry[5]>=char_count||entry[4]>1)return false;
		end=memchr(name,0,char_count-entry[5]);
		if(!end||(name_length=(size_t)(end-name))==0||name_length>TZ_NAME_MAX)return false;
		memcpy(zone->types[i].name,name,name_length);
		zone->types[i].name[name_length]=0;
		zone->types[i].offset=(int32_t)tz_be32(entry);
		zone->types[i].dst=entry[4];
	}
	tz_if_summary(zone);
	start+=block;
	if(data[4]=='2'||data[4]=='3'||data[4]=='4'){
		const unsigned char*end;
		size_t text_length;char text[TZ_SOURCE_MAX];
		if(start>=length||data[start]!='\n')return false;
		end=memchr(data+start+1,'\n',length-start-1U);
		if(!end)return false;
		text_length=(size_t)(end-(data+start+1));
		if(text_length>=TZ_SOURCE_MAX)return false;
		if(text_length){
			memcpy(text,data+start+1,text_length);
			text[text_length]=0;
			if(!tz_parse(text,&zone->tail))return false;
			zone->has_tail=true;
		}
	}
	return true;
}

static bool tz_read_zone(const char*path,tz_zone*zone){
	struct stat st;
	unsigned char*data;
	size_t size,used=0;
	int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0)return false;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<44||
	   (uint64_t)st.st_size>TZIF_DATA_MAX){close(fd);return false;}
	size=(size_t)st.st_size;
	if(!(data=malloc(size))){close(fd);return false;}
	while(used<size){
		ssize_t got=read(fd,data+used,size-used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0){free(data);close(fd);return false;}
		used+=(size_t)got;
	}
	tz_set_utc(zone);
	if(close(fd)<0||!tz_if_parse(data,size,zone)){free(data);tz_set_utc(zone);return false;}
	free(data);
	return true;
}

static bool tz_component_ok(const char*text,size_t length){
	if(!length||length>64||(length==1&&text[0]=='.')||
	   (length==2&&text[0]=='.'&&text[1]=='.'))return false;
	for(size_t i=0;i<length;i++)
		if((unsigned char)text[i]<' '||text[i]=='\\')return false;
	return true;
}

static bool tz_name_valid(const char*name){
	const char*part;
	if(!name||!*name||name[0]=='/'||strlen(name)>=TZ_PATH_MAX)return false;
	part=name;
	for(;;){
		const char*slash=strchr(part,'/');
		size_t length=slash?(size_t)(slash-part):strlen(part);
		if(!tz_component_ok(part,length))return false;
		if(!slash)return true;
		part=slash+1;
		if(!*part)return false;
	}
}

static bool tz_zone_path(const char*name,char*path,size_t size){
	const char*directory;
	int length;
	if(!tz_name_valid(name))return false;
	directory=tz_secure_process()?NULL:getenv("TZDIR");
	if(!directory||!*directory)directory=TZDATA_OVERLAY;
	else if(directory[0]!='/')return false;
	length=snprintf(path,size,"%s/%s",directory,name);
	return length>=0&&(size_t)length<size;
}

static bool tz_path_changed(void){
	struct stat st;
	if(!tz_loaded_file)return false;
	if(stat(tz_path,&st)<0)return true;
	return st.st_dev!=tz_path_stat.st_dev||st.st_ino!=tz_path_stat.st_ino||
		st.st_size!=tz_path_stat.st_size||st.st_mtime!=tz_path_stat.st_mtime||
		st.st_mtime_nsec!=tz_path_stat.st_mtime_nsec||st.st_ctime!=tz_path_stat.st_ctime||
		st.st_ctime_nsec!=tz_path_stat.st_ctime_nsec;
}

static void tz_remember_path(const char*path){
	strlcpy(tz_path,path,sizeof(tz_path));
	memset(&tz_path_stat,0,sizeof(tz_path_stat));
	(void)stat(tz_path,&tz_path_stat);
}

/* The UTC instant a rule's local wall time falls on, in a year, where offset is in force before it. */
static int64_t tz_transition(const tz_rule*rule,int64_t year,int32_t offset){
	static const unsigned month_days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	int64_t first=tz_days_from_civil(year,1,1),day;
	if(rule->kind=='J')day=rule->day-1+(tz_leap(year)&&rule->day>=60);
	else if(rule->kind=='D')day=rule->day;
	else{
		int64_t month_first=tz_days_from_civil(year,(unsigned)rule->month,1);
		int weekday=(int)((month_first+4)%7+7)%7;
		unsigned length=month_days[rule->month-1]+(rule->month==2&&tz_leap(year));
		int mday=1+(rule->day-weekday+7)%7+(rule->week-1)*7;
		if(mday>(int)length)mday-=7;
		day=month_first-first+mday-1;
	}
	return (first+day)*86400+rule->time-offset;
}

static bool tz_is_dst(const tz_posix*zone,time_t value){
	struct tm utc;
	time_t local=value+zone->std_offset;
	int64_t year,start,end;
	if(!zone->has_dst||!gmtime_r(&local,&utc))return false;
	year=(int64_t)utc.tm_year+1900;
	start=tz_transition(&zone->start,year,zone->std_offset);
	end=tz_transition(&zone->end,year,zone->dst_offset);
	/* South of the equator the summer spans the new year. */
	if(start<end)return value>=start&&value<end;
	return value>=start||value<end;
}

static void tz_zone_at(const tz_zone*zone,time_t value,
	int32_t*offset,bool*dst,const char**name
){
	const tz_file_type*type;
	size_t index=0,last;
	if(!zone->file){
		*dst=tz_is_dst(&zone->posix,value);
		*offset=*dst?zone->posix.dst_offset:zone->posix.std_offset;
		*name=*dst?zone->posix.dst_name:zone->posix.std_name;
		return;
	}
	last=zone->transition_count?zone->transition_count-1U:0;
	if(zone->has_tail&&(!zone->transition_count||value>zone->transitions[last])){
		*dst=tz_is_dst(&zone->tail,value);
		*offset=*dst?zone->tail.dst_offset:zone->tail.std_offset;
		*name=*dst?zone->tail.dst_name:zone->tail.std_name;
		return;
	}
	if(zone->transition_count&&value>=zone->transitions[0]){
		size_t low=0,high=zone->transition_count;
		while(low+1U<high){
			size_t middle=low+(high-low)/2U;
			if(zone->transitions[middle]<=value)low=middle;
			else high=middle;
		}
		index=zone->transition_types[low];
	}
	type=zone->types+index;
	*dst=type->dst;
	*offset=type->offset;
	*name=type->name;
}

static bool tz_source_file(const char*name){
	char path[TZ_PATH_MAX];
	if(!tz_zone_path(name,path,sizeof(path)))return false;
	tz_loaded_file=true;
	tz_remember_path(path);
	return tz_read_zone(path,&tz_current);
}

/* Running programs follow a change to TZ, /etc/TZ, /etc/localtime or the overlay. */
void tzset(void){
	char source[TZ_SOURCE_MAX];
	int saved=errno;
	bool secure=tz_secure_process();
	const char*text=secure?NULL:getenv("TZ"),*name;
	tz_posix posix;
	bool explicit_source=text!=NULL,changed;
	if(text)strlcpy(source,text,sizeof(source));
	else tz_read_conf(source,sizeof(source));
	changed=!tz_loaded||tz_loaded_explicit!=explicit_source||strcmp(source,tz_source)||
		tz_path_changed();
	if(!changed){errno=saved;return;}
	tz_loaded=true;tz_loaded_explicit=explicit_source;tz_loaded_file=false;tz_path[0]=0;
	strlcpy(tz_source,source,sizeof(tz_source));
	if(source[0]){
		name=source[0]==':'?source+1:source;
		if(source[0]!=':'&&tz_parse(source,&posix)){
			tz_set_utc(&tz_current);
			tz_current.posix=posix;
		}else if(!tz_source_file(name))tz_set_utc(&tz_current);
	}else if(explicit_source){
		tz_set_utc(&tz_current);
	}else{
		tz_loaded_file=true;
		tz_remember_path(TZ_LOCALTIME);
		if(!tz_read_zone(TZ_LOCALTIME,&tz_current))tz_set_utc(&tz_current);
	}
	tzname[0]=tz_current.posix.std_name;
	tzname[1]=tz_current.posix.dst_name;
	errno=saved;
}

struct tm*localtime_r(const time_t*value,struct tm*result){
	time_t local;
	int32_t offset;
	bool dst;
	const char*name;
	if(unlikely(!value||!result)){errno=EINVAL;return NULL;}
	tzset();
	tz_zone_at(&tz_current,*value,&offset,&dst,&name);
	local=*value+offset;
	if(!gmtime_r(&local,result))return NULL;
	result->tm_isdst=dst;
	result->tm_gmtoff=offset;
	result->tm_zone=name;
	return result;
}

time_t timegm(struct tm*time){
	int64_t year,month,days,seconds;
	time_t result;
	if(unlikely(!time)){errno=EINVAL;return (time_t)-1;}
	month=time->tm_mon;
	year=(int64_t)time->tm_year+1900+month/12;
	month%=12;
	if(month<0){month+=12;year--;}
	days=tz_days_from_civil(year,(unsigned)month+1,1)+time->tm_mday-1;
	seconds=days*86400+(int64_t)time->tm_hour*3600+(int64_t)time->tm_min*60+time->tm_sec;
	result=(time_t)seconds;
	if(!gmtime_r(&result,time))return (time_t)-1;
	return result;
}

static void tz_offsets(const tz_zone*zone,int32_t*offsets,size_t*count){
	size_t used=0;
	if(!zone->file){
		offsets[used++]=zone->posix.std_offset;
		if(zone->posix.has_dst&&zone->posix.dst_offset!=zone->posix.std_offset)
			offsets[used++]=zone->posix.dst_offset;
	}else for(size_t i=0;i<zone->type_count;i++){
		bool seen=false;
		for(size_t j=0;j<used;j++)if(offsets[j]==zone->types[i].offset)seen=true;
		if(!seen)offsets[used++]=zone->types[i].offset;
	}
	if(zone->file&&zone->has_tail){
		bool seen=false;
		for(size_t j=0;j<used;j++)if(offsets[j]==zone->tail.std_offset)seen=true;
		if(!seen)offsets[used++]=zone->tail.std_offset;
		seen=false;
		for(size_t j=0;j<used;j++)if(offsets[j]==zone->tail.dst_offset)seen=true;
		if(!seen)offsets[used++]=zone->tail.dst_offset;
	}
	*count=used;
}

/* A wall time a change of offset repeats or skips reads as tm_isdst says, or as standard time. */
time_t mktime(struct tm*time){
	struct tm wall;
	int32_t offsets[TZIF_TYPE_MAX+2];
	time_t utc,result;
	size_t count;
	bool found=false;
	if(unlikely(!time)){errno=EINVAL;return (time_t)-1;}
	tzset();
	wall=*time;
	if((utc=timegm(&wall))==(time_t)-1&&errno)return (time_t)-1;
	tz_offsets(&tz_current,offsets,&count);
	for(size_t i=0;i<count;i++){
		int32_t actual;
		bool dst;
		const char*name;
		time_t candidate=utc-offsets[i];
		tz_zone_at(&tz_current,candidate,&actual,&dst,&name);
		if(actual!=offsets[i]||(time->tm_isdst>=0&&dst!=!!time->tm_isdst))continue;
		result=candidate;found=true;break;
	}
	if(!found){
		int32_t offset=tz_current.posix.std_offset;
		if(time->tm_isdst>0&&tz_current.posix.has_dst)offset=tz_current.posix.dst_offset;
		result=utc-offset;
	}
	if(!localtime_r(&result,time))return (time_t)-1;
	return result;
}
