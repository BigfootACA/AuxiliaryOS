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
}sshconfig;

typedef struct sshuser{
	char name[64],home[512],shell[256];
	uid_t uid;
	gid_t gid;
	gid_t*groups;
	unsigned group_count;
}sshuser;

typedef struct sshconn{
	int fd;
	sshkeys*keys;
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
extern void ssh_mpint(sshbuf*b,const mbedtls_mpi*n);
extern int ssh_getmpi(sshbuf*b,mbedtls_mpi*n);
extern int ssh_verify(sshbuf key,const char*algorithm,sshbuf signature,const void*data,size_t size);
extern int ssh_auth(sshconn*c);
extern int ssh_confirm(sshconn*c,const sshbuf*request);
extern int ssh_auth_confirm(sshconn*c,const void*request,size_t size);
extern unsigned ssh_user_sessions(const sshsession*sessions,unsigned count,uid_t user);
extern int ssh_channels(sshconn*c);
extern int ssh_sftp(int root);
extern int ssh_selftest(void);
extern bool ssh_group_proc_service(const char*text);
extern bool ssh_group_standalone_allowed(int error,bool from_server,bool in_service);
extern int ssh_group_create(sshgroup*g,uid_t user);
extern int ssh_group_join(sshgroup*g);
extern int ssh_group_signal(sshgroup*g,int sig);
extern void ssh_group_stop(sshgroup*g);
extern void ssh_group_free(sshgroup*g);
#endif
