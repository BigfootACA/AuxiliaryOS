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
#include"esysmgr.h"

static struct output{
	struct output*next;
	int fd,call,level;
	bool attached,retired;
	char unit[AUX_LOG_UNIT_MAX],stream[8],line[AUX_LOG_TEXT_MAX];
	size_t line_len;
}*outputs,*tail;
static int bus=-1;
static bool available;
static mgr_timer tick;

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
	if(m->type==IPCBUS_MSG_UP)available=true;
	if(m->type==IPCBUS_MSG_HANGUP){
		available=false;
		for(struct output*out=outputs;out;out=out->next)out->attached=false;
	}
}

static void on_done(int b,int call,const ipcbus_message*m,void*opaque){
	struct output*out=opaque;
	(void)b;(void)call;
	out->call=-1;
	out->attached=!m->error&&!m->status;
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

static void on_tick(mgr_timer*t){
	if(bus>=0)(void)ipcbus_poll(bus,0);
	if(bus>=0&&!available){
		ipcbus_result state={0};
		if(ipcbus_read_property(bus,AUX_LOG_PATH,"BootId",&state)>=0){
			available=true;
			ipcbus_result_release(bus,&state);
		}
	}
	struct output*last=tail;
	for(unsigned i=0;i<64&&outputs;i++){
		struct output*out=outputs;
		bool end=out==last,done=false;
		outputs=out->next;
		if(!outputs)tail=NULL;
		if(out->retired&&out->call>=0)done=false;
		else if(out->retired&&!out->attached&&available){
			ipcbus_writer w;
			request(&w,out,true);
			out->call=ipcbus_call_method_async_writer(bus,AUX_LOG_PATH,"OpenStream",&w,0,on_done,out);
			ipcbus_writer_fini(&w);
		}
		else if(out->retired)done=true;
		else if(out->call<0){
			struct pollfd p={.fd=out->fd,.events=POLLIN|POLLRDHUP};
			(void)poll(&p,1,0);
			if(out->attached)done=(p.revents&(POLLHUP|POLLRDHUP|POLLERR|POLLNVAL))!=0;
			else if(available){
				ipcbus_writer w;
				request(&w,out,true);
				out->call=ipcbus_call_method_async_writer(bus,AUX_LOG_PATH,"OpenStream",&w,0,on_done,out);
				ipcbus_writer_fini(&w);
			}else{
				char discard[1024];
				ssize_t n=read(out->fd,discard,sizeof(discard));
				done=!n||(n<0&&errno!=EAGAIN&&errno!=EINTR);
			}
		}
		if(done){if(!out->attached)drain(out);if(out->fd>=0)close(out->fd);free(out);}else append(out);
		if(end)break;
	}
	timer_arm_in(t,100);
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

void log_init(void){
	bus=ipcbus_create();
	if(bus>=0){
		ipcbus_set_timeout(bus,500);
		(void)ipcbus_watch_method(bus,AUX_LOG_PATH,"OpenStream",on_server,NULL);
	}
	tick.fn=on_tick;
	timer_arm_in(&tick,100);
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
		close(out->fd),free(out);
	}
	tail=NULL;
	for(out=outputs;out;out=out->next)tail=out;
}
