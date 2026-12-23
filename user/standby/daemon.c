// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>
#include"standby.h"

#define STANDBY_EXEMPT_STATE "/run/standby-exempt"
#define STANDBY_EXEMPT_STATE_TMP "/run/standby-exempt.tmp"
#define STANDBY_EXEMPT_STATE_INVALID "/run/standby-exempt.invalid"
#define STANDBY_EXEMPT_STATE_SIZE (STANDBY_EXEMPT_MAX*12+1)

typedef struct{
	ipcbus_call*call;
	uint64_t since;
	uid_t uid;
}standby_waiter;

typedef struct{
	standby_policy policy;
	standby_waiter waiters[STANDBY_WAIT_MAX];
	int bus;
	int screen_property;
	int exempt_property;
	int events_channel;
}standby_server;

static bool monotonic_ms(uint64_t*now){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return false;
	*now=(uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
	return true;
}

static int check_request(const ipcbus_message*msg,size_t entries){
	if(ipcbus_view_size(msg->value)>128)return -EMSGSIZE;
	if((msg->flags&IPCBUS_MSGF_NOREPLY)||(msg->value.fds&&msg->value.fds->count)||
		ipcbus_view_type(msg->value)!=IPCBUS_TYPE_MAP||
		ipcbus_view_count(msg->value)!=entries)return -EINVAL;
	return 0;
}

static int32_t answer(ipcbus_call*call,int status){
	(void)ipcbus_reply(call,status,NULL);
	return 0;
}

static void screen_write(ipcbus_writer*writer,const standby_policy*policy){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"off");ipcbus_write_bool(writer,policy->off);
	ipcbus_write_key(writer,"off_since");ipcbus_write_int(writer,(int64_t)policy->off_since);
	ipcbus_write_map_end(writer);
}

static int publish_screen(standby_server*server){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	screen_write(&writer,&server->policy);
	if(writer.error){errno=writer.error;result=-1;}
	else result=ipcbus_property_set_writer(server->screen_property,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int publish_exempt(standby_server*server){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<server->policy.count;i++)
		ipcbus_write_int(&writer,(int64_t)server->policy.exempt[i]);
	ipcbus_write_array_end(&writer);
	if(writer.error){errno=writer.error;result=-1;}
	else result=ipcbus_property_set_writer(server->exempt_property,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int write_state(int fd,const char*data,size_t length){
	while(length){
		ssize_t written=write(fd,data,length);
		if(written<0){
			if(errno==EINTR)continue;
			return errno;
		}
		if(!written)return EIO;
		data+=written;
		length-=(size_t)written;
	}
	return 0;
}

static int save_exempt(const standby_policy*policy){
	char data[STANDBY_EXEMPT_MAX*12];
	size_t length=0;
	int fd,error=0;
	for(size_t i=0;i<policy->count;i++){
		int n=snprintf(data+length,sizeof(data)-length,"%u\n",
			(unsigned)policy->exempt[i]);
		if(n<0||(size_t)n>=sizeof(data)-length)return EOVERFLOW;
		length+=(size_t)n;
	}
	fd=open(STANDBY_EXEMPT_STATE_TMP,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);
	if(fd<0)return errno;
	if(fchmod(fd,0600)<0)error=errno;
	if(!error)error=write_state(fd,data,length);
	if(!error&&fsync(fd)<0)error=errno;
	if(close(fd)<0&&!error)error=errno;
	if(error){
		(void)unlink(STANDBY_EXEMPT_STATE_TMP);
		return error;
	}
	if(rename(STANDBY_EXEMPT_STATE_TMP,STANDBY_EXEMPT_STATE)<0){
		error=errno;
		(void)unlink(STANDBY_EXEMPT_STATE_TMP);
		return error;
	}
	return 0;
}

static int load_saved_exempt(standby_server*server){
	char data[STANDBY_EXEMPT_STATE_SIZE];
	standby_policy restored={0};
	struct stat st;
	size_t length=0;
	int fd=open(STANDBY_EXEMPT_STATE,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return errno==ENOENT?0:errno;
	if(fstat(fd,&st)<0){int error=errno;close(fd);return error;}
	if(!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&0077)||st.st_size<0||
	   (uint64_t)st.st_size>=sizeof(data)){
		close(fd);
		return EPROTO;
	}
	for(;;){
		ssize_t n=read(fd,data+length,sizeof(data)-1-length);
		if(n<0){
			if(errno==EINTR)continue;
			int error=errno;
			close(fd);
			return error;
		}
		if(!n)break;
		length+=(size_t)n;
		if(length==sizeof(data)-1){
			char extra;
			do n=read(fd,&extra,1);while(n<0&&errno==EINTR);
			if(n){close(fd);return n<0?errno:EOVERFLOW;}
			break;
		}
	}
	close(fd);
	data[length]=0;
	for(char*cursor=data;*cursor;){
		char*end;
		unsigned long value;
		if(*cursor<'0'||*cursor>'9')return EPROTO;
		errno=0;
		value=strtoul(cursor,&end,10);
		if(errno||end==cursor||*end!='\n'||value>=UINT32_MAX||
		   standby_exempt(&restored,(uid_t)value,true))return EPROTO;
		cursor=end+1;
	}
	server->policy.count=restored.count;
	memcpy(server->policy.exempt,restored.exempt,sizeof(restored.exempt));
	return 0;
}

static bool exempt_same(const standby_policy*a,const standby_policy*b){
	if(a->count!=b->count)return false;
	for(size_t i=0;i<a->count;i++)
		if(a->exempt[i]!=b->exempt[i])return false;
	return true;
}

static int load_exempt(standby_server*server){
	ipcbus_result result={0};
	int error=0;
	if(ipcbus_read_property(server->bus,STANDBY_PATH,"Exempt",&result)<0)
		return errno;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY||
	   ipcbus_view_count(result.value)>STANDBY_EXEMPT_MAX)error=EPROTO;
	server->policy.count=0;
	for(size_t i=0;!error&&i<ipcbus_view_count(result.value);i++){
		int64_t uid;
		if(!ipcbus_view_int(ipcbus_view_at(result.value,i),&uid)||uid<0||uid>=UINT32_MAX)
			error=EPROTO;
		else if(standby_exempt(&server->policy,(uid_t)uid,true))
			error=EPROTO;
	}
	ipcbus_result_release(server->bus,&result);
	if(error)errno=error;
	return error;
}

/*
 * Neither source stops the service: without either, no UID is exempt. A
 * damaged file is set aside before its place is written again.
 */
static void restore_exempt(standby_server*server){
	int error=load_exempt(server);
	if(error){
		server->policy.count=0;
		fprintf(stderr,"standbyd: ignoring published exemptions: %s\n",strerror(error));
	}
	if((error=load_saved_exempt(server))){
		int kept=renameat2(AT_FDCWD,STANDBY_EXEMPT_STATE,AT_FDCWD,
			STANDBY_EXEMPT_STATE_INVALID,RENAME_NOREPLACE)<0?errno:0;
		fprintf(stderr,"standbyd: ignoring saved exemptions: %s\n",strerror(error));
		if(kept&&kept!=EEXIST)return;
	}
	if((error=save_exempt(&server->policy)))
		fprintf(stderr,"standbyd: cannot save exemptions: %s\n",strerror(error));
}

static void admission_event(standby_server*server,const char*decision){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"decision");ipcbus_write_string(&writer,decision);
	ipcbus_write_map_end(&writer);
	if(!writer.error)(void)ipcbus_send_channel_writer(server->events_channel,&writer);
	ipcbus_writer_fini(&writer);
}

static int32_t set_screen_property(int bus,int property,ipcbus_call*call,
				   const ipcbus_message*msg,void*data){
	standby_server*server=data;
	uint64_t now;
	bool off,changed;
	int r;
	(void)bus;(void)property;
	if(!call)return 0;
	if(msg->uid)return answer(call,-EPERM);
	if((r=check_request(msg,1)))return answer(call,r);
	if(!ipcbus_view_bool(ipcbus_view_get(msg->value,"off"),&off))
		return answer(call,-EINVAL);
	if(!monotonic_ms(&now))return answer(call,-errno);
	changed=server->policy.off!=off;
	standby_screen(&server->policy,off,now);
	if(changed&&publish_screen(server)<0)return answer(call,-errno);
	return answer(call,0);
}

static int32_t set_exempt(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	standby_server*server=data;
	int64_t uid;
	bool exempt;
	int r,error;
	standby_policy previous;
	(void)bus;
	if(msg->uid)return -EPERM;
	if((r=check_request(msg,2)))return r;
	if(!ipcbus_view_int(ipcbus_view_get(msg->value,"uid"),&uid)||uid<0||uid>=UINT32_MAX||
		!ipcbus_view_bool(ipcbus_view_get(msg->value,"exempt"),&exempt))return -EINVAL;
	previous=server->policy;
	r=standby_exempt(&server->policy,(uid_t)uid,exempt);
	if(!r&&!exempt_same(&previous,&server->policy)){
		if((error=save_exempt(&server->policy))){
			server->policy=previous;
			return -error;
		}
		if(publish_exempt(server)<0){
			error=errno;
			server->policy=previous;
			if((r=save_exempt(&server->policy)))
				fprintf(stderr,"standbyd: cannot restore exemption state: %s\n",
					strerror(r));
			r=-error;
		}
	}
	(void)call;
	return r;
}

static int32_t admit(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	standby_server*server=data;
	standby_waiter*slot=NULL;
	unsigned int used=0;
	uint64_t now;
	bool wait;
	int r;
	(void)bus;
	if((r=check_request(msg,1)))return r;
	if(!ipcbus_view_bool(ipcbus_view_get(msg->value,"wait"),&wait))return -EINVAL;
	if(!monotonic_ms(&now))return -errno;
	if(!standby_delay(&server->policy,msg->uid,now)){
		admission_event(server,"admitted");
		return 0;
	}
	if(!wait)return -EAGAIN;
	for(size_t i=0;i<STANDBY_WAIT_MAX;i++){
		standby_waiter*w=&server->waiters[i];
		if(!w->call&&!slot)slot=w;
		if(w->call&&w->uid==msg->uid)used++;
	}
	if(used>=STANDBY_WAIT_PER_UID)return -EDQUOT;
	if(!slot)return -ENOSPC;
	if(!(slot->call=ipcbus_defer(call)))return -errno;
	slot->uid=msg->uid;
	slot->since=now;
	admission_event(server,"deferred");
	return 0;
}

static void reply(standby_waiter*w,int status){
	ipcbus_call*call=w->call;
	w->call=NULL;
	(void)ipcbus_reply(call,status,NULL);
}

static void canceled(int bus,int method,const ipcbus_message*msg,void*data){
	standby_server*server=data;
	(void)bus;(void)method;
	for(size_t i=0;i<STANDBY_WAIT_MAX;i++){
		standby_waiter*w=&server->waiters[i];
		if(w->call&&ipcbus_call_id(w->call)==msg->call_id){
			reply(w,-ECANCELED);
			break;
		}
	}
}

static int service_waiters(standby_server*server,uint64_t now){
	int timeout=-1;
	for(size_t i=0;i<STANDBY_WAIT_MAX;i++){
		standby_waiter*w=&server->waiters[i];
		uint64_t age;
		int delay,left;
		if(!w->call)continue;
		age=now>=w->since?now-w->since:0;
		if(age>=STANDBY_WAIT_MS){
			admission_event(server,"expired");
			reply(w,-ETIMEDOUT);
			continue;
		}
		delay=standby_delay(&server->policy,w->uid,now);
		if(!delay){
			admission_event(server,"admitted");
			reply(w,0);
			continue;
		}
		left=STANDBY_WAIT_MS-(int)age;
		if(delay>left)delay=left;
		if(timeout<0||delay<timeout)timeout=delay;
	}
	return timeout;
}

static int inherited_fd(const char*name){
	const char*text=getenv(name);
	char*end;
	long fd;
	if(!text||!*text)return -1;
	errno=0;
	fd=strtol(text,&end,10);
	return errno||*end||fd<3||fd>INT_MAX?-1:(int)fd;
}

int main(void){
	static standby_server server;
	ipcbus_writer initial;
	int bus,method,publication=inherited_fd("ESYSMGR_BUS_FD");
	int ready=inherited_fd("ESYSMGR_STARTUP_FD");
	server.screen_property=server.exempt_property=server.events_channel=-1;
	if(publication<0||ready<0||ready==publication||geteuid()){
		fprintf(stderr,"standbyd: requires its system service unit\n");
		return 1;
	}
	bus=ipcbus_import(publication);
	if(bus<0)goto fail;
	server.bus=bus;
	close(publication);
	if(ipcbus_set_mode(bus,0400)<0)goto fail;
	server.events_channel=ipcbus_create_channel(bus,STANDBY_PATH,"Events");
	if(server.events_channel<0||ipcbus_chmod(server.events_channel,0444)<0)goto fail;
	ipcbus_writer_init(&initial,NULL,0);
	screen_write(&initial,&server.policy);
	server.screen_property=initial.error?-1:ipcbus_create_property_writer(bus,
		STANDBY_PATH,"Screen",IPCBUS_PROP_REVIEW,&initial,
		set_screen_property,&server);
	ipcbus_writer_fini(&initial);
	if(server.screen_property<0||ipcbus_chmod(server.screen_property,0644)<0)goto fail;
	ipcbus_writer_init(&initial,NULL,0);
	ipcbus_write_array_begin(&initial);
	ipcbus_write_array_end(&initial);
	server.exempt_property=initial.error?-1:ipcbus_create_property_writer(bus,
		STANDBY_PATH,"Exempt",IPCBUS_PROP_READONLY|IPCBUS_PROP_PERSISTENT,
		&initial,NULL,NULL);
	ipcbus_writer_fini(&initial);
	if(server.exempt_property<0||ipcbus_chmod(server.exempt_property,0444)<0)goto fail;
	restore_exempt(&server);
	if(publish_exempt(&server)<0)goto fail;
	if(ipcbus_set_mode(bus,0111)<0||
		ipcbus_create_method(bus,STANDBY_PATH,"SetExempt",set_exempt,&server)<0)goto fail;
	method=ipcbus_create_method_ex(bus,STANDBY_PATH,"Admit",IPCBUS_REG_CANCEL,admit,&server);
	if(method<0||ipcbus_method_on_cancel(method,canceled)<0)goto fail;
	if(write(ready,"OK\n",3)!=3)goto fail;
	close(ready);
	for(;;){
		uint64_t now;
		if(!monotonic_ms(&now))break;
		if(ipcbus_poll(bus,service_waiters(&server,now))<0&&errno!=EINTR)break;
	}
fail:
	perror("standbyd");
	return 1;
}
