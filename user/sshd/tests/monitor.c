/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * What the worker accepts of the child that reads an unauthenticated peer,
 * and what that child is left able to do.
 */
#include"../sshd.h"
#include<conf.h>
#include<ipcbus.h>
#include<errno.h>
#include<fcntl.h>
#include<mbedtls/base64.h>
#include<monocypher-ed25519.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

#define check ssh_selftest_check
#define FIXTURE "/tmp/sshd-selftest"

typedef struct pair{
	uint8_t secret[64],pub[32];
}pair;

static void make_pair(pair*p,uint8_t fill){
	uint8_t seed[32];
	memset(seed,fill,sizeof(seed));
	crypto_ed25519_key_pair(p->secret,p->pub,seed);
}

static void blob(sshbuf*b,const pair*p){
	ssh_text(b,"ssh-ed25519");ssh_string(b,p->pub,32);
}

/* A file of its own: what is there is replaced, never written through, and nothing is followed to where it points. */
static void write_file(const char*path,const char*text,mode_t mode){
	int fd;
	(void)unlink(path);
	fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,mode);
	if(fd<0)return;
	(void)!ssh_io(fd,(void*)text,strlen(text),true);
	(void)fchmod(fd,mode);
	close(fd);
}

/*
 * The tests write as root below a directory that only root may change: made here,
 * or found so. One that a local user made first, or a link, is not trusted with
 * files written as root. It can be searched by anyone, so that the account of the
 * child that reads the peer reaches a file whose own mode is what keeps it out.
 */
static bool private_dir(const char*path){
	struct stat st;
	if(!mkdir(path,0700)){if(chmod(path,0711))return false;}
	else if(errno!=EEXIST)return false;
	return !lstat(path,&st)&&S_ISDIR(st.st_mode)&&st.st_uid==geteuid()&&!(st.st_mode&022);
}

/* A home with a .ssh that only root may change, and p as the one key it admits. */
static void account_home(const char*name,const pair*p){
	char path[160],encoded[256],line[320];
	sshbuf key={0};
	size_t n=0;
	snprintf(path,sizeof(path),FIXTURE"/%s",name);
	(void)mkdir(path,0700);
	snprintf(path,sizeof(path),FIXTURE"/%s/.ssh",name);
	(void)mkdir(path,0700);
	blob(&key,p);
	if(mbedtls_base64_encode((unsigned char*)encoded,sizeof(encoded),&n,key.d,key.len))n=0;
	snprintf(line,sizeof(line),"ssh-ed25519 %.*s selftest\n",(int)n,encoded);
	snprintf(path,sizeof(path),FIXTURE"/%s/.ssh/authorized_keys",name);
	write_file(path,line,0600);
	ssh_free(&key);
}

/* A message of the given type as the child forwards a USERAUTH_REQUEST, signed by p for the session. */
static void request_type(sshbuf*out,unsigned type,const char*name,const char*method,unsigned signed_request,
	const pair*p,const uint8_t session[32]){
	sshbuf key={0},data={0},sig={0};
	uint8_t signature[64];
	ssh_u8(out,type);ssh_text(out,name);ssh_text(out,"ssh-connection");ssh_text(out,method);
	if(strcmp(method,"publickey"))return;
	ssh_u8(out,signed_request);ssh_text(out,"ssh-ed25519");
	blob(&key,p);ssh_string(out,key.d,key.len);
	if(signed_request){
		ssh_string(&data,session,32);ssh_put(&data,out->d,out->len);
		crypto_ed25519_sign(signature,p->secret,data.d,data.len);
		ssh_text(&sig,"ssh-ed25519");ssh_string(&sig,signature,64);
		ssh_string(out,sig.d,sig.len);
	}
	ssh_free(&key);ssh_free(&data);ssh_free(&sig);
}

static void request(sshbuf*out,const char*name,const char*method,unsigned signed_request,
	const pair*p,const uint8_t session[32]){
	request_type(out,50,name,method,signed_request,p,session);
}

/* A password request; the change flag is what a request to set a new password carries. */
static void password_request(sshbuf*out,const char*name,unsigned change,const char*text){
	ssh_u8(out,50);ssh_text(out,name);ssh_text(out,"ssh-connection");ssh_text(out,"password");
	ssh_u8(out,change);ssh_text(out,text);
}

static int confirm_request(sshconn*c,const sshbuf*r,const uint8_t session[32]){
	memcpy(c->session,session,32);
	return ssh_auth_confirm(c,r->d,r->len);
}

static void refuses(sshconn*c,sshbuf*r,const uint8_t session[32],const char*name){
	check(confirm_request(c,r,session)!=0,name);
	ssh_free(r);
}

/*
 * A request the worker takes, cut short, changed in any one byte and made longer:
 * the worker parses what the child forwards with the grant, and none of these may
 * be taken as the login that the request was. The last secret bytes of a request
 * are left as they are: a changed password is a failed attempt to the secret
 * store, which refuses every later attempt after a few, the real ones included.
 */
static void mutations(sshconn*c,const sshbuf*good,const uint8_t session[32],const char*what,size_t secret){
	char name[160];
	uint8_t*copy=malloc(good->len+1);
	size_t cut=0,flipped=0,inverted=0,changed=good->len-secret;
	bool taken=confirm_request(c,good,session)==0,longer;
	if(!copy){check(false,"a copy of the request to change");return;}
	for(size_t n=0;n<good->len;n++){
		sshbuf r=ssh_view(good->d,n);
		cut+=confirm_request(c,&r,session)!=0;
	}
	for(size_t i=0;i<changed;i++){
		sshbuf r=ssh_view(copy,good->len);
		memcpy(copy,good->d,good->len);
		copy[i]^=(uint8_t)(1U<<(i&7));
		flipped+=confirm_request(c,&r,session)!=0;
		copy[i]=good->d[i]^0xff;
		inverted+=confirm_request(c,&r,session)!=0;
	}
	{
		sshbuf r=ssh_view(copy,good->len+1);
		memcpy(copy,good->d,good->len);copy[good->len]=0;
		longer=confirm_request(c,&r,session)!=0;
	}
	snprintf(name,sizeof(name),"%s is taken whole and refused cut at any length",what);
	check(taken&&cut==good->len,name);
	snprintf(name,sizeof(name),"%s is refused with any one bit of it changed",what);
	check(taken&&flipped==changed,name);
	snprintf(name,sizeof(name),"%s is refused with any one byte of it inverted",what);
	check(taken&&inverted==changed,name);
	snprintf(name,sizeof(name),"%s is refused with a byte more",what);
	check(taken&&longer,name);
	free(copy);
}

/* Requests no client writes, with the fields of a real one where a parser might trust them. */
static void malformed(sshconn*c,const pair*p,const uint8_t session[32]){
	sshbuf r={0},key={0};
	uint8_t text[40];
	memset(text,'a',sizeof(text));
	blob(&key,p);
	ssh_u8(&r,50);ssh_u32(&r,0xffffffffU);ssh_put(&r,"tester",6);
	refuses(c,&r,session,"a user name longer than the request is refused");
	ssh_u8(&r,50);
	refuses(c,&r,session,"a request of only its type is refused");
	ssh_u8(&r,50);ssh_text(&r,"tester");ssh_text(&r,"ssh-connection");ssh_text(&r,"publickey");ssh_u8(&r,1);
	ssh_u32(&r,0x7fffffffU);ssh_put(&r,"ssh-ed25519",11);
	refuses(c,&r,session,"an algorithm name longer than the request is refused");
	ssh_u8(&r,50);ssh_text(&r,"tester");ssh_text(&r,"ssh-connection");ssh_text(&r,"publickey");ssh_u8(&r,1);
	ssh_string(&r,text,sizeof(text));ssh_string(&r,key.d,key.len);
	refuses(c,&r,session,"an algorithm name longer than any is refused");
	ssh_u8(&r,50);ssh_text(&r,"tester");ssh_text(&r,"ssh-connection");ssh_text(&r,"publickey");ssh_u8(&r,1);
	ssh_text(&r,"ssh-ed25519");ssh_u32(&r,1000);ssh_put(&r,key.d,key.len);
	refuses(c,&r,session,"a key longer than the request is refused");
	request_type(&r,50,"tester","publickey",2,p,session);
	refuses(c,&r,session,"a signed flag that is neither 0 nor 1 is refused, though the signature is good");
	request_type(&r,50,"","publickey",1,p,session);
	refuses(c,&r,session,"an empty user name is refused");
	request_type(&r,0,"tester","publickey",1,p,session);
	refuses(c,&r,session,"a request of type 0 is refused, though it is signed");
	ssh_free(&key);
}

/* The checks the worker repeats on a request the child says proved the account. */
static void confirm_negatives(void){
	pair a,b;
	uint8_t session[32],other[32];
	sshconfig cfg={.password=true,.root=1};
	sshconn*c=calloc(1,sizeof(*c));
	sshbuf r;
	make_pair(&a,1);make_pair(&b,2);
	memset(session,7,sizeof(session));memset(other,9,sizeof(other));
	if(!private_dir(FIXTURE)){check(false,"a directory of its own for the files of the tests");free(c);return;}
	account_home("root",&a);account_home("tester",&a);account_home("other",&b);
	write_file(FIXTURE"/passwd","root::0:0:root:"FIXTURE"/root:/bin/sh\n"
		"tester::1001:1001:Tester:"FIXTURE"/tester:/bin/sh\n"
		"other::1002:1002:Other:"FIXTURE"/other:/bin/sh\n",0644);
	write_file(FIXTURE"/group","tester:x:1001:\n",0644);
	ssh_file_passwd=FIXTURE"/passwd";ssh_file_group=FIXTURE"/group";
	if(!c){check(false,"a connection to confirm requests on");return;}
	c->config=&cfg;
	r=(sshbuf){0};request(&r,"tester","publickey",1,&a,session);
	check(confirm_request(c,&r,session)==0&&c->user.uid==1001,
		"a request signed for this session by a key of the account is confirmed");
	check(confirm_request(c,&r,other)!=0,"the same request is refused for another session id");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"tester","publickey",0,&a,session);
	check(confirm_request(c,&r,session)!=0,"a probe that asks whether a key would do is no login");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"tester","none",0,&a,session);
	check(confirm_request(c,&r,session)!=0,"the method none is no login");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"tester","publickey",1,&b,session);
	check(confirm_request(c,&r,session)!=0,"a key that is not in the account's authorized_keys is refused");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"nobody","publickey",1,&a,session);
	check(confirm_request(c,&r,session)!=0,"an account that does not exist is refused");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"other","publickey",1,&b,session);
	check(confirm_request(c,&r,session)==0&&c->user.uid==1002,
		"another account's own key is confirmed for that account");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"root","publickey",1,&a,session);
	check(confirm_request(c,&r,session)==0&&c->user.uid==0,"root with a key is confirmed while root logins are allowed");
	cfg.root=0;
	check(confirm_request(c,&r,session)!=0,"root is refused under PermitRootLogin no, whatever the child says");
	cfg.root=1;
	ssh_free(&r);
	r=(sshbuf){0};request_type(&r,51,"tester","publickey",1,&a,session);
	check(confirm_request(c,&r,session)!=0,"a message that is not a USERAUTH_REQUEST is refused, signed or not");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"tester","publickey",1,&a,session);
	r.len=r.len/2;
	check(confirm_request(c,&r,session)!=0,"a truncated request is refused");
	ssh_free(&r);
	r=(sshbuf){0};request(&r,"tester","publickey",1,&a,session);
	mutations(c,&r,session,"a request signed for this session",0);
	ssh_free(&r);
	malformed(c,&a,session);
	free(c->user.groups);explicit_bzero(c,sizeof(*c));free(c);
}

static int reserved;

static int count_reserve(uid_t user){
	(void)user;reserved++;return 0;
}

/* The host key blob the worker shows, and that of another server whose session a peer once signed for. */
static const char own_host[]="ssh-host-blob-of-this-worker";
static const char other_host[]="ssh-host-blob-of-another-server";

/* What a key exchange was made of, as the child that read it would tell the worker. */
typedef struct sample{
	uint8_t remote[40],local[40],secret[37];
	sshexchange x;
}sample;

static void make_sample(sample*s,uint8_t fill){
	memset(s->remote,fill,sizeof(s->remote));memset(s->local,fill+1,sizeof(s->local));
	ssh_store32(s->secret,33);memset(s->secret+4,fill+2,33);s->secret[4]&=127;
	s->x=(sshexchange){.client=ssh_view("SSH-2.0-sample",14),.remote=ssh_view(s->remote,sizeof(s->remote)),
		.local=ssh_view(s->local,sizeof(s->local)),.secret=ssh_view(s->secret,sizeof(s->secret))};
	memset(s->x.peer,fill+3,sizeof(s->x.peer));memset(s->x.server,fill+4,sizeof(s->x.server));
}

/* The hash of the sample's exchange as a server that showed that host key would make it. */
static void sample_hash(const sample*s,const char*host,uint8_t hash[32]){
	if(ssh_exchange_hash(&s->x,(const uint8_t*)host,strlen(host),hash))memset(hash,0,32);
}

static void send_blob(int fd,const void*data,size_t size){
	uint32_t length=(uint32_t)size;
	(void)!ssh_io(fd,&length,sizeof(length),true);(void)!ssh_io(fd,(void*)data,size,true);
}

static void send_sign(int fd,unsigned alg,unsigned in_kind,unsigned out_kind,const sshexchange*x){
	uint8_t head[4]={MONITOR_SIGN,(uint8_t)alg,(uint8_t)in_kind,(uint8_t)out_kind};
	(void)!ssh_io(fd,head,sizeof(head),true);
	send_blob(fd,x->client.d,x->client.len);send_blob(fd,x->remote.d,x->remote.len);
	send_blob(fd,x->local.d,x->local.len);
	(void)!ssh_io(fd,(void*)x->peer,sizeof(x->peer),true);(void)!ssh_io(fd,(void*)x->server,sizeof(x->server),true);
	send_blob(fd,x->secret.d,x->secret.len);
}

static void send_confirm(int fd,const uint8_t session[32],const sshbuf*r){
	uint8_t op=MONITOR_CONFIRM;
	uint32_t size=(uint32_t)r->len;
	(void)!ssh_io(fd,&op,1,true);(void)!ssh_io(fd,(void*)session,32,true);
	(void)!ssh_io(fd,&size,sizeof(size),true);(void)!ssh_io(fd,r->d,size,true);
}

/*
 * The state of a finished login: the counters of one that took two packets and sent
 * two, or, with rewind, one that says less. A client that asks for the key exchange
 * again after its service request has the counters start from 0 under the new keys:
 * its request is the one packet taken, the answer the one sent.
 */
enum{REWIND_NONE,REWIND_IN,REWIND_OUT,REWIND_EPOCH,REWIND_RECEIVED,REWIND_COUNT,REWIND_ONE};

static void send_done(int fd,uint8_t in_kind,uint8_t out_kind,bool established,unsigned rewind){
	uint8_t op=MONITOR_DONE;
	sshstate s;
	memset(&s,0,sizeof(s));
	s.in.kind=in_kind;s.out.kind=out_kind;s.established=established;s.strict=true;
	s.in.seq=rewind==REWIND_IN?0:rewind==REWIND_ONE?1:2;s.out.seq=rewind==REWIND_OUT?0:rewind==REWIND_ONE?1:2;
	s.epoch=rewind==REWIND_EPOCH?0:1;
	s.received=rewind==REWIND_RECEIVED?3:rewind==REWIND_ONE?0:1;
	(void)!ssh_io(fd,&op,1,true);(void)!ssh_io(fd,&s,sizeof(s),true);
}

typedef struct step{
	enum{SIGN,CONFIRM,DONE}kind;
	unsigned alg,in_kind,out_kind,rewind;
	const sshexchange*exchange;
	const uint8_t*hash;
	const sshbuf*request;
	bool established;
}step;

static step sign_step(unsigned alg,unsigned in_kind,unsigned out_kind,const sshexchange*x){
	return (step){.kind=SIGN,.alg=alg,.in_kind=in_kind,.out_kind=out_kind,.exchange=x};
}

static step confirm_step(const uint8_t*session,const sshbuf*r){
	return (step){.kind=CONFIRM,.hash=session,.request=r};
}

static step done_step(unsigned in_kind,unsigned out_kind,bool established){
	return (step){.kind=DONE,.in_kind=in_kind,.out_kind=out_kind,.established=established};
}

static step rewound_step(unsigned rewind){
	return (step){.kind=DONE,.in_kind=1,.out_kind=2,.established=true,.rewind=rewind};
}
static void send_steps(int fd,const step*steps,size_t count){
	for(size_t i=0;i<count;i++){
		const step*s=&steps[i];
		if(s->kind==SIGN)send_sign(fd,s->alg,s->in_kind,s->out_kind,s->exchange);
		else if(s->kind==CONFIRM)send_confirm(fd,s->hash,s->request);
		else send_done(fd,(uint8_t)s->in_kind,(uint8_t)s->out_kind,s->established,s->rewind);
	}
}

/* The messages of a child, queued ahead; the worker answers them as it would the socket. */
static int session(sshconn*c,const step*steps,size_t count){
	int fds[2];
	int r=-1;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,fds)<0)return -2;
	send_steps(fds[1],steps,count);
	reserved=0;
	r=ssh_monitor(c,fds[0],ssh_now()+5000);
	close(fds[0]);
	close(fds[1]);
	return r;
}

/*
 * A worker of its own that is handed the steps and then the bytes of tail, and
 * nothing after, as a child that stops writing would: how it ended (0 took the
 * login, 1 refused it), -2 when it still waited for the child after wait
 * milliseconds, and so was ended by the test.
 */
static int stalled_session(sshconn*c,const step*steps,size_t count,const void*tail,size_t size,int64_t limit,int wait){
	int fds[2],done[2],status=0,r=-3;
	void(*pipe_signal)(int)=signal(SIGPIPE,SIG_IGN);
	struct pollfd p;
	pid_t pid;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,fds)<0)return -3;
	if(pipe(done)<0){close(fds[0]);close(fds[1]);return -3;}
	if(!(pid=fork())){
		close(fds[1]);close(done[0]);
		_exit(ssh_monitor(c,fds[0],ssh_now()+limit)?1:0);
	}
	close(fds[0]);close(done[1]);
	if(pid>0){
		bool ended;
		send_steps(fds[1],steps,count);
		if(size)(void)!ssh_io(fds[1],(void*)tail,size,true);
		p=(struct pollfd){.fd=done[0],.events=POLLIN};
		ended=poll(&p,1,wait)==1;
		if(!ended)kill(pid,SIGKILL);
		r=waitpid(pid,&status,0)==pid?(ended?(WIFEXITED(status)?WEXITSTATUS(status):-4):-2):-3;
	}
	close(fds[1]);close(done[0]);
	signal(SIGPIPE,pipe_signal);
	return r;
}

/* A bad request to sign, ahead of a login that would be taken: refused when the worker ends at the bad one. */
static bool sign_refused(sshconn*c,step bad,const sshexchange*x,const uint8_t*hash,const sshbuf*good){
	step steps[4]={bad,sign_step(0,1,2,x),confirm_step(hash,good),done_step(1,2,true)};
	bool refused=session(c,steps,4)!=0&&!c->authenticated;
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	return refused;
}

/* The refusals of a signature asked for with what a key exchange cannot have been made of. */
static void sign_fields(sshconn*c,const sample*s,const uint8_t*hash,const sshbuf*good){
	static uint8_t big[SSH_MONITOR_KEXINIT+1],secret[SSH_MONITOR_SECRET+1];
	sshexchange x=s->x;
	memset(big,0x55,sizeof(big));
	x.client=ssh_view(big,SSH_MONITOR_CLIENT+1);
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a client version longer than any is refused");
	x=s->x;x.client=ssh_view("SSH-1.99-old",12);
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a client version that is not SSH-2.0 is refused");
	x=s->x;x.remote=ssh_view(big,SSH_MONITOR_KEXINIT+1);
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a key exchange of the peer above the limit is refused");
	x=s->x;x.local=ssh_view(big,SSH_MONITOR_KEXINIT+1);
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a key exchange of the server above the limit is refused");
	memcpy(secret,s->secret,sizeof(s->secret));
	x=s->x;x.secret=ssh_view(secret,sizeof(secret));
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a secret longer than a shared secret is refused");
	x=s->x;x.secret=ssh_view(s->secret,sizeof(s->secret)-1);
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a secret whose length is not its own is refused");
	x=s->x;x.secret=ssh_view(s->secret,3);
	check(sign_refused(c,sign_step(0,1,2,&x),&s->x,hash,good),"a secret too short to say its length is refused");
}

/* The worker reads no more of one request than any request can be: it parses it with the grant. */
static void request_limits(sshconn*c,const sample*s,const uint8_t*hash){
	step steps[1]={sign_step(0,1,2,&s->x)};
	uint8_t tail[1+32+4]={MONITOR_CONFIRM};
	uint32_t size=SSH_MONITOR_REQUEST+1;
	memcpy(tail+1,hash,32);memcpy(tail+33,&size,sizeof(size));
	check(stalled_session(c,steps,1,tail,sizeof(tail),30000,3000)==1,
		"a request above the limit is refused when its size is read, before any of its bytes");
	size=SSH_MONITOR_REQUEST;memcpy(tail+33,&size,sizeof(size));
	check(stalled_session(c,steps,1,tail,sizeof(tail),30000,1500)==-2,
		"a request at the limit is waited for");
}

/* What the worker takes from the child: the session id it made itself, a cipher the child named, one login. */
static void monitor_rules(void){
	pair a;
	sshkeys hk={0};
	static sshhost shown;
	static sample again;
	sample mine;
	uint8_t seed[32],hash[32],rehash[32],wrong[32],recorded[32];
	sshconfig cfg={.password=true,.root=1};
	sshconn*c=calloc(1,sizeof(*c));
	sshbuf good={0},for_wrong={0},replay={0},control={0},for_again={0};
	step steps[5];
	make_pair(&a,1);
	memset(seed,3,sizeof(seed));mbedtls_rsa_init(&hk.rsa);
	crypto_ed25519_key_pair(hk.ed,hk.pub,seed);
	make_sample(&mine,0x30);make_sample(&again,0x50);
	memcpy(shown.blob[0],own_host,sizeof(own_host)-1);shown.length[0]=sizeof(own_host)-1;
	sample_hash(&mine,own_host,hash);sample_hash(&mine,other_host,recorded);sample_hash(&again,own_host,rehash);
	memset(wrong,0x24,sizeof(wrong));
	if(!c){check(false,"a connection to monitor");return;}
	c->config=&cfg;c->keys=&hk;c->host=&shown;
	ssh_reserve_hook=count_reserve;
	request(&good,"tester","publickey",1,&a,hash);
	request(&for_wrong,"tester","publickey",1,&a,wrong);
	request(&for_again,"tester","publickey",1,&a,rehash);

	steps[0]=sign_step(0,1,2,&mine.x);
	steps[1]=confirm_step(hash,&good);
	steps[2]=done_step(1,2,true);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated&&c->in.kind==1&&c->out.kind==2,
		"a signed exchange, its confirmed login and the ciphers named for it are taken");
	free(c->user.groups);c->user.groups=NULL;explicit_bzero(&c->in,sizeof(c->in));
	c->authenticated=false;

	steps[2]=confirm_step(hash,&good);
	check(session(c,steps,3)!=0&&reserved==1&&!c->authenticated,
		"a second confirm is refused, and takes no second slot");
	steps[1]=confirm_step(wrong,&for_wrong);
	check(session(c,steps,2)!=0&&reserved==0&&!c->authenticated,
		"a session id other than the hash the worker made is refused");
	steps[1]=confirm_step(wrong,&good);
	steps[2]=done_step(1,2,true);
	check(session(c,steps,3)!=0&&reserved==0&&!c->authenticated,
		"a confirm that names another session id than the hash made is refused, though its request is good");
	steps[0]=confirm_step(hash,&good);
	check(session(c,steps,1)!=0&&reserved==0,"a confirm before any hash was signed is refused");
	check(sign_refused(c,sign_step(0,0,2,&mine.x),&mine.x,hash,&good),"a signature asked for with the cipher kind 0 is refused");
	check(sign_refused(c,sign_step(0,1,3,&mine.x),&mine.x,hash,&good),"a signature asked for with an unknown cipher kind is refused");
	check(sign_refused(c,sign_step(3,1,2,&mine.x),&mine.x,hash,&good),
		"a signature asked for with an unknown host key algorithm is refused");
	sign_fields(c,&mine,hash,&good);

	steps[0]=sign_step(0,1,2,&mine.x);
	steps[1]=confirm_step(hash,&good);
	steps[2]=done_step(2,2,true);
	check(session(c,steps,3)!=0&&!c->authenticated,"a state with a cipher other than the one named is refused");
	steps[2]=done_step(0,0,true);
	check(session(c,steps,3)!=0&&!c->authenticated,"a state that is not encrypted is refused");
	steps[2]=done_step(1,2,false);
	check(session(c,steps,3)!=0&&!c->authenticated,"a state of a login that was never established is refused");
	for(unsigned rewind=REWIND_IN;rewind<REWIND_COUNT;rewind++){
		static const char*const names[]={"","a state that took no packet under its keys is refused",
			"a state that sent no packet under its keys is refused",
			"a state of keys that no key exchange made, in epoch 0, is refused",
			"a state whose last received packet is past its packet counter is refused"};
		steps[2]=rewound_step(rewind);
		check(session(c,steps,3)!=0&&!c->authenticated,names[rewind]);
	}
	steps[1]=done_step(1,2,true);
	check(session(c,steps,2)!=0&&!c->authenticated,"a finished login before any confirm is refused");
	steps[1]=confirm_step(hash,&good);
	steps[2]=sign_step(0,1,2,&mine.x);
	check(session(c,steps,3)!=0,"a signature asked for after the confirm is refused");
	/* A client may ask for the key exchange again before it proves its account: the first hash stays the session id. */
	steps[0]=sign_step(0,1,2,&mine.x);
	steps[1]=sign_step(0,1,2,&again.x);
	steps[2]=confirm_step(hash,&good);
	steps[3]=done_step(1,2,true);
	check(session(c,steps,4)==0&&reserved==1&&c->authenticated,
		"a second key exchange before the login is signed, and the first hash is still the session id");
	free(c->user.groups);c->user.groups=NULL;explicit_bzero(&c->in,sizeof(c->in));c->authenticated=false;
	steps[2]=confirm_step(rehash,&for_again);
	check(session(c,steps,4)!=0&&reserved==0&&!c->authenticated,
		"the hash of the second key exchange is no session id, though its request is signed for it");
	steps[2]=sign_step(0,1,2,&again.x);
	steps[3]=confirm_step(hash,&good);
	steps[4]=done_step(1,2,true);
	check(session(c,steps,5)!=0&&reserved==0&&!c->authenticated,"a third signature asked for is refused");
	/* A client that asks for the key exchange after its service request leaves the counters at one of each. */
	steps[0]=sign_step(0,1,2,&mine.x);
	steps[1]=confirm_step(hash,&good);
	steps[2]=rewound_step(REWIND_ONE);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated,
		"a state that took the request and sent the answer under the keys of a late exchange, one packet each, is taken");
	free(c->user.groups);c->user.groups=NULL;explicit_bzero(&c->in,sizeof(c->in));c->authenticated=false;

	/*
	 * A peer signed a root login for the session id of another server, whose
	 * host key it was shown: that id is no hash of this worker's, whatever the
	 * child says the exchange was made of, and the signed request is refused.
	 */
	request(&replay,"root","publickey",1,&a,recorded);
	request(&control,"root","publickey",1,&a,hash);
	steps[0]=sign_step(0,1,2,&mine.x);
	steps[1]=confirm_step(recorded,&replay);
	steps[2]=done_step(1,2,true);
	check(session(c,steps,3)!=0&&reserved==0&&!c->authenticated,
		"the session id of another server's login, as the child claims it, is no session of this worker");
	free(c->user.groups);c->user.groups=NULL;
	steps[1]=confirm_step(hash,&replay);
	check(session(c,steps,3)!=0&&reserved==0&&!c->authenticated,
		"a root request that was signed for another server's session is refused for the session the worker made");
	free(c->user.groups);c->user.groups=NULL;
	steps[1]=confirm_step(hash,&control);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated&&c->user.uid==0,
		"the same root request signed for the session the worker made is taken");
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	request_limits(c,&mine,hash);

	ssh_reserve_hook=NULL;
	ssh_free(&good);ssh_free(&for_wrong);ssh_free(&replay);ssh_free(&control);ssh_free(&for_again);
	free(c->user.groups);
	explicit_bzero(&hk,sizeof(hk));explicit_bzero(c,sizeof(*c));free(c);
}

/* What the child started in its own group is gone with it, though the child is not the one holding the pipe. */
static void group_kill(void){
	int hold[2];
	pid_t child;
	struct pollfd fds;
	char byte;
	bool gone=false;
	if(pipe(hold)<0){check(false,"a pipe for the child's group");return;}
	if(!(child=fork())){
		close(hold[0]);
		if(setpgid(0,0)<0)_exit(1);
		if(!fork())for(;;)pause();
		if(write(hold[1],"x",1)!=1)_exit(2);
		close(hold[1]);
		for(;;)pause();
	}
	close(hold[1]);
	(void)setpgid(child,child);
	if(child>0&&read(hold[0],&byte,1)==1){
		ssh_stop_child(child,NULL);
		fds=(struct pollfd){.fd=hold[0],.events=POLLIN};
		gone=poll(&fds,1,3000)==1&&read(hold[0],&byte,1)==0;
	}
	check(gone,"ending the child ends what it started in its group too");
	if(child>0)kill(-child,SIGKILL);
	close(hold[0]);
}

/*
 * A child that waits to be put in its scope, as the child that reads the peer does,
 * and then starts a process that leaves the process group and the session. That
 * process says its pid and holds the write end of a pipe, which closes with it.
 */
static pid_t escape_child(int*hold,int*go){
	int up[2],start[2];
	pid_t child;
	if(pipe(up)<0)return -1;
	if(pipe(start)<0){close(up[0]);close(up[1]);return -1;}
	if(!(child=fork())){
		uint8_t byte;
		close(up[0]);close(start[1]);
		if(setpgid(0,0)<0||ssh_io(start[0],&byte,1,false))_exit(1);
		if(!fork()){
			pid_t self=getpid();
			if(setsid()<0||write(up[1],&self,sizeof(self))!=(ssize_t)sizeof(self))_exit(2);
			for(;;)pause();
		}
		close(up[1]);
		for(;;)pause();
	}
	close(up[1]);close(start[0]);
	if(child<0){close(up[0]);close(start[1]);return -1;}
	(void)setpgid(child,child);
	*hold=up[0];*go=start[1];
	return child;
}

/* Whether the process that holds the write end is gone: the pipe says end of file, within wait milliseconds. */
static bool hold_closed(int hold,int wait){
	struct pollfd fds={.fd=hold,.events=POLLIN};
	char byte;
	return poll(&fds,1,wait)==1&&read(hold,&byte,1)==0;
}

/* The pid the process that left the group says, once it has: 0 when it never did. */
static pid_t escaped_pid(int hold){
	struct pollfd fds={.fd=hold,.events=POLLIN};
	pid_t pid=0;
	if(poll(&fds,1,5000)!=1||read(hold,&pid,sizeof(pid))!=(ssize_t)sizeof(pid))return 0;
	return pid;
}

/*
 * What the service manager's scope adds to the process group of the child that
 * reads the peer: a process that left the group with setsid is still in the scope,
 * and ends with it. The same without a scope shows that the process does leave.
 */
void ssh_selftest_scope_checks(void){
	sshconfig cfg={0};
	sshgroup group={0},plain={0};
	int hold=-1,go=-1;
	pid_t child,escaped;
	char start='g';
	if(ssh_pre_account(&cfg)){check(false,"the sshd account that the child that reads the peer runs as");return;}
	if(ssh_group_create(&group,cfg.pre_uid)||!group.scoped){
		check(false,"a service manager makes a scope for the child that reads the peer");
		ssh_group_free(&group);
		return;
	}
	if((child=escape_child(&hold,&go))<0){check(false,"a child that starts a process outside its group");return;}
	check(!ssh_group_attach(&group,child),"the child is put in its scope before it starts anything");
	escaped=write(go,&start,1)==1?escaped_pid(hold):0;
	check(escaped>0&&getpgid(escaped)==escaped&&getpgid(escaped)!=child,
		"the process the child started has left the process group of the child");
	ssh_stop_child(child,&group);
	check(hold_closed(hold,3000),"a process that left the group of the child ends with its scope");
	if(escaped>0)kill(escaped,SIGKILL);
	close(hold);close(go);
	if((child=escape_child(&hold,&go))<0){check(false,"a child that starts a process outside its group");return;}
	plain.pgid=child;
	escaped=write(go,&start,1)==1?escaped_pid(hold):0;
	ssh_stop_child(child,&plain);
	check(escaped>0&&!hold_closed(hold,500),"without a scope, the process that left the group outlives the child");
	if(escaped>0)kill(escaped,SIGKILL);
	check(hold_closed(hold,3000),"and that process is the one that held the pipe");
	close(hold);close(go);
}

/* What the tests refuse to trust, and do not write through, below the directory they use. */
static void fixture_rules(void){
	static const char trap[]=FIXTURE"/trap",victim[]=FIXTURE"/victim",link[]=FIXTURE"/link",other[]=FIXTURE"/other-dir";
	char text[16]={0};
	struct stat st;
	ssize_t n=-1;
	int fd;
	if(!private_dir(FIXTURE)){check(false,"a directory of its own for the files of the tests");return;}
	check(private_dir(FIXTURE),"the directory of the tests is root's and may not be changed by anyone else");
	(void)unlink(trap);(void)unlink(link);(void)rmdir(other);
	write_file(victim,"keep",0600);
	if(symlink(victim,trap)<0){check(false,"a link planted where a test file is to be written");return;}
	write_file(trap,"new",0600);
	if((fd=open(victim,O_RDONLY|O_CLOEXEC))>=0){n=read(fd,text,sizeof(text)-1);close(fd);}
	check(n==4&&!memcmp(text,"keep",4),"a test file written where a link was planted is not written through the link");
	check(!lstat(trap,&st)&&S_ISREG(st.st_mode),"and takes the place of the link as a file of its own");
	if(symlink(FIXTURE,link)<0){check(false,"a link planted where the directory of the tests is to be");return;}
	check(!private_dir(link),"a link to a directory is not the directory of the tests");
	if(mkdir(other,0700)<0||chmod(other,0777)<0){check(false,"a directory that anyone may change");return;}
	check(!private_dir(other),"a directory that anyone may change is not the directory of the tests");
	if(chmod(other,0700)<0||chown(other,1000,1000)<0){check(false,"a directory of another user");return;}
	check(!private_dir(other),"a directory of another user is not the directory of the tests");
	(void)rmdir(other);(void)unlink(link);(void)unlink(trap);(void)unlink(victim);
}

void ssh_selftest_monitor(void){
	fixture_rules();
	confirm_negatives();
	monitor_rules();
	group_kill();
}

/* The status of this process, whole. */
static bool own_status(char*text,size_t size){
	size_t used=0;
	long n;
	int fd=open("/proc/self/status",O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	while(used<size-1&&(n=(long)read(fd,text+used,size-1-used))>0)used+=(size_t)n;
	close(fd);
	text[used]=0;
	return used>0;
}

/* The password path needs the secret store, in which the test that started it left the password of two accounts. */
static __attribute__((noinline)) void password_confirm(void){
	sshconfig cfg={.password=true,.root=1};
	static sshconn c;
	uint8_t session[32]={0};
	sshbuf r={0};
	c=(sshconn){.config=&cfg};
	password_request(&r,"tester",0,"ssh-test-password");
	check(confirm_request(&c,&r,session)==0&&c.user.uid==1001,"a password the store holds is confirmed");
	mutations(&c,&r,session,"a password request outside its password",4+strlen("ssh-test-password"));
	ssh_free(&r);
	password_request(&r,"tester",0,"wrong-password");
	check(confirm_request(&c,&r,session)!=0,"a wrong password is refused");
	ssh_free(&r);
	password_request(&r,"tester",1,"ssh-test-password");
	check(confirm_request(&c,&r,session)!=0,"the right password with the change flag is no login");
	ssh_free(&r);
	password_request(&r,"root",0,"ssh-test-password");
	check(confirm_request(&c,&r,session)!=0,"the root password is refused unless root logins by password are allowed");
	ssh_free(&r);
	cfg.password=false;
	password_request(&r,"tester",0,"ssh-test-password");
	check(confirm_request(&c,&r,session)!=0,"no password is taken while passwords are off");
	ssh_free(&r);
	free(c.user.groups);
	c.user.groups=NULL;
}

/* A self test is root's: asked of the account that reads the peer, it says so and ends before it writes a file. */
static void selftest_refused(const sshconfig*cfg,const char*name){
	char text[160],line[160],*argv[]={"sshd",(char*)name,NULL};
	int fds[2],status=-1;
	size_t used=0;
	pid_t pid;
	snprintf(line,sizeof(line),"%s is refused to the account that reads the peer, before any file is written",name);
	if(pipe(fds)<0){check(false,line);return;}
	if(!(pid=fork())){
		close(fds[0]);
		if(dup2(fds[1],1)<0||dup2(fds[1],2)<0||ssh_unprivileged(cfg))_exit(10);
		execv("/bin/sshd",argv);
		_exit(11);
	}
	close(fds[1]);
	for(long n;pid>0&&used<sizeof(text)-1&&(n=read(fds[0],text+used,sizeof(text)-1-used))>0;)used+=(size_t)n;
	close(fds[0]);
	text[used]=0;
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==1&&
		strstr(text,"root privileges are required"),line);
}

/*
 * What the child that reads the peer is left with, as that child is made: the
 * keys it was handed are gone, it is no root and has none of its privilege, and
 * what only root may write or ask of confd it cannot. The same attempts by root
 * are made first, so a refusal is the child's and not the file's or the store's.
 */
void ssh_selftest_child_context(void){
	sshconfig cfg={0};
	sshkeys keys={0};
	static sshconn c;
	static const uint8_t zero[sizeof(sshkeys)];
	conf_secret_buffer out={0};
	static const char*const files[]={FIXTURE"/root/.ssh/authorized_keys","/.ssh/authorized_keys"};
	int bus=ipcbus_create(),status=-1;
	bool stored=false,writable=false;
	pid_t pid;
	pair a;
	if(ssh_pre_account(&cfg)){check(false,"the sshd account that the child that reads the peer runs as");return;}
	c=(sshconn){.config=&cfg,.keys=&keys};
	make_pair(&a,1);
	if(!private_dir(FIXTURE)){check(false,"a directory of its own for the files of the tests");return;}
	account_home("root",&a);
	mbedtls_rsa_init(&keys.rsa);
	memset(keys.ed,0x5a,sizeof(keys.ed));memset(keys.pub,0xa5,sizeof(keys.pub));
	if(bus>=0)stored=conf_secret_set(bus,"/test/sshd-child",CONF_SECRET_OPAQUE,"secret",6)>=0;
	if(stored)stored=conf_secret_get(bus,"/test/sshd-child",&out)>=0&&out.size==6;
	conf_secret_free(&out);
	check(stored,"root stores and reads a secret that only root made, to compare the child's refusals with");
	{
		int fd=open(files[0],O_WRONLY|O_APPEND|O_CLOEXEC);
		writable=fd>=0;
		if(fd>=0)close(fd);
	}
	check(writable,"root can write the authorized_keys that the child is tested against");
	if(!(pid=fork())){
		char text[2048];
		int cbus;
		if(ssh_child_setup(&c))_exit(10);
		if(c.keys||!c.remote||memcmp(&keys,zero,sizeof(keys)))_exit(11);
		if(getuid()!=cfg.pre_uid||geteuid()!=cfg.pre_uid||getgid()!=cfg.pre_gid||getegid()!=cfg.pre_gid)_exit(12);
		if(setresuid(0,0,0)==0)_exit(13);
		for(unsigned i=0;i<2;i++){
			int fd=open(files[i],O_WRONLY|O_APPEND|O_NOFOLLOW|O_CLOEXEC);
			if(fd>=0)_exit(14);
		}
		if((cbus=ipcbus_create())<0)_exit(15);
		if(conf_secret_get(cbus,"/test/sshd-child",&out)>=0)_exit(16);
		if(conf_secret_set(cbus,"/test/sshd-child-write",CONF_SECRET_OPAQUE,"x",1)>=0)_exit(17);
		if(!own_status(text,sizeof(text)))_exit(18);
		if(!strstr(text,"\nCapEff:\t0000000000000000\n")||!strstr(text,"\nCapPrm:\t0000000000000000\n")||
			!strstr(text,"\nCapBnd:\t0000000000000000\n")||!strstr(text,"\nNoNewPrivs:\t1\n")||
			!strstr(text,"\nGroups:\t \n")||!strstr(text,"\nAuxRole:\tnone\n"))_exit(19);
		_exit(0);
	}
	if(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status))
		printf("sshd selftest: the child context failed at step %d\n",WEXITSTATUS(status));
	check(pid>0&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"the child that reads the peer is the sshd account with no key, group, capability or privilege, "
		"and cannot write root's authorized_keys or reach confd's secrets");
	selftest_refused(&cfg,"--selftest");
	selftest_refused(&cfg,"--selftest-child");
	if(stored)(void)conf_secret_delete(bus,"/test/sshd-child");
	if(bus>=0)ipcbus_destroy(bus);
	explicit_bzero(&keys,sizeof(keys));
	password_confirm();
}
