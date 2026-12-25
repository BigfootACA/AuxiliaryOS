/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AF_VSOCK local endpoint self-test.
 */

#define TAG "network-selftest"
#include<kernel/tests/selftest.h>
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<poll.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<sys/time.h>
#include<vm_sockets.h>
#include<kernel/fs/filesystem.h>
#include<kernel/net/socket.h>
#include<kernel/net/vsock.h>
#include <kernel/task/poll.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task.h>
#include<kernel/mm/vma.h>
#include"network-selftest-private.h"

static bool vsock_test_defer_connect;
static int vsock_test_connect_error;
static uint32_t vsock_test_last_connect_port;
static vsock_transport_endpoint*vsock_test_connect_endpoint;
// holds the endpoint past its connection, as a packet that is being taken in does
static poll_table*vsock_test_connect_table;

static int vsock_test_transport_connect(vsock_transport_endpoint*endpoint){
	const sockaddr_vm*local=vsock_transport_local(endpoint);
	socket*sock=vsock_transport_socket(endpoint);
	if(vsock_test_connect_table&&sock)(void)sock->ops->poll(sock,vsock_test_connect_table);
	vsock_test_last_connect_port=local?local->svm_port:VMADDR_PORT_ANY;
	vsock_test_connect_endpoint=endpoint;
	if(vsock_test_defer_connect)return 0;
	return vsock_transport_set_connected(endpoint,vsock_test_connect_error);
}

static int vsock_test_interrupt_connect(void*arg){
	task_msleep(1U);
	return vsock_transport_set_connected(arg,EINTR);
}

#define VSOCK_TEST_LOCAL_CID 42U

static uint32_t vsock_test_local_cid=VSOCK_TEST_LOCAL_CID;

static uint32_t vsock_test_transport_local_cid(void){
	return vsock_test_local_cid;
}

static uint32_t vsock_test_accept_buffer_size;
static file*vsock_test_accept_close_listener;
static bool vsock_test_accept_closed_listener;

static int vsock_test_transport_accept(vsock_transport_endpoint*endpoint){
	vsock_test_accept_buffer_size=vsock_transport_buffer_size(endpoint);
	if(vsock_test_accept_close_listener){
		file_unref(vsock_test_accept_close_listener);
		vsock_test_accept_close_listener=NULL;
		vsock_test_accept_closed_listener=true;
	}
	return 0;
}

static bool vsock_test_close_detached;
static unsigned vsock_test_cancel_count;
static unsigned vsock_test_close_count;

static void vsock_test_transport_close(vsock_transport_endpoint*endpoint){
	vsock_test_close_detached=vsock_transport_socket(endpoint)==NULL;
	vsock_test_close_count++;
}

static int vsock_test_transport_cancel(vsock_transport_endpoint*endpoint){
	(void)endpoint;
	vsock_test_cancel_count++;
	return 0;
}

#define VSOCK_TEST_MAX_SENDS 8U
#define VSOCK_TEST_SEND_DATA_SIZE 32U

static unsigned vsock_test_send_count;
static size_t vsock_test_send_lengths[VSOCK_TEST_MAX_SENDS];
static uint32_t vsock_test_send_flags[VSOCK_TEST_MAX_SENDS];
static bool vsock_test_send_reserved[VSOCK_TEST_MAX_SENDS];
static uint8_t vsock_test_send_data[VSOCK_TEST_SEND_DATA_SIZE];
static size_t vsock_test_send_bytes;
static int vsock_test_send_error;
static int vsock_test_reserve_error;
static size_t vsock_test_reserved_frames;
static size_t vsock_test_reserve_calls;
static size_t vsock_test_reserve_requested;
static size_t vsock_test_release_calls;
static size_t vsock_test_released_frames;
static size_t vsock_test_unsent_bytes;
static unsigned vsock_test_unsent_count;
static bool vsock_test_writable=true;
static unsigned vsock_test_shutdown_count;
static int vsock_test_shutdown_how;
static int vsock_test_shutdown_error;

static void vsock_test_send_reset(void){
	vsock_test_send_count=0;
	vsock_test_send_bytes=0;
	memzero(vsock_test_send_lengths,sizeof(vsock_test_send_lengths));
	memzero(vsock_test_send_flags,sizeof(vsock_test_send_flags));
	memzero(vsock_test_send_reserved,sizeof(vsock_test_send_reserved));
	memzero(vsock_test_send_data,sizeof(vsock_test_send_data));
	vsock_test_reserve_calls=0;
	vsock_test_reserve_requested=0;
	vsock_test_release_calls=0;
	vsock_test_released_frames=0;
}

static int vsock_test_transport_reserve(size_t frames){
	vsock_test_reserve_calls++;
	vsock_test_reserve_requested=frames;
	if(vsock_test_reserve_error)return vsock_test_reserve_error;
	vsock_test_reserved_frames+=frames;
	return 0;
}

static void vsock_test_transport_release(size_t frames){
	vsock_test_release_calls++;
	vsock_test_released_frames+=frames;
	vsock_test_reserved_frames-=MIN(frames,vsock_test_reserved_frames);
}

static int vsock_test_transport_send(
	vsock_transport_endpoint*endpoint,const void*data,size_t length,
	uint32_t flags,bool reserved
){
	(void)endpoint;
	if(vsock_test_send_error)return vsock_test_send_error;
	if(reserved){
		if(!vsock_test_reserved_frames)RET(EINVAL);
		vsock_test_reserved_frames--;
	}
	if(vsock_test_send_count<VSOCK_TEST_MAX_SENDS){
		vsock_test_send_lengths[vsock_test_send_count]=length;
		vsock_test_send_flags[vsock_test_send_count]=flags;
		vsock_test_send_reserved[vsock_test_send_count]=reserved;
	}
	vsock_test_send_count++;
	if(
		data&&vsock_test_send_bytes<=VSOCK_TEST_SEND_DATA_SIZE&&
		length<=VSOCK_TEST_SEND_DATA_SIZE-vsock_test_send_bytes
	){
		memcpy(vsock_test_send_data+vsock_test_send_bytes,data,length);
		vsock_test_send_bytes+=length;
	}
	return 0;
}

static unsigned vsock_test_credit_updates;
static uint32_t vsock_test_forward_count;
static uint32_t vsock_test_credit_buffer_size;
static uint32_t vsock_test_credit_state_forward_count;

static int vsock_test_transport_credit(
	vsock_transport_endpoint*endpoint,uint32_t fwd_count
){
	vsock_test_credit_updates++;
	vsock_test_forward_count=fwd_count;
	if(vsock_transport_credit_state(
		endpoint,&vsock_test_credit_buffer_size,
		&vsock_test_credit_state_forward_count
	)!=0){
		vsock_test_credit_buffer_size=UINT32_MAX;
		vsock_test_credit_state_forward_count=UINT32_MAX;
	}
	return 0;
}

static int vsock_test_transport_unsent_bytes(
	vsock_transport_endpoint*endpoint,size_t*out
){
	(void)endpoint;
	if(unlikely(!out))RET(EINVAL);
	__atomic_add_fetch(&vsock_test_unsent_count,1U,__ATOMIC_ACQ_REL);
	*out=__atomic_load_n(&vsock_test_unsent_bytes,__ATOMIC_ACQUIRE);
	return 0;
}

static bool vsock_test_transport_writable(void){
	return vsock_test_writable;
}

static int vsock_test_linger_release(void*arg){
	file_unref(arg);
	return 0;
}

static int vsock_test_transport_shutdown(
	vsock_transport_endpoint*endpoint,int how
){
	(void)endpoint;
	vsock_test_shutdown_count++;
	vsock_test_shutdown_how=how;
	return vsock_test_shutdown_error;
}

static const vsock_transport_ops vsock_test_transport={
	.name="test",
	.get_local_cid=vsock_test_transport_local_cid,
	.connect=vsock_test_transport_connect,
	.accept=vsock_test_transport_accept,
	.reserve=vsock_test_transport_reserve,
	.release=vsock_test_transport_release,
	.send=vsock_test_transport_send,
	.credit=vsock_test_transport_credit,
	.cancel=vsock_test_transport_cancel,
	.unsent_bytes=vsock_test_transport_unsent_bytes,
	.writable=vsock_test_transport_writable,
	.shutdown=vsock_test_transport_shutdown,
	.close=vsock_test_transport_close,
	.max_payload=4U,
};

static int vsock_test_buffer_set(
	file*fo,int option,uint64_t value,size_t length
){
	socket_buffer buffer={
		.address=(uintn_t)&value,
		.length=length,
	};
	return socket_setsockopt(socket_from_file(fo),AF_VSOCK,option,&buffer);
}

static bool vsock_test_buffer_equals(file*fo,int option,uint64_t expected){
	uint64_t value=0;
	socket_buffer buffer={
		.address=(uintn_t)&value,
		.length=sizeof(value),
	};
	socklen_t length=sizeof(value);
	return socket_getsockopt(
		socket_from_file(fo),AF_VSOCK,option,&buffer,&length
	)==0&&length==sizeof(value)&&value==expected;
}

static bool vsock_test_ioctl_equals(file*fo,uint64_t action,int expected){
	int value=-1;
	intn_t result=-1;
	return file_ioctl(
		fo,action,(uint64_t)(uintn_t)&value,NULL,&result
	)==0&&result==0&&value==expected;
}

static int network_selftest_vsock_buffer_options(void){
	file*options=NULL;
	uint64_t value=0;
	socket_buffer buffer={
		.address=(uintn_t)&value,
		.length=sizeof(value),
	};
	socklen_t length;
	int queue_bytes=0;
	intn_t ioctl_result=-1;
	int failed=0;
	#define check(_condition,_message) NETWORK_SELFTEST_CHECK(failed,_condition,_message)
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&options)==0,
		"create an AF_VSOCK buffer option socket"
	);
	if(options){
		check(
			file_ioctl(
				options,SIOCINQ,(uint64_t)(uintn_t)&queue_bytes,
				NULL,&ioctl_result
			)==EOPNOTSUPP&&file_ioctl(
				options,SIOCOUTQ,(uint64_t)(uintn_t)&queue_bytes,
				NULL,&ioctl_result
			)==EOPNOTSUPP,
			"reject AF_VSOCK queue-length ioctls before transport assignment"
		);
		check(
			vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_SIZE,256U*1024U
			)&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_MIN_SIZE,128U
			)&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_MAX_SIZE,256U*1024U
			),
			"read the Linux-compatible AF_VSOCK buffer defaults"
		);
		length=sizeof(value)-1U;
		check(
			vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_SIZE,4096U,sizeof(value)-1U
			)==EINVAL&&socket_getsockopt(
				socket_from_file(options),AF_VSOCK,SO_VM_SOCKETS_BUFFER_SIZE,
				&buffer,&length
			)==EINVAL,
			"require 64-bit AF_VSOCK buffer option payloads"
		);
		check(
			vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_SIZE,64U,sizeof(value)
			)==0&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_SIZE,128U
			),
			"clamp the AF_VSOCK buffer size to its minimum"
		);
		check(
			vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_MIN_SIZE,4096U,sizeof(value)
			)==0&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_MIN_SIZE,4096U
			)&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_SIZE,4096U
			),
			"reclamp the AF_VSOCK buffer after raising its minimum"
		);
		check(
			vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_MAX_SIZE,2048U,sizeof(value)
			)==0&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_MAX_SIZE,2048U
			)&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_SIZE,2048U
			),
			"reclamp the AF_VSOCK buffer after lowering its maximum"
		);
		check(
			vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_MIN_SIZE,128U,sizeof(value)
			)==0&&vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_MAX_SIZE,32768U,sizeof(value)
			)==0&&vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_SIZE,65536U,sizeof(value)
			)==0&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_SIZE,32768U
			),
			"clamp an AF_VSOCK buffer assignment to its maximum"
		);
		check(
			vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_MAX_SIZE,
				(uint64_t)UINT32_MAX+4096U,sizeof(value)
			)==0&&vsock_test_buffer_set(
				options,SO_VM_SOCKETS_BUFFER_SIZE,
				(uint64_t)UINT32_MAX+4096U,sizeof(value)
			)==0&&vsock_test_buffer_equals(
				options,SO_VM_SOCKETS_BUFFER_SIZE,
				(uint64_t)UINT32_MAX+4096U
			),
			"preserve a 64-bit AF_VSOCK buffer size before transport assignment"
		);
		file_unref(options);
	}
	#undef check
	return failed;
}

static int network_selftest_vsock_connect_timeout(
	const socket_address*address,const sockaddr_vm*remote
){
	struct{
		long tv_sec;
		long tv_usec;
	}old_timeout={.tv_usec=7000},old_result={0};
	struct{
		int64_t tv_sec;
		int64_t tv_usec;
	}new_timeout={.tv_usec=5000},new_result={0};
	file*options=NULL,*blocking=NULL,*nonblocking=NULL,*interrupted=NULL,*reentered=NULL,*closing=NULL;
	socket_buffer value;
	socklen_t length;
	uint32_t blocking_port=VMADDR_PORT_ANY,nonblocking_port=VMADDR_PORT_ANY;
	uint32_t interrupted_port=VMADDR_PORT_ANY;
	uint32_t reentered_port=VMADDR_PORT_ANY;
	uint32_t closing_port=VMADDR_PORT_ANY;
	uint32_t events=0;
	int socket_error=0,failed=0;
	#define check(_condition,_message) NETWORK_SELFTEST_CHECK(failed,_condition,_message)
	vsock_test_cancel_count=0;
	vsock_test_connect_error=0;
	vsock_test_connect_endpoint=NULL;
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&options)==0,
		"create an AF_VSOCK timeout option socket"
	);
	if(options){
		value=(socket_buffer){
			.address=(uintn_t)&new_result,
			.length=sizeof(new_result),
		};
		length=sizeof(new_result);
		check(
			socket_getsockopt(
				socket_from_file(options),AF_VSOCK,
				SO_VM_SOCKETS_CONNECT_TIMEOUT,&value,&length
			)==0&&length==sizeof(new_result)&&new_result.tv_sec==2&&
			new_result.tv_usec==0,
			"read the default AF_VSOCK connection timeout"
		);
		value=(socket_buffer){
			.address=(uintn_t)&old_timeout,
			.length=sizeof(old_timeout),
		};
		check(
			socket_setsockopt(
				socket_from_file(options),AF_VSOCK,
				SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD,&value
			)==0,
			"set the old-timeval AF_VSOCK connection timeout"
		);
		value=(socket_buffer){
			.address=(uintn_t)&old_result,
			.length=sizeof(old_result),
		};
		length=sizeof(old_result);
		check(
			socket_getsockopt(
				socket_from_file(options),AF_VSOCK,
				SO_VM_SOCKETS_CONNECT_TIMEOUT_OLD,&value,&length
			)==0&&length==sizeof(old_result)&&old_result.tv_sec==0&&
			old_result.tv_usec==7000,
			"read the old-timeval AF_VSOCK connection timeout"
		);
		value=(socket_buffer){
			.address=(uintn_t)&new_timeout,
			.length=sizeof(new_timeout),
		};
		check(
			socket_setsockopt(
				socket_from_file(options),AF_VSOCK,
				SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW,&value
			)==0,
			"set the time64 AF_VSOCK connection timeout"
		);
		value=(socket_buffer){
			.address=(uintn_t)&new_result,
			.length=sizeof(new_result),
		};
		length=sizeof(new_result);
		check(
			socket_getsockopt(
				socket_from_file(options),AF_VSOCK,
				SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW,&value,&length
			)==0&&length==sizeof(new_result)&&new_result.tv_sec==0&&
			new_result.tv_usec==5000,
			"read the time64 AF_VSOCK connection timeout"
		);
		new_timeout.tv_usec=1000000;
		value=(socket_buffer){
			.address=(uintn_t)&new_timeout,
			.length=sizeof(new_timeout),
		};
		check(
			socket_setsockopt(
				socket_from_file(options),AF_VSOCK,
				SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW,&value
			)==ERANGE,
			"reject an invalid AF_VSOCK connection timeout"
		);
	}
	new_timeout.tv_sec=0;
	new_timeout.tv_usec=2000;
	value=(socket_buffer){
		.address=(uintn_t)&new_timeout,
		.length=sizeof(new_timeout),
	};
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM,0,&blocking)==0&&
		socket_setsockopt(
			socket_from_file(blocking),AF_VSOCK,
			SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW,&value
		)==0,
		"configure a blocking AF_VSOCK connection timeout"
	);
	if(blocking){
		wait_queue*queues[3]={0};
		void*owners[3]={0};
		poll_owner_get_t owner_get[3]={0};
		poll_owner_put_t owner_put[3]={0};
		poll_table held={
			.queues=queues,.owners=owners,.owner_get=owner_get,.owner_put=owner_put,
			.capacity=ARRAY_SIZE(queues),
		};
		vsock_test_defer_connect=true;
		vsock_test_connect_table=&held;
		check(
			socket_connect(socket_from_file(blocking),address,0)==ETIMEDOUT&&
			vsock_test_cancel_count==1U,
			"expire a blocking AF_VSOCK connection"
		);
		vsock_test_connect_table=NULL;
		check(
			held.count&&!held.error&&!vsock_transport_socket(vsock_test_connect_endpoint),
			"a failed AF_VSOCK connection lets go of its socket"
		);
		poll_table_release(&held);
		blocking_port=vsock_test_last_connect_port;
		check(
			blocking_port!=VMADDR_PORT_ANY&&vsock_transport_rx(
				remote->svm_cid,remote->svm_port,VSOCK_TEST_LOCAL_CID,
				blocking_port,1U,VSOCK_TRANSPORT_OP_RESPONSE,0,16U,0,NULL,0
			)==ENOENT,
			"reject a response after a blocking AF_VSOCK timeout"
		);
		vsock_test_defer_connect=false;
		check(
			socket_connect(socket_from_file(blocking),address,0)==0,
			"retry a blocking AF_VSOCK socket after timeout"
		);
	}
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&nonblocking)==0&&
		socket_setsockopt(
			socket_from_file(nonblocking),AF_VSOCK,
			SO_VM_SOCKETS_CONNECT_TIMEOUT_NEW,&value
		)==0,
		"configure a nonblocking AF_VSOCK connection timeout"
	);
	if(nonblocking){
		vsock_test_defer_connect=true;
		check(
			socket_connect(
				socket_from_file(nonblocking),address,SOCK_NONBLOCK
			)==EINPROGRESS,
			"start a nonblocking AF_VSOCK connection timeout"
		);
		nonblocking_port=vsock_test_last_connect_port;
		selftest_wait_while(!has_bit(events,POLLERR)){
			task_msleep(1U);
			events=file_poll(nonblocking,NULL);
		}
		value=(socket_buffer){
			.address=(uintn_t)&socket_error,
			.length=sizeof(socket_error),
		};
		length=sizeof(socket_error);
		check(
			has_bit(events,POLLERR)&&has_bit(events,POLLHUP)&&
			has_bit(events,POLLOUT)&&has_bit(events,POLLWRNORM)&&
			socket_getsockopt(
				socket_from_file(nonblocking),SOL_SOCKET,SO_ERROR,&value,&length
			)==0&&socket_error==ETIMEDOUT&&vsock_test_cancel_count==2U,
			"publish an asynchronous AF_VSOCK timeout through poll and SO_ERROR"
		);
		check(
			nonblocking_port!=VMADDR_PORT_ANY&&vsock_transport_rx(
				remote->svm_cid,remote->svm_port,VSOCK_TEST_LOCAL_CID,
				nonblocking_port,1U,VSOCK_TRANSPORT_OP_RESPONSE,0,16U,0,NULL,0
			)==ENOENT,
			"reject a response after a nonblocking AF_VSOCK timeout"
		);
		vsock_test_defer_connect=false;
		check(
			socket_connect(
				socket_from_file(nonblocking),address,SOCK_NONBLOCK
			)==0,
			"retry a nonblocking AF_VSOCK socket after consuming its timeout"
		);
	}
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM,0,&interrupted)==0,
		"create an interruptible AF_VSOCK connection"
	);
	if(interrupted){
		unsigned cancel_before=vsock_test_cancel_count;
		vsock_test_connect_error=EINTR;
		check(
			socket_connect(socket_from_file(interrupted),address,0)==EINTR&&
			vsock_test_cancel_count==cancel_before+1U,
			"cancel an interrupted AF_VSOCK connection"
		);
		interrupted_port=vsock_test_last_connect_port;
		check(
			interrupted_port!=VMADDR_PORT_ANY&&vsock_transport_rx(
				remote->svm_cid,remote->svm_port,VSOCK_TEST_LOCAL_CID,
				interrupted_port,1U,VSOCK_TRANSPORT_OP_RESPONSE,0,16U,0,NULL,0
			)==ENOENT,
			"reject a response after an interrupted AF_VSOCK connection"
		);
		vsock_test_connect_error=0;
		check(
			socket_connect(socket_from_file(interrupted),address,0)==0,
			"retry an interrupted AF_VSOCK socket"
		);
	}
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&reentered)==0,
		"create a repeated AF_VSOCK connection"
	);
	if(reentered){
		task*interrupt_task=NULL;
		unsigned cancel_before=vsock_test_cancel_count;
		int start_result=EINVAL;
		bool started=false;
		vsock_test_defer_connect=true;
		check(
			socket_connect(
				socket_from_file(reentered),address,SOCK_NONBLOCK
			)==EINPROGRESS&&vsock_test_connect_endpoint!=NULL,
			"start a repeated AF_VSOCK connection"
		);
		reentered_port=vsock_test_last_connect_port;
		if(vsock_test_connect_endpoint){
			interrupt_task=task_create_kernel_ex(
				"vsock-connect-error",vsock_test_interrupt_connect,
				vsock_test_connect_endpoint,TASK_PRIORITY_DEFAULT,false
			);
			if(interrupt_task)start_result=task_start(interrupt_task);
		}
		check(
			interrupt_task&&start_result==0,
			"start an AF_VSOCK connect-error worker"
		);
		if(interrupt_task&&!start_result){
			started=true;
			check(
				socket_connect(socket_from_file(reentered),address,0)==EINTR&&
				vsock_test_cancel_count==cancel_before+1U,
				"cancel a repeated interrupted AF_VSOCK connection"
			);
			check(
				task_join(interrupt_task,NULL)==0,
				"join an AF_VSOCK connect-error worker"
			);
		}else if(interrupt_task)task_free(interrupt_task);
		vsock_test_defer_connect=false;
		if(started){
			check(
				reentered_port!=VMADDR_PORT_ANY&&vsock_transport_rx(
					remote->svm_cid,remote->svm_port,VSOCK_TEST_LOCAL_CID,
					reentered_port,1U,VSOCK_TRANSPORT_OP_RESPONSE,0,16U,0,NULL,0
				)==ENOENT,
				"reject a response after a repeated interrupted AF_VSOCK connection"
			);
			check(
				socket_connect(socket_from_file(reentered),address,0)==0,
				"retry a repeated interrupted AF_VSOCK socket"
			);
		}
	}
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&closing)==0,
		"create an AF_VSOCK connection-close socket"
	);
	if(closing){
		unsigned cancel_before=vsock_test_cancel_count;
		unsigned close_before=vsock_test_close_count;
		vsock_test_defer_connect=true;
		check(
			socket_connect(
				socket_from_file(closing),address,SOCK_NONBLOCK
			)==EINPROGRESS,
			"start an AF_VSOCK connection before close"
		);
		closing_port=vsock_test_last_connect_port;
		vsock_test_close_detached=false;
		file_unref(closing);
		closing=NULL;
		check(
			vsock_test_cancel_count==cancel_before+1U&&
			vsock_test_close_count==close_before+1U&&
			vsock_test_close_detached&&closing_port!=VMADDR_PORT_ANY&&
			vsock_transport_rx(
				remote->svm_cid,remote->svm_port,VSOCK_TEST_LOCAL_CID,
				closing_port,1U,VSOCK_TRANSPORT_OP_RESPONSE,0,16U,0,NULL,0
			)==ENOENT,
			"cancel an AF_VSOCK connection when its socket closes"
		);
	}
	vsock_test_defer_connect=false;
	vsock_test_connect_error=0;
	vsock_test_connect_endpoint=NULL;
	if(closing)file_unref(closing);
	if(reentered)file_unref(reentered);
	if(interrupted)file_unref(interrupted);
	if(nonblocking)file_unref(nonblocking);
	if(blocking)file_unref(blocking);
	if(options)file_unref(options);
	#undef check
	return failed;
}

static int network_selftest_vsock_listen_state(const socket_address*remote){
	sockaddr_vm bind_value={
		.svm_family=AF_VSOCK,
		.svm_cid=VMADDR_CID_ANY,
		.svm_port=61050U,
	};
	sockaddr_vm probe_value={
		.svm_family=AF_VSOCK,
		.svm_cid=VMADDR_CID_LOCAL,
		.svm_port=61050U,
	};
	socket_address bind_address={.length=sizeof(bind_value)};
	socket_address probe_address={.length=sizeof(probe_value)};
	file*client=NULL,*probe=NULL;
	int failed=0,r=EINVAL;
	#define check(_condition,_message) NETWORK_SELFTEST_CHECK(failed,_condition,_message)
	memcpy(bind_address.data,&bind_value,sizeof(bind_value));
	memcpy(probe_address.data,&probe_value,sizeof(probe_value));
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&client)==0,
		"create a bound AF_VSOCK listen-state client"
	);
	if(client){
		r=socket_bind(socket_from_file(client),&bind_address);
		if(!r)r=socket_connect(socket_from_file(client),remote,SOCK_NONBLOCK);
		check(!r,"bind and connect an AF_VSOCK listen-state client");
		if(!r){
			check(
				socket_listen(socket_from_file(client),1)==EINVAL,
				"reject listen on a connected AF_VSOCK endpoint"
			);
			check(
				socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&probe)==0&&
				socket_connect(
					socket_from_file(probe),&probe_address,SOCK_NONBLOCK
				)==ECONNREFUSED,
				"preserve the non-listening local endpoint after rejected AF_VSOCK listen"
			);
		}
	}
	if(probe)file_unref(probe);
	if(client)file_unref(client);
	#undef check
	return failed;
}

static int network_selftest_vsock_transport_reset(void){
	struct sockaddr_vm bind_address={
		.svm_family=AF_VSOCK,
		.svm_cid=VSOCK_TEST_LOCAL_CID,
		.svm_port=VMADDR_PORT_ANY,
		.svm_flags=VMADDR_FLAG_TO_HOST,
	};
	struct sockaddr_vm remote_address={
		.svm_family=AF_VSOCK,
		.svm_cid=VMADDR_CID_HOST,
		.svm_port=52001U,
		.svm_flags=VMADDR_FLAG_TO_HOST,
	};
	struct sockaddr_vm client_address,client_peer_address,reset_client_address;
	struct sockaddr_vm listener_address,accepted_address,pending_address;
	struct sockaddr_vm pending_invalid_value=remote_address;
	socket_address address={.length=sizeof(remote_address)+8U};
	socket_address pending_invalid_address=address;
	socket_address client_local={0},client_peer={0},reset_local={0};
	socket_address pending_peer={0};
	socket_address local={0},accepted_local={0},pending_local={0};
	file*client=NULL,*bind_probe=NULL,*routed_client=NULL,*linger_client=NULL,*shutdown_client=NULL;
	file*reset_client=NULL;
	file*listener=NULL;
	file*accepted=NULL,*device=NULL,*pending_client=NULL;
	socket_message zero_message={0};
	socket_buffer option;
	socklen_t option_length;
	static const uint8_t payload[]={1U,2U,3U,4U,5U};
	uint8_t eof_output=0;
	size_t transferred=0;
	int socket_error=0;
	uint32_t events,local_cid=VMADDR_CID_ANY;
	intn_t ioctl_result=-1;
	int failed=0,r;
	bool registered=false;
	#define check(_condition,_message) NETWORK_SELFTEST_CHECK(failed,_condition,_message)
	vsock_test_writable=true;
	vsock_test_send_error=0;
	r=vsock_transport_register(&vsock_test_transport);
	if(r==EBUSY)return 0;
	check(r==0,"register the AF_VSOCK reset test transport");
	if(r)goto done;
	registered=true;
	check(
		vsock_transport_register(&vsock_test_transport)==EBUSY,
		"reject a second AF_VSOCK transport registration as busy"
	);
	memcpy(address.data,&remote_address,sizeof(remote_address));
	failed+=network_selftest_vsock_buffer_options();
	failed+=network_selftest_vsock_connect_timeout(&address,&remote_address);
	failed+=network_selftest_vsock_listen_state(&address);
	check(file_open(NULL,&device,"/dev/vsock",FILE_READ)==0,"open the Linux-compatible VSOCK control device");
	if(device){
		check(
			file_ioctl(
				device,IOCTL_VM_SOCKETS_GET_LOCAL_CID,
				(uint64_t)(uintn_t)&local_cid,NULL,&ioctl_result
			)==0&&ioctl_result==0&&local_cid==VSOCK_TEST_LOCAL_CID,
			"read the active transport CID through /dev/vsock"
		);
		check(
			file_ioctl(device,IOCTL_VM_SOCKETS_GET_LOCAL_CID,0,NULL,&ioctl_result)==EFAULT,
			"reject an invalid /dev/vsock CID destination"
		);
		check(file_ioctl(device,0,0,NULL,&ioctl_result)==ENOTTY,"reject an unknown /dev/vsock ioctl");
	}
	vsock_test_defer_connect=true;
	pending_invalid_value.svm_flags=0x80U;
	memcpy(
		pending_invalid_address.data,&pending_invalid_value,
		sizeof(pending_invalid_value)
	);
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&pending_client)==0&&
		socket_connect(socket_from_file(pending_client),&address,SOCK_NONBLOCK)==EINPROGRESS&&
		socket_recvmsg(
			socket_from_file(pending_client),&zero_message,&transferred
		)==ENOTCONN&&transferred==0&&
		socket_connect(
			socket_from_file(pending_client),&pending_invalid_address,
			SOCK_NONBLOCK
		)==EALREADY&&
		socket_getname(socket_from_file(pending_client),&pending_local,false)==0&&
		pending_local.length==sizeof(pending_address)&&
		socket_getname(socket_from_file(pending_client),&pending_peer,true)==ENOTCONN,
		"keep one endpoint for a deferred AF_VSOCK connection"
	);
	vsock_test_defer_connect=false;
	if(pending_client&&pending_local.length==sizeof(pending_address)){
		memcpy(&pending_address,pending_local.data,sizeof(pending_address));
		option=(socket_buffer){
			.address=(uintn_t)&socket_error,
			.length=sizeof(socket_error),
		};
		option_length=sizeof(socket_error);
		check(
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,pending_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_RW,0,16U,0,payload,1U
			)==EPROTO&&
			has_bit(file_poll(pending_client,NULL),POLLERR)&&
			has_bit(file_poll(pending_client,NULL),POLLHUP)&&
			socket_getsockopt(
				socket_from_file(pending_client),SOL_SOCKET,SO_ERROR,
				&option,&option_length
			)==0&&socket_error==EPROTO,
			"abort a connecting AF_VSOCK endpoint on an invalid data packet"
		);
	}
	if(pending_client){
		file_unref(pending_client);
		pending_client=NULL;
	}
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&client)==0&&
		socket_connect(socket_from_file(client),&address,SOCK_NONBLOCK)==0&&
		socket_connect(socket_from_file(client),&address,SOCK_NONBLOCK)==EISCONN&&
		socket_getname(socket_from_file(client),&client_local,false)==0&&
		client_local.length==sizeof(client_address)&&
		socket_getname(socket_from_file(client),&client_peer,true)==0&&
		client_peer.length==sizeof(client_peer_address),
		"complete a synchronous AF_VSOCK transport connection once"
	);
	if(
		client&&client_local.length==sizeof(client_address)&&
		client_peer.length==sizeof(client_peer_address)
	){
		memcpy(&client_address,client_local.data,sizeof(client_address));
		memcpy(&client_peer_address,client_peer.data,sizeof(client_peer_address));
		check(
			client_address.svm_cid==VSOCK_TEST_LOCAL_CID&&
			client_peer_address.svm_cid==remote_address.svm_cid&&
			client_peer_address.svm_port==remote_address.svm_port&&
			client_peer_address.svm_flags==VMADDR_FLAG_TO_HOST,
			"accept an oversized AF_VSOCK address and preserve its routing flag"
		);
		check(
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID+1U,client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_CREDIT_UPDATE,0,16U,0,NULL,0
			)==ENOENT&&!has_bit(file_poll(client,NULL),POLLOUT),
			"reject an AF_VSOCK connected packet for another destination CID"
		);
		{
			sockaddr_vm probe_value={
				.svm_family=AF_VSOCK,
				.svm_cid=VMADDR_CID_ANY,
				.svm_port=client_address.svm_port,
			};
			socket_address probe_address={.length=sizeof(probe_value)};
			memcpy(probe_address.data,&probe_value,sizeof(probe_value));
			check(
				socket_create_file(
					AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&bind_probe
				)==0&&socket_bind(
					socket_from_file(bind_probe),&probe_address
				)==EADDRINUSE,
				"reserve an automatically bound AF_VSOCK transport source port"
			);
		}
		{
			sockaddr_vm invalid_value=remote_address;
			socket_address invalid_address=address;
			invalid_value.svm_flags=0x80U;
			memcpy(invalid_address.data,&invalid_value,sizeof(invalid_value));
			check(
				socket_connect(
					socket_from_file(client),&invalid_address,SOCK_NONBLOCK
				)==EISCONN,
				"prefer AF_VSOCK connected state over unknown address flags"
			);
			invalid_address=address;
			invalid_address.length=sizeof(sockaddr_vm)-1U;
			check(
				socket_connect(
					socket_from_file(client),&invalid_address,SOCK_NONBLOCK
				)==EISCONN,
				"prefer AF_VSOCK connected state over a short address"
			);
			invalid_address.length=sizeof(invalid_address.data)+1U;
			check(
				socket_connect(
					socket_from_file(client),&invalid_address,SOCK_NONBLOCK
				)==EINVAL,
				"reject an AF_VSOCK address larger than socket storage"
			);
		}
		vsock_test_unsent_bytes=7U;
		check(
			vsock_test_ioctl_equals(client,SIOCINQ,0)&&
			vsock_test_ioctl_equals(client,SIOCOUTQ,7)&&
			file_ioctl(client,SIOCINQ,0,NULL,&ioctl_result)==EFAULT,
			"report AF_VSOCK input and output queue lengths through ioctl"
		);
		vsock_test_credit_updates=0;
		vsock_test_forward_count=UINT32_MAX;
		vsock_test_credit_buffer_size=0;
		vsock_test_credit_state_forward_count=UINT32_MAX;
		check(
			vsock_test_buffer_set(
				client,SO_VM_SOCKETS_BUFFER_SIZE,4096U,sizeof(uint64_t)
			)==0&&vsock_test_credit_updates==1U&&
			vsock_test_forward_count==0U&&
			vsock_test_credit_buffer_size==4096U&&
			vsock_test_credit_state_forward_count==0U&&
			vsock_test_buffer_equals(
				client,SO_VM_SOCKETS_BUFFER_SIZE,4096U
			)&&vsock_test_buffer_set(
				client,SO_VM_SOCKETS_BUFFER_SIZE,4096U,sizeof(uint64_t)
			)==0&&vsock_test_credit_updates==1U,
			"publish one AF_VSOCK credit update after changing the receive window"
		);
		vsock_test_send_reset();
		check(
			file_write(client,payload,sizeof(payload),&transferred)==EAGAIN&&
			transferred==0&&vsock_test_send_count==0&&
			!has_bit(file_poll(client,NULL),POLLOUT)&&
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_CREDIT_UPDATE,0,4U,0,NULL,0
			)==0&&has_bit(file_poll(client,NULL),POLLOUT),
			"publish AF_VSOCK write readiness only after peer credit"
		);
		vsock_test_writable=false;
		vsock_test_send_reset();
		check(
			!has_bit(file_poll(client,NULL),POLLOUT)&&
			file_write(client,payload,1U,&transferred)==EAGAIN&&
			transferred==0&&vsock_test_send_count==0,
			"apply AF_VSOCK transport queue backpressure"
		);
		vsock_test_writable=true;
		vsock_transport_tx_complete(&vsock_test_transport);
		check(
			has_bit(file_poll(client,NULL),POLLOUT),
			"restore AF_VSOCK write readiness after TX completion"
		);
		vsock_test_send_error=ENOSPC;
		check(
			file_write(client,payload,1U,&transferred)==EAGAIN&&
			transferred==0&&vsock_test_send_count==0&&
			has_bit(file_poll(client,NULL),POLLOUT),
			"translate a raced AF_VSOCK transport queue exhaustion"
		);
		vsock_test_send_error=0;
		check(
			file_write(client,payload,sizeof(payload),&transferred)==0&&
			transferred==sizeof(payload)-1U&&vsock_test_send_count==1U&&
			vsock_test_send_lengths[0]==sizeof(payload)-1U&&
			!memcmp(vsock_test_send_data,payload,sizeof(payload)-1U)&&
			!has_bit(file_poll(client,NULL),POLLOUT)&&
			file_write(client,payload,1U,&transferred)==EAGAIN,
			"return a partial nonblocking AF_VSOCK stream write at the credit limit"
		);
		vsock_test_credit_updates=0;
		vsock_test_forward_count=UINT32_MAX;
		check(
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_CREDIT_REQUEST,0,4U,4U,NULL,0
			)==0&&vsock_test_credit_updates==1U&&
			vsock_test_forward_count==0U&&
			has_bit(file_poll(client,NULL),POLLOUT)&&
			file_write(client,payload,1U,&transferred)==0&&transferred==1U,
			"resume AF_VSOCK writes and answer peer credit requests"
		);
		vsock_test_send_reset();
		check(
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_CREDIT_UPDATE,0,16U,5U,NULL,0
			)==0&&
			file_write(client,payload,sizeof(payload),&transferred)==0&&
			transferred==sizeof(payload)&&vsock_test_send_count==2U&&
			vsock_test_send_lengths[0]==4U&&vsock_test_send_lengths[1]==1U&&
			vsock_test_send_flags[0]==0&&vsock_test_send_flags[1]==0&&
			!memcmp(vsock_test_send_data,payload,sizeof(payload)),
			"fragment an AF_VSOCK stream write at the transport payload limit"
		);
		{
			uint8_t hinted_payload=0x5aU;
			socket_iovec hinted_iov={
				.base=(uintn_t)&hinted_payload,
				.length=sizeof(hinted_payload),
			};
			socket_message hinted_message={
				.iov=&hinted_iov,
				.iov_count=1,
				.length=sizeof(hinted_payload),
				.flags=MSG_DONTROUTE|MSG_CONFIRM|MSG_MORE|MSG_BATCH,
			};
			vsock_test_send_reset();
			check(
				socket_sendmsg(
					socket_from_file(client),&hinted_message,&transferred
				)==0&&transferred==sizeof(hinted_payload)&&
				vsock_test_send_count==1U&&vsock_test_send_lengths[0]==1U&&
				vsock_test_send_flags[0]==0&&
				vsock_test_send_data[0]==hinted_payload,
				"accept ignored AF_VSOCK stream send hints"
			);
			hinted_message.has_name=true;
			hinted_message.name.length=sizeof(sockaddr_vm);
			vsock_test_send_reset();
			check(
				socket_sendmsg(
					socket_from_file(client),&hinted_message,&transferred
				)==EISCONN&&transferred==0&&vsock_test_send_count==0,
				"reject a destination on a connected AF_VSOCK stream"
			);
		}
		{
			static const uint8_t first_stream_fragment[]={'s','t'};
			static const uint8_t last_stream_fragment[]={'r','e','a'};
			uint8_t peek_output[5]={0},partial_output[3]={0},stream_output[2]={0};
			int receive_lowat=3;
			socket_iovec peek_iov={.base=(uintn_t)peek_output,.length=sizeof(peek_output)};
			socket_iovec partial_iov={.base=(uintn_t)partial_output,.length=sizeof(partial_output)};
			socket_iovec stream_iov={.base=(uintn_t)stream_output,.length=sizeof(stream_output)};
			socket_buffer lowat_option={
				.address=(uintn_t)&receive_lowat,
				.length=sizeof(receive_lowat),
			};
			socket_message peek_message={
				.iov=&peek_iov,
				.iov_count=1,
				.length=sizeof(peek_output),
				.flags=MSG_PEEK,
			};
			socket_message partial_message={
				.iov=&partial_iov,
				.iov_count=1,
				.length=sizeof(partial_output),
				.flags=MSG_WAITALL,
			};
			socket_message stream_message={
				.iov=&stream_iov,
				.iov_count=1,
				.length=sizeof(stream_output),
				.flags=MSG_WAITALL,
				.name={.length=sizeof(sockaddr_vm)},
				.has_name=true,
			};
			vsock_test_credit_updates=0;
			vsock_test_forward_count=UINT32_MAX;
			vsock_test_credit_buffer_size=0;
			vsock_test_credit_state_forward_count=UINT32_MAX;
			check(
				socket_setsockopt(
					socket_from_file(client),SOL_SOCKET,SO_RCVLOWAT,&lowat_option
				)==0&&vsock_transport_rx(
					remote_address.svm_cid,remote_address.svm_port,
					VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_RW,0,16U,5U,
					first_stream_fragment,sizeof(first_stream_fragment)
				)==0&&vsock_test_ioctl_equals(client,SIOCINQ,2)&&
				!has_bit(file_poll(client,NULL),POLLIN)&&
				vsock_transport_rx(
					remote_address.svm_cid,remote_address.svm_port,
					VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_RW,0,16U,5U,
					last_stream_fragment,sizeof(last_stream_fragment)
				)==0&&vsock_test_ioctl_equals(client,SIOCINQ,5)&&
				socket_recvmsg(
					socket_from_file(client),&peek_message,&transferred
				)==0&&transferred==sizeof(peek_output)&&
				!memcmp(peek_output,"strea",sizeof(peek_output))&&
				has_bit(file_poll(client,NULL),POLLIN)&&
				socket_recvmsg(
					socket_from_file(client),&partial_message,&transferred
				)==0&&transferred==sizeof(partial_output)&&
				!memcmp(partial_output,"str",sizeof(partial_output))&&
				vsock_test_ioctl_equals(client,SIOCINQ,2)&&
				vsock_test_credit_updates==1U&&
				vsock_test_forward_count==3U&&
				vsock_test_credit_buffer_size==4096U&&
				vsock_test_credit_state_forward_count==3U&&
				!has_bit(file_poll(client,NULL),POLLIN),
				"apply SO_RCVLOWAT while peeking and partially consuming an AF_VSOCK stream"
			);
			receive_lowat=1;
			check(
				socket_setsockopt(
					socket_from_file(client),SOL_SOCKET,SO_RCVLOWAT,&lowat_option
				)==0&&has_bit(file_poll(client,NULL),POLLIN)&&
				socket_recvmsg(
					socket_from_file(client),&stream_message,&transferred
				)==0&&transferred==sizeof(stream_output)&&
				stream_message.name.length==0&&
				!memcmp(stream_output,"ea",sizeof(stream_output))&&
				vsock_test_credit_updates==2U&&
				vsock_test_forward_count==5U&&
				vsock_test_credit_state_forward_count==5U&&
				vsock_test_ioctl_equals(client,SIOCINQ,0)&&
				!has_bit(file_poll(client,NULL),POLLIN),
				"publish the AF_VSOCK stream remainder after lowering SO_RCVLOWAT"
			);
		}
		{
			socket_iovec shutdown_iov={.base=(uintn_t)payload,.length=1};
			uint8_t shutdown_output=0;
			unsigned close_before=vsock_test_close_count;
			socket_message shutdown_message={
				.iov=&shutdown_iov,
				.iov_count=1,
				.length=1,
				.flags=MSG_NOSIGNAL,
			};
			check(
				has_bit(file_poll(client,NULL),POLLOUT)&&vsock_transport_rx(
					remote_address.svm_cid,remote_address.svm_port,
					VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_RW,0,16U,10U,payload,1U
				)==0&&has_bit(file_poll(client,NULL),POLLIN)&&
				vsock_transport_rx(
					remote_address.svm_cid,remote_address.svm_port,
					VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_SHUTDOWN,VSOCK_TRANSPORT_SHUTDOWN_RCV,
					16U,10U,NULL,0
				)==0&&(events=file_poll(client,NULL))&&
				vsock_test_close_count==close_before&&
				has_bit(events,POLLOUT)&&has_bit(events,POLLWRNORM)&&
				socket_sendmsg(
					socket_from_file(client),&shutdown_message,&transferred
				)==EPIPE&&transferred==0&&
				vsock_transport_rx(
					remote_address.svm_cid,remote_address.svm_port,
					VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_SHUTDOWN,VSOCK_TRANSPORT_SHUTDOWN_SEND,
					16U,10U,NULL,0
				)==0&&(events=file_poll(client,NULL))&&
				vsock_test_close_count==close_before+1U&&
				has_bit(events,POLLRDHUP)&&has_bit(events,POLLHUP)&&
				has_bit(events,POLLIN)&&has_bit(events,POLLOUT)&&
				has_bit(events,POLLWRNORM)&&!has_bit(events,POLLERR)&&
				file_read(client,&shutdown_output,1U,&transferred)==0&&
				transferred==1U&&shutdown_output==payload[0]&&
				(events=file_poll(client,NULL))&&has_bit(events,POLLIN)&&
				has_bit(events,POLLRDNORM)&&
				file_read(client,&shutdown_output,1U,&transferred)==0&&
				transferred==0&&
				vsock_transport_rx(
					remote_address.svm_cid,remote_address.svm_port,
					VSOCK_TEST_LOCAL_CID,client_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_RW,0,16U,10U,payload,1U
				)==ENOENT,
				"apply peer AF_VSOCK shutdown directions and complete full shutdown with RST"
			);
		}
	}
	{
		sockaddr_vm routed_value={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_LOCAL,
			.svm_port=63000U,
			.svm_flags=VMADDR_FLAG_TO_HOST,
		};
		sockaddr_vm routed_peer_value;
		socket_address routed_address={.length=sizeof(routed_value)};
		socket_address routed_peer={0};
		memcpy(routed_address.data,&routed_value,sizeof(routed_value));
		check(
			socket_create_file(
				AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&routed_client
			)==0&&socket_connect(
				socket_from_file(routed_client),&routed_address,SOCK_NONBLOCK
			)==0&&socket_getname(
				socket_from_file(routed_client),&routed_peer,true
			)==0&&routed_peer.length==sizeof(routed_peer_value),
			"route VMADDR_FLAG_TO_HOST through the host transport"
		);
		if(routed_peer.length==sizeof(routed_peer_value)){
			memcpy(&routed_peer_value,routed_peer.data,sizeof(routed_peer_value));
			check(
				routed_peer_value.svm_cid==VMADDR_CID_LOCAL&&
				routed_peer_value.svm_port==routed_value.svm_port&&
				routed_peer_value.svm_flags==VMADDR_FLAG_TO_HOST,
				"publish the forced-host AF_VSOCK peer address"
			);
		}
	}
	check(
		socket_create_file(
			AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&linger_client
		)==0&&socket_connect(
			socket_from_file(linger_client),&address,SOCK_NONBLOCK
		)==0,
		"connect an AF_VSOCK linger test endpoint"
	);
	if(linger_client){
		socket_address linger_local={0};
		struct linger linger={.l_onoff=1,.l_linger=1};
		socket_buffer linger_option={
			.address=(uintn_t)&linger,
			.length=sizeof(linger),
		};
		task*linger_task=NULL;
		int start_result=EINVAL;
		check(
			socket_setsockopt(
				socket_from_file(linger_client),SOL_SOCKET,SO_LINGER,&linger_option
			)==0&&socket_getname(
				socket_from_file(linger_client),&linger_local,false
			)==0&&linger_local.length==sizeof(sockaddr_vm),
			"enable AF_VSOCK close linger"
		);
		if(linger_local.length==sizeof(sockaddr_vm)){
			__atomic_store_n(&vsock_test_unsent_bytes,1U,__ATOMIC_RELEASE);
			__atomic_store_n(&vsock_test_unsent_count,0U,__ATOMIC_RELEASE);
			linger_task=task_create_kernel_ex(
				"vsock-linger",vsock_test_linger_release,linger_client,
				TASK_PRIORITY_DEFAULT,false
			);
			if(linger_task)start_result=task_start(linger_task);
			check(linger_task&&start_result==0,"start an AF_VSOCK lingering close");
			if(linger_task&&!start_result){
				linger_client=NULL;
				selftest_wait_loop("AF_VSOCK linger observes unsent transport data"){
					if(__atomic_load_n(
						&vsock_test_unsent_count,__ATOMIC_ACQUIRE
					))break;
					task_msleep(1U);
				}
				__atomic_store_n(&vsock_test_unsent_bytes,0U,__ATOMIC_RELEASE);
				vsock_transport_tx_complete(&vsock_test_transport);
				check(
					task_join(linger_task,NULL)==0&&
					__atomic_load_n(
						&vsock_test_unsent_count,__ATOMIC_ACQUIRE
					)>=2U,
					"wake AF_VSOCK close linger after transport TX completion"
				);
			}else if(linger_task)task_free(linger_task);
			if(linger_client)
				__atomic_store_n(&vsock_test_unsent_bytes,0U,__ATOMIC_RELEASE);
		}
	}
	vsock_test_shutdown_count=0;
	vsock_test_shutdown_how=-1;
	vsock_test_shutdown_error=0;
	check(
		socket_create_file(
			AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&shutdown_client
		)==0&&socket_connect(
			socket_from_file(shutdown_client),&address,SOCK_NONBLOCK
		)==0,
		"connect an AF_VSOCK shutdown test endpoint"
	);
	if(shutdown_client){
		socket_address shutdown_peer={0};
		uint8_t shutdown_output=0;
		vsock_test_shutdown_error=EIO;
		check(
			socket_shutdown(socket_from_file(shutdown_client),SHUT_RD)==EIO&&
			vsock_test_shutdown_count==1U&&vsock_test_shutdown_how==SHUT_RD&&
			socket_getname(
				socket_from_file(shutdown_client),&shutdown_peer,true
			)==0&&shutdown_peer.length==sizeof(sockaddr_vm)&&
			!has_bit(file_poll(shutdown_client,NULL),POLLRDHUP),
			"preserve AF_VSOCK state when transport shutdown fails"
		);
		vsock_test_shutdown_error=0;
		check(
			socket_shutdown(socket_from_file(shutdown_client),SHUT_RD)==0&&
			vsock_test_shutdown_count==2U&&vsock_test_shutdown_how==SHUT_RD&&
			has_bit(file_poll(shutdown_client,NULL),POLLRDHUP)&&
			file_read(shutdown_client,&shutdown_output,1U,&transferred)==0&&
			transferred==0&&
			socket_shutdown(socket_from_file(shutdown_client),SHUT_WR)==0&&
			vsock_test_shutdown_count==3U&&vsock_test_shutdown_how==SHUT_WR&&
			socket_getname(
				socket_from_file(shutdown_client),&shutdown_peer,true
			)==ENOTCONN&&
			(events=file_poll(shutdown_client,NULL))&&
			has_bit(events,POLLHUP)&&!has_bit(events,POLLOUT),
			"publish local AF_VSOCK shutdown only after transport success"
		);
		file_unref(shutdown_client);
		shutdown_client=NULL;
	}
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&reset_client)==0&&
		socket_connect(socket_from_file(reset_client),&address,0)==0&&
		socket_getname(socket_from_file(reset_client),&reset_local,false)==0&&
		reset_local.length==sizeof(reset_client_address),
		"connect a separate AF_VSOCK peer reset endpoint"
	);
	if(reset_client&&reset_local.length==sizeof(reset_client_address)){
		socket_address reset_peer={0};
		memcpy(&reset_client_address,reset_local.data,sizeof(reset_client_address));
		check(
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,reset_client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_RESPONSE,0,16U,10U,NULL,0
			)==EINVAL&&socket_getname(
				socket_from_file(reset_client),&reset_peer,true
			)==0&&reset_peer.length==sizeof(sockaddr_vm),
			"reject a duplicate AF_VSOCK response without closing the connection"
		);
		check(
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,reset_client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_RW,0,16U,10U,payload,1U
			)==0&&has_bit(file_poll(reset_client,NULL),POLLIN)&&
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,reset_client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_RST,0,16U,10U,NULL,0
			)==0&&
			vsock_transport_rx(
				remote_address.svm_cid,remote_address.svm_port,
				VSOCK_TEST_LOCAL_CID,reset_client_address.svm_port,1U,
				VSOCK_TRANSPORT_OP_RW,0,16U,10U,payload,1U
			)==ENOENT&&
			(events=file_poll(reset_client,NULL))&&has_bit(events,POLLERR)&&
			has_bit(events,POLLHUP)&&has_bit(events,POLLRDHUP)&&
			has_bit(events,POLLIN)&&has_bit(events,POLLRDNORM)&&
			has_bit(events,POLLOUT)&&has_bit(events,POLLWRNORM)&&
			socket_shutdown(
				socket_from_file(reset_client),SHUT_RDWR
			)==ENOTCONN,
			"close and purge an AF_VSOCK endpoint after peer reset"
		);
	}
	check(
		vsock_transport_reset(&vsock_test_transport,ECONNRESET)==0,
		"reset connected AF_VSOCK transport endpoints"
	);
	if(reset_client){
		events=file_poll(reset_client,NULL);
		option=(socket_buffer){
			.address=(uintn_t)&socket_error,
			.length=sizeof(socket_error),
		};
		option_length=sizeof(socket_error);
		check(
			has_bit(events,POLLERR)&&has_bit(events,POLLHUP)&&
			has_bit(events,POLLOUT)&&has_bit(events,POLLWRNORM)&&
			socket_getsockopt(
				socket_from_file(reset_client),SOL_SOCKET,SO_ERROR,
				&option,&option_length
			)==0&&socket_error==ECONNRESET&&
			(events=file_poll(reset_client,NULL))&&
			has_bit(events,POLLIN)&&has_bit(events,POLLRDNORM)&&
			!has_bit(events,POLLERR)&&
			file_read(reset_client,&eof_output,1U,&transferred)==0&&
			transferred==0,
			"report and consume ECONNRESET on a reset AF_VSOCK endpoint"
		);
	}
	address=(socket_address){.length=sizeof(bind_address)};
	memcpy(address.data,&bind_address,sizeof(bind_address));
	check(
		socket_create_file(AF_VSOCK,SOCK_SEQPACKET|SOCK_NONBLOCK,0,&listener)==0&&
		socket_bind(socket_from_file(listener),&address)==0&&
		socket_getname(socket_from_file(listener),&local,false)==0&&
		local.length==sizeof(listener_address)&&
		socket_listen(socket_from_file(listener),4)==0&&
		vsock_test_buffer_set(
			listener,SO_VM_SOCKETS_BUFFER_MIN_SIZE,1024U,sizeof(uint64_t)
		)==0&&vsock_test_buffer_set(
			listener,SO_VM_SOCKETS_BUFFER_MAX_SIZE,128U*1024U,sizeof(uint64_t)
		)==0&&vsock_test_buffer_set(
			listener,SO_VM_SOCKETS_BUFFER_SIZE,64U*1024U,sizeof(uint64_t)
		)==0,
		"create an AF_VSOCK transport listener"
	);
	if(listener&&local.length==sizeof(listener_address)){
		unsigned shutdown_count=vsock_test_shutdown_count;
		socket_address listener_connect={.length=sizeof(remote_address)};
		memcpy(listener_connect.data,&remote_address,sizeof(remote_address));
		memcpy(&listener_address,local.data,sizeof(listener_address));
		check(
			listener_address.svm_cid==VSOCK_TEST_LOCAL_CID&&
			listener_address.svm_flags==0,
			"accept and clear an AF_VSOCK bind routing flag"
		);
		check(
			socket_shutdown(socket_from_file(listener),SHUT_RDWR)==ENOTCONN&&
			vsock_test_shutdown_count==shutdown_count,
			"reject AF_VSOCK shutdown on a listener without transport traffic"
		);
		check(
			socket_recvmsg(
				socket_from_file(listener),&zero_message,&transferred
			)==ENOTCONN&&transferred==0,
			"reject AF_VSOCK receive on a listener"
		);
		check(
			socket_connect(
				socket_from_file(listener),&listener_connect,SOCK_NONBLOCK
			)==EINVAL,
			"reject AF_VSOCK connect on a listener"
		);
		check(
			file_ioctl(
				listener,SIOCINQ,(uint64_t)(uintn_t)&socket_error,
				NULL,&ioctl_result
			)==EINVAL&&file_ioctl(
				listener,SIOCOUTQ,(uint64_t)(uintn_t)&socket_error,
				NULL,&ioctl_result
			)==EINVAL,
			"reject AF_VSOCK queue-length ioctls on a listener"
		);
		check(
			vsock_transport_rx(
				44U,62001U,VSOCK_TEST_LOCAL_CID+1U,
				listener_address.svm_port,2U,VSOCK_TRANSPORT_OP_REQUEST,
				0,64U,0,NULL,0
			)==ENOENT&&socket_accept(
				socket_from_file(listener),SOCK_NONBLOCK,NULL,&accepted
			)==EAGAIN&&accepted==NULL,
			"reject an AF_VSOCK listener request for another destination CID"
		);
		check(
			vsock_transport_rx(
				44U,62001U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_SHUTDOWN,VSOCK_TRANSPORT_SHUTDOWN_RCV,
				64U,0,NULL,0
			)==ENOENT&&!has_bit(file_poll(listener,NULL),POLLHUP),
			"reject non-request transport packets without closing an AF_VSOCK listener"
		);
		check(
			vsock_transport_rx(
				44U,62001U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			)==0,
			"queue a pending AF_VSOCK transport connection"
		);
		check(
			vsock_transport_reset(&vsock_test_transport,ECONNRESET)==0&&
			socket_accept(
				socket_from_file(listener),SOCK_NONBLOCK,NULL,&accepted
			)==EAGAIN&&accepted==NULL,
			"discard pending AF_VSOCK connections during transport reset"
		);
		vsock_test_accept_buffer_size=0;
		check(
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			)==0&&vsock_test_accept_buffer_size==64U*1024U&&
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			)==0,
			"ignore a duplicate pending AF_VSOCK request without sending reset"
		);
		check(
			vsock_test_buffer_set(
				listener,SO_VM_SOCKETS_BUFFER_SIZE,32U*1024U,sizeof(uint64_t)
			)==0,
			"change an AF_VSOCK listener buffer after queuing a connection"
		);
		check(
			socket_accept(
				socket_from_file(listener),SOCK_NONBLOCK,NULL,&accepted
			)==0&&accepted!=NULL&&socket_accept(
				socket_from_file(listener),SOCK_NONBLOCK,NULL,&pending_client
			)==EAGAIN&&pending_client==NULL,
			"accept one child for duplicate AF_VSOCK transport requests"
		);
	}
	if(accepted){
		static const uint8_t first_fragment[]={'a','b'};
		static const uint8_t last_fragment[]={'c','d'};
		static const uint8_t send_payload[]={'v','s','o','c','k'};
		static const uint8_t oversize_payload[65]={0};
		static const uint8_t receive_capacity_payload[(64U*1024U)/2U]={0};
		uint8_t peek_output[4]={0},output[3]={0};
		socket_iovec fault_iov={.base=0,.length=sizeof(peek_output)};
		socket_iovec peek_iov={.base=(uintn_t)peek_output,.length=sizeof(peek_output)};
		socket_iovec iov={.base=(uintn_t)output,.length=sizeof(output)};
		socket_iovec send_iov={.base=(uintn_t)send_payload,.length=sizeof(send_payload)};
		socket_iovec oversize_iov={.base=(uintn_t)oversize_payload,.length=sizeof(oversize_payload)};
		struct timeval receive_timeout={.tv_usec=1000};
		unsigned int close_before_overflow;
		socket_buffer timeout_option={
			.address=(uintn_t)&receive_timeout,
			.length=sizeof(receive_timeout),
		};
		socket_message peek_message={
			.iov=&peek_iov,
			.iov_count=1,
			.length=sizeof(peek_output),
			.flags=MSG_PEEK,
		};
		socket_message fault_message={
			.iov=&fault_iov,
			.iov_count=1,
			.length=sizeof(peek_output),
		};
		socket_message record_message={
			.iov=&iov,
			.iov_count=1,
			.length=sizeof(output),
		};
		check(
			vsock_test_buffer_equals(
				accepted,SO_VM_SOCKETS_BUFFER_SIZE,64U*1024U
			)&&vsock_test_buffer_equals(
				accepted,SO_VM_SOCKETS_BUFFER_MIN_SIZE,1024U
			)&&vsock_test_buffer_equals(
				accepted,SO_VM_SOCKETS_BUFFER_MAX_SIZE,128U*1024U
			)&&vsock_test_buffer_equals(
				listener,SO_VM_SOCKETS_BUFFER_SIZE,32U*1024U
			),
			"inherit an AF_VSOCK listener's request-time buffer options"
		);
		check(
			socket_getname(socket_from_file(accepted),&accepted_local,false)==0&&
			accepted_local.length==sizeof(accepted_address),
			"read the local address of an accepted AF_VSOCK connection"
		);
		if(accepted_local.length==sizeof(accepted_address)){
			memcpy(&accepted_address,accepted_local.data,sizeof(accepted_address));
			check(
				accepted_address.svm_cid==VSOCK_TEST_LOCAL_CID,
				"publish the transport local CID for an accepted AF_VSOCK connection"
			);
		}
		check(
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_RW,0,64U,0,
				first_fragment,sizeof(first_fragment)
			)==0&&vsock_test_ioctl_equals(accepted,SIOCINQ,2)&&
			!has_bit(file_poll(accepted,NULL),POLLIN),
			"hide incomplete AF_VSOCK seqpacket messages from poll"
		);
		record_message=(socket_message){
			.iov=&iov,
			.iov_count=1,
			.length=sizeof(output),
		};
		check(
			socket_setsockopt(
				socket_from_file(accepted),SOL_SOCKET,SO_RCVTIMEO,&timeout_option
			)==0&&
			socket_recvmsg(
				socket_from_file(accepted),&record_message,&transferred
			)==EAGAIN&&transferred==0,
			"apply SO_RCVTIMEO while waiting for a complete AF_VSOCK seqpacket"
		);
		check(
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_RW,
				VSOCK_TRANSPORT_SEQ_EOM|VSOCK_TRANSPORT_SEQ_EOR,64U,0,
				last_fragment,sizeof(last_fragment)
			)==0&&vsock_test_ioctl_equals(accepted,SIOCINQ,4)&&
			has_bit(file_poll(accepted,NULL),POLLIN),
			"publish complete AF_VSOCK seqpacket messages to poll"
		);
		check(
			socket_recvmsg(
				socket_from_file(accepted),&zero_message,&transferred
			)==0&&transferred==0&&vsock_test_ioctl_equals(accepted,SIOCINQ,4)&&
			has_bit(file_poll(accepted,NULL),POLLIN),
			"leave an AF_VSOCK seqpacket queued after a zero-length receive"
		);
		check(
			socket_recvmsg(
				socket_from_file(accepted),&fault_message,&transferred
			)==EFAULT&&transferred==0&&has_bit(file_poll(accepted,NULL),POLLIN),
			"preserve an AF_VSOCK seqpacket when copying it to userspace fails"
		);
		check(
			socket_recvmsg(
				socket_from_file(accepted),&peek_message,&transferred
			)==0&&transferred==sizeof(peek_output)&&
			!memcmp(peek_output,"abcd",sizeof(peek_output))&&
			has_bit(peek_message.result_flags,MSG_EOR)&&
			has_bit(file_poll(accepted,NULL),POLLIN),
			"peek a fragmented AF_VSOCK seqpacket without consuming it"
		);
		check(
			socket_recvmsg(
				socket_from_file(accepted),&record_message,&transferred
			)==0&&transferred==sizeof(output)&&
			!memcmp(output,"abc",sizeof(output))&&
			has_bit(record_message.result_flags,MSG_TRUNC)&&
			has_bit(record_message.result_flags,MSG_EOR)&&
			vsock_test_ioctl_equals(accepted,SIOCINQ,0)&&
			!has_bit(file_poll(accepted,NULL),POLLIN),
			"truncate and consume one complete AF_VSOCK seqpacket message"
		);
		record_message=(socket_message){
			.iov=&send_iov,
			.iov_count=1,
			.length=sizeof(send_payload),
			.flags=MSG_EOR,
		};
		vsock_test_send_reset();
		vsock_test_reserve_error=ENOSPC;
		record_message.flags=MSG_EOR|MSG_DONTWAIT;
		check(
			socket_sendmsg(
				socket_from_file(accepted),&record_message,&transferred
			)==EAGAIN&&transferred==0&&vsock_test_send_count==0&&
			vsock_test_reserve_calls==1U&&vsock_test_reserve_requested==2U&&
			vsock_test_reserved_frames==0&&vsock_test_release_calls==0,
			"reserve every AF_VSOCK seqpacket frame before nonblocking output"
		);
		vsock_test_reserve_error=0;
		record_message.flags=MSG_EOR;
		vsock_test_send_reset();
		vsock_test_send_error=ENOMEM;
		check(
			socket_sendmsg(
				socket_from_file(accepted),&record_message,&transferred
			)==ENOMEM&&transferred==0&&vsock_test_send_count==0&&
			vsock_test_reserve_calls==1U&&vsock_test_reserve_requested==2U&&
			vsock_test_reserved_frames==0&&vsock_test_release_calls==1U&&
			vsock_test_released_frames==2U,
			"release an AF_VSOCK seqpacket reservation after transport failure"
		);
		vsock_test_send_error=0;
		vsock_test_send_reset();
		check(
			socket_sendmsg(
				socket_from_file(accepted),&record_message,&transferred
			)==0&&transferred==sizeof(send_payload)&&
			vsock_test_reserve_calls==1U&&vsock_test_reserve_requested==2U&&
			vsock_test_reserved_frames==0&&vsock_test_release_calls==0&&
			vsock_test_send_count==2U&&
			vsock_test_send_lengths[0]==4U&&vsock_test_send_lengths[1]==1U&&
			vsock_test_send_reserved[0]&&vsock_test_send_reserved[1]&&
			vsock_test_send_flags[0]==0&&
			vsock_test_send_flags[1]==(VSOCK_TRANSPORT_SEQ_EOM|VSOCK_TRANSPORT_SEQ_EOR)&&
			!memcmp(vsock_test_send_data,send_payload,sizeof(send_payload)),
			"fragment an AF_VSOCK seqpacket and mark only its final transport frame"
		);
		{
			task*current=task_current();
			mm_struct*old_mm=current?current->mm:NULL,*test_mm=NULL;
			fd_table*old_files=current?current->files:NULL,*test_files=NULL;
			struct{uintn_t base,len;}vectors[2]={
				{.base=0x38001000,.len=4},{.base=0x38001004,.len=1},
			};
			static const char data[]="abcde";
			file*held=NULL;
			int fd=-1;
			intn_t result=-EIO;
			bool ready=current&&
				(test_mm=mm_new())&&(test_files=fdtable_new())&&
				mm_map_area(test_mm,0x38000000,2*PAGE_SIZE,
					VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)==0&&
				mm_write_user(test_mm,0x38000000,
					vectors,sizeof(vectors))==0&&
				mm_write_user(test_mm,0x38001000,data,sizeof(data)-1U)==0;
			if(ready){
				current->mm=test_mm;
				current->files=test_files;
				held=file_ref(accepted);
				fd=fd_install(held,0,0);
				if(fd<0){file_unref(held);held=NULL;}
				vsock_test_send_reset();
				result=fd<0?-EBADF:syscall_dispatch(
					SYS_writev,(uintn_t)fd,0x38000000,2,0,0,0
				);
				check(result==(intn_t)(sizeof(data)-1U)&&
					vsock_test_send_count==2U&&
					vsock_test_send_flags[0]==0&&
					vsock_test_send_flags[1]==
						(VSOCK_TRANSPORT_SEQ_EOM|VSOCK_TRANSPORT_SEQ_EOR),
					"writev marks the final AF_VSOCK seqpacket frame EOR");
				if(fd>=0)fd_close(fd);
				current->mm=old_mm;
				current->files=old_files;
				mm_unref(test_mm);
				fdtable_unref(test_files);
			}else{
				check(false,"prepare an AF_VSOCK writev EOR syscall");
				if(test_mm)mm_unref(test_mm);
				if(test_files)fdtable_unref(test_files);
			}
		}
		record_message=(socket_message){
			.iov=&oversize_iov,
			.iov_count=1,
			.length=sizeof(oversize_payload),
		};
		vsock_test_send_reset();
		check(
			socket_sendmsg(
				socket_from_file(accepted),&record_message,&transferred
			)==EMSGSIZE&&transferred==0&&vsock_test_send_count==0,
			"reject an AF_VSOCK seqpacket larger than the peer receive window"
		);
		close_before_overflow = vsock_test_close_count;
		check(
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_RW,0,64U,0,
				receive_capacity_payload,sizeof(receive_capacity_payload)
			)==0&&
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_RW,VSOCK_TRANSPORT_SEQ_EOM,64U,0,
				receive_capacity_payload,sizeof(receive_capacity_payload)
			)==0&&
			vsock_transport_rx(
				45U,62002U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_RW,
				VSOCK_TRANSPORT_SEQ_EOM|VSOCK_TRANSPORT_SEQ_EOR,64U,0,
				receive_capacity_payload,1U
			)==ENOBUFS&&
			vsock_test_close_count == close_before_overflow &&
			(events=file_poll(accepted,NULL))&&
			has_bit(events,POLLERR)&&has_bit(events,POLLHUP)&&
			has_bit(events,POLLRDHUP)&&has_bit(events,POLLIN)&&
			has_bit(events,POLLOUT)&&has_bit(events,POLLWRNORM)&&
			has_bit(events,POLLRDNORM),
			"close an AF_VSOCK endpoint when received payload exceeds its buffer"
		);
		socket_error=0;
		option=(socket_buffer){
			.address=(uintn_t)&socket_error,
			.length=sizeof(socket_error),
		};
		option_length=sizeof(socket_error);
		check(
			socket_getsockopt(
				socket_from_file(accepted),SOL_SOCKET,SO_ERROR,
				&option,&option_length
			)==0&&socket_error==ENOBUFS&&
			(events=file_poll(accepted,NULL))&&
			has_bit(events,POLLIN)&&has_bit(events,POLLRDNORM)&&
			!has_bit(events,POLLERR)&&
			file_read(accepted,&eof_output,1U,&transferred)==0&&transferred==0,
			"report and consume AF_VSOCK receive overflow through SO_ERROR"
		);
	}
	if(accepted){
		struct wait_queue *queues[2];
		void *owners[2] = { 0 };
		poll_owner_put_t owner_put[2] = { 0 };
		poll_table table = {
			.queues = queues,
			.owners = owners,
			.owner_put = owner_put,
			.capacity = ARRAY_SIZE(queues),
		};
		unsigned int close_before = vsock_test_close_count;
		bool held;

		(void)file_poll(accepted, &table);
		held = !table.error && table.count == 2 && owners[0] == owners[1] &&
			owners[0] && owner_put[0] && owner_put[1];
		check(held, "retain the closed AF_VSOCK endpoint through poll references");
		file_unref(accepted);
		accepted=NULL;
		check(held && vsock_transport_socket(owners[0]) == NULL &&
		      vsock_test_close_count == close_before,
		      "detach a receive-aborted AF_VSOCK socket without another transport close");
		poll_table_release(&table);
	}
	if(listener&&local.length==sizeof(listener_address)){
		file*cid_accepted=NULL;
		vsock_test_local_cid=VSOCK_TEST_LOCAL_CID+1U;
		check(
			vsock_transport_reset(&vsock_test_transport,ECONNRESET)==0&&
			vsock_transport_rx(
				49U,62006U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			)==ENOENT&&vsock_transport_rx(
				49U,62006U,VSOCK_TEST_LOCAL_CID+1U,
				listener_address.svm_port,2U,VSOCK_TRANSPORT_OP_REQUEST,
				0,64U,0,NULL,0
			)==0&&socket_accept(
				socket_from_file(listener),SOCK_NONBLOCK,NULL,&cid_accepted
			)==0&&cid_accepted!=NULL,
			"move an AF_VSOCK listener to the replacement transport CID"
		);
		if (cid_accepted) {
			unsigned int close_before = vsock_test_close_count;

			vsock_test_close_detached = false;
			file_unref(cid_accepted);
			check(vsock_test_close_count == close_before + 1 &&
			      vsock_test_close_detached,
			      "detach an established AF_VSOCK socket before its transport close");
		}
		vsock_test_local_cid=VSOCK_TEST_LOCAL_CID;
		check(
			vsock_transport_reset(&vsock_test_transport,ECONNRESET)==0,
			"restore the AF_VSOCK listener transport CID"
		);
	}
	if(listener&&local.length==sizeof(listener_address)){
		sockaddr_vm late_bind_value={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_ANY,
			.svm_port=VMADDR_PORT_ANY,
		};
		sockaddr_vm late_listener_address;
		socket_address late_bind={.length=sizeof(late_bind_value)};
		socket_address late_local={0};
		file*replacement=NULL,*late_listener=NULL,*late_accepted=NULL;
		int lifecycle_result;
		memcpy(late_bind.data,&late_bind_value,sizeof(late_bind_value));
		check(
			socket_listen(socket_from_file(listener),1)==0&&vsock_transport_rx(
				46U,62003U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			)==0,
			"queue an AF_VSOCK connection before transport unregister"
		);
		lifecycle_result=vsock_transport_unregister(&vsock_test_transport);
		if(!lifecycle_result)registered=false;
		check(lifecycle_result==0,"unregister a transport with an active AF_VSOCK listener");
		if(!lifecycle_result){
			check(
				!(file_poll(listener,NULL)&(POLLERR|POLLHUP))&&socket_accept(
					socket_from_file(listener),SOCK_NONBLOCK,NULL,&replacement
				)==EAGAIN&&replacement==NULL&&vsock_transport_rx(
					47U,62004U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
					2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
				)==ENOENT,
				"preserve the AF_VSOCK listener and discard its stale pending connection"
			);
			check(
				socket_create_file(
					AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&late_listener
				)==0&&socket_bind(
					socket_from_file(late_listener),&late_bind
				)==0&&socket_getname(
					socket_from_file(late_listener),&late_local,false
				)==0&&late_local.length==sizeof(late_listener_address)&&
				socket_listen(socket_from_file(late_listener),1)==0,
				"create an AF_VSOCK listener without an active transport"
			);
			lifecycle_result=vsock_transport_register(&vsock_test_transport);
			if(!lifecycle_result)registered=true;
			check(lifecycle_result==0,"register a replacement AF_VSOCK transport");
		}
		if(registered)check(
			vsock_transport_rx(
				47U,62004U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			)==0&&socket_accept(
				socket_from_file(listener),SOCK_NONBLOCK,NULL,&replacement
			)==0&&replacement!=NULL,
			"reuse an AF_VSOCK listener after transport replacement"
		);
		if(
			registered&&late_listener&&
			late_local.length==sizeof(late_listener_address)
		){
			memcpy(
				&late_listener_address,late_local.data,
				sizeof(late_listener_address)
			);
			check(
				vsock_transport_rx(
					48U,62005U,VSOCK_TEST_LOCAL_CID,
					late_listener_address.svm_port,1U,
					VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
				)==0&&socket_accept(
					socket_from_file(late_listener),SOCK_NONBLOCK,NULL,
					&late_accepted
				)==0&&late_accepted!=NULL,
				"activate a dormant AF_VSOCK listener after transport registration"
			);
		}
		if(late_accepted)file_unref(late_accepted);
		if(late_listener)file_unref(late_listener);
		if(replacement)file_unref(replacement);
	}
	if(registered){
		sockaddr_vm race_listener_address;
		socket_address race_bind={.length=sizeof(bind_address)};
		socket_address race_local={0};
		file*race_listener=NULL;
		unsigned cancel_before=vsock_test_cancel_count;
		unsigned close_before=vsock_test_close_count;
		int race_result=EINVAL;
		memcpy(race_bind.data,&bind_address,sizeof(bind_address));
		check(
			socket_create_file(
				AF_VSOCK,SOCK_SEQPACKET|SOCK_NONBLOCK,0,&race_listener
			)==0&&socket_bind(socket_from_file(race_listener),&race_bind)==0&&
			socket_getname(socket_from_file(race_listener),&race_local,false)==0&&
			race_local.length==sizeof(race_listener_address)&&
			socket_listen(socket_from_file(race_listener),1)==0,
			"create an AF_VSOCK listener for the accept close race"
		);
		if(race_listener&&race_local.length==sizeof(race_listener_address)){
			memcpy(
				&race_listener_address,race_local.data,
				sizeof(race_listener_address)
			);
			vsock_test_accept_closed_listener=false;
			vsock_test_accept_close_listener=race_listener;
			vsock_test_close_detached=false;
			race_result=vsock_transport_rx(
				51U,62008U,VSOCK_TEST_LOCAL_CID,race_listener_address.svm_port,
				2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
			);
			if(vsock_test_accept_closed_listener)race_listener=NULL;
			vsock_test_accept_close_listener=NULL;
			check(
				race_result==ECONNREFUSED&&vsock_test_accept_closed_listener&&
				vsock_test_cancel_count==cancel_before+1U&&
				vsock_test_close_count==close_before+1U&&
				vsock_test_close_detached&&vsock_transport_rx(
					51U,62008U,VSOCK_TEST_LOCAL_CID,
					race_listener_address.svm_port,2U,VSOCK_TRANSPORT_OP_RW,
					0,64U,0,NULL,0
				)==ENOENT,
				"cancel an AF_VSOCK response when its listener closes during accept"
			);
		}
		if(race_listener)file_unref(race_listener);
	}
	if(listener&&registered&&local.length==sizeof(listener_address)){
		unsigned cancel_before=vsock_test_cancel_count;
		unsigned close_before=vsock_test_close_count;
		int drop_result=vsock_transport_rx(
			50U,62007U,VSOCK_TEST_LOCAL_CID,listener_address.svm_port,
			2U,VSOCK_TRANSPORT_OP_REQUEST,0,64U,0,NULL,0
		);
		vsock_test_close_detached=false;
		if(!drop_result){
			file_unref(listener);
			listener=NULL;
		}
		check(
			!drop_result&&vsock_test_cancel_count==cancel_before+1U&&
			vsock_test_close_count==close_before+1U&&
			vsock_test_close_detached,
			"cancel and close an unaccepted AF_VSOCK child with its listener"
		);
	}
	done:
	if(accepted){
		vsock_test_close_detached=false;
		file_unref(accepted);
		accepted=NULL;
		check(vsock_test_close_detached,"detach the AF_VSOCK socket before the transport close callback");
	}
	if(listener)file_unref(listener);
	if(reset_client)file_unref(reset_client);
	if(shutdown_client)file_unref(shutdown_client);
	if(linger_client)file_unref(linger_client);
	if(routed_client)file_unref(routed_client);
	if(bind_probe)file_unref(bind_probe);
	if(client)file_unref(client);
	if(pending_client)file_unref(pending_client);
	if(device)file_unref(device);
	if(registered)check(
		vsock_transport_unregister(&vsock_test_transport)==0,
		"unregister the AF_VSOCK reset test transport"
	);
	#undef check
	return failed;
}

int network_selftest_vsock(void){
	struct sockaddr_vm bind_address={
		.svm_family=AF_VSOCK,
		.svm_cid=VMADDR_CID_ANY,
		.svm_port=VMADDR_PORT_ANY,
	};
	struct sockaddr_vm unbound_address,listener_address,client_address,peer_address;
	socket_address address={.length=sizeof(bind_address)};
	socket_address unbound={0},local={0},client_local={0},peer={0};
	file*protocol=NULL,*invalid=NULL,*pair_first=NULL,*pair_second=NULL;
	file*listener=NULL,*client=NULL,*accepted=NULL;
	uint8_t output[sizeof("vsock")-1U]={0};
	static const uint8_t payload[]="vsock";
	size_t transferred=0;
	int failed=0;
	#define check(_condition,_message) NETWORK_SELFTEST_CHECK(failed,_condition,_message)
	memcpy(address.data,&bind_address,sizeof(bind_address));
	check(
		socket_create_file(
			AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,PF_VSOCK,&protocol
		)==0,
		"accept PF_VSOCK as the AF_VSOCK socket protocol"
	);
	check(
		protocol&&socket_getname(
			socket_from_file(protocol),&unbound,false
		)==0&&unbound.length==sizeof(unbound_address),
		"read an unbound AF_VSOCK local address"
	);
	if(unbound.length==sizeof(unbound_address)){
		memcpy(&unbound_address,unbound.data,sizeof(unbound_address));
		check(
			unbound_address.svm_family==AF_VSOCK&&
			unbound_address.svm_cid==VMADDR_CID_ANY&&
			unbound_address.svm_port==VMADDR_PORT_ANY,
			"publish wildcard CID and port for an unbound AF_VSOCK socket"
		);
	}
	if(protocol){
		sockaddr_vm invalid_value=bind_address;
		socket_address invalid_address=address;
		invalid_value.svm_family=AF_UNIX;
		memcpy(invalid_address.data,&invalid_value,sizeof(invalid_value));
		check(
			socket_bind(socket_from_file(protocol),&invalid_address)==EINVAL,
			"reject an AF_VSOCK bind address from another family"
		);
		invalid_value=bind_address;
		invalid_value.svm_flags=0x80U;
		memcpy(invalid_address.data,&invalid_value,sizeof(invalid_value));
		check(
			socket_bind(socket_from_file(protocol),&invalid_address)==EINVAL,
			"reject unknown AF_VSOCK bind address flags"
		);
		invalid_address=address;
		invalid_address.length=sizeof(sockaddr_vm)-1U;
		check(
			socket_bind(socket_from_file(protocol),&invalid_address)==EINVAL,
			"reject a short AF_VSOCK bind address"
		);
	}
	check(
		socket_create_file(
			AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,PF_VSOCK+1,&invalid
		)==EPROTONOSUPPORT&&invalid==NULL,
		"reject an unknown AF_VSOCK socket protocol"
	);
	check(
		socket_pair_files(
			AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&pair_first,&pair_second
		)==EOPNOTSUPP&&pair_first==NULL&&pair_second==NULL,
		"reject AF_VSOCK socketpair creation"
	);
	check(
		socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&listener)==0,
		"create AF_VSOCK listener"
	);
	if(listener){
		check(
			socket_bind(socket_from_file(listener),&address)==0&&
			socket_getname(socket_from_file(listener),&local,false)==0&&
			local.length==sizeof(listener_address),
			"bind a local CID_ANY and report the assigned address"
		);
		if(local.length==sizeof(listener_address)){
			sockaddr_vm repeat_value=bind_address;
			socket_address repeat_address={.length=sizeof(repeat_value)};
			memcpy(&listener_address,local.data,sizeof(listener_address));
			repeat_value.svm_cid=VMADDR_CID_HOST;
			repeat_value.svm_port=listener_address.svm_port;
			memcpy(repeat_address.data,&repeat_value,sizeof(repeat_value));
			check(
				listener_address.svm_cid==VMADDR_CID_ANY&&
				listener_address.svm_port>UINT16_MAX&&
				listener_address.svm_port!=VMADDR_PORT_ANY,
				"preserve a wildcard CID and assign a 32-bit ephemeral port"
			);
			check(
				socket_bind(socket_from_file(listener),&repeat_address)==EINVAL,
				"prefer AF_VSOCK bound state over a replacement CID"
			);
		}
		check(
			socket_listen(socket_from_file(listener),4)==0,
			"listen on a local AF_VSOCK endpoint"
		);
	}
	if(listener){
		struct sockaddr_vm connect_address={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_LOCAL,
			.svm_port=listener_address.svm_port,
		};
		address=(socket_address){.length=sizeof(connect_address)};
		memcpy(address.data,&connect_address,sizeof(connect_address));
		check(
			socket_create_file(AF_VSOCK,SOCK_STREAM|SOCK_NONBLOCK,0,&client)==0&&
			socket_connect(socket_from_file(client),&address,SOCK_NONBLOCK)==0&&
			socket_getname(socket_from_file(client),&client_local,false)==0&&
			client_local.length==sizeof(client_address),
			"connect a local AF_VSOCK client"
		);
		if(client_local.length==sizeof(client_address)){
			memcpy(&client_address,client_local.data,sizeof(client_address));
			check(
				client_address.svm_cid==VMADDR_CID_ANY&&
				client_address.svm_port!=VMADDR_PORT_ANY,
				"preserve the wildcard CID of an automatically bound AF_VSOCK client"
			);
		}
	}
	if(listener&&client){
		check(
			socket_accept(socket_from_file(listener),SOCK_NONBLOCK,&peer,&accepted)==0&&
			accepted!=NULL&&peer.length==sizeof(peer_address),
			"accept a local AF_VSOCK connection"
		);
		if(peer.length==sizeof(peer_address)){
			memcpy(&peer_address,peer.data,sizeof(peer_address));
			check(
				peer_address.svm_family==AF_VSOCK&&
				peer_address.svm_cid==VMADDR_CID_LOCAL&&
				peer_address.svm_port!=VMADDR_PORT_ANY,
				"report a sockaddr_vm peer from local AF_VSOCK accept"
			);
		}
	}
	if(client&&accepted){
		sockaddr_vm invalid_value={
			.svm_family=AF_VSOCK,
			.svm_cid=VMADDR_CID_LOCAL,
			.svm_port=listener_address.svm_port,
		};
		socket_address invalid_address={.length=sizeof(invalid_value)};
		socket_iovec receive_iov={.base=(uintn_t)output,.length=sizeof(output)};
		socket_message receive_message={
			.iov=&receive_iov,
			.iov_count=1,
			.length=sizeof(output),
			.name={.length=sizeof(sockaddr_vm)},
			.has_name=true,
		};
		check(
			file_write(client,payload,sizeof(payload)-1U,&transferred)==0&&
			transferred==sizeof(payload)-1U&&
			socket_recvmsg(
				socket_from_file(accepted),&receive_message,&transferred
			)==0&&receive_message.name.length==0&&
			transferred==sizeof(output)&&!memcmp(output,payload,sizeof(output)),
			"transfer local AF_VSOCK data without exposing its AF_UNIX address"
		);
		check(
			socket_getname(socket_from_file(accepted),&peer,true)==0&&
			peer.length==sizeof(peer_address),
			"report the connected peer address"
		);
		if(peer.length==sizeof(peer_address)){
			memcpy(&peer_address,peer.data,sizeof(peer_address));
			check(
				peer_address.svm_family==AF_VSOCK&&
				peer_address.svm_cid==VMADDR_CID_LOCAL,
				"preserve the peer CID"
			);
		}
		invalid_value.svm_flags=0x80U;
		memcpy(invalid_address.data,&invalid_value,sizeof(invalid_value));
		check(
			socket_connect(
				socket_from_file(client),&invalid_address,SOCK_NONBLOCK
			)==EISCONN,
			"prefer local AF_VSOCK connected state over replacement address flags"
		);
		check(
			socket_connect(
				socket_from_file(listener),&invalid_address,SOCK_NONBLOCK
			)==EINVAL,
			"prefer local AF_VSOCK listener state over replacement address flags"
		);
	}
	if(accepted)file_unref(accepted);
	if(client)file_unref(client);
	if(listener)file_unref(listener);
	if(pair_second)file_unref(pair_second);
	if(pair_first)file_unref(pair_first);
	if(invalid)file_unref(invalid);
	if(protocol)file_unref(protocol);
	failed+=network_selftest_vsock_transport_reset();
	#undef check
	return failed?EIO:0;
}
