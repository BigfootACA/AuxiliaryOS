/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SSHD_H
#define SSHD_H
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<sys/resource.h>
#include<mbedtls/rsa.h>

#define SSH_MAX 262144U
#define SSH_WINDOW 262144U
#define SSH_CHANNELS 8
#define SSH_SESSIONS 32
#define SSH_STARTUPS 8
#define SSH_WORKERS (SSH_SESSIONS+SSH_STARTUPS)
#define SSH_QUEUE_PACKETS 256U
#define SSH_QUEUE_MAX (SSH_CHANNELS*SSH_WINDOW+SSH_MAX)
#define SSH_QUEUE_OVERHEAD (3U*sizeof(uint32_t))
#define SSH_GROUPS 128U
#define SSH_HOSTKEY_MAX 1100U
#define SSH_BUS "/system/sshd"

typedef struct sshbuf{
	uint8_t*d;
	size_t len,cap,pos,limit;
	bool bad,owned;
}sshbuf;

typedef struct sshcipher{
	uint8_t key[64],iv[12];
	unsigned kind;
	uint32_t seq;
	uint64_t bytes;
}sshcipher;

typedef struct sshkeys{
	uint8_t ed[64],pub[32];
	mbedtls_rsa_context rsa;
}sshkeys;

/* What a peer is told of the host keys, so the process that talks to it needs none of the private halves. */
typedef struct sshhost{
	uint8_t blob[2][SSH_HOSTKEY_MAX];
	size_t length[2];
}sshhost;

typedef struct sshgroup{
	uint64_t scope;
	pid_t pgid;
	bool scoped;
}sshgroup;

typedef struct sshsession{
	pid_t pid;
	uint32_t ip;
	bool authenticated;
	uid_t user;
	char address[64];
}sshsession;

typedef struct sshconfig{
	char address[64],keydir[512],chroot[512];
	unsigned port,max_sessions,max_user_sessions,grace;
	bool password;
	unsigned root;
	struct rlimit limits[2];
	uint64_t rekey;
	/* The account the child that reads an unauthenticated peer runs as. */
	uid_t pre_uid;
	gid_t pre_gid;
}sshconfig;

typedef struct sshuser{
	char name[64],home[512],shell[256];
	uid_t uid;
	gid_t gid;
	gid_t*groups;
	unsigned group_count;
}sshuser;

/* What the child that reads the peer may ask of the worker, each as the byte that opens the message. */
enum{MONITOR_CONFIRM=1,MONITOR_DONE,MONITOR_KEX,MONITOR_KEY,MONITOR_PASSWORD};

/* The most the child may put in one message to the worker: a request to confirm, and what the peer said in an exchange. */
#define SSH_MONITOR_REQUEST 16384U
#define SSH_MONITOR_KEXINIT 8192U
#define SSH_MONITOR_CLIENT 255U

/*
 * What the exchange hash is made of. The child that read the peer tells the worker
 * what the peer said: the client's version, both key exchange messages and the
 * peer's public value. The rest is the worker's own, made where the host keys are:
 * the server's version, the host key blob, the server's public value and the shared
 * secret, whose private half is drawn by the worker for every exchange and never
 * leaves it. The child fills client, remote, local and peer; server and secret are
 * only ever filled by the process that makes the hash.
 */
typedef struct sshexchange{
	sshbuf client,remote,local,secret;
	uint8_t peer[32],server[32];
}sshexchange;

/*
 * What the server's side of an exchange makes and the child is given: the public
 * value the peer is shown, the hash, the signature over it and the keys of the
 * transport. The shared secret is not in it.
 */
typedef struct sshreply{
	uint8_t server[32],hash[32];
	sshcipher in,out;
	sshbuf sign;
}sshreply;

/* What the worker takes over from the child that read the login off the wire, besides the account. */
typedef struct sshstate{
	sshcipher in,out;
	uint32_t received,epoch;
	bool established,strict;
	char client[256];
}sshstate;

typedef struct sshconn{
	int fd;
	/* The private host keys: held by the worker, never by the child that reads the peer. */
	sshkeys*keys;
	const sshhost*host;
	/* Whether account, key and password questions go to the worker. */
	bool remote;
	sshconfig*config;
	sshcipher in,out;
	sshbuf queued;
	uint32_t received,epoch;
	unsigned queued_count;
	uint8_t session[32];
	bool established,authenticated,strict;
	int64_t deadline;
	char client[256];
	sshuser user;
}sshconn;

extern sshbuf ssh_view(const void*data,size_t len);
extern void ssh_free(sshbuf*b);
extern void ssh_reset(sshbuf*b);
extern void ssh_put(sshbuf*b,const void*data,size_t len);
extern void ssh_u8(sshbuf*b,unsigned n);
extern void ssh_u32(sshbuf*b,uint32_t n);
extern void ssh_u64(sshbuf*b,uint64_t n);
extern void ssh_string(sshbuf*b,const void*data,size_t len);
extern void ssh_text(sshbuf*b,const char*s);
extern unsigned ssh_get8(sshbuf*b);
extern uint32_t ssh_get32(sshbuf*b);
extern uint64_t ssh_get64(sshbuf*b);
extern sshbuf ssh_getstring(sshbuf*b);
extern bool ssh_equal(sshbuf b,const char*s);
extern bool ssh_equal_bytes(const void*a,const void*b,size_t size);
extern bool ssh_copy(sshbuf b,char*out,size_t size);
extern bool ssh_done(const sshbuf*b);
extern uint32_t ssh_load32(const uint8_t*p);
extern void ssh_store32(uint8_t*p,uint32_t n);
extern int ssh_random(void*unused,unsigned char*out,size_t size);
extern int ssh_hash(const void*data,size_t size,uint8_t*out,bool wide);
extern int ssh_io(int fd,void*data,size_t size,bool output);
extern int64_t ssh_now(void);
extern int ssh_network(sshconn*c,void*data,size_t size,bool output);
extern int ssh_send(sshconn*c,sshbuf*b);
extern int ssh_recv(sshconn*c,sshbuf*b);
extern int ssh_next(sshconn*c,sshbuf*b);
extern int ssh_queue(sshconn*c,sshbuf*b);
extern int ssh_kex(sshconn*c,sshbuf*peer);
extern int ssh_identify(sshconn*c);
extern int ssh_keys(sshkeys*k,const char*dir);
extern void ssh_keys_free(sshkeys*k);
extern int ssh_host_blobs(const sshkeys*k,sshhost*h);
extern int ssh_keys_sign(sshkeys*k,const char*algorithm,const uint8_t*hash,sshbuf*out);
extern int ssh_exchange_hash(const sshexchange*x,const uint8_t*host,size_t host_size,uint8_t*hash);
extern int ssh_kex_server(sshkeys*keys,const sshhost*host,unsigned alg,const sshexchange*x,const uint8_t*session,unsigned in_kind,
	unsigned out_kind,int(*rng)(void*,unsigned char*,size_t),sshreply*reply);
extern int ssh_kex_exchange(sshconn*c,unsigned alg,const sshexchange*x,unsigned in_kind,unsigned out_kind,sshreply*reply);
extern void ssh_mpint(sshbuf*b,const mbedtls_mpi*n);
extern int ssh_getmpi(sshbuf*b,mbedtls_mpi*n);
extern int ssh_verify(sshbuf key,const char*algorithm,sshbuf signature,const void*data,size_t size);
extern int ssh_auth(sshconn*c);
extern int ssh_confirm(sshconn*c,const sshbuf*request);
extern int ssh_auth_confirm(sshconn*c,const void*request,size_t size);
extern int ssh_auth_key(sshconn*c,sshbuf name,sshbuf key);
extern int ssh_auth_password(sshconn*c,sshbuf name,sshbuf pass);
extern int ssh_monitor_key(sshconn*c,sshbuf name,sshbuf key);
extern int ssh_monitor_password(sshconn*c,sshbuf name,sshbuf pass);
extern int ssh_monitor(sshconn*c,int sock,int64_t limit);
extern void ssh_stop_child(pid_t child,sshgroup*group);
extern void ssh_signal_stop(int number);
extern int ssh_pre_account(sshconfig*cfg);
extern int ssh_unprivileged(const sshconfig*cfg);
extern int ssh_child_setup(sshconn*c);
extern void ssh_selftest_check(bool ok,const char*name);
extern void ssh_selftest_monitor(void);
extern void ssh_selftest_child_context(void);
extern int ssh_selftest_child(void);
extern int ssh_selftest_scope(void);
extern void ssh_selftest_scope_checks(void);
extern const char*ssh_file_passwd,*ssh_file_group;
extern int (*ssh_reserve_hook)(uid_t user);
extern int (*ssh_kex_random)(void*unused,unsigned char*out,size_t size);
extern unsigned ssh_user_sessions(const sshsession*sessions,unsigned count,uid_t user);
extern int ssh_channels(sshconn*c);
extern int ssh_sftp(int root);
extern int ssh_selftest(void);
extern bool ssh_group_proc_service(const char*text);
extern bool ssh_group_standalone_allowed(int error,bool from_server,bool in_service);
extern int ssh_group_create(sshgroup*g,uid_t user);
extern int ssh_group_join(sshgroup*g);
extern int ssh_group_attach(sshgroup*g,pid_t pid);
extern int ssh_group_signal(sshgroup*g,int sig);
extern void ssh_group_stop(sshgroup*g);
extern void ssh_group_free(sshgroup*g);
#endif
