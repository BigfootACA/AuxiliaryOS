/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS, the kernel message bus: the system call interface
 *
 * Objects live in one flat namespace keyed by a path and a name, such as
 * "/desktop/session0/shell" and "Open". A channel carries events from its
 * owner to every subscriber, a method takes calls from anyone and answers
 * them. There is no broker process: the kernel copies a message straight
 * from the sender's memory into the receiver.
 *
 * Every handle is a descriptor and closing it undoes it: the bus (one
 * receive queue), a channel, a subscription, a method and an asynchronous
 * call. A child handle keeps its bus open.
 *
 * Received messages land in a receive pool, which the receiver maps read
 * only (mmap of the bus descriptor, MAP_SHARED, PROT_READ). ipcbus_recv
 * hands back where each one is; the receiver returns the space by passing
 * the message's handle to a later ipcbus_recv, which saves a call per batch.
 *
 * Fields are fixed width and pointers travel as uint64_t, so the layout is
 * the same for 32 and 64 bit callers.
 */
#ifndef _SYS_IPCBUS_H
#define _SYS_IPCBUS_H
#include<stdint.h>
#include<fcntl.h>

// both include the terminating NUL
#define IPCBUS_PATH_MAX 256
#define IPCBUS_NAME_MAX 64
// descriptors passed with one message, FD and SHM values together
#define IPCBUS_MAX_FDS 16

// receive pool size, a power of two; 0 asks for the default
#define IPCBUS_POOL_MIN     0x10000U
#define IPCBUS_POOL_DEFAULT 0x40000U
#define IPCBUS_POOL_MAX     0x400000U
// a message never takes more than half of the pool, or this
#define IPCBUS_PAYLOAD_MAX  0x100000U
// every message in the pool starts on this boundary
#define IPCBUS_ALIGN 64U
// ipcbus_recv_ent.off of a record that has no data in the pool
#define IPCBUS_OFF_NONE 0xFFFFFFFFU
// a synchronous answer up to this long comes back in the call's own buffer
#define IPCBUS_REPLY_INLINE 512U

// descriptor flags for every call that returns one, and for passed fds
#define IPCBUS_CLOEXEC O_CLOEXEC

enum ipcbus_msg_type{
	// a channel event, in the pool
	IPCBUS_MSG_EVENT  = 1,
	// a call to one of our methods, in the pool; answer with ipcbus_reply
	IPCBUS_MSG_CALL   = 2,
	/*
	 * The answer to an asynchronous call. In the pool when the method
	 * answered; with no data (off is IPCBUS_OFF_NONE) when the call failed,
	 * and then arg is the negative errno.
	 */
	IPCBUS_MSG_REPLY  = 3,
	// events this subscription dropped because its queue was full, in arg
	IPCBUS_MSG_LOST   = 4,
	// the channel this subscription names went away
	IPCBUS_MSG_HANGUP = 5,
	// the channel this subscription names exists, or came back
	IPCBUS_MSG_UP     = 6,
};

// ipcbus_msg_hdr.flags: the receiver could not take every passed descriptor
#define IPCBUS_MSGF_FDS_TRUNC 0x1

/*
 * What the kernel writes at the start of each message in the pool. The
 * passed descriptors, already installed in the receiver, follow at fds_off
 * and the payload at payload_off, both counted from the header.
 */
struct ipcbus_msg_hdr{
	uint16_t type;
	uint16_t flags;
	// bytes the message takes in the pool, header included
	uint32_t size;
	// what the subscription, method or asynchronous call was given
	uint64_t cookie;
	// CALL: what to pass to ipcbus_reply
	uint64_t call_id;
	// EVENT: the channel's sequence number, a gap means events were lost
	uint64_t seq;
	// the sender, stamped by the kernel; zero for the kernel itself
	int32_t pid;
	int32_t tgid;
	int32_t sid;
	// REPLY: what the method answered
	int32_t status;
	uint32_t payload_off;
	uint32_t payload_len;
	uint16_t nfds;
	uint16_t fds_off;
	// what to give back to ipcbus_recv to free the space
	uint32_t handle;
};

struct ipcbus_recv_ent{
	uint32_t type;
	// the message header in the pool, or IPCBUS_OFF_NONE
	uint32_t off;
	uint64_t cookie;
	// LOST: how many; REPLY with no data: the negative errno
	int64_t arg;
	// as in the header, 0 for records with no data
	uint32_t handle;
	uint32_t reserved;
};

// ipcbus_channel, ipcbus_subscribe, ipcbus_method
struct ipcbus_reg_args{
	uint64_t path;
	uint64_t name;
	// echoed in every message this subscription or method receives
	uint64_t cookie;
	// IPCBUS_CLOEXEC
	uint32_t flags;
	uint32_t reserved;
};

struct ipcbus_send_args{
	uint64_t data;
	// int[nfds]
	uint64_t fds;
	uint32_t len;
	uint32_t nfds;
	uint32_t flags;
	uint32_t reserved;
};

struct ipcbus_call_args{
	uint64_t path;
	uint64_t name;
	uint64_t data;
	// int[nfds]
	uint64_t fds;
	uint32_t len;
	uint32_t nfds;
	// ipcbus_call_async: echoed in the REPLY
	uint64_t cookie;
	// IPCBUS_CLOEXEC, for the async descriptor and received fds
	uint32_t flags;
	// ipcbus_call: 0 or less waits for as long as it takes
	int32_t timeout_ms;
	// ipcbus_call: where the answer goes
	uint64_t reply;
	uint32_t reply_cap;
	uint32_t reply_fds_cap;
	// int[reply_fds_cap]
	uint64_t reply_fds;
	/*
	 * Written back by ipcbus_call. An answer longer than reply_cap is put
	 * in the caller's pool instead: reply_off is then its header, which
	 * must be released like a received message, else IPCBUS_OFF_NONE.
	 */
	uint32_t reply_len;
	int32_t status;
	uint32_t reply_off;
	uint32_t reply_handle;
	uint32_t reply_nfds;
	/*
	 * In: a handle of this bus's pool given back before the call, such as
	 * the last answer that came in the pool; 0 for none.
	 */
	uint32_t release;
};

struct ipcbus_reply_args{
	uint64_t call_id;
	uint64_t data;
	// int[nfds]
	uint64_t fds;
	uint32_t len;
	uint32_t nfds;
	int32_t status;
	uint32_t flags;
};

// ipcbus_recv_args.flags: answer args.reply before receiving
#define IPCBUS_RECV_REPLY 0x1U
// handles ipcbus_recv_args carries in itself
#define IPCBUS_RELEASE_INLINE 7

/*
 * A server's loop is one call: answer the last call, give back what it is
 * done with and wait for more, all from this one structure. An answer the
 * caller no longer waits for is dropped silently; any other failure to
 * answer fails the call before anything is received.
 */
struct ipcbus_recv_args{
	// uint32_t[nrelease] handles of messages done with
	uint64_t release;
	// struct ipcbus_recv_ent[ents_cap]
	uint64_t ents;
	uint32_t nrelease;
	uint32_t ents_cap;
	// 0 does not wait, less than 0 waits for as long as it takes
	int32_t timeout_ms;
	// IPCBUS_CLOEXEC for the descriptors passed with these messages, IPCBUS_RECV_REPLY
	uint32_t flags;
	// more handles done with, without an array to read
	uint32_t nrelease_inline;
	uint32_t release_inline[IPCBUS_RELEASE_INLINE];
	// IPCBUS_RECV_REPLY: the answer
	struct ipcbus_reply_args reply;
};

#define IPCBUS_CTL_INFO 1

struct ipcbus_info{
	uint32_t pool_size;
	uint32_t pool_used;
	uint32_t slots;
	uint32_t slots_used;
	uint32_t queued;
	uint32_t calls;
	uint64_t reserved[2];
};

#ifdef USER
/*
 * user/libc/ipcbus.c: the system calls themselves, -1 and errno on failure.
 * <ipcbus.h> builds the callback interface on top of these.
 */
extern int ipcbus_sys_create(uint32_t flags,uint32_t pool_size);
extern int ipcbus_sys_channel(int bus,const struct ipcbus_reg_args*args);
extern int ipcbus_sys_subscribe(int bus,const struct ipcbus_reg_args*args);
extern int ipcbus_sys_send(int channel,const struct ipcbus_send_args*args);
extern int ipcbus_sys_method(int bus,const struct ipcbus_reg_args*args);
extern int ipcbus_sys_call(int bus,struct ipcbus_call_args*args);
extern int ipcbus_sys_call_async(int bus,const struct ipcbus_call_args*args);
extern int ipcbus_sys_reply(int bus,const struct ipcbus_reply_args*args);
extern int ipcbus_sys_recv(int bus,const struct ipcbus_recv_args*args);
extern int ipcbus_sys_ctl(int fd,uint32_t op,void*arg);
#endif
#endif
