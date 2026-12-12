/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../sshd.h"
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<monocypher-ed25519.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<sys/socket.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned checks,failures;
#define TEST_SESSIONS "/system/esysmgr/sessions"

/* Answers like a service manager that cannot make the scope. */
static int32_t refuse_scope(int bus,ipcbus_call*call,const ipcbus_message*message,void*data){
	(void)bus,(void)message,(void)data;
	return ipcbus_reply_error(call,-ENOENT,"NoSuchScope","no free session scope");
}

static void check(bool ok,const char*name){
	checks++;
	printf("sshd selftest: %s: %s\n",ok?"ok":"FAIL",name);
	if(!ok)failures++;
}

void ssh_selftest_check(bool ok,const char*name){
	check(ok,name);
}

static void fail_closed(void){
	sshgroup group={0};
	char ready=0;
	int fds[2],r=-1,error=EIO;
	pid_t pid;
	if(pipe2(fds,O_CLOEXEC)<0){
		check(false,"a service manager to refuse a scope");
		return;
	}
	if((pid=fork())<0){
		close(fds[0]),close(fds[1]);
		check(false,"a service manager to refuse a scope");
		return;
	}
	if(!pid){
		int bus;
		int method;
		close(fds[0]);
		bus = ipcbus_create();
		method = ipcbus_create_method(
			bus, "/system/esysmgr/sessions", "CreateScope",
			refuse_scope, NULL);
		if (bus < 0 || method < 0 || write(fds[1], "r", 1) != 1)
			_exit(1);
		for (;;)
			(void)ipcbus_poll(bus, 1000);
	}
	check(true,"a service manager to refuse a scope");
	close(fds[1]);
	if(read(fds[0],&ready,1)==1){
		r=ssh_group_create(&group,1001);
		error=errno;
	}
	close(fds[0]);
	(void)kill(pid,SIGKILL);
	while(waitpid(pid,NULL,0)<0&&errno==EINTR);
	check(r<0&&error==ENOENT&&!group.scoped,
		"a service manager that refuses a scope fails the session");
}

typedef struct scope_fixture{
	unsigned states;
	int error;
	bool removed,empty;
}scope_fixture;

static int32_t scope_state(int bus,ipcbus_call*call,const ipcbus_message*message,void*data){
	scope_fixture*fixture=data;
	ipcbus_value*value;
	int r;
	(void)bus;(void)message;
	if(!call)return 0;
	value=ipcbus_value_map();
	fixture->states++;
	ipcbus_value_set(value,"populated",ipcbus_value_bool(!fixture->empty));
	r=ipcbus_reply(call,0,value);
	ipcbus_value_free(value);
	return r;
}

static int32_t scope_remove(int bus,ipcbus_call*call,const ipcbus_message*message,void*data){
	scope_fixture*fixture=data;
	(void)bus;(void)call;(void)message;
	if(!call)return 0;
	fixture->removed=true;
	return 0;
}

static void scope_wait(void){
	scope_fixture*fixture=mmap(NULL,sizeof(*fixture),PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS,-1,0);
	sshgroup group={.scope=42,.scoped=true};
	int fds[2];
	pid_t pid;
	char ready=0;
	if(fixture==MAP_FAILED||pipe2(fds,O_CLOEXEC)<0){
		check(false,"a scope change fixture");
		if(fixture!=MAP_FAILED)munmap(fixture,sizeof(*fixture));
		return;
	}
	memset(fixture,0,sizeof(*fixture));
	pid=fork();
	if(!pid){
		int bus=ipcbus_create(),channel;
		bool sent=false;
		close(fds[0]);
		if(bus<0||
		   ipcbus_create_method(bus,TEST_SESSIONS,"State",scope_state,fixture)<0||
		   ipcbus_create_method(bus,TEST_SESSIONS,"Remove",scope_remove,fixture)<0||
		   (channel=ipcbus_create_channel(bus,TEST_SESSIONS,"Changed"))<0||
		   write(fds[1],&ready,1)!=1){fixture->error=errno;_exit(1);}
		for(;;){
			(void)ipcbus_poll(bus,10);
			if(!sent&&fixture->states){
				fixture->empty=true;
				ipcbus_value*value=ipcbus_value_map();
				ipcbus_value_set(value,"scope",ipcbus_value_int(42));
				ipcbus_value_set(value,"populated",ipcbus_value_bool(false));
				(void)ipcbus_send_channel(channel,value);
				ipcbus_value_free(value);
				sent=true;
			}
		}
	}
	close(fds[1]);
	bool started=pid>0&&read(fds[0],&ready,1)==1;
	check(started,"the scope State and Changed fixture is ready");
	if(started)ssh_group_free(&group);
	close(fds[0]);
	if(pid>0){
		(void)kill(pid,SIGKILL);
		while(waitpid(pid,NULL,0)<0&&errno==EINTR);
	}
	if(!fixture->removed||fixture->states>2)
		printf("scope fixture: %u calls, removed %d, error %d\n",
			fixture->states,fixture->removed,fixture->error);
	check(fixture->removed&&fixture->states<=2,
		"scope cleanup waits for Changed instead of polling State");
	munmap(fixture,sizeof(*fixture));
}

static void decode(const char*hex,uint8_t*out,size_t size){
	for(size_t i=0;i<size;i++){
		unsigned n=0;sscanf(hex+i*2,"%2x",&n);out[i]=n;
	}
}

static void buffers(void){
	sshbuf b={0};
	ssh_u32(&b,0x12345678);ssh_u64(&b,0x0123456789abcdefULL);ssh_text(&b,"test");
	check(ssh_get32(&b)==0x12345678&&ssh_get64(&b)==0x0123456789abcdefULL&&
		ssh_equal(ssh_getstring(&b),"test")&&ssh_done(&b),"network integers and counted strings");
	ssh_get8(&b);check(b.bad,"truncated byte rejected");ssh_free(&b);
	uint8_t huge[]={255,255,255,255};b=ssh_view(huge,4);
	ssh_getstring(&b);check(b.bad,"overflowing string length rejected");
	b=(sshbuf){0};ssh_put(&b,"",SSH_MAX+1);
	check(b.bad,"outgoing allocation bounded");ssh_free(&b);
	uint8_t embedded[]={'a',0,'b'};char text[4];
	check(!ssh_copy(ssh_view(embedded,3),text,sizeof(text)),"embedded NUL rejected in text");
	uint8_t left[32]={0},right[32]={0};
	check(ssh_equal_bytes(left,right,sizeof(left)),"equal byte strings compare equal");
	right[17]=1;
	check(!ssh_equal_bytes(left,right,sizeof(left)),"one bit difference rejected");
	mbedtls_mpi n;
	mbedtls_mpi_init(&n);mbedtls_mpi_lset(&n,128);
	ssh_mpint(&b,&n);
	check(b.len==6&&b.d[4]==0&&b.d[5]==128&&!ssh_getmpi(&b,&n)&&ssh_done(&b),"positive mpint sign byte");
	ssh_free(&b);uint8_t negative[]={0,0,0,1,128};b=ssh_view(negative,5);
	check(ssh_getmpi(&b,&n)<0,"negative mpint rejected");
	mbedtls_mpi_free(&n);
}

static void ed25519(void){
	uint8_t seed[32],key[64],pub[32],expected[32],signature[64],vector[64];
	decode("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",seed,32);
	decode("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",expected,32);
	decode("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555f"
		"b8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",vector,64);
	crypto_ed25519_key_pair(key,pub,seed);crypto_ed25519_sign(signature,key,(void*)"",0);
	check(!memcmp(pub,expected,32)&&!memcmp(signature,vector,64),"RFC 8032 Ed25519 vector");
	sshbuf public={0},signed_data={0};ssh_text(&public,"ssh-ed25519");ssh_string(&public,pub,32);
	ssh_text(&signed_data,"ssh-ed25519");ssh_string(&signed_data,signature,64);
	check(!ssh_verify(ssh_view(public.d,public.len),"ssh-ed25519",ssh_view(signed_data.d,signed_data.len),"",0),
		"SSH Ed25519 key and signature encoding");
	signed_data.d[signed_data.len-1]^=1;
	check(ssh_verify(ssh_view(public.d,public.len),"ssh-ed25519",ssh_view(signed_data.d,signed_data.len),"",0)!=0,
		"corrupt signature rejected");
	ssh_free(&public);ssh_free(&signed_data);explicit_bzero(key,sizeof(key));
}

static void hashes(void){
	uint8_t expected[64],out[64];
	decode("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",expected,32);
	check(!ssh_hash("abc",3,out,false)&&!memcmp(out,expected,32),"AF_ALG SHA-256 known answer");
	decode("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
		"2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",expected,64);
	check(!ssh_hash("abc",3,out,true)&&!memcmp(out,expected,64),"AF_ALG SHA-512 known answer");
}

static void packets(unsigned kind){
	int fds[2];
	if(socketpair(AF_UNIX,SOCK_STREAM,0,fds)<0){check(false,"packet socketpair");return;}
	sshconn a={.fd=fds[0]},b={.fd=fds[1]};
	a.out.kind=b.in.kind=kind;
	for(unsigned i=0;i<64;i++)a.out.key[i]=b.in.key[i]=i;
	for(unsigned i=0;i<12;i++)a.out.iv[i]=b.in.iv[i]=i;
	sshbuf payload={0},received={0};ssh_u8(&payload,94);ssh_text(&payload,"packet boundary test");
	bool good=true;
	for(unsigned i=0;i<3;i++)if(ssh_send(&a,&payload)||ssh_recv(&b,&received)||
		received.len!=payload.len||memcmp(received.d,payload.d,payload.len))good=false;
	check(good,kind==0?"clear packet alignment":kind==1?"ChaCha20 packet sequence and round trip":"AES-GCM nonce and round trip");
	if(kind){
		sshcipher before=a.out;
		if(ssh_send(&a,&payload))good=false;
		uint8_t wire[256];
		size_t block=kind==2?16:8,pad=block-(payload.len+1)%block;
		if(pad<4)pad+=block;
		size_t size=payload.len+pad+5+16;
		if(size<16||size>sizeof(wire)){
			check(false,"corrupt packet fits wire buffer");
			goto done;
		}
		if(ssh_io(fds[1],wire,size,false))good=false;
		wire[size-1]^=1;
		b.in=before;
		if(ssh_io(fds[0],wire,size,true))good=false;
		check(good&&ssh_recv(&b,&received)!=0,kind==1?"ChaCha20 corrupt tag rejected":"GCM corrupt tag rejected");
	}else{
		uint8_t bad[]={0,4,0,0};
		ssh_io(fds[0],bad,4,true);
		check(ssh_recv(&b,&received)!=0,"oversized wire packet rejected before allocation");
	}
	a.out.seq=UINT32_MAX;
	check(ssh_send(&a,&payload)!=0,"packet sequence exhaustion rejected");
	if(kind==2){
		a.out.seq=0;memset(a.out.iv+4,255,8);
		check(ssh_send(&a,&payload)!=0,"GCM invocation counter exhaustion rejected");
	}
done:
	ssh_free(&payload);ssh_free(&received);close(fds[0]);close(fds[1]);
}

__attribute__((noinline)) int ssh_selftest(void){
	checks=failures=0;
	{
		sshgroup missing={0};
		errno=0;
		check(ssh_group_signal(&missing,SIGHUP)<0&&errno==ESRCH,
			"a standalone signal without a process group reports failure");
	}
	buffers();hashes();ed25519();packets(0);packets(1);packets(2);
	sshconn*c=calloc(1,sizeof(*c));sshbuf data={0},received={0};
	uint8_t*bytes=calloc(1,32768),*large=calloc(1,200000),*huge=calloc(1,SSH_MAX);
	bool queued=c&&bytes&&large&&huge;
	if(c)c->fd=-1;
	if(queued){
		ssh_u8(&data,94);ssh_u32(&data,0);ssh_string(&data,bytes,32768);
		for(unsigned i=0;i<SSH_CHANNELS*8&&queued;i++){
			c->received=i;queued=!ssh_queue(c,&data);
		}
		check(queued&&c->queued.len>SSH_MAX,"rekey queue holds every channel window with framing");
		bool replayed=queued;
		for(unsigned i=0;i<SSH_CHANNELS*8&&replayed;i++){
			replayed=!ssh_next(c,&received)&&received.len==data.len&&
				(i+1==SSH_CHANNELS*8||c->received==i);
		}
		check(replayed&&!c->queued.len&&!c->queued_count&&c->received==c->in.seq,
			"queued packets preserve old sequence numbers");
		queued=replayed;
		ssh_reset(&data);ssh_u8(&data,80);ssh_string(&data,large,200000);
		size_t large_len=data.len;
		c->received=100;bool large_first=queued&&!ssh_queue(c,&data);
		c->received++;bool second=large_first&&!ssh_queue(c,&data);
		ssh_reset(&data);ssh_u8(&data,94);ssh_string(&data,bytes,32768);
		for(unsigned i=0;i<(SSH_CHANNELS-1)*8&&second;i++){
			c->received=200+i;second=!ssh_queue(c,&data);
		}
		check(second&&c->queued.len>SSH_CHANNELS*SSH_WINDOW,
			"rekey queue holds two 200 KiB non-DATA packets beyond channel windows");
		bool mixed=second;
		for(unsigned i=0;i<2+(SSH_CHANNELS-1)*8&&mixed;i++){
			mixed=!ssh_next(c,&received)&&received.len==(i<2?large_len:data.len);
		}
		check(mixed&&!c->queued.len&&!c->queued_count,
			"large non-DATA rekey records replay in order");
		queued=mixed;
		ssh_free(&c->queued);c->queued_count=0;
		ssh_reset(&data);ssh_u8(&data,94);ssh_string(&data,huge,SSH_MAX-37);
		for(unsigned i=0;i<SSH_CHANNELS+1&&queued;i++){
			c->received=300+i;queued=!ssh_queue(c,&data);
		}
		check(queued&&c->queued.len==(SSH_CHANNELS+1)*(SSH_MAX-32+SSH_QUEUE_OVERHEAD),
			"rekey queue fills with maximum-size transport records");
		ssh_reset(&data);ssh_u8(&data,94);ssh_string(&data,bytes,167);
		bool bounded=queued&&ssh_queue(c,&data)!=0&&!c->queued.bad&&
			c->queued_count==SSH_CHANNELS+1&&c->queued.len<=SSH_QUEUE_MAX;
		check(bounded,"rekey queue framing counts against the byte limit");
		for(unsigned i=0;i<SSH_CHANNELS+1&&bounded;i++){
			bounded=!ssh_next(c,&received)&&received.len==SSH_MAX-32;
		}
		check(bounded&&!c->queued.len&&!c->queued_count,
			"maximum-size rekey records replay in order");
		queued=bounded;
		ssh_free(&c->queued);c->queued_count=0;
		ssh_reset(&data);ssh_u8(&data,94);
		for(unsigned i=0;i<SSH_QUEUE_PACKETS&&queued;i++)queued=!ssh_queue(c,&data);
		check(queued&&ssh_queue(c,&data)!=0,"rekey queue bounds in-flight packet count");
		ssh_free(&c->queued);
		c->queued_count=0;c->epoch=7;c->in.seq=0;
		ssh_reset(&data);ssh_u8(&data,94);
		for(unsigned i=91;i<93&&queued;i++){c->received=i;queued=!ssh_queue(c,&data);}
		c->epoch++;
		bool first=queued&&!ssh_next(c,&received)&&c->received==91&&c->queued_count==1;
		check(first,
			"queued packet retains its pre-NEWKEYS strict-KEX sequence");
		check(first&&!ssh_next(c,&received)&&!c->queued_count&&c->received==c->in.seq,
			"queued packet retains its pre-NEWKEYS strict-KEX epoch");
		ssh_free(&c->queued);
	}else check(false,"rekey queue allocation");
	ssh_free(&data);ssh_free(&received);free(bytes);free(large);free(huge);free(c);
	check(!ssh_group_standalone_allowed(ENOENT,true,false),
		"a server saying ENOENT is not an absent service manager");
	check(!ssh_group_standalone_allowed(ENOTSUP,true,false)&&
		!ssh_group_standalone_allowed(ENOSYS,true,false)&&
		!ssh_group_standalone_allowed(EACCES,true,false),
		"every other server refusal fails the session instead");
	check(ssh_group_standalone_allowed(ENOENT,false,false)&&
		ssh_group_standalone_allowed(ENOTCONN,false,false),
		"only a path that is not there, with no service cgroup, is standalone");
	check(!ssh_group_standalone_allowed(ENOENT,false,true),
		"a scoped sshd may not fall back to running without a scope");
	check(ssh_group_proc_service("0::/system/sshd\n")&&
		ssh_group_proc_service("0::/system/sessions/7\n"),
		"a service cgroup is recognized from /proc/self/cgroup");
	check(!ssh_group_proc_service("0::/\n"),"the root cgroup is not a service");
	check(ssh_group_proc_service(""),"an unreadable cgroup fails closed");
	fail_closed();
	scope_wait();
	{
		static sshsession users[SSH_WORKERS];
		memset(users,0,sizeof(users));
		for(unsigned i=0;i<SSH_CHANNELS;i++){
			users[i].pid=(pid_t)(i+1);
			users[i].authenticated=true;
			users[i].user=1001;
		}
		check(ssh_user_sessions(users,SSH_WORKERS,1001)==SSH_CHANNELS,
			"authenticated workers are counted for their own user");
		check(!ssh_user_sessions(users,SSH_WORKERS,1002),
			"and only for that user");
		users[0].authenticated=false;
		check(ssh_user_sessions(users,SSH_WORKERS,1001)==SSH_CHANNELS-1,
			"an unauthenticated worker holds no slot");
	}
	ssh_selftest_monitor();
	printf("sshd selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}

/* The checks that need the secret store, which a selftest before it is up cannot make. */
int ssh_selftest_child(void){
	ssh_selftest_child_context();
	printf("sshd selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}

/* The checks that need the service manager that makes session scopes, which only a service has. */
int ssh_selftest_scope(void){
	ssh_selftest_scope_checks();
	printf("sshd selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
