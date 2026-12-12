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
#include<sys/time.h>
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

/* A home with a .ssh that only root may change, and the key blob of the type as the one key it admits. */
static void account_key(const char*name,const char*type,const sshbuf*key){
	char path[160],encoded[512],line[640];
	size_t n=0;
	snprintf(path,sizeof(path),FIXTURE"/%s",name);
	(void)mkdir(path,0700);
	snprintf(path,sizeof(path),FIXTURE"/%s/.ssh",name);
	(void)mkdir(path,0700);
	if(mbedtls_base64_encode((unsigned char*)encoded,sizeof(encoded),&n,key->d,key->len))n=0;
	snprintf(line,sizeof(line),"%s %.*s selftest\n",type,(int)n,encoded);
	snprintf(path,sizeof(path),FIXTURE"/%s/.ssh/authorized_keys",name);
	write_file(path,line,0600);
}

/* A home that admits p as its one key. */
static void account_home(const char*name,const pair*p){
	sshbuf key={0};
	blob(&key,p);
	account_key(name,"ssh-ed25519",&key);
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

/* The blob of an RSA public key, as an authorized_keys line and a request carry it. */
static void rsa_blob(sshbuf*b,mbedtls_rsa_context*rsa){
	mbedtls_mpi n,e;
	mbedtls_mpi_init(&n);mbedtls_mpi_init(&e);
	if(!mbedtls_rsa_export(rsa,&n,NULL,NULL,NULL,&e)){ssh_text(b,"ssh-rsa");ssh_mpint(b,&e);ssh_mpint(b,&n);}
	mbedtls_mpi_free(&n);mbedtls_mpi_free(&e);
}

/* A USERAUTH_REQUEST of a key query that is signed with an RSA key, with the hash that the algorithm's name says. */
static void rsa_request(sshbuf*out,const char*name,mbedtls_rsa_context*rsa,const char*algorithm,const uint8_t session[32]){
	sshbuf key={0},data={0},sig={0};
	uint8_t digest[64],signature[512];
	bool wide=!strcmp(algorithm,"rsa-sha2-512");
	ssh_u8(out,50);ssh_text(out,name);ssh_text(out,"ssh-connection");ssh_text(out,"publickey");
	ssh_u8(out,1);ssh_text(out,algorithm);
	rsa_blob(&key,rsa);ssh_string(out,key.d,key.len);
	ssh_string(&data,session,32);ssh_put(&data,out->d,out->len);
	if(!ssh_hash(data.d,data.len,digest,wide)&&
		!mbedtls_rsa_pkcs1_sign(rsa,ssh_random,NULL,wide?MBEDTLS_MD_SHA512:MBEDTLS_MD_SHA256,wide?64:32,digest,signature)){
		ssh_text(&sig,algorithm);ssh_string(&sig,signature,mbedtls_rsa_get_len(rsa));
		ssh_string(out,sig.d,sig.len);
	}
	ssh_free(&key);ssh_free(&data);ssh_free(&sig);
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

/*
 * The same requests with the signature of an RSA key, in both hashes a client may
 * sign with: confirmed for the account that admits the key, and refused cut, changed
 * and lengthened as the Ed25519 ones are, whose parser is not the RSA signature's.
 */
static __attribute__((noinline)) void rsa_confirm(sshconn*c,const uint8_t session[32],const uint8_t other[32]){
	static const char*const algorithms[]={"rsa-sha2-256","rsa-sha2-512"};
	static mbedtls_rsa_context rsa;
	char what[96];
	sshbuf key={0},r;
	mbedtls_rsa_init(&rsa);
	if(mbedtls_rsa_gen_key(&rsa,ssh_random,NULL,2048,65537)){check(false,"an RSA key to sign requests with");return;}
	rsa_blob(&key,&rsa);
	account_key("rsa","ssh-rsa",&key);
	for(unsigned i=0;i<2;i++){
		r=(sshbuf){0};rsa_request(&r,"rsa",&rsa,algorithms[i],session);
		snprintf(what,sizeof(what),"a request signed with %s for this session",algorithms[i]);
		check(confirm_request(c,&r,session)==0&&c->user.uid==1003,"a request signed with RSA by a key of the account is confirmed");
		check(confirm_request(c,&r,other)!=0,"the same RSA request is refused for another session id");
		mutations(c,&r,session,what,0);
		ssh_free(&r);
	}
	r=(sshbuf){0};rsa_request(&r,"tester",&rsa,algorithms[0],session);
	check(confirm_request(c,&r,session)!=0,"an RSA key that is not in the account's authorized_keys is refused");
	ssh_free(&r);
	ssh_free(&key);
	mbedtls_rsa_free(&rsa);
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
		"other::1002:1002:Other:"FIXTURE"/other:/bin/sh\n"
		"rsa::1003:1003:Rsa:"FIXTURE"/rsa:/bin/sh\n",0644);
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
	rsa_confirm(c,session,other);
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

/* What the peer said in a key exchange, as the child that read it would tell the worker. */
typedef struct sample{
	uint8_t remote[40],local[40];
	sshexchange x;
}sample;

static void make_sample(sample*s,uint8_t fill){
	memset(s->remote,fill,sizeof(s->remote));memset(s->local,fill+1,sizeof(s->local));
	s->x=(sshexchange){.client=ssh_view("SSH-2.0-sample",14),.remote=ssh_view(s->remote,sizeof(s->remote)),
		.local=ssh_view(s->local,sizeof(s->local))};
	memset(s->x.peer,fill+3,sizeof(s->x.peer));
}

/*
 * The worker's random for the exchanges of a test: a stream a test starts again from
 * a seed, so that the key pair the worker draws is one the test can draw too, and
 * predict what the worker answers. Another seed is another connection.
 */
static uint8_t stream_seed;
static unsigned stream_block;

static void stream_start(uint8_t seed){
	stream_seed=seed;stream_block=0;
}

static int stream(void*unused,unsigned char*out,size_t size){
	(void)unused;
	while(size){
		uint8_t input[5],block[32];
		size_t n=size<sizeof(block)?size:sizeof(block);
		input[0]=stream_seed;ssh_store32(input+1,stream_block++);
		if(ssh_hash(input,sizeof(input),block,false))return -1;
		memcpy(out,block,n);out+=n;size-=n;
	}
	return 0;
}

static sshkeys host_keys;
static sshhost shown;

/* What the worker answers the exchange of s with the stream that starts at seed, and the second exchange of the connection when asked. */
static bool predict(const sample*s,const sample*second,uint8_t seed,sshreply*reply,sshreply*again){
	stream_start(seed);
	if(ssh_kex_server(&host_keys,&shown,0,&s->x,NULL,1,2,stream,reply))return false;
	return !second||!ssh_kex_server(&host_keys,&shown,0,&second->x,reply->hash,1,2,stream,again);
}

/* The hash of the exchange as the version before the worker drew its own value made it, from a server value and secret the child chose. */
static void chosen_hash(const sample*s,const uint8_t server[32],const uint8_t secret[37],const char*host,uint8_t hash[32]){
	sshexchange x=s->x;
	memcpy(x.server,server,32);x.secret=ssh_view(secret,37);
	if(ssh_exchange_hash(&x,(const uint8_t*)host,strlen(host),hash))memset(hash,0,32);
}

static void send_blob(int fd,const void*data,size_t size){
	uint32_t length=(uint32_t)size;
	(void)!ssh_io(fd,&length,sizeof(length),true);(void)!ssh_io(fd,(void*)data,size,true);
}

static void send_kex(int fd,unsigned alg,unsigned in_kind,unsigned out_kind,const sshexchange*x){
	uint8_t head[4]={MONITOR_KEX,(uint8_t)alg,(uint8_t)in_kind,(uint8_t)out_kind};
	(void)!ssh_io(fd,head,sizeof(head),true);
	send_blob(fd,x->client.d,x->client.len);send_blob(fd,x->remote.d,x->remote.len);
	send_blob(fd,x->local.d,x->local.len);
	(void)!ssh_io(fd,(void*)x->peer,sizeof(x->peer),true);
}

/* The message of the version before: the child also sent a public value of the server's and the shared secret. */
static void send_old(int fd,const sshexchange*x,const uint8_t server[32],const uint8_t secret[37]){
	send_kex(fd,0,1,2,x);
	(void)!ssh_io(fd,(void*)server,32,true);send_blob(fd,secret,37);
}

/* The message of the version before that: the child said the hash itself. */
static void send_hash(int fd,const uint8_t*hash,size_t size){
	uint8_t op=MONITOR_KEX;
	(void)!ssh_io(fd,&op,1,true);(void)!ssh_io(fd,(void*)hash,size,true);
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
	enum{KEX,CONFIRM,DONE,OLD,HASH}kind;
	unsigned alg,in_kind,out_kind,rewind;
	const sshexchange*exchange;
	const uint8_t*hash,*secret;
	const sshbuf*request;
	size_t size;
	bool established;
}step;

static step kex_step(unsigned alg,unsigned in_kind,unsigned out_kind,const sshexchange*x){
	return (step){.kind=KEX,.alg=alg,.in_kind=in_kind,.out_kind=out_kind,.exchange=x};
}

/* An exchange in the message of the version before, with a public value and a secret of the child's own. */
static step old_step(const sshexchange*x,const uint8_t server[32],const uint8_t secret[37]){
	return (step){.kind=OLD,.exchange=x,.hash=server,.secret=secret};
}

/* The first bytes of a message to the worker: the opening byte of an exchange and then size bytes of a hash. */
static step hash_step(const uint8_t*hash,size_t size){
	return (step){.kind=HASH,.hash=hash,.size=size};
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
		if(s->kind==KEX)send_kex(fd,s->alg,s->in_kind,s->out_kind,s->exchange);
		else if(s->kind==OLD)send_old(fd,s->exchange,s->hash,s->secret);
		else if(s->kind==HASH)send_hash(fd,s->hash,s->size);
		else if(s->kind==CONFIRM)send_confirm(fd,s->hash,s->request);
		else send_done(fd,(uint8_t)s->in_kind,(uint8_t)s->out_kind,s->established,s->rewind);
	}
}

/* The seed of the worker's random for the next session, and what the worker wrote to the child in it. */
static uint8_t session_seed=1;
static uint8_t answer[2048];
static size_t answered;

/* The messages of a child, queued ahead; the worker answers them as it would the socket. */
static int session(sshconn*c,const step*steps,size_t count){
	int fds[2];
	int r=-1;
	ssize_t n;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,fds)<0)return -2;
	send_steps(fds[1],steps,count);
	reserved=0;
	stream_start(session_seed);
	r=ssh_monitor(c,fds[0],ssh_now()+5000);
	n=recv(fds[1],answer,sizeof(answer),MSG_DONTWAIT);
	answered=n>0?(size_t)n:0;
	close(fds[0]);
	close(fds[1]);
	return r;
}

/*
 * The index-th answer to an exchange in what the worker wrote, or NULL: a status,
 * the public value, the hash, the two ciphers and the signature, each answer as long
 * as the signature in it says.
 */
static const uint8_t*answer_at(unsigned index){
	size_t at=0,body=4+32+32+2*sizeof(sshcipher);
	for(unsigned i=0;;i++){
		uint32_t length;
		if(at+body+4>answered)return NULL;
		memcpy(&length,answer+at+body,sizeof(length));
		if(at+body+4+length>answered)return NULL;
		if(i==index)return answer+at;
		at+=body+4+length;
	}
}

static const uint8_t*answer_server(unsigned index){
	const uint8_t*p=answer_at(index);
	return p?p+4:NULL;
}

static const uint8_t*answer_hash(unsigned index){
	const uint8_t*p=answer_at(index);
	return p?p+36:NULL;
}

/* The cipher of the answer, in is 0 for the one the child reads with and 1 for the one it writes with. */
static bool answer_cipher(unsigned index,unsigned out,sshcipher*cipher){
	const uint8_t*p=answer_at(index);
	if(!p)return false;
	memcpy(cipher,p+68+out*sizeof(*cipher),sizeof(*cipher));
	return true;
}

/*
 * What a child that stops writing does to a worker of its own, in milliseconds:
 * limit is the time the worker has, wait how long the test waits for the worker
 * to end, receive the timeout of the worker's socket as sshd sets it, drip a
 * byte sent this often, term when the worker is told to end.
 */
typedef struct stall{
	int64_t limit;
	int wait,receive,drip,term;
}stall;

/*
 * A worker of its own is handed the steps and then the bytes of tail, and
 * nothing more than the stall says: how it ended (0 took the login, 1 refused
 * it), -2 when it still waited for the child after the test's wait, and so was
 * ended by the test.
 */
static int stalled_session(sshconn*c,const step*steps,size_t count,const void*tail,size_t size,const stall*s){
	int fds[2],done[2],status=0,r=-3;
	void(*pipe_signal)(int)=signal(SIGPIPE,SIG_IGN);
	pid_t pid;
	if(socketpair(AF_UNIX,SOCK_STREAM,0,fds)<0)return -3;
	if(pipe(done)<0){close(fds[0]);close(fds[1]);return -3;}
	stream_start(session_seed);
	if(!(pid=fork())){
		struct timeval timeout={.tv_sec=s->receive/1000,.tv_usec=s->receive%1000*1000};
		close(fds[1]);close(done[0]);
		if(s->term&&signal(SIGTERM,ssh_signal_stop)==SIG_ERR)_exit(2);
		if(s->receive&&setsockopt(fds[0],SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))<0)_exit(2);
		_exit(ssh_monitor(c,fds[0],ssh_now()+s->limit)?1:0);
	}
	close(fds[0]);close(done[1]);
	if(pid>0){
		struct pollfd p={.fd=done[0],.events=POLLIN};
		int64_t started=ssh_now(),until=started+s->wait;
		bool ended=false,terminated=false;
		uint8_t zero=0;
		send_steps(fds[1],steps,count);
		if(size)(void)!ssh_io(fds[1],(void*)tail,size,true);
		while(!ended&&ssh_now()<until){
			int64_t nap=until-ssh_now();
			if(s->drip&&nap>s->drip)nap=s->drip;
			if(s->term&&!terminated&&started+s->term-ssh_now()<nap)nap=started+s->term-ssh_now();
			if(poll(&p,1,nap>0?(int)nap:0)==1){ended=true;break;}
			if(s->term&&!terminated&&ssh_now()>=started+s->term){kill(pid,SIGTERM);terminated=true;}
			if(s->drip)(void)!ssh_io(fds[1],&zero,1,true);
		}
		if(!ended)kill(pid,SIGKILL);
		r=waitpid(pid,&status,0)==pid?(ended?(WIFEXITED(status)?WEXITSTATUS(status):-4):-2):-3;
	}
	close(fds[1]);close(done[0]);
	signal(SIGPIPE,pipe_signal);
	return r;
}

/* A request for an exchange that the worker ends at, without a word to the child: nothing is answered, nothing is taken. */
static bool kex_refused(sshconn*c,const step*steps,size_t count){
	bool refused=session(c,steps,count)!=0&&answered==0&&!c->authenticated;
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	return refused;
}

/* The refusals of an exchange asked for with what the peer cannot have said. */
static void kex_fields(sshconn*c,const sample*s){
	static uint8_t big[SSH_MONITOR_KEXINIT+1];
	sshexchange x=s->x;
	step bad;
	memset(big,0x55,sizeof(big));
	x.client=ssh_view(big,SSH_MONITOR_CLIENT+1);
	bad=kex_step(0,1,2,&x);
	check(kex_refused(c,&bad,1),"a client version longer than any is refused");
	x=s->x;x.client=ssh_view("SSH-1.99-old",12);
	check(kex_refused(c,&bad,1),"a client version that is not SSH-2.0 is refused");
	x=s->x;x.remote=ssh_view(big,SSH_MONITOR_KEXINIT+1);
	check(kex_refused(c,&bad,1),"a key exchange of the peer above the limit is refused");
	x=s->x;x.local=ssh_view(big,SSH_MONITOR_KEXINIT+1);
	check(kex_refused(c,&bad,1),"a key exchange of the server above the limit is refused");
	x=s->x;memset(x.peer,0,sizeof(x.peer));
	check(kex_refused(c,&bad,1),"a public value of the peer that gives a zero shared secret is refused");
	x=s->x;
	bad=kex_step(0,0,2,&x);
	check(kex_refused(c,&bad,1),"an exchange asked for with the cipher kind 0 is refused");
	bad=kex_step(0,1,3,&x);
	check(kex_refused(c,&bad,1),"an exchange asked for with an unknown cipher kind is refused");
	bad=kex_step(3,1,2,&x);
	check(kex_refused(c,&bad,1),"an exchange asked for with an unknown host key algorithm is refused");
	bad=kex_step(1,1,2,&x);
	check(kex_refused(c,&bad,1),"an exchange asked for with a host key the worker shows none of is refused");
}

/* The worker reads no more of one request than any request can be: it parses it with the grant. */
static void request_limits(sshconn*c,const sample*s,const uint8_t*hash){
	step steps[1]={kex_step(0,1,2,&s->x)};
	uint8_t tail[1+32+4]={MONITOR_CONFIRM};
	uint32_t size=SSH_MONITOR_REQUEST+1;
	memcpy(tail+1,hash,32);memcpy(tail+33,&size,sizeof(size));
	check(stalled_session(c,steps,1,tail,sizeof(tail),&(stall){.limit=30000,.wait=3000})==1,
		"a request above the limit is refused when its size is read, before any of its bytes");
	size=SSH_MONITOR_REQUEST;memcpy(tail+33,&size,sizeof(size));
	check(stalled_session(c,steps,1,tail,sizeof(tail),&(stall){.limit=30000,.wait=1500})==-2,
		"a request at the limit is waited for");
}

/*
 * A child that holds the worker for as long as it is let: a byte at a time, each
 * well inside the socket's own timeout, or nothing while the worker is told to end.
 */
static void slow_child(sshconn*c,const sample*s,const uint8_t*hash){
	step steps[1]={kex_step(0,1,2,&s->x)};
	uint8_t tail[1+32+4]={MONITOR_CONFIRM};
	uint32_t size=SSH_MONITOR_REQUEST;
	memcpy(tail+1,hash,32);memcpy(tail+33,&size,sizeof(size));
	check(stalled_session(c,steps,1,tail,sizeof(tail),&(stall){.limit=1000,.wait=3500,.receive=500,.drip=100})==1,
		"a child that sends a request one byte at a time cannot hold the worker past its time");
	check(stalled_session(c,steps,1,tail,sizeof(tail),&(stall){.limit=30000,.wait=2500,.receive=20000,.term=300})==1,
		"a worker that is told to end stops waiting for the child in the middle of a request");
}

/*
 * What the worker takes from the child: the exchange it made itself, with a public
 * value of its own, the session id that is its hash, a cipher the child named, one
 * login. Every exchange of the tests runs with the worker's random a test can draw
 * too, so that what the worker answers is known beforehand.
 */
static void monitor_rules(void){
	pair a;
	static sample mine,again;
	static sshreply expect,second,fresh;
	sshcipher cipher;
	uint8_t seed[32],hash[32],wrong[32],recorded[32],server[32],secret[37],chosen[32];
	sshconfig cfg={.password=true,.root=1};
	sshconn*c=calloc(1,sizeof(*c));
	sshbuf good={0},for_wrong={0},replay={0},control={0},for_again={0},for_chosen={0},for_other={0},for_fresh={0};
	step steps[5];
	make_pair(&a,1);
	memset(seed,3,sizeof(seed));mbedtls_rsa_init(&host_keys.rsa);
	crypto_ed25519_key_pair(host_keys.ed,host_keys.pub,seed);
	make_sample(&mine,0x30);make_sample(&again,0x50);
	memcpy(shown.blob[0],own_host,sizeof(own_host)-1);shown.length[0]=sizeof(own_host)-1;
	if(!predict(&mine,&again,1,&expect,&second)){check(false,"the exchanges that the worker is expected to make");return;}
	memcpy(hash,expect.hash,32);
	memset(wrong,0x24,sizeof(wrong));
	if(!c){check(false,"a connection to monitor");return;}
	c->config=&cfg;c->keys=&host_keys;c->host=&shown;
	ssh_reserve_hook=count_reserve;ssh_kex_random=stream;
	request(&good,"tester","publickey",1,&a,hash);
	request(&for_wrong,"tester","publickey",1,&a,wrong);
	request(&for_again,"tester","publickey",1,&a,second.hash);

	steps[0]=kex_step(0,1,2,&mine.x);
	steps[1]=confirm_step(hash,&good);
	steps[2]=done_step(1,2,true);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated&&c->in.kind==1&&c->out.kind==2,
		"an exchange the worker made, its confirmed login and the ciphers named for it are taken");
	free(c->user.groups);c->user.groups=NULL;explicit_bzero(&c->in,sizeof(c->in));
	c->authenticated=false;
	check(answer_hash(0)&&!memcmp(answer_hash(0),hash,32)&&answer_server(0)&&!memcmp(answer_server(0),expect.server,32),
		"the child is told the hash and the public value that the worker made, which a test draws the same from the random");
	check(answer_cipher(0,0,&cipher)&&cipher.kind==1&&!memcmp(cipher.key,expect.in.key,sizeof(cipher.key))&&
		!memcmp(cipher.iv,expect.in.iv,sizeof(cipher.iv))&&!cipher.seq&&
		answer_cipher(0,1,&cipher)&&cipher.kind==2&&!memcmp(cipher.key,expect.out.key,sizeof(cipher.key)),
		"and the keys of the transport, which the worker derived from a secret that the child never has");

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
	kex_fields(c,&mine);

	steps[0]=kex_step(0,1,2,&mine.x);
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
	steps[2]=kex_step(0,1,2,&mine.x);
	check(session(c,steps,3)!=0,"an exchange asked for after the confirm is refused");
	/* A client may ask for the key exchange again before it proves its account: the first hash stays the session id. */
	steps[0]=kex_step(0,1,2,&mine.x);
	steps[1]=kex_step(0,1,2,&again.x);
	steps[2]=confirm_step(hash,&good);
	steps[3]=done_step(1,2,true);
	check(session(c,steps,4)==0&&reserved==1&&c->authenticated,
		"a second key exchange before the login is signed, and the first hash is still the session id");
	free(c->user.groups);c->user.groups=NULL;explicit_bzero(&c->in,sizeof(c->in));c->authenticated=false;
	check(answer_hash(1)&&!memcmp(answer_hash(1),second.hash,32)&&memcmp(answer_hash(1),hash,32)&&
		answer_server(1)&&memcmp(answer_server(1),answer_server(0),32),
		"the second exchange has a hash and a public value of its own, drawn again by the worker");
	check(answer_cipher(1,0,&cipher)&&!memcmp(cipher.key,second.in.key,sizeof(cipher.key))&&
		!memcmp(cipher.iv,second.in.iv,sizeof(cipher.iv)),
		"and its keys are made with the session id of the first exchange");
	steps[2]=confirm_step(second.hash,&for_again);
	check(session(c,steps,4)!=0&&reserved==0&&!c->authenticated,
		"the hash of the second key exchange is no session id, though its request is signed for it");
	steps[2]=kex_step(0,1,2,&again.x);
	steps[3]=confirm_step(hash,&good);
	steps[4]=done_step(1,2,true);
	check(session(c,steps,5)!=0&&reserved==0&&!c->authenticated&&answer_at(1)&&!answer_at(2),
		"a third exchange asked for is refused, and not answered");
	/* A client that asks for the key exchange after its service request leaves the counters at one of each. */
	steps[0]=kex_step(0,1,2,&mine.x);
	steps[1]=confirm_step(hash,&good);
	steps[2]=rewound_step(REWIND_ONE);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated,
		"a state that took the request and sent the answer under the keys of a late exchange, one packet each, is taken");
	free(c->user.groups);c->user.groups=NULL;explicit_bzero(&c->in,sizeof(c->in));c->authenticated=false;

	/*
	 * The message of the version before: the child chose the public value of the
	 * server and the shared secret, and so the hash, itself. What it sends of the
	 * two is left aside, and the worker answers with what it made: another hash than
	 * the one a request was signed for, and no login for the one the child computed.
	 */
	memset(server,0x77,sizeof(server));ssh_store32(secret,33);memset(secret+4,0x78,33);secret[4]&=127;
	chosen_hash(&mine,server,secret,own_host,chosen);
	request(&for_chosen,"root","publickey",1,&a,chosen);
	steps[0]=old_step(&mine.x,server,secret);
	steps[1]=confirm_step(chosen,&for_chosen);
	steps[2]=done_step(1,2,true);
	check(session(c,steps,3)!=0&&reserved==0&&!c->authenticated,
		"a hash the child made of a public value and a secret of its own chosing is no session id");
	check(answer_hash(0)&&!memcmp(answer_hash(0),hash,32)&&memcmp(answer_hash(0),chosen,32)&&
		answer_server(0)&&memcmp(answer_server(0),server,32),
		"and the worker answers with its own value and hash, whatever the child sent of the two");
	steps[0]=hash_step(hash,32);
	check(kex_refused(c,steps,1),"a hash the child says itself, as the message of the version before that was, is refused");
	memset(chosen,0,sizeof(chosen));chosen[1]=1;chosen[2]=2;
	steps[0]=hash_step(chosen,32);
	check(kex_refused(c,steps,1),"a hash that opens like an exchange is refused all the same");

	/*
	 * A peer signed a root login for the session id of another server, whose
	 * host key it was shown: that id is no hash of this worker's, whatever the
	 * child says the exchange was made of, and the signed request is refused.
	 */
	chosen_hash(&mine,server,secret,other_host,recorded);
	request(&replay,"root","publickey",1,&a,recorded);
	request(&control,"root","publickey",1,&a,hash);
	steps[0]=kex_step(0,1,2,&mine.x);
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

	/*
	 * A whole login recorded off the wire, and sent again to the same host by a child
	 * that says the same exchange: the client's version, the lists and its public
	 * value, and the root request signed for the first hash. A hash that no one chose
	 * is the worker's own public value in it, drawn again for the new connection.
	 */
	request(&for_other,"root","publickey",1,&a,hash);
	steps[0]=kex_step(0,1,2,&mine.x);
	steps[1]=confirm_step(hash,&for_other);
	steps[2]=done_step(1,2,true);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated&&c->user.uid==0,
		"a root login on a connection of the worker is taken the first time");
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	session_seed=2;
	check(predict(&mine,NULL,2,&fresh,NULL)&&memcmp(fresh.hash,hash,32)&&memcmp(fresh.server,expect.server,32),
		"the worker's answer to the same fields on another connection has another public value and hash");
	check(session(c,steps,3)!=0&&reserved==0&&!c->authenticated,
		"the same root login sent again on the next connection to the host, recorded whole, is refused");
	check(answer_hash(0)&&!memcmp(answer_hash(0),fresh.hash,32)&&memcmp(answer_hash(0),hash,32),
		"the hash the worker made for it is the new one, and so the recorded signature is over another session");
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	steps[1]=confirm_step(fresh.hash,&for_other);
	check(session(c,steps,3)!=0&&reserved==0&&!c->authenticated,
		"the recorded request is refused for the new hash too, the signature in it is over the old one");
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	request(&for_fresh,"root","publickey",1,&a,fresh.hash);
	steps[1]=confirm_step(fresh.hash,&for_fresh);
	check(session(c,steps,3)==0&&reserved==1&&c->authenticated&&c->user.uid==0,
		"a root request signed for the new hash is taken: the refusals are the old signature's");
	free(c->user.groups);c->user.groups=NULL;c->authenticated=false;
	session_seed=1;
	request_limits(c,&mine,hash);
	slow_child(c,&mine,hash);

	ssh_reserve_hook=NULL;ssh_kex_random=NULL;
	ssh_free(&good);ssh_free(&for_wrong);ssh_free(&replay);ssh_free(&control);ssh_free(&for_again);
	ssh_free(&for_chosen);ssh_free(&for_other);ssh_free(&for_fresh);
	ssh_free(&expect.sign);ssh_free(&second.sign);ssh_free(&fresh.sign);
	free(c->user.groups);
	explicit_bzero(&host_keys,sizeof(host_keys));explicit_bzero(c,sizeof(*c));free(c);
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
 * A child that waits to be put in its scope and then forks without end: four
 * chains, each link forking the next and ending, each in a session of its own and
 * holding the write end of a pipe, which closes with the last of them. A link is
 * the last when its time is up, so that a test that fails leaves no storm behind.
 * Idle processes come before the chains, so that the kill has them to go round
 * first and the chains keep forking all the while it does. The first chain says it
 * has started with a byte.
 */
static pid_t storm_child(int*hold,int*go,int64_t life){
	int up[2],start[2];
	pid_t child;
	if(pipe(up)<0)return -1;
	if(pipe(start)<0){close(up[0]);close(up[1]);return -1;}
	if(!(child=fork())){
		uint8_t byte;
		int64_t until=ssh_now()+life;
		bool first=true;
		close(up[0]);close(start[1]);
		if(setpgid(0,0)<0||ssh_io(start[0],&byte,1,false))_exit(1);
		for(unsigned idle=0;idle<512;idle++)if(!fork()){
			while(ssh_now()<until)(void)usleep(100000);
			_exit(0);
		}
		for(unsigned chain=1;chain<4;chain++)if(!fork()){first=false;break;}
		if(first&&write(up[1],"x",1)!=1)_exit(2);
		for(;;){
			pid_t next;
			if(ssh_now()>=until)_exit(0);
			if(!(next=fork())){(void)setsid();continue;}
			if(next>0)_exit(0);
		}
	}
	close(up[1]);close(start[0]);
	if(child<0){close(up[0]);close(start[1]);return -1;}
	(void)setpgid(child,child);
	*hold=up[0];*go=start[1];
	return child;
}

/*
 * The kill of a scope is guarded: a process forked while it goes round, or after,
 * ends with it. Whether one in flight is missed by a kill that is not guarded
 * depends on the timing, so the storm is put in a scope and killed several times.
 */
static void storm_rounds(const sshconfig*cfg){
	bool ready=true,ended=true;
	for(unsigned round=0;round<6;round++){
		sshgroup group={0};
		char start='g',byte;
		int hold=-1,go=-1;
		pid_t child;
		if(ssh_group_create(&group,cfg->pre_uid)||!group.scoped||(child=storm_child(&hold,&go,12000))<0){
			ssh_group_free(&group);
			ready=false;
			break;
		}
		if(ssh_group_attach(&group,child)||write(go,&start,1)!=1||read(hold,&byte,1)!=1)ready=false;
		ssh_stop_child(child,&group);
		if(!hold_closed(hold,3000))ended=false;
		close(hold);close(go);
	}
	check(ready,"a child that forks without end is put in a scope, and is forking");
	check(ended,"what a child forks without end, the forks in flight when the scope is killed too, ends with its scope");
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
	storm_rounds(&cfg);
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
	selftest_refused(&cfg,"--test");
	selftest_refused(&cfg,"--selftest-child");
	selftest_refused(&cfg,"--selftest-scope");
	if(stored)(void)conf_secret_delete(bus,"/test/sshd-child");
	if(bus>=0)ipcbus_destroy(bus);
	explicit_bzero(&keys,sizeof(keys));
	password_confirm();
}
