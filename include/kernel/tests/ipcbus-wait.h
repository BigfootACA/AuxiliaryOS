/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TESTS_IPCBUS_WAIT_H
#define _KERNEL_TESTS_IPCBUS_WAIT_H
#include<kernel/tests/selftest.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/core/kernel.h>
#include<errno.h>

static inline int selftest_recv_checked(ipcbus_kconn*conn,const uint32_t*release,
	size_t nrelease,struct ipcbus_recv_ent*ents,size_t cap,size_t*count,
	const char*condition,const char*file,unsigned line){
	int limit=(int)selftest_wait_budget();
	int result=ipcbus_kconn_recv(conn,release,nrelease,ents,cap,limit,count);
	if(result==ETIMEDOUT||(!result&&cap&&(!count||!*count)))
		panic("selftest wait failed: IPCBUS receive in %s at %s:%u; last result=%d count=%zu cap=%zu limit=%d ms",
			condition,file,line,result,count?*count:0,cap,limit);
	return result;
}
#define selftest_wait_recv(conn,release,nrelease,ents,cap,count) \
	selftest_recv_checked((conn),(release),(nrelease),(ents),(cap),(count),__func__,__FILE__,__LINE__)

static inline int selftest_call_checked(ipcbus_kconn*conn,const char*path,const char*name,
	const void*data,size_t len,void*reply,size_t cap,size_t*reply_len,int*status,int ms,
	const char*file,unsigned line){
	int limit=ms>0?ms:(int)selftest_wait_budget();
	int result=ipcbus_kconn_call(conn,path,name,data,len,reply,cap,reply_len,status,limit);
	if(ms<=0&&result==ETIMEDOUT)
		panic("selftest wait failed: IPCBUS reply %s/%s at %s:%u; last result=%d reply_received=0 limit=%d ms",
			path,name,file,line,result,limit);
	return result;
}
#define selftest_wait_call(conn,path,name,data,len,reply,cap,reply_len,status,ms) \
	selftest_call_checked((conn),(path),(name),(data),(len),(reply),(cap),(reply_len),(status),(ms),__FILE__,__LINE__)
#endif
