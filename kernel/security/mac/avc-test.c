/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/task/perm.h>
#include "mac-private.h"

static bool field(ipcbus_view event,const char *key,const char *wanted)
{
	const char *value=ipcbus_view_string(ipcbus_view_get(event,key),NULL);
	return value&&!strcmp(value,wanted);
}

static int64_t cache_hits(void)
{
	uint64_t buf[32];
	size_t size;
	if(ipcbus_kproperty_get("/kernel/security","AvcStats",buf,sizeof(buf),&size,NULL))return -1;
	ipcbus_view stats=ipcbus_view_root(buf,size,NULL);
	int64_t hits,misses;
	if(!ipcbus_view_int(ipcbus_view_get(stats,"misses"),&misses)||misses<=0)return -1;
	return ipcbus_view_int(ipcbus_view_get(stats,"hits"),&hits)?hits:-1;
}

int mac_avc_test(uint32_t source,uint32_t target)
{
	ipcbus_kconn *bus;
	ipcbus_ksub *sub=NULL;
	file *opened=NULL;
	int error=file_open(NULL,&opened,"/tmp/mac-context",FILE_CREATE|FILE_RW);
	if(error)return error;
	uint32_t label;
	error=mac_file_sid(opened,&label);
	if(!error&&label!=target)error=EIO;
	if(!error)error=ipcbus_kconn_create(0,&bus);
	if(error)goto out;
	error=ipcbus_kconn_subscribe(bus,"/kernel/security","Events",1,&sub);
	struct task *task=task_current();
	struct mac_cred *cred=mac_task_cred(task);
	uint32_t original=cred->sid;
	uint64_t caps=task->cap_effective;
	uid_t original_euid=task->euid;
	const uid_t test_euid=42422;
	unsigned received=0,saved=mac_get_mode();
	int64_t limited=0;
	int64_t previous=0,hits=cache_hits();
	for(unsigned mode=1;!error&&mode<=2;mode++){
		error=mac_set_mode(mode);
		cred->sid=source;
		task->cap_effective=caps&~(1ULL<<NS_CAP_AUDIT_CONTROL);
		task->euid=test_euid;
		for(unsigned i=0;!error&&i<4;i++)
			if(security_file_permission(opened,FILE_WRITE)!=(mode==1?0:EACCES))error=EIO;
		task->cap_effective=caps;
		task->euid=original_euid;
		cred->sid=original;
	}
	security_audit_flush();
	for(unsigned batch=0;!error&&received<=5&&(received<5||limited<3)&&batch<32;batch++){
		struct ipcbus_recv_ent entries[16];
		uint32_t handles[16];
		size_t count=0,n=0,ignored;
		error=ipcbus_kconn_recv(bus,NULL,0,entries,16,2000,&count);
		if(!error&&!count)error=ETIMEDOUT;
		for(size_t i=0;i<count;i++){
			if(entries[i].off!=IPCBUS_OFF_NONE)handles[n++]=entries[i].handle;
			if(entries[i].type!=IPCBUS_MSG_EVENT)continue;
			ipcbus_view event=ipcbus_kconn_value(bus,&entries[i]);
			int64_t euid;
			if(!ipcbus_view_int(ipcbus_view_get(event,"euid"),&euid)||euid!=test_euid)
				continue;
			if(field(event,"type","RATE_LIMITED")){
				int64_t count,first,last;
				if(!ipcbus_view_int(ipcbus_view_get(event,"count"),&count)||count<=0||
					!ipcbus_view_int(ipcbus_view_get(event,"first_ns"),&first)||
					!ipcbus_view_int(ipcbus_view_get(event,"last_ns"),&last)||first>last){
					error=EIO;
					break;
				}
				limited+=count;
				continue;
			}
			if(!field(event,"type","AVC_DENIED")||
				!field(event,"scontext","system_u:system_r:test_denied_t:s0")||
				!field(event,"tcontext","system_u:object_r:test_object_t:s0")||
				!field(event,"tclass","file")||!field(event,"perms","write"))continue;
			bool permissive;
			int64_t seq,result;
			if(!ipcbus_view_bool(ipcbus_view_get(event,"permissive"),&permissive)||
				!ipcbus_view_int(ipcbus_view_get(event,"result"),&result)||
				!ipcbus_view_int(ipcbus_view_get(event,"seq"),&seq)||seq<=previous||
				permissive!=(received<4)||result!=(permissive?0:EACCES)){error=EIO;break;}
			previous=seq;received++;
		}
		if(n)ipcbus_kconn_recv(bus,handles,n,NULL,0,0,&ignored);
	}
	if(mac_set_mode(saved))error=EIO;
	if(hits<0||cache_hits()<hits+3)error=EIO;
	if(sub)ipcbus_ksub_destroy(sub);
	ipcbus_kconn_destroy(bus);
	log_info("MAC audit: %u detailed denials and %lld summarized",received,(long long)limited);
	if(received!=5||limited!=3)error=EIO;
out:
	file_remove(opened);file_unref(opened);
	return error;
}

#define FLOOD_DENIALS 8192
#define FLOOD_EARLIER_EUID 42423
#define FLOOD_EUID 42424
#define FLOOD_DETAILED_MAX 64
#define REPLAY_PAGE 16
#define REPLAY_PAGES 64
#define REPLAY_BYTES (64U*1024U)

static int replay_call(ipcbus_kconn *bus,int64_t after,int64_t limit,void *reply,ipcbus_view *root)
{
	ipcbus_writer writer;
	const void *request;
	size_t length,size=0;
	int status=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"after");ipcbus_write_int(&writer,after);
	ipcbus_write_key(&writer,"limit");ipcbus_write_int(&writer,limit);
	ipcbus_write_map_end(&writer);
	int error=ipcbus_writer_finish(&writer,&request,&length);
	if(!error)error=ipcbus_kconn_call(bus,"/kernel/security","Replay",request,length,reply,REPLAY_BYTES,&size,&status,2000);
	ipcbus_writer_fini(&writer);
	if(!error&&status)error=status<0?-status:status;
	if(!error)*root=ipcbus_view_root(reply,size,NULL);
	return error;
}

static int replay_newest(ipcbus_kconn *bus,void *reply,int64_t *newest)
{
	ipcbus_view root;
	int error=replay_call(bus,0,1,reply,&root);
	if(error)return error;
	return ipcbus_view_int(ipcbus_view_get(root,"newest"),newest)?0:EIO;
}

static int replay_first(ipcbus_kconn *bus,void *reply,int64_t after,uid_t euid,int64_t *seq)
{
	for(unsigned page=0;page<REPLAY_PAGES;page++){
		ipcbus_view root,events;
		int64_t newest,next;
		int error=replay_call(bus,after,REPLAY_PAGE,reply,&root);
		if(error)return error;
		events=ipcbus_view_get(root,"events");
		for(size_t i=0;i<ipcbus_view_count(events);i++){
			ipcbus_view event=ipcbus_view_at(events,i);
			int64_t owner;
			if(!field(event,"type","AVC_DENIED")||!ipcbus_view_int(ipcbus_view_get(event,"euid"),&owner)||owner!=(int64_t)euid)continue;
			return ipcbus_view_int(ipcbus_view_get(event,"seq"),seq)?0:EIO;
		}
		if(!ipcbus_view_int(ipcbus_view_get(root,"newest"),&newest)||!ipcbus_view_int(ipcbus_view_get(root,"next"),&next)||
			next<=after||next>=newest)break;
		after=next;
	}
	return ENOENT;
}

static int replay_survived(ipcbus_kconn *bus,void *reply,int64_t seq,uid_t euid)
{
	ipcbus_view root,events,event;
	int64_t lost,record,owner;
	int error=replay_call(bus,seq-1,1,reply,&root);
	if(error)return error;
	events=ipcbus_view_get(root,"events");
	if(!ipcbus_view_int(ipcbus_view_get(root,"lost"),&lost)||lost||ipcbus_view_count(events)!=1)return EIO;
	event=ipcbus_view_at(events,0);
	if(!ipcbus_view_int(ipcbus_view_get(event,"seq"),&record)||record!=seq||!field(event,"type","AVC_DENIED")||
		!ipcbus_view_int(ipcbus_view_get(event,"euid"),&owner)||owner!=(int64_t)euid)return EIO;
	return 0;
}

int mac_avc_flood_test(uint32_t source,uint32_t target)
{
	struct task *task=task_current();
	uint64_t caps=task->cap_effective;
	uid_t original_euid=task->euid;
	ipcbus_kconn *bus=NULL;
	ipcbus_ksub *sub=NULL;
	int64_t newest=0,earlier=0,detailed=0,limited=0;
	void *reply=malloc(REPLAY_BYTES);
	int error=reply?ipcbus_kconn_create(0,&bus):ENOMEM;
	if(!error)error=ipcbus_kconn_subscribe(bus,"/kernel/security","Events",1,&sub);
	if(!error)error=replay_newest(bus,reply,&newest);
	task->cap_effective=caps&~(1ULL<<NS_CAP_AUDIT_CONTROL);
	if(!error){
		task->euid=FLOOD_EARLIER_EUID;
		mac_check(source,target,"file","write");
		error=replay_first(bus,reply,newest,FLOOD_EARLIER_EUID,&earlier);
	}
	task->euid=FLOOD_EUID;
	for(unsigned i=0;!error&&i<FLOOD_DENIALS;i++)mac_check(source,target,"file","write");
	task->cap_effective=caps;
	task->euid=original_euid;
	security_audit_flush();
	for(unsigned batch=0;!error&&detailed+limited<FLOOD_DENIALS&&batch<32;batch++){
		struct ipcbus_recv_ent entries[16];
		uint32_t handles[16];
		size_t received=0,held=0,ignored;
		error=ipcbus_kconn_recv(bus,NULL,0,entries,16,2000,&received);
		if(!error&&!received)error=ETIMEDOUT;
		for(size_t i=0;i<received;i++){
			if(entries[i].off!=IPCBUS_OFF_NONE)handles[held++]=entries[i].handle;
			if(entries[i].type!=IPCBUS_MSG_EVENT)continue;
			ipcbus_view event=ipcbus_kconn_value(bus,&entries[i]);
			int64_t owner,count;
			if(!ipcbus_view_int(ipcbus_view_get(event,"euid"),&owner)||owner!=FLOOD_EUID)continue;
			if(field(event,"type","AVC_DENIED"))detailed++;
			else if(field(event,"type","RATE_LIMITED")&&ipcbus_view_int(ipcbus_view_get(event,"count"),&count))limited+=count;
		}
		if(held)ipcbus_kconn_recv(bus,handles,held,NULL,0,0,&ignored);
	}
	/* The flood is far larger than the ring, so rotating the earlier record out would need the limiter to be bypassed. */
	if(!error&&(detailed+limited!=FLOOD_DENIALS||detailed>=FLOOD_DETAILED_MAX))error=EIO;
	if(!error)error=replay_survived(bus,reply,earlier,FLOOD_EARLIER_EUID);
	log_info("MAC audit flood: %lld detailed and %lld summarized, earlier record %lld error=%d",
		(long long)detailed,(long long)limited,(long long)earlier,error);
	if(sub)ipcbus_ksub_destroy(sub);
	if(bus)ipcbus_kconn_destroy(bus);
	free(reply);
	return error;
}
