/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Sockets, which start their service when someone comes
 *
 *   socket:
 *     service: name                         what it starts (required)
 *     listen: endpoint | [endpoint, ...]    (required) any of
 *         unix:///a/path                    a path in the file system
 *         unix://@name                      an abstract name
 *         unix-dgram:///a/path              Unix datagrams with credentials
 *         tcp://1.2.3.4:80                  IPv4
 *         tcp://[::1]:80                    IPv6, and an address of * is
 *                                           every one, IPv4 and IPv6
 *         udp://...                         as tcp, for datagrams
 *     backlog: 1 to 65535                   128 unless said
 *     accept: bool                          one connection a run
 *     mode: octal                           of a socket in the file system,
 *                                           0666 unless said, as systemd's
 *     user: name or id                      who owns it, root unless said
 *     group: name or id                     its group, the user's unless said
 *     trigger-limit-burst: count            starts of the service in the
 *                                           interval past which the socket
 *                                           fails, 0 for none; 20, or 200
 *                                           with accept, unless said
 *     trigger-limit-interval-sec: seconds   2 unless said
 *
 * Who may connect to a path is what its mode lets write it, and the
 * folders it is made in are root's, 0755. An abstract name has no owner:
 * anyone in the network namespace can connect, and so start the service.
 *
 * The socket is running once it listens. While its service is down it
 * waits for someone to come, then starts the service, which gets every
 * descriptor as 3 and on, ESYSMGR_LISTEN_FDS saying how many. With
 * accept, the socket takes the connection itself, and the service gets
 * that alone as 3, as inetd would give it. Once the service is down again
 * the socket waits again. A path it made goes when it stops.
 */
#include<errno.h>
#include<fcntl.h>
#include<stddef.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<arpa/inet.h>
#include<netinet/in.h>
#include<sys/epoll.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/un.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

#define LISTEN_MAX 16
// tcp://*:port is a descriptor for IPv4 and one for IPv6
#define FDS_MAX (LISTEN_MAX*2)
// a service that failed, or did not run, is started again from the socket at most this often
#define RETRY_MS 1000
/*
 * Starts of its service more than its burst in its interval, as systemd's
 * TriggerLimit has it, and the socket fails: a service that ends well
 * without taking who came, a run-once one or one whose conditions do not
 * hold, would else be started over and over for as long as they wait, by
 * anyone who can connect. With accept each connection is a start, so it
 * takes ten times as many, as systemd's defaults are.
 */
#define TRIGGER_BURST 20
#define TRIGGER_BURST_ACCEPT 200
#define TRIGGER_INTERVAL_MS 2000

typedef enum listen_type{
	LISTEN_UNIX,
	LISTEN_UNIX_DGRAM,
	LISTEN_TCP,
	LISTEN_UDP,
}listen_type;

typedef struct endpoint{
	char*text;
	listen_type type;
	// AF_UNIX, AF_INET, AF_INET6, or AF_UNSPEC for both
	int family;
	// the path, @ and the name for an abstract one, or the address, empty for any
	char*address;
	uint16_t port;
}endpoint;

typedef struct sock sock;

typedef struct open_fd{
	unit*u;
	int fd;
	int family;
	size_t endpoint;
	watch*w;
	// a path it bound, removed only while it is still that socket
	bool owns_path;
	dev_t dev;
	ino_t ino;
}open_fd;

struct sock{
	char*service;
	endpoint listen[LISTEN_MAX];
	size_t nlisten;
	int backlog;
	bool accept;
	// a path socket's mode, and its owner and group as named, NULL for root and the owner's
	mode_t mode;
	char*user;
	char*group;
	// starts of the service in trigger_ms past which it fails, 0 for no limit; -1 before said
	long trigger_burst;
	uint64_t trigger_ms;

	// what it is doing
	open_fd fds[FDS_MAX];
	size_t nfds;
	// a connection accepted for the service, until it takes it
	int conn;
	uint64_t accepted;
	uint64_t activated;
	mgr_timer check;
	// the starts since triggers_from, and that there were too many: it fails from the loop
	uint64_t triggers_from;
	unsigned triggers;
	bool tripped;
};

#define SOCK(u) ((sock*)(u)->data)

static void sock_close(sock*s);

static void sock_free(unit*u){
	sock*s=SOCK(u);
	if(!s)return;
	timer_cancel(&s->check);
	sock_close(s);
	free(s->service);
	free(s->user);
	free(s->group);
	for(size_t i=0;i<s->nlisten;i++){
		free(s->listen[i].text);
		free(s->listen[i].address);
	}
	free(s);
	u->data=NULL;
}

/* ---------------------------------------------------------------- parsing */

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

static bool parse_port(const char*s,uint16_t*port){
	char*end;
	long v;
	if(*s<'0'||*s>'9')return false;
	v=strtol(s,&end,10);
	if(*end||v<0||v>65535)return false;
	*port=(uint16_t)v;
	return true;
}

// host:port, [v6]:port or *:port after tcp:// or udp://; numbers only, as nothing resolves names here
static bool parse_network(const char*text,endpoint*e){
	char host[256],*shut;
	const char*port;
	unsigned char addr[16];
	bool bracketed=false;
	if(!*text||strpbrk(text,"/?#@")||strlen(text)>=sizeof(host))return false;
	snprintf(host,sizeof(host),"%s",text);
	if(host[0]=='['){
		bracketed=true;
		if(!(shut=strchr(host,']'))||shut==host+1||shut[1]!=':')return false;
		port=text+(shut-host)+2;
		*shut=0;
		memmove(host,host+1,strlen(host+1)+1);
	}else{
		char*colon=strchr(host,':');
		if(!colon||strchr(colon+1,':'))return false;
		*colon=0;
		port=text+(colon-host)+1;
	}
	if(!parse_port(port,&e->port))return false;
	if(!strcmp(host,"*"))host[0]=0;
	e->family=AF_UNSPEC;
	if(host[0]){
		if(!bracketed&&inet_pton(AF_INET,host,addr)==1)e->family=AF_INET;
		else if(bracketed&&inet_pton(AF_INET6,host,addr)==1)e->family=AF_INET6;
		else return false;
	}
	return (e->address=strdup(host))!=NULL;
}

static bool parse_endpoint(const char*text,endpoint*e){
	struct sockaddr_un sa;
	if(!strncmp(text,"unix://",7)||!strncmp(text,"unix-dgram://",13)){
		bool dgram=!strncmp(text,"unix-dgram://",13);
		const char*path=text+(dgram?13:7);
		e->type=dgram?LISTEN_UNIX_DGRAM:LISTEN_UNIX;
		e->family=AF_UNIX;
		if(path[0]!='/'&&!(path[0]=='@'&&path[1]))return false;
		if(strlen(path)>=sizeof(sa.sun_path))return false;
		e->address=strdup(path);
	}else if(!strncmp(text,"tcp://",6)){
		e->type=LISTEN_TCP;
		if(!parse_network(text+6,e))return false;
	}else if(!strncmp(text,"udp://",6)){
		e->type=LISTEN_UDP;
		if(!parse_network(text+6,e))return false;
	}else return false;
	return e->address&&(e->text=strdup(text));
}

static int sock_parse(unit*u,const cfg*c,char*error,size_t len){
	sock*s;
	long n;
	if(!c||c->kind!=CFG_MAP)FAIL("%s: a socket needs a socket: map",u->name);
	if(!(s=calloc(1,sizeof(*s))))return ENOMEM;
	u->data=s;
	s->backlog=128;
	s->conn=-1;
	s->mode=0666;
	s->trigger_burst=-1;
	s->trigger_ms=TRIGGER_INTERVAL_MS;
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		const cfg*v=c->items[i];
		if(!strcmp(key,"service")){
			if(!cfg_str(v)||!*cfg_str(v))FAIL("%s: service is the name of a service",u->name);
			if(!(s->service=strdup(cfg_str(v))))return ENOMEM;
		}else if(!strcmp(key,"listen")){
			const cfg one={.kind=CFG_LIST,.count=1,.items=(cfg**)&v};
			const cfg*list=v->kind==CFG_LIST?v:&one;
			for(size_t j=0;j<list->count;j++){
				const char*text=cfg_str(list->items[j]);
				if(!text)FAIL("%s: listen is an endpoint or a list of them",u->name);
				for(size_t k=0;k<s->nlisten;k++)if(!strcmp(text,s->listen[k].text))FAIL("%s: %s is there twice",u->name,text);
				if(s->nlisten>=LISTEN_MAX)FAIL("%s: more than %d endpoints",u->name,LISTEN_MAX);
				// counted before it is checked, so what it got so far is freed
				if(!parse_endpoint(text,&s->listen[s->nlisten++]))
					FAIL("%s: %s is no unix:///path, unix://@name, tcp:// or udp://address:port",u->name,text);
			}
		}else if(!strcmp(key,"backlog")){
			if(!cfg_long(v,&n)||n<1||n>65535)FAIL("%s: backlog is 1 to 65535",u->name);
			s->backlog=(int)n;
		}else if(!strcmp(key,"accept")){
			if(!cfg_bool(v,&s->accept))FAIL("%s: accept is true or false",u->name);
		}else if(!strcmp(key,"mode")){
			const char*m=cfg_str(v);
			char*end;
			unsigned long mode=m&&*m?strtoul(m,&end,8):~0UL;
			if(!m||!*m||*end||mode>0777)FAIL("%s: mode is octal, 0777 at most",u->name);
			s->mode=(mode_t)mode;
		}else if(!strcmp(key,"user")){
			if(s->user||!cfg_str(v)||!*cfg_str(v))FAIL("%s: user is a user's name or id, once",u->name);
			if(!(s->user=strdup(cfg_str(v))))return ENOMEM;
		}else if(!strcmp(key,"group")){
			if(s->group||!cfg_str(v)||!*cfg_str(v))FAIL("%s: group is a group's name or id, once",u->name);
			if(!(s->group=strdup(cfg_str(v))))return ENOMEM;
		}else if(!strcmp(key,"trigger-limit-burst")){
			if(!cfg_long(v,&s->trigger_burst)||s->trigger_burst<0||s->trigger_burst>1000000)
				FAIL("%s: trigger-limit-burst is a count, 0 for no limit",u->name);
		}else if(!strcmp(key,"trigger-limit-interval-sec")){
			if(!cfg_seconds(v,&s->trigger_ms)||s->trigger_ms<1)FAIL("%s: trigger-limit-interval-sec is seconds, 0.001 or more",u->name);
		}else FAIL("%s: a socket has no %s",u->name,key);
	}
	if(s->trigger_burst<0)s->trigger_burst=s->accept?TRIGGER_BURST_ACCEPT:TRIGGER_BURST;
	if(!s->service)FAIL("%s: a socket needs a service",u->name);
	if(!s->nlisten)FAIL("%s: a socket needs somewhere to listen",u->name);
	if(s->user||s->group||s->mode!=0666){
		bool path=false;
		for(size_t i=0;i<s->nlisten;i++)path=path||(s->listen[i].family==AF_UNIX&&s->listen[i].address[0]=='/');
		if(!path)FAIL("%s: mode, user and group are for a socket in the file system",u->name);
	}
	for(size_t i=0;i<s->nlisten&&s->accept;i++)
		if(s->listen[i].type==LISTEN_UDP||s->listen[i].type==LISTEN_UNIX_DGRAM)
			FAIL("%s: accept needs every endpoint to be a stream",u->name);
	return 0;
}

const char*socket_target(unit*u){
	return u->type==UNIT_SOCKET&&SOCK(u)?SOCK(u)->service:NULL;
}

/* -------------------------------------------------------------- listening */

static void drop_connection(sock*s){
	if(s->conn>=0)close(s->conn);
	s->conn=-1;
}

static void disarm(sock*s){
	for(size_t i=0;i<s->nfds;i++){
		unwatch(s->fds[i].w);
		s->fds[i].w=NULL;
	}
}

static bool armed(sock*s){
	for(size_t i=0;i<s->nfds;i++)if(s->fds[i].w)return true;
	return false;
}

static void sock_close(sock*s){
	disarm(s);
	for(size_t i=0;i<s->nfds;i++){
		open_fd*f=&s->fds[i];
		struct stat st;
		const char*path=s->listen[f->endpoint].address;
		close(f->fd);
		// someone may have put another there since
		if(f->owns_path&&lstat(path,&st)==0&&S_ISSOCK(st.st_mode)&&st.st_dev==f->dev&&st.st_ino==f->ino)unlink(path);
	}
	s->nfds=0;
	drop_connection(s);
}

static int bind_unix(const sock*s,open_fd*f,const endpoint*e){
	struct sockaddr_un sa={.sun_family=AF_UNIX};
	socklen_t salen;
	size_t n=strlen(e->address);
	struct stat st;
	mode_t mask;
	int r=0;
	if(e->address[0]=='@'){
		// abstract: a nul, then the name, no nul after it
		memcpy(sa.sun_path+1,e->address+1,n-1);
		salen=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+n);
	}else{
		char dir[sizeof(sa.sun_path)];
		char*slash;
		memcpy(sa.sun_path,e->address,n+1);
		salen=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+n+1);
		snprintf(dir,sizeof(dir),"%s",e->address);
		if((slash=strrchr(dir,'/'))&&slash!=dir){
			*slash=0;
			(void)mkdir_p(dir,0755);
		}
		/*
		 * A socket left over from before is in the way; one somebody still
		 * listens on is theirs, as is anything else there, and taken from
		 * them it would leave them listening for nobody.
		 */
		if(lstat(e->address,&st)==0&&S_ISSOCK(st.st_mode)){
			int type=e->type==LISTEN_UNIX_DGRAM?SOCK_DGRAM:SOCK_STREAM;
			int probe=socket(AF_UNIX,type|SOCK_NONBLOCK|SOCK_CLOEXEC,0),r=0;
			if(probe>=0&&connect(probe,(struct sockaddr*)&sa,salen)<0)r=errno;
			if(probe>=0)close(probe);
			if(probe>=0&&r!=ECONNREFUSED)return EADDRINUSE;
			unlink(e->address);
		}
	}
	/*
	 * Made with its mode from the start, through the umask, never there a
	 * moment with the manager's own: one meant for fewer is not open to
	 * more while it is changed.
	 */
	mask=umask((mode_t)(~s->mode&0777));
	if(bind(f->fd,(struct sockaddr*)&sa,salen)<0)r=errno;
	(void)umask(mask);
	if(r)return r;
	if(e->address[0]!='@'&&lstat(e->address,&st)==0){
		f->owns_path=true;
		f->dev=st.st_dev;
		f->ino=st.st_ino;
		// the umask takes bits away only: set as asked, whatever it took
		if(fchmodat(AT_FDCWD,e->address,s->mode,AT_SYMLINK_NOFOLLOW)<0&&errno!=EOPNOTSUPP)return errno;
		if(s->user||s->group){
			uid_t uid=0;
			gid_t gid=0;
			if(s->user&&(r=lookup_user(s->user,&uid,&gid,NULL)))return r;
			if(s->group&&(r=lookup_group(s->group,&gid)))return r;
			if(fchownat(AT_FDCWD,e->address,uid,gid,AT_SYMLINK_NOFOLLOW)<0)return errno;
		}
	}
	return 0;
}

static int bind_network(open_fd*f,const endpoint*e){
	struct sockaddr_storage ss;
	socklen_t salen;
	int one=1;
	memset(&ss,0,sizeof(ss));
	if(e->type==LISTEN_TCP&&setsockopt(f->fd,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one))<0)return errno;
	if(f->family==AF_INET){
		struct sockaddr_in*in=(struct sockaddr_in*)&ss;
		in->sin_family=AF_INET;
		in->sin_port=htons(e->port);
		in->sin_addr.s_addr=htonl(INADDR_ANY);
		if(e->address[0]&&inet_pton(AF_INET,e->address,&in->sin_addr)!=1)return EINVAL;
		salen=sizeof(*in);
	}else{
		struct sockaddr_in6*in6=(struct sockaddr_in6*)&ss;
		// the IPv4 side, if any, has a socket of its own
		if(setsockopt(f->fd,IPPROTO_IPV6,IPV6_V6ONLY,&one,sizeof(one))<0)return errno;
		in6->sin6_family=AF_INET6;
		in6->sin6_port=htons(e->port);
		in6->sin6_addr=in6addr_any;
		if(e->address[0]&&inet_pton(AF_INET6,e->address,&in6->sin6_addr)!=1)return EINVAL;
		salen=sizeof(*in6);
	}
	if(bind(f->fd,(struct sockaddr*)&ss,salen)<0)return errno;
	return 0;
}

// a descriptor for endpoint i in family; 0, or an errno
static int open_endpoint(sock*s,unit*u,size_t i,int family){
	const endpoint*e=&s->listen[i];
	open_fd*f=&s->fds[s->nfds];
	int type=e->type==LISTEN_UDP||e->type==LISTEN_UNIX_DGRAM?SOCK_DGRAM:SOCK_STREAM,r;
	if(s->nfds>=FDS_MAX)return ENOSPC;
	memset(f,0,sizeof(*f));
	f->u=u;
	f->family=family;
	f->endpoint=i;
	if((f->fd=socket(family,type|SOCK_NONBLOCK|SOCK_CLOEXEC,0))<0)return errno;
	if(e->type==LISTEN_UNIX_DGRAM){
		int one=1;
		if(setsockopt(f->fd,SOL_SOCKET,SO_PASSCRED,&one,sizeof(one))<0){
			r=errno;
			close(f->fd);
			return r;
		}
	}
	r=family==AF_UNIX?bind_unix(s,f,e):bind_network(f,e);
	if(!r&&type==SOCK_STREAM&&listen(f->fd,s->backlog)<0)r=errno;
	if(r){
		close(f->fd);
		if(f->owns_path)unlink(e->address);
		return r;
	}
	s->nfds++;
	return 0;
}

static bool family_missing(int e){
	return e==EAFNOSUPPORT||e==EPROTONOSUPPORT||e==EPFNOSUPPORT||e==EADDRNOTAVAIL;
}

static int open_all(unit*u,sock*s){
	for(size_t i=0;i<s->nlisten;i++){
		const endpoint*e=&s->listen[i];
		size_t before=s->nfds;
		int r;
		if(e->family!=AF_UNSPEC)r=open_endpoint(s,u,i,e->family);
		else{
			// any address: IPv4 and IPv6, either of them missing from the system but not both
			int r4=open_endpoint(s,u,i,AF_INET),r6=open_endpoint(s,u,i,AF_INET6);
			r=r4&&!family_missing(r4)?r4:r6&&!family_missing(r6)?r6:s->nfds==before?r4:0;
		}
		if(r){
			unit_set_reason(u,"cannot listen on %s: %s",e->text,strerror(r));
			return r;
		}
	}
	return 0;
}

static unit*service_of(sock*s){
	unit*svc=unit_find(s->service);
	return svc&&svc->type==UNIT_SERVICE?svc:NULL;
}

static void on_ready(void*ctx,uint32_t events);

static void arm(unit*u,sock*s){
	for(size_t i=0;i<s->nfds;i++){
		open_fd*f=&s->fds[i];
		if(!f->w&&!(f->w=watch_fd(f->fd,EPOLLIN,on_ready,f)))
			mgr_log(LOG_WARN,"%s: cannot wait on %s",u->name,s->listen[f->endpoint].text);
	}
}

// down, or a run-once one that ran and is done: one to start when someone comes
static bool service_idle(const unit*svc){
	return svc->status==STAT_STOPPED||svc->status==STAT_STARTED;
}

static void check_fire(mgr_timer*t){
	unit*u=t->ctx;
	sock*s=SOCK(u);
	unit*svc;
	if(u->status!=STAT_RUNNING)return;
	if(s->tripped){
		s->tripped=false;
		drop_connection(s);
		sock_close(s);
		unit_set_stopped(u,RES_FAILED,"its service was started too often");
		return;
	}
	if(!(svc=service_of(s)))return;
	// up again: its stop calls back
	if(!service_idle(svc))return;
	// what it accepted for a run that never took it
	drop_connection(s);
	// one that did not run at all, as its conditions said, is no readier for someone coming at once
	if((svc->result==RES_FAILED||svc->result==RES_SKIPPED)&&now_ms()<s->activated+RETRY_MS){
		timer_arm(t,s->activated+RETRY_MS);
		return;
	}
	arm(u,s);
}

static void on_ready(void*ctx,uint32_t events){
	open_fd*f=ctx;
	unit*u=f->u;
	sock*s=SOCK(u);
	unit*svc=service_of(s);
	int r;
	(void)events;
	/*
	 * Whatever is not taken here is no longer waited on: the descriptors
	 * are level triggered, and a connection left waiting would wake the
	 * loop for good.
	 */
	if(u->status!=STAT_RUNNING||!svc||!service_idle(svc)){
		// stopping, or started some other way: its stop calls back
		disarm(s);
		return;
	}
	if(s->accept&&s->conn<0){
		int c;
		while((c=accept4(f->fd,NULL,NULL,SOCK_CLOEXEC))<0&&errno==EINTR);
		if(c<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK)return;
			// out of descriptors or memory: tried again in a while, not at once
			mgr_log(LOG_WARN,"%s: accepting on %s: %s",u->name,s->listen[f->endpoint].text,strerror(errno));
			disarm(s);
			s->activated=now_ms();
			timer_arm(&s->check,s->activated+RETRY_MS);
			return;
		}
		s->conn=c;
		s->accepted++;
	}
	disarm(s);
	s->activated=now_ms();
	if(s->activated-s->triggers_from>=s->trigger_ms){
		s->triggers_from=s->activated;
		s->triggers=0;
	}
	if(s->trigger_burst&&++s->triggers>(unsigned long)s->trigger_burst){
		// closed from the loop, not from inside a watch of one of its descriptors
		mgr_log(LOG_WARN,"%s: %s started %u times in %llu ms, giving up",u->name,svc->name,s->triggers-1,(unsigned long long)s->trigger_ms);
		s->tripped=true;
		timer_arm(&s->check,s->activated);
		return;
	}
	// should it never get as far as stopping, this looks again
	timer_arm(&s->check,s->activated+RETRY_MS);
	mgr_log(LOG_DEBUG,"%s: starting %s",u->name,svc->name);
	if((r=unit_activate(svc,NULL))){
		mgr_log(LOG_WARN,"%s: cannot start %s: %s",u->name,svc->name,strerror(r));
		drop_connection(s);
	}
}

/* ---------------------------------------------------------------- the ops */

static int sock_start(unit*u){
	sock*s=SOCK(u);
	unit*svc=service_of(s);
	int r;
	s->check.fn=check_fire;
	s->check.ctx=u;
	s->conn=-1;
	s->accepted=0;
	s->triggers=0;
	s->triggers_from=0;
	s->tripped=false;
	if(!svc){
		unit_set_reason(u,"there is no service %s",s->service);
		return ENOENT;
	}
	if((r=open_all(u,s))){
		sock_close(s);
		return r;
	}
	unit_set_active(u,STAT_RUNNING);
	// from the loop, the service having had its chance to start with it
	timer_arm(&s->check,now_ms());
	return 0;
}

static void sock_stop(unit*u){
	sock*s=SOCK(u);
	unit*svc=service_of(s);
	timer_cancel(&s->check);
	/*
	 * A service handed what this listens on goes with it: its listeners are
	 * taken away, a path of them unlinked, and one started again would
	 * listen where the service no longer does, or not at all. One that was
	 * given only a connection it accepted keeps it. A restart of this one
	 * takes it, and what requires it, down and back up again, by when this
	 * listens anew, as its going down waits on its processes and this
	 * comes back at once.
	 */
	if(!s->accept&&svc&&!service_idle(svc))
		(void)(u->restart_after_stop?
			(u->restart_origin==UNIT_START_EXTERNAL?unit_cycle(svc):
			 unit_cycle_for_activation(svc)):unit_stop(svc));
	sock_close(s);
	unit_set_stopped(u,RES_SUCCESS,NULL);
}

void socket_service_stopped(unit*u){
	sock*s=u->type==UNIT_SOCKET?SOCK(u):NULL;
	if(!s||u->status!=STAT_RUNNING)return;
	// from the loop, once the service is all the way down
	timer_arm(&s->check,now_ms());
}

size_t socket_fds(unit*u,int*out,size_t cap){
	sock*s=u->type==UNIT_SOCKET?SOCK(u):NULL;
	// with accept, the service gets the connection alone
	if(!s||s->accept||u->status!=STAT_RUNNING)return 0;
	for(size_t i=0;i<s->nfds&&i<cap;i++)out[i]=s->fds[i].fd;
	return s->nfds;
}

int socket_take_connection(unit*u){
	sock*s=u->type==UNIT_SOCKET?SOCK(u):NULL;
	int c;
	if(!s)return -1;
	c=s->conn;
	s->conn=-1;
	return c;
}

static void sock_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	sock*s=SOCK(u);
	ipcbus_write_key(w,"service");
	ipcbus_write_string(w,s->service);
	ipcbus_write_key(w,"listen");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<s->nlisten;i++)ipcbus_write_string(w,s->listen[i].text);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"accept");
	ipcbus_write_bool(w,s->accept);
	ipcbus_write_key(w,"armed");
	ipcbus_write_bool(w,armed(s));
	ipcbus_write_key(w,"accepted");
	ipcbus_write_int(w,(int64_t)s->accepted);
}

const unit_ops socket_ops={
	.parse=sock_parse,
	.start=sock_start,
	.stop=sock_stop,
	.describe=sock_describe,
	.free=sock_free,
};
