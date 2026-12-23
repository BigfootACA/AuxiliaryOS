/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include"../nettools/nettools.h"
#include<ipcbus.h>
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/resource.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/time.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

typedef struct sshserver{
	sshsession sessions[SSH_WORKERS];
	struct{uint32_t ip;time_t stamp;unsigned tokens;bool used;}rates[128];
	int property;
	unsigned max_sessions;
	unsigned max_user_sessions;
}sshserver;

static volatile sig_atomic_t stopping;
static int worker=-1;

void ssh_signal_stop(int number){
	(void)number;stopping=1;
	if(worker>=0)shutdown(worker,SHUT_RDWR);
}

static int boolean(const char*text,bool*out){
	if(!strcmp(text,"yes"))*out=true;
	else if(!strcmp(text,"no"))*out=false;
	else return -1;
	return 0;
}

static int count(const char*text,unsigned low,unsigned high,unsigned*out){
	char*end;
	errno=0;
	unsigned long n=strtoul(text,&end,10);
	if(!*text||*end||errno||n<low||n>high)return -1;
	*out=n;return 0;
}

static __attribute__((noinline)) int config(sshconfig*c,const char*file,bool required){
	*c=(sshconfig){.port=22,.max_sessions=SSH_SESSIONS,.max_user_sessions=SSH_SESSIONS/2,
		.grace=60,.password=true,.root=1,.rekey=1024*1024*1024U};
	strcpy(c->address,"0.0.0.0");strcpy(c->keydir,"/var/lib/sshd");
	int fd=open(file,O_RDONLY|O_CLOEXEC);
	if(fd<0)return !required&&errno==ENOENT?0:-1;
	struct stat st;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_uid||st.st_mode&022){close(fd);return -1;}
	FILE*f=fdopen(fd,"r");
	if(!f){close(fd);return -1;}
	char line[1024];
	int r=-1;
	while(fgets(line,sizeof(line),f)){
		if(!strchr(line,'\n')&&!feof(f))goto done;
		char*hash=strchr(line,'#');
		if(hash)*hash=0;
		char*save=NULL,*key=strtok_r(line," \t\r\n",&save);
		if(!key)continue;
		char*value=strtok_r(NULL," \t\r\n",&save);
		if(!value||strtok_r(NULL," \t\r\n",&save))goto done;
		if(!strcmp(key,"Port")){if(count(value,1,65535,&c->port))goto done;}
		else if(!strcmp(key,"MaxSessions")){if(count(value,1,SSH_SESSIONS,&c->max_sessions))goto done;}
		else if(!strcmp(key,"MaxSessionsPerUser")){if(count(value,1,SSH_SESSIONS,&c->max_user_sessions))goto done;}
		else if(!strcmp(key,"LoginGraceTime")){if(count(value,5,300,&c->grace))goto done;}
		else if(!strcmp(key,"RekeyLimit")){
			unsigned limit;if(count(value,65536,UINT32_MAX,&limit))goto done;c->rekey=limit;
		}
		else if(!strcmp(key,"PasswordAuthentication")){if(boolean(value,&c->password))goto done;}
		else if(!strcmp(key,"PermitRootLogin")){
			if(!strcmp(value,"no"))c->root=0;
			else if(!strcmp(value,"prohibit-password"))c->root=1;
			else if(!strcmp(value,"yes"))c->root=2;
			else goto done;
		}else if(!strcmp(key,"ListenAddress")){
			if(strlen(value)>=sizeof(c->address))goto done;
			strcpy(c->address,value);
		}else if(!strcmp(key,"HostKeyDirectory")){
			if(value[0]!='/'||strlen(value)>=sizeof(c->keydir))goto done;
			strcpy(c->keydir,value);
		}else if(!strcmp(key,"ChrootDirectory")){
			if(value[0]!='/'||strlen(value)>=sizeof(c->chroot))goto done;
			strcpy(c->chroot,value);
		}else if(strcmp(key,"AllowTcpForwarding")||strcmp(value,"no"))goto done;
	}
	if(ferror(f))goto done;
	r=0;
done:
	fclose(f);return r;
}

static int32_t kill_session(int bus,ipcbus_call*call,const ipcbus_message*m,void*data){
	sshserver*s=data;
	int64_t pid;
	(void)bus;(void)call;
	if(!ipcbus_peer_capable(m,CAP_KILL))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(m->value,"pid"),&pid)||pid<=0||pid>INT32_MAX)return -EINVAL;
	for(unsigned i=0;i<SSH_WORKERS;i++)if(s->sessions[i].pid==pid)return kill(pid,SIGTERM)<0?-errno:0;
	return -ESRCH;
}

static int publish(sshserver*s){
	ipcbus_value*list=ipcbus_value_array();
	if(!list)return -1;
	for(unsigned i=0;i<SSH_WORKERS;i++)if(s->sessions[i].pid){
		ipcbus_value*entry=ipcbus_value_map();
		if(!entry){ipcbus_value_free(list);return -1;}
		if(ipcbus_value_set(entry,"pid",ipcbus_value_int(s->sessions[i].pid))<0||
			ipcbus_value_set(entry,"address",ipcbus_value_string(s->sessions[i].address))<0){
			ipcbus_value_free(entry);ipcbus_value_free(list);return -1;
		}
		if(ipcbus_value_append(list,entry)<0){ipcbus_value_free(list);return -1;}
	}
	int r=ipcbus_property_set(s->property,list);
	ipcbus_value_free(list);return r;
}

static int32_t authenticated(int bus,ipcbus_call*call,const ipcbus_message*m,void*data){
	sshserver*s=data;
	int64_t user;
	(void)bus;(void)call;
	if(!ipcbus_peer_capable(m,CAP_SYS_ADMIN))return -EACCES;
	if(!ipcbus_view_int(ipcbus_view_get(m->value,"user"),&user)||user<0||(uint64_t)user>(uid_t)-1)
		return -EINVAL;
	unsigned count=0;
	for(unsigned i=0;i<SSH_WORKERS;i++)if(s->sessions[i].pid&&s->sessions[i].authenticated)count++;
	for(unsigned i=0;i<SSH_WORKERS;i++)if(s->sessions[i].pid==m->tgid){
		if(s->sessions[i].authenticated)return 0;
		if(count>=s->max_sessions)return -ENOSPC;
		if(ssh_user_sessions(s->sessions,SSH_WORKERS,(uid_t)user)>=s->max_user_sessions)
			return -ENOSPC;
		s->sessions[i].user=(uid_t)user;
		s->sessions[i].authenticated=true;return 0;
	}
	return -ESRCH;
}

unsigned ssh_user_sessions(const sshsession*sessions,unsigned count,uid_t user){
	unsigned found=0;
	for(unsigned i=0;i<count;i++)
		if(sessions[i].pid&&sessions[i].authenticated&&sessions[i].user==user)found++;
	return found;
}

static bool admit(sshserver*s,uint32_t ip);

static bool startup(sshserver*s,uint32_t ip,unsigned max){
	unsigned ready=0,pending=0,source=0;
	for(unsigned i=0;i<SSH_WORKERS;i++)if(s->sessions[i].pid){
		if(s->sessions[i].authenticated)ready++;
		else{pending++;if(s->sessions[i].ip==ip)source++;}
	}
	if(ready>=max||pending>=SSH_STARTUPS||source>=3)return false;
	uint8_t random;
	if(pending>=4&&(ssh_random(NULL,&random,1)||random<(pending-4)*64))return false;
	return admit(s,ip);
}

static bool reap(sshserver*s){
	bool changed=false;
	pid_t pid;
	while((pid=waitpid(-1,NULL,WNOHANG))>0)for(unsigned i=0;i<SSH_WORKERS;i++){
		if(s->sessions[i].pid==pid){s->sessions[i]=(sshsession){0};changed=true;break;}
	}
	return changed;
}

static bool admit(sshserver*s,uint32_t ip){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	unsigned oldest=0,index;
	for(index=0;index<128;index++){
		if(s->rates[index].used&&s->rates[index].ip==ip)break;
		if(s->rates[index].stamp<s->rates[oldest].stamp)oldest=index;
	}
	if(index==128){
		index=oldest;
		s->rates[index].ip=ip;s->rates[index].tokens=32;s->rates[index].stamp=now.tv_sec;
		s->rates[index].used=true;
	}
	unsigned refill=(now.tv_sec-s->rates[index].stamp)/2;
	if(refill){
		unsigned tokens=s->rates[index].tokens+refill;
		s->rates[index].tokens=tokens>32?32:tokens;
		s->rates[index].stamp=now.tv_sec;
	}
	if(!s->rates[index].tokens)return false;
	s->rates[index].tokens--;return true;
}

/*
 * How often the child may ask the worker: the worker counts for itself what the
 * child says it did. A login needs one key exchange, the one it takes first, and
 * may have one more for a key exchange the client asks for again before it proves
 * the account: the hash of the first is the session id, whatever follows, and the
 * second is no session id.
 */
#define SSH_MONITOR_KEXES 2U
#define SSH_MONITOR_KEYS 24U
#define SSH_MONITOR_PASSWORDS 6U

/* What the worker knows of the login the child claims: the hash it made and signed is the session id. */
typedef struct sshwatch{
	uint8_t first[32],in_kind,out_kind;
	unsigned kexes,keys,passwords;
	bool signed_hash,confirmed;
	int64_t limit;
}sshwatch;

static int monitor=-1;
int (*ssh_reserve_hook)(uid_t user);
int (*ssh_kex_random)(void*unused,unsigned char*out,size_t size);

/*
 * The worker's read or write of the child is over when its time is: a child that
 * sends one byte at a time, each in time for the socket's own timeout, gets no
 * more time for a request than one that sends none. A signal ends it too.
 */
static int timed_io(int sock,void*data,size_t size,bool output,int64_t limit){
	uint8_t*p=data;
	while(size){
		struct pollfd fds={.fd=sock,.events=output?POLLOUT:POLLIN};
		int64_t left=limit-ssh_now();
		ssize_t n;
		int ready;
		if(stopping||left<=0)return -1;
		ready=poll(&fds,1,left>200?200:(int)left);
		if(ready<0&&errno!=EINTR)return -1;
		if(ready<=0)continue;
		n=output?send(sock,p,size,MSG_DONTWAIT):recv(sock,p,size,MSG_DONTWAIT);
		if(n<0&&(errno==EINTR||errno==EAGAIN))continue;
		if(n<=0)return -1;
		p+=n;size-=n;
	}
	return 0;
}

/* The child's side has the socket's own timeout and no limit of its own: 0. */
static int io(int sock,void*data,size_t size,bool output,int64_t limit){
	return limit?timed_io(sock,data,size,output,limit):ssh_io(sock,data,size,output);
}

static int put_blob(int sock,const void*data,uint32_t size,int64_t limit){
	return io(sock,&size,sizeof(size),true,limit)||io(sock,(void*)data,size,true,limit);
}

/* A size, then that many bytes, no more than max of them. */
static int get_blob(int sock,uint32_t max,uint8_t**data,uint32_t*size,int64_t limit){
	*data=NULL;
	if(io(sock,size,sizeof(*size),false,limit)||*size>max||!(*data=malloc(*size?:1)))return -1;
	if(io(sock,*data,*size,false,limit)){free(*data);*data=NULL;return -1;}
	return 0;
}

static int reserve(uid_t user){
	int bus;
	ipcbus_value*args;
	if(ssh_reserve_hook)return ssh_reserve_hook(user);
	if((bus=ipcbus_create())<0)return -1;
	ipcbus_result result={0};
	args=ipcbus_value_map();
	if(!args||ipcbus_value_set(args,"user",ipcbus_value_int(user))<0){
		ipcbus_value_free(args);
		ipcbus_destroy(bus);
		return -1;
	}
	int r=ipcbus_call_method(bus,SSH_BUS,"Authenticated",args,&result);
	ipcbus_value_free(args);
	if(!r){r=result.status? -1:0;ipcbus_result_release(bus,&result);}
	ipcbus_destroy(bus);return r;
}

/* The child asks the worker to check the request that proved the account, and to take the slot for it. */
int ssh_confirm(sshconn*c,const sshbuf*request){
	uint8_t op=MONITOR_CONFIRM;
	int32_t status=-1;
	if(monitor<0||request->bad||!request->len)return -1;
	if(ssh_io(monitor,&op,1,true)||ssh_io(monitor,c->session,sizeof(c->session),true)||
		put_blob(monitor,request->d,(uint32_t)request->len,0)||
		ssh_io(monitor,&status,sizeof(status),false))return -1;
	return status;
}

/*
 * The server's half of a key exchange is made by the worker, which holds the host
 * keys, and not by the child that reads the peer. The child says what the peer
 * said, the version, the two lists of the exchange and the peer's public value,
 * and the worker draws its own key pair for it, takes the shared secret itself,
 * makes the hash, signs it and derives the keys of the transport. The child is
 * given the worker's public value, the hash, the signature and the keys it is to
 * read and write with, and never the secret. What makes a hash fresh is the
 * worker's own public value, which no peer's value can stand in for.
 */
int ssh_kex_exchange(sshconn*c,unsigned alg,const sshexchange*x,unsigned in_kind,unsigned out_kind,sshreply*reply){
	uint8_t head[4]={MONITOR_KEX,(uint8_t)alg,(uint8_t)in_kind,(uint8_t)out_kind},*data;
	uint32_t size;
	int32_t status=-1;
	if(c->keys)return ssh_kex_server(c->keys,c->host,alg,x,c->established?c->session:NULL,in_kind,out_kind,ssh_random,reply);
	memset(reply,0,sizeof(*reply));
	if(alg>2||x->client.len>SSH_MONITOR_CLIENT||x->remote.len>SSH_MONITOR_KEXINIT||x->local.len>SSH_MONITOR_KEXINIT)return -1;
	if(monitor<0||ssh_io(monitor,head,sizeof(head),true)||put_blob(monitor,x->client.d,(uint32_t)x->client.len,0)||
		put_blob(monitor,x->remote.d,(uint32_t)x->remote.len,0)||put_blob(monitor,x->local.d,(uint32_t)x->local.len,0)||
		ssh_io(monitor,(void*)x->peer,sizeof(x->peer),true)||ssh_io(monitor,&status,sizeof(status),false)||status||
		ssh_io(monitor,reply->server,sizeof(reply->server),false)||ssh_io(monitor,reply->hash,sizeof(reply->hash),false)||
		ssh_io(monitor,&reply->in,sizeof(reply->in),false)||ssh_io(monitor,&reply->out,sizeof(reply->out),false)||
		get_blob(monitor,SSH_HOSTKEY_MAX,&data,&size,0))goto bad;
	ssh_put(&reply->sign,data,size);free(data);
	/* The ciphers are the ones asked for, and not yet used. */
	if(reply->sign.bad||reply->in.kind!=in_kind||reply->out.kind!=out_kind||reply->in.seq||reply->out.seq)goto bad;
	return 0;
bad:
	ssh_free(&reply->sign);explicit_bzero(reply,sizeof(*reply));return -1;
}

/* The child asks the worker about an account and a key or a password: what 0 or -1 answers is the worker's. */
static int ask(uint8_t op,sshbuf name,sshbuf secret){
	int32_t status=-1;
	if(monitor<0||name.bad||secret.bad||ssh_io(monitor,&op,1,true)||put_blob(monitor,name.d,(uint32_t)name.len,0)||
		put_blob(monitor,secret.d,(uint32_t)secret.len,0)||ssh_io(monitor,&status,sizeof(status),false))return -1;
	return status;
}

int ssh_monitor_key(sshconn*c,sshbuf name,sshbuf key){
	(void)c;return ask(MONITOR_KEY,name,key);
}

int ssh_monitor_password(sshconn*c,sshbuf name,sshbuf pass){
	(void)c;return ask(MONITOR_PASSWORD,name,pass);
}

/*
 * The child says what the peer said in an exchange, and the worker makes the rest
 * of it: its own key pair for this exchange, drawn here, the shared secret, the
 * hash from both halves with its own host key and version, the signature and the
 * keys of the transport. Every exchange has a hash of its own because the worker's
 * public value in it is, so no hash the worker signs for one connection stands for
 * another: a login a peer once signed for the session of an earlier connection to
 * this host is no session of this one, whatever the child sends again. What the
 * child still chooses are the fields of the peer's half, and the worker signs a
 * hash that has them next to a value of its own, twice at the most.
 */
static int kex(sshconn*c,int sock,sshwatch*w){
	uint8_t head[3],*client=NULL,*remote=NULL,*local=NULL;
	uint32_t sizes[3]={0};
	sshexchange x={0};
	sshreply reply;
	int32_t status=0;
	int r=-1;
	memset(&reply,0,sizeof(reply));
	if(io(sock,head,sizeof(head),false,w->limit))return -1;
	/* Both ciphers are named, each 1 or 2: a login that later comes back with any other state is refused. */
	if(w->confirmed||w->kexes>=SSH_MONITOR_KEXES||!c->keys||!c->host||head[0]>2||head[1]<1||head[1]>2||head[2]<1||
		head[2]>2||!c->host->length[head[0]?1:0])return -1;
	if(get_blob(sock,SSH_MONITOR_CLIENT,&client,&sizes[0],w->limit)||
		get_blob(sock,SSH_MONITOR_KEXINIT,&remote,&sizes[1],w->limit)||
		get_blob(sock,SSH_MONITOR_KEXINIT,&local,&sizes[2],w->limit)||io(sock,x.peer,sizeof(x.peer),false,w->limit))goto done;
	/* The client says what a client says. */
	if(sizes[0]<8||memcmp(client,"SSH-2.0-",8))goto done;
	x.client=ssh_view(client,sizes[0]);x.remote=ssh_view(remote,sizes[1]);x.local=ssh_view(local,sizes[2]);
	if(ssh_kex_server(c->keys,c->host,head[0],&x,w->signed_hash?w->first:NULL,head[1],head[2],
		ssh_kex_random?:ssh_random,&reply))goto done;
	if(!w->signed_hash){memcpy(w->first,reply.hash,sizeof(reply.hash));w->signed_hash=true;}
	w->kexes++;w->in_kind=head[1];w->out_kind=head[2];
	r=io(sock,&status,sizeof(status),true,w->limit)||io(sock,reply.server,sizeof(reply.server),true,w->limit)||
		io(sock,reply.hash,sizeof(reply.hash),true,w->limit)||io(sock,&reply.in,sizeof(reply.in),true,w->limit)||
		io(sock,&reply.out,sizeof(reply.out),true,w->limit)||put_blob(sock,reply.sign.d,(uint32_t)reply.sign.len,w->limit)?-1:0;
done:
	free(client);free(remote);free(local);
	ssh_free(&reply.sign);explicit_bzero(&reply,sizeof(reply));return r;
}

static int query(sshconn*c,int sock,sshwatch*w,bool pass){
	uint8_t*name,*secret=NULL;
	uint32_t name_size,secret_size=0;
	int32_t status=-1;
	int r=-1;
	if(w->confirmed||(pass?w->passwords>=SSH_MONITOR_PASSWORDS:w->keys>=SSH_MONITOR_KEYS))return -1;
	if(get_blob(sock,256,&name,&name_size,w->limit))return -1;
	if(get_blob(sock,pass?256:8192,&secret,&secret_size,w->limit))goto done;
	if(pass)w->passwords++;else w->keys++;
	status=(pass?ssh_auth_password(c,ssh_view(name,name_size),ssh_view(secret,secret_size)):
		ssh_auth_key(c,ssh_view(name,name_size),ssh_view(secret,secret_size)))?-1:0;
	r=io(sock,&status,sizeof(status),true,w->limit)?-1:0;
done:
	free(name);
	if(secret){explicit_bzero(secret,secret_size);free(secret);}
	return r;
}

/*
 * Only the session id of this connection, the hash made and signed for it, can
 * stand for the login the child proved. The request is read by a parser that
 * runs with the grant, so it is no bigger than a request of any key can be.
 */
static int confirm(sshconn*c,int sock,sshwatch*w){
	uint8_t session[32],*data;
	uint32_t size;
	int32_t status=-1;
	if(w->confirmed||!w->signed_hash||io(sock,session,sizeof(session),false,w->limit)||
		!ssh_equal_bytes(session,w->first,sizeof(session)))return -1;
	if(get_blob(sock,SSH_MONITOR_REQUEST,&data,&size,w->limit))return -1;
	memcpy(c->session,w->first,sizeof(c->session));
	if(size&&!ssh_auth_confirm(c,data,size)&&!reserve(c->user.uid))status=0;
	explicit_bzero(data,size);free(data);
	return io(sock,&status,sizeof(status),true,w->limit)||status?-1:0;
}

/*
 * The state of the finished login: only the ciphers the child named when it had
 * the hash signed, in a state that is a login's. A login that went through a key
 * exchange, a service request and the request that proved the account has taken
 * and sent a packet under the keys of the last exchange at the least, the request
 * and the answer: the counters start from 0 at every exchange, one made after the
 * service request leaves them at 1. A state that says fewer, or a packet counter
 * that is behind the last packet, is a state rewound.
 */
static int take(sshconn*c,int sock,const sshwatch*w){
	sshstate s;
	const uint8_t*established=(const uint8_t*)&s.established,*strict=(const uint8_t*)&s.strict;
	if(io(sock,&s,sizeof(s),false,w->limit))return -1;
	if(*established!=1||*strict!=1||s.in.kind!=w->in_kind||s.out.kind!=w->out_kind||!s.in.seq||!s.out.seq||s.epoch<1||
		s.received>s.in.seq){
		explicit_bzero(&s,sizeof(s));return -1;
	}
	c->in=s.in;c->out=s.out;c->received=s.received;c->epoch=s.epoch;
	c->established=true;c->strict=true;
	memcpy(c->client,s.client,sizeof(c->client));c->client[sizeof(c->client)-1]=0;
	explicit_bzero(&s,sizeof(s));
	c->authenticated=true;return 0;
}

/* The worker keeps the role, the keys and the account; the child only brings the state of the finished login. */
int ssh_monitor(sshconn*c,int sock,int64_t limit){
	sshwatch w={.limit=limit};
	for(;;){
		uint8_t op;
		struct pollfd fds={.fd=sock,.events=POLLIN};
		int64_t left=limit-ssh_now();
		if(stopping||left<=0)return -1;
		int ready=poll(&fds,1,left>200?200:(int)left);
		if(ready<0&&errno!=EINTR)return -1;
		if(ready<=0)continue;
		if(io(sock,&op,1,false,limit))return -1;
		if(op==MONITOR_KEX){if(kex(c,sock,&w))return -1;}
		else if(op==MONITOR_KEY||op==MONITOR_PASSWORD){if(query(c,sock,&w,op==MONITOR_PASSWORD))return -1;}
		else if(op==MONITOR_CONFIRM){if(confirm(c,sock,&w))return -1;w.confirmed=true;}
		else if(op==MONITOR_DONE&&w.confirmed)return take(c,sock,&w);
		else return -1;
	}
}

static int finish(sshconn*c,int sock){
	sshstate s={.in=c->in,.out=c->out,.received=c->received,.epoch=c->epoch,
		.established=c->established,.strict=c->strict};
	uint8_t op=MONITOR_DONE;
	memcpy(s.client,c->client,sizeof(s.client));
	int r=ssh_io(sock,&op,1,true)||ssh_io(sock,&s,sizeof(s),true);
	explicit_bzero(&s,sizeof(s));return r;
}

/*
 * The child that reads the peer gives up what a flaw in that reading could
 * use: its role, every capability, no way back to the root user, no new
 * privilege at exec, and an account of its own with no groups. What is left
 * is the network socket, the socket to the worker, and no key.
 */
int ssh_unprivileged(const sshconfig*cfg){
	struct __user_cap_header_struct head={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct caps[2]={{0},{0}};
	for(unsigned cap=0;prctl(PR_CAPBSET_READ,(uintn_t)cap,0UL,0UL,0UL)>=0;cap++)
		if(prctl(PR_CAPBSET_DROP,(uintn_t)cap,0UL,0UL,0UL)<0)return -1;
	if(prctl(PR_SET_NO_NEW_PRIVS,1UL,0UL,0UL,0UL)<0||setgroups(0,NULL)<0||
		setresgid(cfg->pre_gid,cfg->pre_gid,cfg->pre_gid)<0||
		setresuid(cfg->pre_uid,cfg->pre_uid,cfg->pre_uid)<0)return -1;
	if(getuid()!=cfg->pre_uid||geteuid()!=cfg->pre_uid||getgid()!=cfg->pre_gid||getegid()!=cfg->pre_gid)return -1;
	/* Giving up the root ids ends the capability sets; they are cleared and read back all the same. */
	if(capset(&head,caps)<0||capget(&head,caps)<0)return -1;
	return caps[0].effective||caps[0].permitted||caps[0].inheritable||
		caps[1].effective||caps[1].permitted||caps[1].inheritable?-1:0;
}

/* What the child that reads the peer is made before it reads anything: no role, no key, no root. */
int ssh_child_setup(sshconn*c){
	if(getppid()==1||prctl(PR_AUX_SET_EXEC_ROLE,(uintn_t)AUX_ROLE_NONE,0UL,0UL,0UL)<0)return -1;
	if(c->keys)ssh_keys_free(c->keys);
	c->keys=NULL;c->remote=true;
	return ssh_unprivileged(c->config);
}

/*
 * Everything up to the proven account runs in a child that is no root and holds
 * no key or role: what the network sends is parsed there and never by the
 * process that holds the admin grant and the host keys. The child still parses
 * network bytes, and so a flaw in that parsing is the child's: it gets the
 * socket and what the worker answers it, nothing else. The worker still parses
 * the requests the child forwards, and checks them again.
 */
static int preauth(sshconn*c,int64_t deadline,int sock){
	sshconfig*cfg=c->config;
	monitor=sock;
	if(ssh_child_setup(c)||prctl(PR_SET_PDEATHSIG,(uintn_t)SIGKILL,0UL,0UL,0UL)<0||getppid()==1)return 1;
	c->deadline=ssh_now()+(cfg->grace<10?cfg->grace:10)*1000;
	if(stopping||ssh_identify(c))return 1;
	c->deadline=deadline;
	if(ssh_kex(c,NULL)||ssh_auth(c)||stopping||c->queued.len||c->queued_count)return 1;
	return finish(c,sock)?1:0;
}

/*
 * The socket is the worker's alone from here: the child and whatever it started
 * go, all that is in its scope, or in its process group when there is no scope.
 * A process that left the group with setsid is still in the scope, and the kill
 * of a scope is the service manager's guarded one: a process that forks while it
 * goes round dies with the rest, so the scope is empty when the kill is done.
 */
void ssh_stop_child(pid_t child,sshgroup*group){
	if(group)(void)ssh_group_signal(group,SIGKILL);
	kill(-child,SIGKILL);
	kill(child,SIGKILL);
	while(waitpid(child,NULL,0)<0&&errno==EINTR);
	if(group)ssh_group_free(group);
}

/*
 * The child waits for the worker to put it in a scope of its own, before it reads
 * a byte or starts a process: what it starts from then on is in the scope. Where
 * there is no service manager to make one, the process group is all there is.
 */
static int authenticate(sshconn*c,int64_t deadline){
	struct timeval timeout={.tv_sec=c->config->grace};
	sshgroup group={0};
	int pair[2],go[2],r=-1;
	pid_t child;
	if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair)<0)return -1;
	if(pipe2(go,O_CLOEXEC)<0){close(pair[0]);close(pair[1]);return -1;}
	if((child=fork())<0){close(pair[0]);close(pair[1]);close(go[0]);close(go[1]);return -1;}
	if(!child){
		uint8_t start=0;
		close(pair[0]);close(go[1]);
		if(setpgid(0,0)<0||ssh_io(go[0],&start,1,false)||start!='g')_exit(1);
		close(go[0]);
		_exit(preauth(c,deadline,pair[1]));
	}
	(void)setpgid(child,child);
	close(pair[1]);close(go[0]);
	if(!ssh_group_create(&group,c->config->pre_uid)){
		uint8_t start='g';
		if(!group.scoped)group.pgid=child;
		if(!ssh_group_attach(&group,child)&&!ssh_io(go[1],&start,1,true))
			r=setsockopt(pair[0],SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))<0?-1:ssh_monitor(c,pair[0],deadline+2000);
	}
	close(go[1]);close(pair[0]);
	ssh_stop_child(child,&group);
	return r;
}

static __attribute__((noinline)) int connection(int fd,sshkeys*keys,sshconfig*cfg){
	sshconn*c=calloc(1,sizeof(*c));
	sshhost*host=calloc(1,sizeof(*host));
	if(!c||!host){free(c);free(host);return 1;}
	c->fd=fd;c->keys=keys;c->config=cfg;c->host=host;
	int64_t deadline=ssh_now()+cfg->grace*1000;
	struct timeval timeout={.tv_sec=cfg->grace};
	worker=fd;
	int r=1,bus=-1;
	if(prctl(PR_SET_PDEATHSIG,(uintn_t)SIGTERM,0UL,0UL,0UL)<0||getppid()==1||setsid()<0||
		setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))<0||
		setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout))<0)goto done;
	if(ssh_host_blobs(keys,host)||stopping||authenticate(c,deadline)||stopping)goto done;
	c->deadline=0;
	/* Only a root session can use what the worker holds: it ends here for anyone else. */
	if(aux_drop_admin_for_user(c->user.uid)<0)goto done;
	char path[96];
	snprintf(path,sizeof(path),SSH_BUS"/sessions/%d",getpid());
	ipcbus_value*name=ipcbus_value_string(c->user.name);
	if(!name||(bus=ipcbus_create())<0){ipcbus_value_free(name);goto done;}
	int property=ipcbus_create_property(bus,path,"User",IPCBUS_PROP_READONLY,name,NULL,NULL);
	ipcbus_value_free(name);
	if(property<0||ipcbus_chmod(property,0444)<0)goto done;
	timeout.tv_sec=300;
	if(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))<0||
		setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout))<0)goto done;
	ssh_channels(c);r=0;
done:
	if(bus>=0)ipcbus_destroy(bus);
	free(c->user.groups);
	ssh_free(&c->queued);
	free(host);
	explicit_bzero(c,sizeof(*c));free(c);return r;
}

/* The account the child that reads an unauthenticated peer runs as: the sshd entry, and neither root nor -1. */
__attribute__((noinline)) int ssh_pre_account(sshconfig*cfg){
	char line[1024];
	FILE*f=fopen(ssh_file_passwd,"r");
	int r=-1;
	while(f&&fgets(line,sizeof(line),f)){
		char*at=line,*part[4],*end;
		unsigned i;
		for(i=0;i<4;i++){
			part[i]=at;
			if(!(end=strchr(at,':')))break;
			*end=0;at=end+1;
		}
		if(i<4||strcmp(part[0],"sshd"))continue;
		unsigned long uid=strtoul(part[2],&end,10),gid;
		if(!*part[2]||*end||!uid||uid>=UINT32_MAX)break;
		gid=strtoul(part[3],&end,10);
		if(!*part[3]||*end||!gid||gid>=UINT32_MAX)break;
		cfg->pre_uid=uid;cfg->pre_gid=gid;r=0;break;
	}
	if(f)fclose(f);
	return r;
}

int sshd_main(int argc,char**argv){
	sshconfig*cfg=NULL;
	sshkeys*keys=NULL;
	sshserver*s=NULL;
	const char*file="/etc/sshd.conf";
	int listener=-1,bus=-1,r=1;
	bool keys_loaded=false;
	/* The test init runs its program with --test. */
	bool test=argc==2&&(!strcmp(argv[1],"--selftest")||!strcmp(argv[1],"--test")||!strcmp(argv[1],"--selftest-child")||
		!strcmp(argv[1],"--selftest-scope"));
	if(argc==3&&!strcmp(argv[1],"-f"))file=argv[2];
	else if(argc!=1&&!test){fprintf(stderr,"Usage: sshd [-f CONFIG] | --selftest\n");return 2;}
	/* The self tests write files as root: they are root's, and anyone else is refused before one is touched. */
	if(geteuid()){fprintf(stderr,"sshd: root privileges are required\n");return 1;}
	if(test&&!strcmp(argv[1],"--selftest-child"))return ssh_selftest_child();
	if(test&&!strcmp(argv[1],"--selftest-scope"))return ssh_selftest_scope();
	if(test)return ssh_selftest();
	umask(0077);
	struct rlimit core={0},files;
	struct rlimit login[2];
	if(getrlimit(RLIMIT_NOFILE,&files)<0||getrlimit(RLIMIT_CORE,&login[0])<0){perror("sshd: limits");return 1;}
	login[1]=files;
	if(files.rlim_cur>1024)files.rlim_cur=1024;
	if(files.rlim_max>1024)files.rlim_max=1024;
	if(setrlimit(RLIMIT_CORE,&core)<0||setrlimit(RLIMIT_NOFILE,&files)<0||
		prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL)<0){perror("sshd: process limits");return 1;}
	if(!(cfg=calloc(1,sizeof(*cfg)))||!(keys=calloc(1,sizeof(*keys)))){
		perror("sshd");free(keys);free(cfg);return 1;
	}
	if(config(cfg,file,argc==3)){
		fprintf(stderr,"sshd: invalid configuration: %s\n",file);
		free(keys);free(cfg);return 1;
	}
	memcpy(cfg->limits,login,sizeof(login));
	if(ssh_pre_account(cfg)){
		fprintf(stderr,"sshd: no unprivileged sshd account for the pre-authentication child\n");
		free(keys);free(cfg);return 1;
	}
	if(signal(SIGTERM,ssh_signal_stop)==SIG_ERR||signal(SIGINT,ssh_signal_stop)==SIG_ERR||signal(SIGPIPE,SIG_IGN)==SIG_ERR||
		signal(SIGCHLD,SIG_DFL)==SIG_ERR){
		free(keys);free(cfg);return 1;
	}
	if(!strcmp(cfg->keydir,"/var/lib/sshd")){
		if((mkdir("/var",0755)<0&&errno!=EEXIST)||(mkdir("/var/lib",0755)<0&&errno!=EEXIST)){
			free(keys);free(cfg);return 1;
		}
	}
	if(ssh_keys(keys,cfg->keydir)){
		fprintf(stderr,"sshd: cannot load or persist host keys\n");
		free(keys);free(cfg);return 1;
	}
	keys_loaded=true;
	struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(cfg->port)};
	int yes=1;
	if(inet_pton(AF_INET,cfg->address,&address.sin_addr)!=1||
		(listener=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0))<0||
		setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes))<0||
		bind(listener,(void*)&address,sizeof(address))<0||listen(listener,32)<0||(bus=ipcbus_create())<0)goto done;
	if(!(s=calloc(1,sizeof(*s))))goto done;
	s->max_sessions=cfg->max_sessions;
	s->max_user_sessions=cfg->max_user_sessions;
	ipcbus_value*empty=ipcbus_value_array();
	if(!empty)goto done;
	s->property=ipcbus_create_property(bus,SSH_BUS,"Sessions",IPCBUS_PROP_READONLY,empty,NULL,NULL);
	ipcbus_value_free(empty);
	int method=ipcbus_create_method(bus,SSH_BUS,"Kill",kill_session,s);
	int auth=ipcbus_create_method(bus,SSH_BUS,"Authenticated",authenticated,s);
	if(s->property<0||method<0||auth<0||ipcbus_chmod(auth,0500)<0||
		ipcbus_chmod(s->property,0444)<0||ipcbus_chmod(method,0500)<0||
		ipcbus_set_policy(bus,SSH_BUS,0,-1)<0||ipcbus_set_mode(bus,0555)<0)goto done;
	const char*ready=getenv("ESYSMGR_STARTUP_FD");
	if(ready){
		unsigned fd;
		if(count(ready,3,1023,&fd)||ssh_io(fd,"OK\n",3,true)||close(fd)<0)goto done;
	}
	printf("sshd: listening on %s:%u\n",cfg->address,cfg->port);fflush(stdout);r=0;
	while(!stopping){
		pid_t pid;
		if(reap(s)&&publish(s)<0){r=1;break;}
		struct pollfd fds[]={{.fd=listener,.events=POLLIN},{.fd=bus,.events=POLLIN}};
		if(poll(fds,2,200)<0&&errno!=EINTR){r=1;break;}
		if(fds[1].revents&&ipcbus_poll(bus,0)<0&&errno!=EINTR){r=1;break;}
		if(!(fds[0].revents&POLLIN))continue;
		struct sockaddr_in peer;
		socklen_t size=sizeof(peer);
		if(reap(s)&&publish(s)<0)break;
		int fd=accept4(listener,(void*)&peer,&size,SOCK_CLOEXEC);
		if(fd<0)continue;
		if(reap(s)&&publish(s)<0){close(fd);r=1;break;}
		unsigned index;
		for(index=0;index<SSH_WORKERS;index++)if(!s->sessions[index].pid)break;
		if(index==SSH_WORKERS||!startup(s,peer.sin_addr.s_addr,cfg->max_sessions)){close(fd);continue;}
		pid=fork();
		if(!pid){
			close(listener);
			/* Forked buses retain descriptors but cannot use the client API. */
			close(auth);close(method);close(s->property);close(bus);free(s);
			int status=connection(fd,keys,cfg);
			close(fd);ssh_keys_free(keys);_exit(status);
		}
		close(fd);
		if(pid<0)continue;
		s->sessions[index].pid=pid;
		s->sessions[index].ip=peer.sin_addr.s_addr;s->sessions[index].authenticated=false;
		inet_ntop(AF_INET,&peer.sin_addr,s->sessions[index].address,sizeof(s->sessions[index].address));
		if(publish(s)<0){r=1;break;}
	}
done:
	if(r)perror("sshd");
	if(listener>=0)close(listener);
	if(s){
		for(unsigned i=0;i<SSH_WORKERS;i++)if(s->sessions[i].pid)kill(s->sessions[i].pid,SIGTERM);
		while(waitpid(-1,NULL,0)>0||errno==EINTR);
		free(s);
	}
	if(bus>=0)ipcbus_destroy(bus);
	if(keys_loaded)ssh_keys_free(keys);
	free(keys);free(cfg);return r;
}
