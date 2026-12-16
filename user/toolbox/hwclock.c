/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include"date_util.h"

#define HWCLOCK_RTC_DEFAULT "/sys/class/rtc/rtc0/since_epoch"

static int hwclock_ipcbus_rtc(bool write,const timespec*set,timespec*read){
	int bus=ipcbus_create();
	int error=0;
	bool found=false;
	if(bus<0)return -1;
	/* /bus lists individual properties. Only the RTC collection pairs
	 * a provider path with the instance required by SetTime. The RTC core
	 * registers at most one active provider. */
	ipcbus_result listing={0};
	if(ipcbus_call_method(bus,"/kernel/rtc","ListPage",NULL,&listing)<0){
		error=errno;
		goto out;
	}
	if(listing.status<0){
		error=-listing.status;
		goto out;
	}
	ipcbus_view entries=ipcbus_view_get(listing.value,"entries");
	if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||
	   ipcbus_view_count(entries)>1){
		error=EBADMSG;
		goto out;
	}
	if(ipcbus_view_count(entries)){
		ipcbus_view row=ipcbus_view_at(entries,0);
		const char*path=ipcbus_view_string(
			ipcbus_view_get(row,"path"),NULL
		);
		ipcbus_result result={0};
		int64_t sec,nsec=0,instance;
		ipcbus_view id=ipcbus_view_get(row,"instance");
		if(!path||!ipcbus_view_int(id,&instance)||instance<=0){
			error=EBADMSG;
			goto out;
		}
		if(!write){
			if(ipcbus_read_property(bus,path,"Time",&result)<0){
				error=errno;
				goto out;
			}
			ipcbus_view value=result.value;
			ipcbus_view ok=ipcbus_view_get(value,"valid");
			ipcbus_view seconds=ipcbus_view_get(value,"unix_sec");
			ipcbus_view nanos=ipcbus_view_get(value,"nsec");
			bool valid=false;
			if(ipcbus_view_bool(ok,&valid)&&valid&&
			   ipcbus_view_int(seconds,&sec)&&
			   ipcbus_view_int(nanos,&nsec)&&
			   sec>=0&&nsec>=0&&nsec<1000000000L){
				read->tv_sec=(time_t)sec;
				read->tv_nsec=(long)nsec;
				found=true;
				error=(int64_t)read->tv_sec==sec?0:EOVERFLOW;
			}
			ipcbus_result_release(bus,&result);
		}else{
			ipcbus_writer writer;
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"instance");
			ipcbus_write_int(&writer,instance);
			ipcbus_write_key(&writer,"unix_sec");
			ipcbus_write_int(&writer,set->tv_sec);
			ipcbus_write_key(&writer,"nsec");
			ipcbus_write_int(&writer,set->tv_nsec);
			ipcbus_write_map_end(&writer);
			if(ipcbus_call_method_writer(
				bus,path,"SetTime",&writer,&result
			)<0)
				error=errno;
			else if(result.status<0)error=-result.status;
			else found=true;
			ipcbus_result_release(bus,&result);
			ipcbus_writer_fini(&writer);
		}
	}
out:
	ipcbus_result_release(bus,&listing);
	if(!error&&!found)error=ENODATA;
	ipcbus_destroy(bus);
	if(error){errno=error;return -1;}
	return 0;
}

static int hwclock_read_rtc(const char*path,timespec*time){
	char text[64],*end=NULL;
	long long epoch;
	size_t length=0;
	ssize_t got;
	int fd;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	while(length<sizeof(text)-1){
		got=read(fd,text+length,sizeof(text)-1-length);
		if(got<0&&errno==EINTR)continue;
		if(got<0)goto fail;
		if(!got)break;
		length+=(size_t)got;
	}
	if(length==sizeof(text)-1){
		char extra;
		do got=read(fd,&extra,1);while(got<0&&errno==EINTR);
		if(got<0)goto fail;
		if(got){errno=EOVERFLOW;goto fail;}
	}
	{
		int saved=errno;
		close(fd);
		errno=saved;
	}
	if(!length){errno=ENODATA;return -1;}
	text[length]=0;
	if(memchr(text,0,length))return errno=EINVAL,-1;
	errno=0;
	epoch=strtoll(text,&end,10);
	if(errno||end==text)return errno=EINVAL,-1;
	while(isspace((unsigned char)*end))end++;
	if(*end||epoch<0)return errno=EINVAL,-1;
	time->tv_sec=(time_t)epoch,time->tv_nsec=0;
	if((long long)time->tv_sec!=epoch)return errno=EOVERFLOW,-1;
	return 0;
fail:
	{
		int saved=errno;
		close(fd);
		errno=saved;
	}
	return -1;
}

static int hwclock_write_rtc(const char*path,const timespec*time){
	char text[32];
	int length=snprintf(text,sizeof(text),"%lld\n",(long long)time->tv_sec);
	int fd,r;
	if(length<0||(size_t)length>=sizeof(text))return -1;
	if((fd=open(path,O_WRONLY|O_CLOEXEC))<0)return -1;
	r=full_write(fd,text,(size_t)length);
	{
		int saved=errno;
		if(close(fd)<0&&r>=0)r=-1,saved=errno;
		errno=saved;
	}
	return r<0?-1:0;
}

int hwclock_main(int argc,char**argv){
	enum{OPT_VERBOSE=256};
	static const struct option long_options[]={
		{"rtc",required_argument,NULL,'f'},
		{"show",no_argument,NULL,'r'},
		{"systohc",no_argument,NULL,'w'},
		{"hctosys",no_argument,NULL,'s'},
		{"utc",no_argument,NULL,'u'},
		{"localtime",no_argument,NULL,'l'},
		{"verbose",no_argument,NULL,OPT_VERBOSE},
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*rtc=HWCLOCK_RTC_DEFAULT;
	bool show=false,systohc=false,hctosys=false,utc=true,verbose=false;
	int option,status=0;
	timespec now={0};
	optind=0;
	while((option=getopt_long(argc,argv,"f:rwsulhV",long_options,NULL))!=-1)
		switch(option){
			case 'f':rtc=optarg;break;
			case 'r':show=true;break;
			case 'w':systohc=true;break;
			case 's':hctosys=true;break;
			case 'u':utc=true;break;
			case 'l':utc=false;break;
			case OPT_VERBOSE:verbose=true;break;
			case 'h':return toolbox_print_help("hwclock")<0?1:0;
			case 'V':return toolbox_print_version("hwclock")<0?1:0;
			default:return 1;
		}
	if(optind!=argc){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if(show+systohc+hctosys>1){error_msg("choose one of --show, --systohc or --hctosys");return 1;}
	if(!systohc&&!hctosys)show=true;
	if(systohc){
		if(clock_gettime(CLOCK_REALTIME,&now)<0){perror_msg("cannot read system clock");return 1;}
		if(!strcmp(rtc,HWCLOCK_RTC_DEFAULT)?
		   hwclock_ipcbus_rtc(true,&now,NULL):hwclock_write_rtc(rtc,&now)<0){
			perror_msg(rtc);return 1;
		}
		if(!verbose)return 0;
	}else{
		if(!strcmp(rtc,HWCLOCK_RTC_DEFAULT)?
		   hwclock_ipcbus_rtc(false,NULL,&now):hwclock_read_rtc(rtc,&now)<0){
			perror_msg(rtc);return 1;
		}
		if(hctosys&&clock_settime(CLOCK_REALTIME,&now)<0){
			perror_msg("cannot set system clock");return 1;
		}
	}
	if(show||hctosys||verbose){
		char text[128];
		if(date_format_time(text,sizeof(text),"%Y-%m-%d %H:%M:%S.%N%:z",&now,utc)!=0){
			error_msg("cannot format realtime clock");return 1;
		}
		printf("%s\n",text);
	}
	return status;
}
