/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<aux-log.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<stdarg.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/socket.h>
#include<sys/epoll.h>
#include"esysmgr.h"

static struct output{
	struct output*next;
	int fd,call,level;
	bool attached,retired;
	watch*source;
	uint64_t retry_due;
	char unit[AUX_LOG_UNIT_MAX],stream[8],line[AUX_LOG_TEXT_MAX];
	size_t line_len;
}*outputs,*tail;
static int bus=-1;
static bool available;
static mgr_timer tick;

static void log_schedule(uint64_t due){
	if(!tick.armed||due<tick.due)timer_arm(&tick,due);
}

void mgr_log(int level,const char*fmt,...){
	va_list ap;
	int saved=errno;
	va_start(ap,fmt);
	(void)aux_vlog(level,"esysmgr",fmt,ap);
	va_end(ap);
	errno=saved;
}

static void append(struct output*out){
	if(tail)tail->next=out;else outputs=out;
	tail=out,out->next=NULL;
}

static void on_server(int b,int sub,const ipcbus_message*m,void*opaque){
	(void)b;(void)sub;(void)opaque;
	if(m->type==IPCBUS_MSG_UP){
		available=true;
		for(struct output*out=outputs;out;out=out->next)out->retry_due=0;
	}else if(m->type==IPCBUS_MSG_HANGUP||m->type==IPCBUS_MSG_LOST){
		available=false;
		for(struct output*out=outputs;out;out=out->next)out->attached=false;
	}else return;
	log_schedule(now_ms());
}

static void on_done(int b,int call,const ipcbus_message*m,void*opaque){
	struct output*out=opaque;
	(void)b;(void)call;
	out->call=-1;
	out->attached=!m->error&&!m->status;
	out->retry_due=out->attached?0:now_ms()+500U;
	log_schedule(now_ms());
}

static void request(ipcbus_writer*w,const struct output*out,bool recover){
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"unit");ipcbus_write_string(w,out->unit);
	ipcbus_write_key(w,"stream");ipcbus_write_string(w,out->stream);
	ipcbus_write_key(w,"level");ipcbus_write_int(w,out->level);
	if(recover){ipcbus_write_key(w,"reader");ipcbus_write_fd(w,out->fd);}
	ipcbus_write_map_end(w);
}

static void forward(struct output*out,const char*text,size_t len){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"tag");ipcbus_write_string(&w,out->unit);
	ipcbus_write_key(&w,"level");ipcbus_write_int(&w,out->level);
	ipcbus_write_key(&w,"message");ipcbus_write_stringn(&w,text,len);
	ipcbus_write_key(&w,"unit");ipcbus_write_string(&w,out->unit);
	ipcbus_write_key(&w,"stream");ipcbus_write_string(&w,out->stream);
	ipcbus_write_key(&w,"source");ipcbus_write_string(&w,"service");
	ipcbus_write_map_end(&w);
	ipcbus_call_method_writer(bus,AUX_LOG_PATH,"Write",&w,NULL);
	ipcbus_writer_fini(&w);
}

static void flush(struct output*out){
	if(out->line_len)forward(out,out->line,out->line_len);
	out->line_len=0;
}

static void drain(struct output*out);

static void clear_output_watch(struct output*out){
	if(!out->source)return;
	unwatch(out->source);
	out->source=NULL;
}

static void on_output(void*ctx,uint32_t events){
	struct output*out=ctx;
	(void)events;
	clear_output_watch(out);
	log_schedule(now_ms());
}

static void watch_output(struct output*out){
	uint32_t events=EPOLLRDHUP;
	if(out->call>=0||out->retired)return;
	if(!out->attached&&!available)events|=EPOLLIN;
	out->source=watch_fd(out->fd,events,on_output,out);
	if(!out->source)log_schedule(now_ms()+500U);
}

static void reopen_output(struct output*out){
	ipcbus_writer w;
	request(&w,out,true);
	out->call=ipcbus_call_method_async_writer(bus,AUX_LOG_PATH,"OpenStream",&w,0,on_done,out);
	ipcbus_writer_fini(&w);
	if(out->call<0){
		out->retry_due=now_ms()+500U;
		log_schedule(out->retry_due);
	}
}

static void on_tick(mgr_timer*t){
	int timeout;
	(void)t;
	if(bus>=0)(void)ipcbus_poll(bus,0);
	if(bus>=0&&!available){
		ipcbus_result state={0};
		if(ipcbus_read_property(bus,AUX_LOG_PATH,"BootId",&state)>=0){
			available=state.status>=0;
			ipcbus_result_release(bus,&state);
		}
	}
	struct output*last=tail;
	while(outputs){
		struct output*out=outputs;
		bool end=out==last,done=false;
		outputs=out->next;
		if(!outputs)tail=NULL;
		clear_output_watch(out);
		if(out->retired&&out->call>=0)done=false;
		else if(out->retired&&!out->attached&&available&&!out->retry_due)
			reopen_output(out);
		else if(out->retired)done=true;
		else if(out->call<0){
			struct pollfd p={.fd=out->fd,.events=POLLIN|POLLRDHUP};
			(void)poll(&p,1,0);
			if(out->attached)done=(p.revents&(POLLHUP|POLLRDHUP|POLLERR|POLLNVAL))!=0;
			else if(available){
				if(out->retry_due>now_ms())log_schedule(out->retry_due);
				else reopen_output(out);
			}else{
				char discard[1024];
				ssize_t n=read(out->fd,discard,sizeof(discard));
				done=!n||(n<0&&errno!=EAGAIN&&errno!=EINTR);
			}
		}
		if(done){if(!out->attached)drain(out);if(out->fd>=0)close(out->fd);free(out);}
		else{
			watch_output(out);
			append(out);
		}
		if(end)break;
	}
	if(bus>=0&&(timeout=ipcbus_timeout(bus))>=0)log_schedule(now_ms()+(unsigned)timeout);
}

static void drain(struct output*out){
	while(out->fd>=0){
		struct pollfd p={.fd=out->fd,.events=POLLIN|POLLRDHUP};
		int r=poll(&p,1,0);
		if(r<0&&errno==EINTR)continue;
		if(r>0&&(p.revents&(POLLIN|POLLHUP|POLLRDHUP))){
			char buf[1024];
			ssize_t n=read(out->fd,buf,sizeof(buf));
			if(n>0){
				for(ssize_t i=0;i<n;i++){
					char ch=buf[i];
					if(ch=='\n'){flush(out);continue;}
					if(out->line_len==sizeof(out->line)-1)flush(out);
					out->line[out->line_len++]=ch?:' ';
				}
				continue;
			}
			if(!n){flush(out);close(out->fd),out->fd=-1;}
			else if(errno!=EAGAIN&&errno!=EINTR)close(out->fd),out->fd=-1;
			else if(p.revents&(POLLHUP|POLLRDHUP)){flush(out);close(out->fd),out->fd=-1;}
			continue;
		}
		if(r<0&&errno!=EAGAIN&&errno!=EINTR)close(out->fd),out->fd=-1;
		break;
	}
}

static void on_log_bus(void*ctx,uint32_t events){
	(void)ctx,(void)events;
	(void)ipcbus_poll(bus,0);
}

void log_init(void){
	tick.fn=on_tick;
	bus=ipcbus_create();
	if(bus>=0){
		ipcbus_set_timeout(bus,500);
		if(ipcbus_watch_method(bus,AUX_LOG_PATH,"OpenStream",on_server,NULL)<0||
			!watch_fd(bus,EPOLLIN,on_log_bus,NULL)){
			ipcbus_destroy(bus);
			bus=-1;
		}
	}
}

static int open_stream(const char*unit,const char*stream,int level){
	struct output*out=calloc(1,sizeof(*out));
	int writer=-1;
	if(!out)return -1;
	out->fd=out->call=-1,out->level=level;
	snprintf(out->unit,sizeof(out->unit),"%s",unit);
	snprintf(out->stream,sizeof(out->stream),"%s",stream);
	if(bus>=0)(void)ipcbus_poll(bus,0);
	if(available){
		ipcbus_writer w;
		ipcbus_result result={.timeout_ms=500};
		request(&w,out,false);
		if(ipcbus_call_method_writer(bus,AUX_LOG_PATH,"OpenStream",&w,&result)>=0){
			if(!result.status){
				writer=ipcbus_view_take_fd(ipcbus_view_get(result.value,"writer"));
				out->fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,"recovery"));
				out->attached=true;
			}
			ipcbus_result_release(bus,&result);
		}
		ipcbus_writer_fini(&w);
	}
	if(writer<0||out->fd<0){
		int fds[2],one=1;
		if(writer>=0)close(writer);
		if(out->fd>=0)close(out->fd);
		if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0,fds)<0){free(out);return -1;}
		if(setsockopt(fds[0],SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))<0){
			close(fds[0]),close(fds[1]);free(out);return -1;
		}
		out->fd=fds[0],writer=fds[1],out->attached=false;
	}
	append(out);
	log_schedule(now_ms());
	return writer;
}

int log_service_streams(const char*unit,int*fds){
	fds[0]=open_stream(unit,"stdout",AUX_LOG_INFO);
	fds[1]=open_stream(unit,"stderr",AUX_LOG_ERR);
	if(fds[0]>=0&&fds[1]>=0)return 0;
	if(fds[0]>=0)close(fds[0]);
	if(fds[1]>=0)close(fds[1]);
	fds[0]=fds[1]=-1;
	return -1;
}

void log_service_stopped(const char*unit){
	struct output**link=&outputs,*out;
	while(*link){
		out=*link;
		if(strcmp(out->unit,unit)){link=&out->next;continue;}
		if(out->call>=0||!out->attached){out->retired=true;link=&out->next;continue;}
		*link=out->next;
		clear_output_watch(out);
		close(out->fd),free(out);
	}
	tail=NULL;
	for(out=outputs;out;out=out->next)tail=out;
	if(outputs)log_schedule(now_ms());
}
