/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux socket syscall wrappers.
 */

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<syscall.h>
#include<sys/socket.h>

#if defined(__arm__)
#define SYS_socket      281
#define SYS_bind        282
#define SYS_connect     283
#define SYS_listen      284
#define SYS_accept      285
#define SYS_getsockname 286
#define SYS_getpeername 287
#define SYS_socketpair  288
#define SYS_send        289
#define SYS_sendto      290
#define SYS_recv        291
#define SYS_recvfrom    292
#define SYS_shutdown    293
#define SYS_setsockopt  294
#define SYS_getsockopt  295
#define SYS_sendmsg     296
#define SYS_recvmsg     297
#define SYS_recvmmsg    417
#define SYS_sendmmsg    374
#define SYS_accept4     366
#elif defined(__x86_64__)
#define SYS_socket      41
#define SYS_socketpair  53
#define SYS_bind        49
#define SYS_listen      50
#define SYS_accept      43
#define SYS_connect      42
#define SYS_getsockname 51
#define SYS_getpeername 52
#define SYS_sendto      44
#define SYS_recvfrom    45
#define SYS_setsockopt  54
#define SYS_getsockopt  55
#define SYS_shutdown    48
#define SYS_sendmsg     46
#define SYS_recvmsg     47
#define SYS_recvmmsg    299
#define SYS_sendmmsg    307
#define SYS_accept4     288
#else
#define SYS_socket      198
#define SYS_socketpair  199
#define SYS_bind        200
#define SYS_listen      201
#define SYS_accept      202
#define SYS_connect     203
#define SYS_getsockname 204
#define SYS_getpeername 205
#define SYS_sendto      206
#define SYS_recvfrom    207
#define SYS_setsockopt  208
#define SYS_getsockopt  209
#define SYS_shutdown    210
#define SYS_sendmsg     211
#define SYS_recvmsg     212
// a 32 bit caller passes its timeout in the 64 bit time form
#if WORD_SIZE==4
#define SYS_recvmmsg    417
#else
#define SYS_recvmmsg    243
#endif
#define SYS_sendmmsg    269
#define SYS_accept4     242
#endif

static int socket_result(intn_t result){
	if(result<0){errno=(int)-result;return -1;}
	return (int)result;
}

static ssize_t socket_size_result(intn_t result){
	if(result<0){errno=(int)-result;return -1;}
	return (ssize_t)result;
}

int socket(int domain,int type,int protocol){
	return socket_result(syscall(
		SYS_socket,(uintn_t)(intn_t)domain,
		(uintn_t)(intn_t)type,(uintn_t)(intn_t)protocol
	));
}

int socketpair(int domain,int type,int protocol,int sockets[2]){
	return socket_result(syscall(
		SYS_socketpair,(uintn_t)(intn_t)domain,(uintn_t)(intn_t)type,
		(uintn_t)(intn_t)protocol,(uintn_t)sockets
	));
}

int bind(int fd,const struct sockaddr*address,socklen_t length){
	return socket_result(syscall(
		SYS_bind,(uintn_t)(intn_t)fd,(uintn_t)address,(uintn_t)length
	));
}

int connect(int fd,const struct sockaddr*address,socklen_t length){
	return socket_result(syscall(
		SYS_connect,(uintn_t)(intn_t)fd,(uintn_t)address,(uintn_t)length
	));
}

int listen(int fd,int backlog){
	return socket_result(syscall(
		SYS_listen,(uintn_t)(intn_t)fd,(uintn_t)(intn_t)backlog
	));
}

int accept(int fd,struct sockaddr*address,socklen_t*length){
	return socket_result(syscall(
		SYS_accept,(uintn_t)(intn_t)fd,(uintn_t)address,(uintn_t)length
	));
}

int accept4(int fd,struct sockaddr*address,socklen_t*length,int flags){
	return socket_result(syscall(
		SYS_accept4,(uintn_t)(intn_t)fd,(uintn_t)address,
		(uintn_t)length,(uintn_t)(intn_t)flags
	));
}

int getsockname(int fd,struct sockaddr*address,socklen_t*length){
	return socket_result(syscall(
		SYS_getsockname,(uintn_t)(intn_t)fd,
		(uintn_t)address,(uintn_t)length
	));
}

int getpeername(int fd,struct sockaddr*address,socklen_t*length){
	return socket_result(syscall(
		SYS_getpeername,(uintn_t)(intn_t)fd,
		(uintn_t)address,(uintn_t)length
	));
}

ssize_t sendto(
	int fd,const void*buffer,size_t length,int flags,
	const struct sockaddr*address,socklen_t address_length
){
	return socket_size_result(syscall(
		SYS_sendto,(uintn_t)(intn_t)fd,(uintn_t)buffer,(uintn_t)length,
		(uintn_t)(intn_t)flags,(uintn_t)address,(uintn_t)address_length
	));
}

ssize_t recvfrom(
	int fd,void*buffer,size_t length,int flags,
	struct sockaddr*address,socklen_t*address_length
){
	return socket_size_result(syscall(
		SYS_recvfrom,(uintn_t)(intn_t)fd,(uintn_t)buffer,(uintn_t)length,
		(uintn_t)(intn_t)flags,(uintn_t)address,(uintn_t)address_length
	));
}

ssize_t send(int fd,const void*buffer,size_t length,int flags){
	#if defined(__arm__)
	return socket_size_result(syscall(
		SYS_send,(uintn_t)(intn_t)fd,(uintn_t)buffer,
		(uintn_t)length,(uintn_t)(intn_t)flags
	));
	#else
	return sendto(fd,buffer,length,flags,NULL,0);
	#endif
}

ssize_t recv(int fd,void*buffer,size_t length,int flags){
	#if defined(__arm__)
	return socket_size_result(syscall(
		SYS_recv,(uintn_t)(intn_t)fd,(uintn_t)buffer,
		(uintn_t)length,(uintn_t)(intn_t)flags
	));
	#else
	return recvfrom(fd,buffer,length,flags,NULL,NULL);
	#endif
}

ssize_t sendmsg(int fd,const struct msghdr*message,int flags){
	return socket_size_result(syscall(
		SYS_sendmsg,(uintn_t)(intn_t)fd,
		(uintn_t)message,(uintn_t)(intn_t)flags
	));
}

ssize_t recvmsg(int fd,struct msghdr*message,int flags){
	return socket_size_result(syscall(
		SYS_recvmsg,(uintn_t)(intn_t)fd,
		(uintn_t)message,(uintn_t)(intn_t)flags
	));
}

int sendmmsg(int fd,struct mmsghdr*messages,unsigned int count,int flags){
	return socket_result(syscall(
		SYS_sendmmsg,(uintn_t)(intn_t)fd,(uintn_t)messages,
		(uintn_t)count,(uintn_t)(intn_t)flags
	));
}

int recvmmsg(
	int fd,struct mmsghdr*messages,unsigned int count,int flags,
	struct timespec*timeout
){
	return socket_result(syscall(
		SYS_recvmmsg,(uintn_t)(intn_t)fd,(uintn_t)messages,
		(uintn_t)count,(uintn_t)(intn_t)flags,(uintn_t)timeout
	));
}

int setsockopt(
	int fd,int level,int option,const void*value,socklen_t length
){
	return socket_result(syscall(
		SYS_setsockopt,(uintn_t)(intn_t)fd,(uintn_t)(intn_t)level,
		(uintn_t)(intn_t)option,(uintn_t)value,(uintn_t)length
	));
}

int getsockopt(
	int fd,int level,int option,void*value,socklen_t*length
){
	return socket_result(syscall(
		SYS_getsockopt,(uintn_t)(intn_t)fd,(uintn_t)(intn_t)level,
		(uintn_t)(intn_t)option,(uintn_t)value,(uintn_t)length
	));
}

int shutdown(int fd,int how){
	return socket_result(syscall(
		SYS_shutdown,(uintn_t)(intn_t)fd,(uintn_t)(intn_t)how
	));
}
