/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"logd.h"
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<sys/param.h>
#include<sys/capability.h>
#include<aux/permissions.h>
#include<cJSON.h>

void logd_put_int(ipcbus_writer*w,const char*key,int64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,value);
}

void logd_put_string(ipcbus_writer*w,const char*key,const char*value){
	ipcbus_write_key(w,key);
	ipcbus_write_string(w,value);
}

static int number(ipcbus_view v,const char*key,int64_t*value,int64_t min,int64_t max){
	ipcbus_view field=ipcbus_view_get(v,key);
	if(!field.at)return 0;
	return ipcbus_view_int(field,value)&&*value>=min&&*value<=max?0:-EINVAL;
}

static const char*string(ipcbus_view v,const char*key,size_t max){
	size_t len;
	const char*s=ipcbus_view_string(ipcbus_view_get(v,key),&len);
	return s&&len<max&&!memchr(s,0,len)?s:NULL;
}

/* Explicit replies keep one ipcbus_poll bounded to one receive batch. */
static int answer(ipcbus_call*call,int status){
	ipcbus_reply(call,status,NULL);
	return 0;
}

static bool logd_peer_readable(const ipcbus_message*m){
	return ipcbus_peer_capable(m,CAP_SYSLOG)||
		(m&&m->uid&&ipcbus_peer_in_group(m,AUX_SYSLOG_GID));
}

static bool logd_peer_control(const ipcbus_message*m){
	return m&&m->uid&&ipcbus_peer_in_group(m,AUX_SYSLOG_CONTROL_GID);
}

static bool logd_peer_level(const ipcbus_message*m){
	return m&&m->uid&&(ipcbus_peer_in_group(m,AUX_SETTINGS_GID)||
		ipcbus_peer_in_group(m,AUX_SYSLOG_CONTROL_GID));
}

static int logd_restrict_method(int method,gid_t group){
	int saved;
	if(method<0)return -1;
	if(ipcbus_chown(method,(uid_t)-1,group)<0||
		ipcbus_chmod(method,0610)<0){
		saved=errno;
		ipcbus_close(method);
		errno=saved;
		return -1;
	}
	return 0;
}

static void on_security_event(int bus,int sub,const ipcbus_message*m,void*opaque)
{
	logd*d=opaque;
	(void)bus;(void)sub;
	if(m->type==IPCBUS_MSG_EVENT||m->type==IPCBUS_MSG_LOST)d->security_pending=true;
}

static void security_replay(logd*d)
{
	ipcbus_writer writer;
	if(!logd_security_storage(d))return;
	int64_t after=d->security_seq;
	ipcbus_writer_init(&writer,NULL,0);
	for(unsigned page=0;page<256;page++){
		ipcbus_result reply={0};
		uint64_t committed = d->security_seq;
		ipcbus_writer_reset(&writer);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"after");ipcbus_write_int(&writer,after);
		ipcbus_write_map_end(&writer);
		if(ipcbus_call_method_writer(d->bus,"/kernel/security","Replay",&writer,&reply)<0||reply.status!=0){
			if(reply.value.at)ipcbus_result_release(d->bus,&reply);
			break;
		}
		int64_t lost=0;
		ipcbus_view_int(ipcbus_view_get(reply.value,"lost"),&lost);
		if(lost>0&&logd_security_event(d,(ipcbus_view){0},(uint64_t)lost)<0){
			ipcbus_result_release(d->bus,&reply);break;
		}
		if(lost>0)d->security_seq+=(uint64_t)lost;
		ipcbus_view events=ipcbus_view_get(reply.value,"events");
		bool written=true;
		for(size_t i=0;i<ipcbus_view_count(events);i++){
			ipcbus_view event=ipcbus_view_at(events,i);
			int64_t seq;
			if(!ipcbus_view_int(ipcbus_view_get(event,"seq"),&seq)||
				logd_security_event(d,event,0)<0){written=false;break;}
			d->security_seq=seq;
		}
		int64_t next=after;
		bool more=ipcbus_view_int(ipcbus_view_get(reply.value,"next"),&next)&&next>after;
		ipcbus_result_release(d->bus,&reply);
		if (written && logd_security_sync(d) < 0)
			written = false;
		if (!written)
			d->security_seq = committed;
		if(!written||!more)break;
		after=next;
	}
	ipcbus_writer_fini(&writer);
	/* An open file would keep /data from being unmounted. */
	logd_security_close(d);
}

static int on_write(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	logd*d=opaque;
	int64_t level=AUX_LOG_INFO;
	const char*tag=string(m->value,"tag",AUX_LOG_TAG_MAX);
	const char*text=string(m->value,"message",AUX_LOG_TEXT_MAX);
	aux_log_record r={.level=level};
	(void)bus;
	if(!tag||!tag[0]||!text||number(m->value,"level",&level,0,AUX_LOG_VERBOSE)<0)
		return answer(call,-EINVAL);
	r.level=level;
	logd_identity(&r,m->tgid,m->pid,m->uid,m->gid);
	snprintf(r.tag,sizeof(r.tag),"%s",tag);
	snprintf(r.message,sizeof(r.message),"%s",text);
	strcpy(r.source,"client");
	/* Anyone may write; only init says for whom. Others are who the kernel says they are. */
	if(!m->uid&&m->tgid==1){
		const char*unit=string(m->value,"unit",AUX_LOG_UNIT_MAX);
		const char*stream=string(m->value,"stream",8);
		const char*source=string(m->value,"source",sizeof(r.source));
		if(unit)snprintf(r.unit,sizeof(r.unit),"%s",unit);
		if(stream)snprintf(r.stream,sizeof(r.stream),"%s",stream);
		if(source)snprintf(r.source,sizeof(r.source),"%s",source);
	}
	ipcbus_view fields=ipcbus_view_get(m->value,"fields");
	if(fields.at){
		if(ipcbus_view_type(fields)!=IPCBUS_TYPE_MAP||ipcbus_view_count(fields)>16)return answer(call,-EINVAL);
		cJSON*object=cJSON_CreateObject();
		if(!object)return answer(call,-ENOMEM);
		bool valid=true;
		for(size_t i=0;i<ipcbus_view_count(fields);i++){
			size_t len;
			const char*key=ipcbus_view_key_at(fields,i,&len);
			const char*value=ipcbus_view_string(ipcbus_view_at(fields,i),NULL);
			if(!key||len>63||!value||strlen(value)>255||!cJSON_AddStringToObject(object,key,value)){valid=false;break;}
		}
		if(!cJSON_PrintPreallocated(object,r.fields,sizeof(r.fields),false))valid=false;
		cJSON_Delete(object);
		if(!valid)return answer(call,-EINVAL);
	}
	return answer(call,logd_push(d,&r));
}

static bool matches(const aux_log_record*r,const aux_log_query*q){
	return r->level<=q->level&&(q->pid<0||r->pid==q->pid)&&
		(!q->tag||!strcmp(q->tag,r->tag))&&(!q->source||!strcmp(q->source,r->source))&&
		(!q->unit||!strcmp(q->unit,r->unit))&&(!q->boot||!strcmp(q->boot,r->boot))&&
		(!q->buffer||!strcmp(q->buffer,r->buffer))&&
		r->time>=q->since&&(!q->until||r->time<=q->until);
}

static void write_record(ipcbus_writer*w,const aux_log_record*r){
	ipcbus_write_map_begin(w);
	logd_put_int(w,"seq",r->seq);
	logd_put_int(w,"time",r->time);
	logd_put_int(w,"level",r->level);
	logd_put_int(w,"pid",r->pid);
	logd_put_int(w,"uid",r->uid);
	logd_put_int(w,"tid",r->tid);
	logd_put_int(w,"gid",r->gid);
	logd_put_int(w,"realtime",r->realtime);
	logd_put_int(w,"received",r->received);
	logd_put_int(w,"facility",r->facility);
	logd_put_string(w,"boot",r->boot);
	logd_put_string(w,"comm",r->comm);
	logd_put_string(w,"unit",r->unit);
	logd_put_string(w,"stream",r->stream);
	logd_put_string(w,"buffer",r->buffer);
	logd_put_string(w,"fields",r->fields);
	logd_put_string(w,"tag",r->tag);
	logd_put_string(w,"source",r->source);
	logd_put_string(w,"message",r->message);
	ipcbus_write_map_end(w);
}

static int on_read(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	logd*d=opaque;
	aux_log_query q={.level=AUX_LOG_VERBOSE,.pid=-1};
	const aux_log_record*page[LOGD_PAGE];
	unsigned count=0;
	int64_t cursor=0,epoch=0,level=q.level,pid=-1,since=0,until=0;
	uint64_t end,oldest=d->next,present=0;
	ipcbus_writer w;
	(void)bus;
	if(!logd_peer_readable(m))return answer(call,-EACCES);
	if(number(m->value,"cursor",&cursor,0,INT64_MAX)<0||number(m->value,"epoch",&epoch,0,INT64_MAX)<0||
		number(m->value,"level",&level,0,AUX_LOG_VERBOSE)<0||number(m->value,"pid",&pid,-1,INT_MAX)<0||
		number(m->value,"since",&since,0,INT64_MAX)<0||number(m->value,"until",&until,0,INT64_MAX)<0)
		return answer(call,-EINVAL);
	q.tag=string(m->value,"tag",AUX_LOG_TAG_MAX),q.source=string(m->value,"source",16);
	q.unit=string(m->value,"unit",AUX_LOG_UNIT_MAX),q.boot=string(m->value,"boot",33),q.buffer=string(m->value,"buffer",8);
	if((ipcbus_view_get(m->value,"unit").at&&!q.unit)||(ipcbus_view_get(m->value,"boot").at&&!q.boot)||
		(ipcbus_view_get(m->value,"buffer").at&&!q.buffer))return answer(call,-EINVAL);
	if((ipcbus_view_get(m->value,"tag").at&&!q.tag)||(ipcbus_view_get(m->value,"source").at&&!q.source))
		return answer(call,-EINVAL);
	if(epoch&&(uint64_t)epoch!=d->epoch)cursor=0;
	if((uint64_t)cursor>d->next)return answer(call,-ERANGE);
	q.level=level,q.pid=pid,q.since=since,q.until=until;
	for(unsigned i=0;i<LOGD_RECORDS;i++){
		const aux_log_record*r=&d->ring[i].record;
		unsigned at;
		if(!r->seq)continue;
		if(r->seq<oldest)oldest=r->seq;
		if(r->seq<(uint64_t)cursor||!matches(r,&q))continue;
		for(at=0;at<count&&page[at]->seq<r->seq;at++);
		if(at==LOGD_PAGE)continue;
		if(count<LOGD_PAGE)count++;
		for(unsigned j=count-1;j>at;j--)page[j]=page[j-1];
		page[at]=r;
	}
	if(!cursor)cursor=oldest;
	end=count==LOGD_PAGE?page[count-1]->seq+1:d->next;
	for(unsigned i=0;i<LOGD_RECORDS;i++){
		uint64_t seq=d->ring[i].record.seq;
		if(seq&&(uint64_t)cursor<=seq&&seq<end)present++;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	logd_put_int(&w,"cursor",end);
	logd_put_int(&w,"epoch",d->epoch);
	logd_put_int(&w,"oldest",oldest);
	logd_put_int(&w,"next",d->next);
	logd_put_int(&w,"lost",end-(uint64_t)cursor-present);
	/* Not the epoch: that would give every follower the kept records again. */
	logd_put_int(&w,"cleared",d->cleared);
	ipcbus_write_key(&w,"records");
	ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<count;i++)write_record(&w,page[i]);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return 0;
}

static int on_clear(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	logd*d=opaque;
	int64_t buffers=7;
	(void)bus;
	if(!logd_peer_control(m)&&!ipcbus_peer_capable(m,CAP_SYSLOG))
		return answer(call,-EACCES);
	if(number(m->value,"buffers",&buffers,1,7)<0)return answer(call,-EINVAL);
	bool removed=false;
	for(unsigned i=0;i<LOGD_RECORDS;i++){
		logd_slot*s=&d->ring[i];
		unsigned b=!strcmp(s->record.buffer,"kernel")?4:!strcmp(s->record.buffer,"system")?2:1;
		if(s->record.seq&&(buffers&b))s->source->records--,s->record.seq=0,removed=true;
	}
	if(removed)d->cleared++;
	d->dirty=true;
	return answer(call,0);
}

static void add_pipe(logd*d,logd_pipe*p){
	if(d->tail)d->tail->next=p;else d->pipes=p;
	d->tail=p,p->next=NULL;
}

static int on_stream(int bus,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	logd*d=opaque;
	const char*unit=string(m->value,"unit",AUX_LOG_UNIT_MAX);
	const char*stream=string(m->value,"stream",8);
	int64_t level=AUX_LOG_INFO;
	int fds[2]={-1,-1},r,one=1,type,domain;
	socklen_t size=sizeof(type);
	logd_pipe*p;
	ipcbus_writer w;
	(void)bus;
	if(!ipcbus_peer_capable(m,CAP_SYSLOG)||m->tgid!=1)return answer(call,-EACCES);
	if(!unit||!unit[0]||!stream||(strcmp(stream,"stdout")&&strcmp(stream,"stderr"))||
		number(m->value,"level",&level,0,AUX_LOG_VERBOSE)<0)return answer(call,-EINVAL);
	if(!(p=calloc(1,sizeof(*p))))return answer(call,-ENOMEM);
	ipcbus_view recovery=ipcbus_view_get(m->value,"reader");
	if(recovery.at){
		fds[0]=ipcbus_view_fd(recovery);
		if(fds[0]<0||getsockopt(fds[0],SOL_SOCKET,SO_TYPE,&type,&size)<0||type!=SOCK_STREAM||
			getsockopt(fds[0],SOL_SOCKET,SO_DOMAIN,&domain,&size)<0||domain!=AF_UNIX){
			free(p);return answer(call,-EINVAL);
		}
		fds[0]=ipcbus_view_take_fd(recovery);
	}else if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0,fds)<0){free(p);return answer(call,-errno);}
	if(setsockopt(fds[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))<0||
		fcntl(fds[0],F_SETFL,fcntl(fds[0],F_GETFL)|O_NONBLOCK)<0){
		r=-errno;
		close(fds[0]);if(fds[1]>=0)close(fds[1]);free(p);
		return answer(call,r);
	}
	p->fd=fds[0],p->level=level;
	snprintf(p->unit,sizeof(p->unit),"%s",unit);
	snprintf(p->stream,sizeof(p->stream),"%s",stream);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	if(fds[1]>=0){
		ipcbus_write_key(&w,"writer");ipcbus_write_fd(&w,fds[1]);
		ipcbus_write_key(&w,"recovery");ipcbus_write_fd(&w,fds[0]);
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	if(fds[1]>=0)close(fds[1]);
	if(r<0){close(p->fd);free(p);}else add_pipe(d,p);
	return 0;
}

static int on_level(int bus,int prop,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	int64_t level;
	(void)bus;(void)prop;
	if(!call)return 0;
	if(!logd_peer_level(m)&&!ipcbus_peer_capable(m,CAP_SYSLOG))
		return answer(call,-EACCES);
	if(!ipcbus_view_int(m->value,&level)||level< -1||level>AUX_LOG_VERBOSE)return answer(call,-EINVAL);
	if(ipcbus_property_set_view(prop,m->value)<0)return answer(call,-errno);
	*(int*)opaque=(int)level;
	return answer(call,0);
}

static int on_console_level(int bus,int prop,ipcbus_call*call,const ipcbus_message*m,void*opaque){
	int64_t level;
	if(call&&(!ipcbus_view_int(m->value,&level)||level>AUX_LOG_WARN))return answer(call,-EINVAL);
	return on_level(bus,prop,call,m,opaque);
}

static int property(logd*d,const char*name,int value,uint32_t flags,void*opaque){
	ipcbus_value*v=ipcbus_value_int(value);
	int r=ipcbus_create_property(d->bus,AUX_LOG_PATH,name,flags,v,
		!strcmp(name,"ConsoleLevel")?on_console_level:on_level,opaque);
	ipcbus_value_free(v);
	if(r>=0&&(
		ipcbus_chown(r,(uid_t)-1,
			!strcmp(name,"Level")||!strcmp(name,"ConsoleLevel")?
			AUX_SETTINGS_GID:AUX_SYSLOG_GID)<0||
		ipcbus_chmod(r,flags&IPCBUS_PROP_REVIEW?0660:0440)<0)){
		int saved=errno;
		ipcbus_close(r);
		errno=saved;
		return -1;
	}
	return r;
}

int logd_open(logd*d){
	int method;
	if(logd_boot(d)<0)return -1;
	if((d->bus=ipcbus_create_ex(IPCBUS_CLOEXEC|IPCBUS_FAIR_CALLS,0))<0||
		(d->writes=ipcbus_create_ex(IPCBUS_CLOEXEC|IPCBUS_FAIR_CALLS,0))<0)return -1;
	if(ipcbus_ensure_policy(d->bus,AUX_LOG_PATH,0,-1)<0||ipcbus_set_mode(d->bus,0600)<0||
		ipcbus_set_mode(d->writes,0111)<0)return -1;
	if((d->channel=ipcbus_create_channel(d->bus,AUX_LOG_PATH,"Follow"))<0||
		ipcbus_chown(d->channel,(uid_t)-1,AUX_SYSLOG_GID)<0||
		ipcbus_chmod(d->channel,0440)<0||
		(d->security_sub=ipcbus_subscribe(d->bus,"/kernel/security","Events",on_security_event,d))<0)
		return -1;
	if((method=ipcbus_create_method(d->bus,AUX_LOG_PATH,"Read",on_read,d))<0||
		logd_restrict_method(method,AUX_SYSLOG_GID)<0||
		(method=ipcbus_create_method(d->bus,AUX_LOG_PATH,"Clear",on_clear,d))<0||
		logd_restrict_method(method,AUX_SYSLOG_CONTROL_GID)<0||
		(method=ipcbus_create_method(d->bus,AUX_LOG_PATH,"OpenStream",on_stream,d))<0||
		property(d,"Level",d->level,IPCBUS_PROP_REVIEW,&d->level)<0||
		property(d,"ConsoleLevel",d->console_level,IPCBUS_PROP_REVIEW,&d->console_level)<0||
		property(d,"Capacity",LOGD_RECORDS,IPCBUS_PROP_READONLY,NULL)<0||
		property(d,"Bytes",sizeof(d->ring),IPCBUS_PROP_READONLY,NULL)<0||
		(d->size_prop=property(d,"Size",0,IPCBUS_PROP_READONLY,NULL))<0||
		ipcbus_create_method(d->writes,AUX_LOG_PATH,"Write",on_write,d)<0)return -1;
	security_replay(d);
	ipcbus_value*boot=ipcbus_value_string(d->boot);
	int prop=ipcbus_create_property(d->bus,AUX_LOG_PATH,"BootId",IPCBUS_PROP_READONLY,boot,NULL,NULL);
	ipcbus_value_free(boot);
	if(prop<0)return -1;
	d->kmsg=open("/dev/kmsg",O_RDONLY|O_NONBLOCK|O_CLOEXEC);
	d->console=open("/dev/console",O_WRONLY|O_NONBLOCK|O_NOCTTY|O_CLOEXEC);
	const char*listen=getenv("ESYSMGR_LISTEN_FDS");
	if(listen&&atoi(listen)>0){
		int one=1;
		d->syslog=3;
		if(setsockopt(d->syslog,SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))<0)return -1;
	}
	return 0;
}

static void flush_writer(logd*d,logd_writer*w){
	w->partial.message[w->length]=0;
	logd_push(d,&w->partial);
	w->length=0;
}

static void append_writer(logd_pipe*p,logd_writer*w){
	if(p->tail)p->tail->next=w;else p->head=w;
	p->tail=w,w->next=NULL;
}

static logd_writer*writer_get(logd*d,logd_pipe*p,const struct ucred*who){
	unsigned hash=(unsigned)who->pid%64;
	logd_writer*w;
	for(w=p->writers[hash];w;w=w->hash_next)if(w->partial.pid==who->pid)break;
	if(w&&(w->partial.uid!=who->uid||w->partial.gid!=who->gid)){
		if(w->length)flush_writer(d,w);
		w->partial.comm[0]=0;
	}
	if(!w){
		if(!(w=calloc(1,sizeof(*w))))return NULL;
		w->hash_next=p->writers[hash],p->writers[hash]=w;
		append_writer(p,w);
	}
	aux_log_record*r=&w->partial;
	if(!w->length)logd_identity(r,who->pid,who->pid,who->uid,who->gid);
	r->level=p->level;
	snprintf(r->unit,sizeof(r->unit),"%s",p->unit);
	snprintf(r->tag,sizeof(r->tag),"%.*s",(int)sizeof(r->tag)-1,p->unit);
	snprintf(r->stream,sizeof(r->stream),"%s",p->stream);
	strcpy(r->source,"service");
	return w;
}

static void reap_writers(logd*d,logd_pipe*p,bool eof){
	logd_writer*last=p->tail;
	for(unsigned i=0;i<16&&p->head;i++){
		logd_writer*w=p->head;
		bool end=w==last;
		p->head=w->next;
		if(!p->head)p->tail=NULL;
		if(eof||logd_exited(w->partial.pid)){
			if(w->length)flush_writer(d,w);
			logd_writer**at=&p->writers[(unsigned)w->partial.pid%64];
			while(*at!=w)at=&(*at)->hash_next;
			*at=w->hash_next;
			free(w);
		}else append_writer(p,w);
		if(end)break;
	}
}

static ssize_t receive(int fd,char*data,size_t size,struct ucred*who){
	union{
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(*who))+CMSG_SPACE(sizeof(int))];
	}control;
	struct iovec iov={.iov_base=data,.iov_len=size};
	struct msghdr msg={.msg_iov=&iov,.msg_iovlen=1,.msg_control=&control,.msg_controllen=sizeof(control)};
	ssize_t n=recvmsg(fd,&msg,MSG_DONTWAIT|MSG_CMSG_CLOEXEC);
	who->pid=-1;
	for(struct cmsghdr*c=n>=0?CMSG_FIRSTHDR(&msg):NULL;c;c=CMSG_NXTHDR(&msg,c)){
		if(c->cmsg_level!=SOL_SOCKET)continue;
		if(c->cmsg_type==SCM_CREDENTIALS&&c->cmsg_len==CMSG_LEN(sizeof(*who)))memcpy(who,CMSG_DATA(c),sizeof(*who));
		if(c->cmsg_type==SCM_RIGHTS){
			int*fds=(void*)CMSG_DATA(c);
			for(size_t i=0;i<(c->cmsg_len-CMSG_LEN(0))/sizeof(int);i++)close(fds[i]);
		}
	}
	if(msg.msg_flags&(MSG_TRUNC|MSG_CTRUNC))who->pid=-1;
	return n;
}

static __attribute__((noinline)) bool read_pipe(logd*d,logd_pipe*p){
	char data[1024];
	struct ucred who;
	ssize_t n=receive(p->fd,data,sizeof(data),&who);
	if(n<0&&(errno==EAGAIN||errno==EINTR)){
		if(errno==EAGAIN)reap_writers(d,p,false);
		return true;
	}
	if(n<=0){reap_writers(d,p,true);return p->head!=NULL;}
	if(who.pid<=0)return true;
	logd_writer*w=writer_get(d,p,&who);
	if(!w)return true;
	for(ssize_t i=0;i<n;i++){
		if(!w->length)w->partial.time=logd_now(),w->partial.realtime=0;
		char ch=data[i];
		if(ch!='\n')w->partial.message[w->length++]=ch?:' ';
		if(ch=='\n'||w->length==sizeof(w->partial.message)-1)flush_writer(d,w);
	}
	return true;
}

static __attribute__((noinline)) void read_syslog(logd*d){
	char data[2048];
	struct ucred who;
	ssize_t n=receive(d->syslog,data,sizeof(data)-1,&who);
	if(n<0||who.pid<=0)return;
	data[n]=0;
	logd_syslog(d,data,&who);
}

static void notify(logd*d){
	ipcbus_writer w;
	uint64_t now=logd_now();
	if(!d->dirty||now-d->notified<100000)return;
	unsigned count=0;
	for(unsigned i=0;i<LOGD_RECORDS;i++)if(d->ring[i].record.seq)count++;
	ipcbus_value*size=ipcbus_value_int(count);
	(void)ipcbus_property_set(d->size_prop,size);
	ipcbus_value_free(size);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	logd_put_int(&w,"next",d->next);
	logd_put_int(&w,"epoch",d->epoch);
	logd_put_int(&w,"suppressed",d->suppressed);
	ipcbus_write_map_end(&w);
	(void)ipcbus_send_channel_writer(d->channel,&w);
	ipcbus_writer_fini(&w);
	d->notified=now,d->dirty=false;
}

static int wait_sources(logd*d){
	size_t count=4;
	uint64_t now=logd_now(),due=UINT64_MAX;
	for(logd_pipe*p=d->pipes;p;p=p->next){
		count++;
		for(logd_writer*w=p->head;w;w=w->next)
			if(w->length)due=MIN(due,now+1000000);
	}
	if(d->dirty)due=MIN(due,d->notified+100000);
	for(unsigned i=0;i<LOGD_RECORDS;i++)
		if(d->max_age&&d->ring[i].record.seq)
			due=MIN(due,MAX(d->ring[i].stored+d->max_age,d->maintenance+1000000));
	for(unsigned i=0;i<LOGD_BUCKETS;i++)for(logd_source*s=d->sources[i];s;s=s->next){
		if(s->suppressed)due=MIN(due,MAX(s->summary+1000000,d->maintenance+1000000));
		if(!s->records)due=MIN(due,MAX(s->seen+60000001,d->maintenance+1000000));
	}
	if(d->file_path)due=MIN(due,d->maintenance+1000000);
	due=MIN(due,d->security_due);
	struct pollfd*fds=calloc(count,sizeof(*fds));
	if(!fds)return -1;
	fds[0]=(struct pollfd){.fd=d->bus,.events=POLLIN};
	fds[1]=(struct pollfd){.fd=d->writes,.events=POLLIN};
	fds[2]=(struct pollfd){.fd=d->syslog,.events=POLLIN};
	fds[3]=(struct pollfd){.fd=d->kmsg,.events=POLLIN};
	count=4;
	for(logd_pipe*p=d->pipes;p;p=p->next)fds[count++]=(struct pollfd){.fd=p->fd,.events=POLLIN};
	int timeout=due==UINT64_MAX?-1:due<=now?0:(int)MIN((due-now+999)/1000,(uint64_t)INT_MAX);
	int r=poll(fds,count,timeout),saved=errno;
	free(fds);errno=saved;
	return r;
}

int logd_run(logd*d,volatile sig_atomic_t*stop){
	char*line=malloc(16384);
	int result=0;
	if(!line)return -1;
	while(!*stop){
		if(wait_sources(d)<0){
			if(errno==EINTR)continue;
			result=-1;break;
		}
		/* Separate queues reserve service time for readers during a Write flood. */
		if(ipcbus_poll(d->bus,0)<0&&errno!=EAGAIN&&errno!=EINTR){result=-1;break;}
		if(ipcbus_poll(d->writes,0)<0&&errno!=EAGAIN&&errno!=EINTR){result=-1;break;}
		if(d->security_pending||logd_now()>=d->security_due){
			d->security_pending=false;
			d->security_due=logd_now()+1000000;
			security_replay(d);
		}
		logd_pipe*last=d->tail;
		for(unsigned i=0;i<64&&d->pipes;i++){
			logd_pipe*p=d->pipes;
			bool end=p==last;
			d->pipes=p->next;
			if(!d->pipes)d->tail=NULL;
			if(read_pipe(d,p))add_pipe(d,p);else{close(p->fd);free(p);}
			if(end)break;
		}
		for(unsigned i=0;d->syslog>=0&&i<16;i++)read_syslog(d);
		for(unsigned i=0;d->kmsg>=0&&i<16;i++){
			ssize_t n=read(d->kmsg,line,16383);
			if(n<=0)break;
			line[n]=0;
			logd_kernel(d,line);
		}
		logd_summaries(d);
		notify(d);
	}
	free(line);
	return result;
}

void logd_close(logd*d){
	while(d->pipes){
		logd_pipe*p=d->pipes;
		d->pipes=p->next;
		while(p->head)reap_writers(d,p,true);
		close(p->fd);free(p);
	}
	if(d->security_sub>=0)ipcbus_close(d->security_sub);
	if(d->bus>=0)ipcbus_destroy(d->bus);
	if(d->writes>=0)ipcbus_destroy(d->writes);
	if(d->kmsg>=0)close(d->kmsg);
	if(d->console>=0)close(d->console);
	if(d->file>=0)close(d->file);
	logd_security_close(d);
	if(d->syslog>=0)close(d->syslog);
	logd_free(d);
}
