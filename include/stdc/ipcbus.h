/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS with callbacks, on top of <sys/ipcbus.h>
 *
 *   int bus=ipcbus_create();
 *   int ch=ipcbus_create_channel(bus,"/kernel/device/test_folder","TestChannel");
 *   int sub=ipcbus_subscribe(bus,"/kernel/device/test_folder","TestChannel",on_event,NULL);
 *   ipcbus_send_channel(ch,&(ipcbus_data){.data="hi",.len=2});
 *   int m=ipcbus_create_method(bus,"/desktop/session0/shell","Open",on_open,NULL);
 *   ipcbus_call_method(bus,"/desktop/session0/shell","Open",&data,&result);
 *   int call=ipcbus_call_method_async(bus,"/desktop/session0/shell","Open",&data,on_done,NULL);
 *   while(ipcbus_poll(bus,-1)>=0);
 *
 * Every handle is a descriptor; ipcbus_close undoes one, ipcbus_destroy the
 * whole bus. Callbacks run inside ipcbus_poll, on the thread calling it,
 * and the message they get, data and descriptor numbers included, stays
 * valid only until they return: copy what has to live longer. Descriptors
 * passed with a message are the callback's to close.
 *
 * One bus belongs to one thread at a time; the calls here do no locking.
 */
#ifndef _IPCBUS_H
#define _IPCBUS_H
#ifdef USER
#include<stdint.h>
#include<stddef.h>
#include<sys/types.h>
#include<sys/ipcbus.h>

// how long a call waits for its answer unless told otherwise
#define IPCBUS_DEFAULT_TIMEOUT_MS 25000

// something to send: bytes and descriptors, either may be empty
typedef struct ipcbus_data{
	const void*data;
	size_t len;
	const int*fds;
	unsigned nfds;
}ipcbus_data;

// what a callback is handed
typedef struct ipcbus_message{
	// IPCBUS_MSG_*
	uint32_t type;
	const void*data;
	size_t len;
	const int*fds;
	unsigned nfds;
	// the sender, 0 for the kernel
	pid_t pid;
	pid_t tgid;
	pid_t sid;
	// EVENT: the channel's sequence number
	uint64_t seq;
	// REPLY: what the method answered
	int32_t status;
	// REPLY: 0, or why the call failed (ETIMEDOUT, ECONNRESET, ...)
	int error;
	// LOST: events dropped since the last LOST
	uint64_t lost;
}ipcbus_message;

// a synchronous call's answer: set buf and cap, the rest is filled in
typedef struct ipcbus_result{
	void*buf;
	size_t cap;
	// the answer: in buf, or, when longer than cap, in the bus's pool
	const void*data;
	size_t len;
	int32_t status;
	int fds[IPCBUS_MAX_FDS];
	unsigned nfds;
	// nonzero when data is in the pool: give it back with ipcbus_result_release
	uint32_t handle;
	// 0 waits IPCBUS_DEFAULT_TIMEOUT_MS, less than 0 waits forever
	int timeout_ms;
}ipcbus_result;

// an incoming call, valid during the method callback unless deferred
typedef struct ipcbus_call ipcbus_call;

/*
 * A subscription callback sees EVENT, and LOST, UP and HANGUP about the
 * channel. A method callback answers with ipcbus_reply, or returns a
 * status that is sent with an empty answer, or defers the call to answer
 * later. An async callback gets the REPLY; its handle is closed after.
 */
typedef void(*ipcbus_event_cb)(int bus,int sub,const ipcbus_message*msg,void*userdata);
typedef int32_t(*ipcbus_method_cb)(int bus,ipcbus_call*call,const ipcbus_message*msg,void*userdata);
typedef void(*ipcbus_done_cb)(int bus,int async,const ipcbus_message*msg,void*userdata);

extern int ipcbus_create(void);
extern int ipcbus_create_ex(uint32_t flags,uint32_t pool_size);
extern int ipcbus_destroy(int bus);
// dispatch what has arrived; the number of callbacks run, or -1
extern int ipcbus_poll(int bus,int timeout_ms);
extern int ipcbus_close(int handle);

extern int ipcbus_create_channel(int bus,const char*path,const char*name);
extern int ipcbus_send_channel(int channel,const ipcbus_data*event);
extern int ipcbus_subscribe(int bus,const char*path,const char*name,ipcbus_event_cb cb,void*userdata);

extern int ipcbus_create_method(int bus,const char*path,const char*name,ipcbus_method_cb cb,void*userdata);
extern int ipcbus_reply(ipcbus_call*call,int32_t status,const ipcbus_data*answer);
// keep a call past its callback; the pointer returned is what to answer
extern ipcbus_call*ipcbus_defer(ipcbus_call*call);
// the id of a call, which ipcbus_sys_reply also takes
extern uint64_t ipcbus_call_id(const ipcbus_call*call);

extern int ipcbus_call_method(int bus,const char*path,const char*name,const ipcbus_data*data,ipcbus_result*result);
extern void ipcbus_result_release(int bus,ipcbus_result*result);
extern int ipcbus_call_method_async(int bus,const char*path,const char*name,const ipcbus_data*data,ipcbus_done_cb cb,void*userdata);
// for later asynchronous calls on this bus, as ipcbus_result.timeout_ms
extern void ipcbus_set_timeout(int bus,int timeout_ms);
#endif
#endif
