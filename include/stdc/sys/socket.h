/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible socket userspace ABI.
 */

#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H
#define SO_PEERSEC 31
#include<stddef.h>
#include<stdint.h>
#include<limits.h>
#include<sys/uio.h>
#include<sys/time.h>
#include<time.h>

typedef uint16_t sa_family_t;
typedef uint32_t socklen_t;

struct sockaddr{
	sa_family_t sa_family;
	char sa_data[14];
};

#define _SS_MAXSIZE 128
struct sockaddr_storage{
	union{
		struct{
			sa_family_t ss_family;
			char __ss_data[_SS_MAXSIZE-sizeof(sa_family_t)];
		};
		void*__ss_align;
	};
};

struct msghdr{
	void*msg_name;
	socklen_t msg_namelen;
	struct iovec*msg_iov;
	size_t msg_iovlen;
	void*msg_control;
	size_t msg_controllen;
	int msg_flags;
};

struct mmsghdr{
	struct msghdr msg_hdr;
	unsigned int msg_len;
};

struct cmsghdr{
	size_t cmsg_len;
	int cmsg_level;
	int cmsg_type;
};

#define __CMSG_ALIGN(len) (((len)+sizeof(size_t)-1)&~(sizeof(size_t)-1))
#define CMSG_ALIGN(len) __CMSG_ALIGN(len)
#define CMSG_DATA(cmsg) ((unsigned char*)(cmsg)+CMSG_ALIGN(sizeof(struct cmsghdr)))
#define CMSG_SPACE(len) (CMSG_ALIGN(sizeof(struct cmsghdr))+CMSG_ALIGN(len))
#define CMSG_LEN(len) (CMSG_ALIGN(sizeof(struct cmsghdr))+(len))
#define CMSG_FIRSTHDR(msg) \
	((msg)->msg_controllen>=sizeof(struct cmsghdr)?(struct cmsghdr*)(msg)->msg_control:NULL)
#define CMSG_NXTHDR(msg,cmsg) __cmsg_nxthdr((msg),(cmsg))

static inline struct cmsghdr*__cmsg_nxthdr(
	const struct msghdr*msg,const struct cmsghdr*cmsg
){
	uintptr_t base,current;
	size_t offset,remaining,aligned;
	if(!msg||!cmsg||!msg->msg_control)return NULL;
	base=(uintptr_t)msg->msg_control;
	current=(uintptr_t)cmsg;
	if(current<base)return NULL;
	offset=(size_t)(current-base);
	if(offset>msg->msg_controllen)return NULL;
	remaining=msg->msg_controllen-offset;
	if(remaining<sizeof(*cmsg)||cmsg->cmsg_len<sizeof(*cmsg)||cmsg->cmsg_len>remaining)return NULL;
	if(cmsg->cmsg_len>SIZE_MAX-(sizeof(size_t)-1))return NULL;
	aligned=CMSG_ALIGN(cmsg->cmsg_len);
	if(aligned>remaining||remaining-aligned<sizeof(*cmsg)||aligned>UINTPTR_MAX-current)return NULL;
	return (struct cmsghdr*)(uintptr_t)(current+aligned);
}

#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOCK_RAW       3
#define SOCK_RDM       4
#define SOCK_SEQPACKET 5
#define SOCK_DCCP      6
#define SOCK_PACKET    10
#define SOCK_TYPE_MASK 0x0f
#define SOCK_NONBLOCK  00004000
#define SOCK_CLOEXEC   02000000

#define AF_UNSPEC     0
#define AF_UNIX       1
#define AF_LOCAL      AF_UNIX
#define AF_INET       2
#define AF_AX25       3
#define AF_IPX        4
#define AF_APPLETALK  5
#define AF_NETROM     6
#define AF_BRIDGE     7
#define AF_ATMPVC     8
#define AF_X25        9
#define AF_INET6      10
#define AF_ROSE       11
#define AF_DECnet     12
#define AF_NETBEUI    13
#define AF_SECURITY   14
#define AF_KEY        15
#define AF_NETLINK    16
#define AF_ROUTE      AF_NETLINK
#define AF_PACKET     17
#define AF_ASH        18
#define AF_ECONET     19
#define AF_ATMSVC     20
#define AF_RDS        21
#define AF_SNA        22
#define AF_IRDA       23
#define AF_PPPOX      24
#define AF_WANPIPE    25
#define AF_LLC        26
#define AF_IB         27
#define AF_MPLS       28
#define AF_CAN        29
#define AF_TIPC       30
#define AF_BLUETOOTH  31
#define AF_IUCV       32
#define AF_RXRPC      33
#define AF_ISDN       34
#define AF_PHONET     35
#define AF_IEEE802154 36
#define AF_CAIF       37
#define AF_ALG        38
#define AF_NFC        39
#define AF_VSOCK      40
#define AF_KCM        41
#define AF_QIPCRTR    42
#define AF_SMC        43
#define AF_XDP        44
#define AF_MCTP       45
#define AF_MAX        46

#define PF_UNSPEC AF_UNSPEC
#define PF_UNIX AF_UNIX
#define PF_LOCAL AF_LOCAL
#define PF_INET AF_INET
#define PF_INET6 AF_INET6
#define PF_NETLINK AF_NETLINK
#define PF_PACKET AF_PACKET
#define PF_CAN AF_CAN
#define PF_VSOCK AF_VSOCK

#define SOL_SOCKET 1
#define SOL_RAW    255
#define SOL_PACKET 263
#define SO_DEBUG       1
#define SO_REUSEADDR   2
#define SO_TYPE        3
#define SO_ERROR       4
#define SO_DONTROUTE   5
#define SO_BROADCAST   6
#define SO_SNDBUF      7
#define SO_RCVBUF      8
#define SO_KEEPALIVE   9
#define SO_OOBINLINE   10
#define SO_NO_CHECK    11
#define SO_PRIORITY    12
#define SO_LINGER      13
#define SO_REUSEPORT   15
#define SO_PASSCRED    16
#define SO_PEERCRED    17
#define SO_RCVLOWAT    18
#define SO_SNDLOWAT    19
#define SO_RCVTIMEO    20
#define SO_SNDTIMEO    21
#define SO_BINDTODEVICE 25
#define SO_ATTACH_FILTER 26
#define SO_DETACH_FILTER 27
#define SO_ACCEPTCONN  30
#define SO_PROTOCOL    38
#define SO_DOMAIN      39
#define SO_BINDTOIFINDEX 62

#define MSG_OOB          0x0001
#define MSG_PEEK         0x0002
#define MSG_DONTROUTE    0x0004
#define MSG_CTRUNC       0x0008
#define MSG_TRUNC        0x0020
#define MSG_DONTWAIT     0x0040
#define MSG_EOR          0x0080
#define MSG_WAITALL      0x0100
#define MSG_FIN          0x0200
#define MSG_SYN          0x0400
#define MSG_CONFIRM      0x0800
#define MSG_RST          0x1000
#define MSG_ERRQUEUE     0x2000
#define MSG_NOSIGNAL     0x4000
#define MSG_MORE         0x8000
#define MSG_WAITFORONE   0x10000
#define MSG_BATCH        0x40000
#define MSG_ZEROCOPY     0x4000000
#define MSG_FASTOPEN     0x20000000
#define MSG_CMSG_CLOEXEC 0x40000000

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

#define SCM_RIGHTS      0x01
#define SCM_CREDENTIALS 0x02

struct linger{
	int l_onoff;
	int l_linger;
};

struct ucred{
	int32_t pid;
	uint32_t uid;
	uint32_t gid;
};

#ifdef USER
extern int socket(int domain,int type,int protocol);
extern int socketpair(int domain,int type,int protocol,int sockets[2]);
extern int bind(int fd,const struct sockaddr*address,socklen_t length);
extern int connect(int fd,const struct sockaddr*address,socklen_t length);
extern int listen(int fd,int backlog);
extern int accept(int fd,struct sockaddr*address,socklen_t*length);
extern int accept4(int fd,struct sockaddr*address,socklen_t*length,int flags);
extern int getsockname(int fd,struct sockaddr*address,socklen_t*length);
extern int getpeername(int fd,struct sockaddr*address,socklen_t*length);
extern ssize_t send(int fd,const void*buffer,size_t length,int flags);
extern ssize_t recv(int fd,void*buffer,size_t length,int flags);
extern ssize_t sendto(
	int fd,const void*buffer,size_t length,int flags,
	const struct sockaddr*address,socklen_t address_length
);
extern ssize_t recvfrom(
	int fd,void*buffer,size_t length,int flags,
	struct sockaddr*address,socklen_t*address_length
);
extern ssize_t sendmsg(int fd,const struct msghdr*message,int flags);
extern ssize_t recvmsg(int fd,struct msghdr*message,int flags);
extern int sendmmsg(
	int fd,struct mmsghdr*messages,unsigned int count,int flags
);
extern int recvmmsg(
	int fd,struct mmsghdr*messages,unsigned int count,int flags,
	struct timespec*timeout
);
extern int setsockopt(
	int fd,int level,int option,const void*value,socklen_t length
);
extern int getsockopt(
	int fd,int level,int option,void*value,socklen_t*length
);
extern int shutdown(int fd,int how);
#endif
#endif
