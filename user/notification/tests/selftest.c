/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../notification-private.h"
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>

#define TEST_WINDOW_FD 70
#define TEST_WINDOW_WIDTH 480U
#define TEST_WINDOW_HEIGHT 320U
#define TEST_DAEMON_LISTEN_FD 56
#define TEST_DAEMON_CLIENT_FD 57
#define TEST_DAEMON_MANY_CLIENTS 80U

typedef struct notification_test_stream notification_test_stream;
typedef struct notification_test_window notification_test_window;
typedef struct notification_test_daemon_transport notification_test_daemon_transport;

struct notification_test_stream{
	uint8_t input[NOTIFICATION_RESPONSE_MAX];
	uint8_t output[NOTIFICATION_RESPONSE_MAX];
	size_t input_size;
	size_t input_offset;
	size_t output_size;
	size_t chunk;
	unsigned opens;
	unsigned closes;
	short wait_revents;
	bool read_again;
};

struct notification_test_window{
	struct window_ioctl_caps caps;
	struct window_ioctl_info info;
	uint8_t pixels[TEST_WINDOW_WIDTH*TEST_WINDOW_HEIGHT*4];
	unsigned opens;
	unsigned closes;
	unsigned creates;
	unsigned destroys;
	unsigned maps;
	unsigned unmaps;
	unsigned damages;
	unsigned presents;
	unsigned resizes;
	unsigned moves;
};

struct notification_test_daemon_transport{
	uint8_t input[NOTIFICATION_FRAME_MAX];
	uint8_t output[sizeof(notification_wire_reply)*2];
	size_t input_size;
	size_t input_offset;
	size_t output_size;
	unsigned client_closes;
	unsigned server_closes;
	unsigned removes;
	size_t accepted;
	size_t accept_limit;
};

static unsigned failures;
static notification_model test_model;
static notification_test_stream test_stream;
static notification_test_window test_window;
static notification_test_daemon_transport test_daemon_transport;
static notification_daemon test_daemon;
static uint64_t test_daemon_now;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static notification_message test_message(const char*title){
	notification_message message;
	notification_message_init(&message);
	(void)snprintf(message.title,sizeof(message.title),"%s",title);
	(void)snprintf(message.body,sizeof(message.body),"A bounded body");
	(void)snprintf(message.app,sizeof(message.app),"selftest");
	(void)snprintf(message.category,sizeof(message.category),"test.category");
	(void)snprintf(message.hint,sizeof(message.hint),"source=unit");
	return message;
}

static void test_protocol(void){
	static uint8_t frame[NOTIFICATION_FRAME_MAX];
	static uint8_t unaligned[NOTIFICATION_FRAME_MAX+1];
	static uint8_t snapshot_frame[NOTIFICATION_RESPONSE_MAX+1];
	notification_message source=test_message("Protocol title"),decoded;
	notification_wire_header*header=(notification_wire_header*)frame;
	notification_wire_header request;
	notification_wire_reply reply;
	notification_wire_close close;
	static notification_summary summaries[2]={
		{
			.created_ms=100,
			.id=41,
			.urgency=NOTIFICATION_URGENCY_NORMAL,
			.output=49,
			.title="Older",
			.body="First body",
			.app="selftest",
			.icon="terminal",
			.app_icon="utilities-terminal",
		},
		{
			.created_ms=200,
			.id=42,
			.urgency=NOTIFICATION_URGENCY_CRITICAL,
			.output=49,
			.title="Newer",
			.body="Second body",
			.app="selftest",
			.icon="settings",
		},
	};
	static notification_summary corrupt_summary;
	static notification_summary decoded_summaries[2];
	size_t length,expected,count;
	int status;
	uint32_t id,output,action_index;
	notification_close_reason close_reason;
	uint16_t type;
	source.flags=NOTIFICATION_FLAG_TRANSIENT|NOTIFICATION_FLAG_WAIT;
	source.urgency=NOTIFICATION_URGENCY_CRITICAL;
	source.timeout_ms=1234,source.output=49,source.replace_id=9;
	strlcpy(source.icon,"terminal",sizeof(source.icon));
	strlcpy(source.app_icon,"utilities-terminal",sizeof(source.app_icon));
	source.action_count=2;
	strlcpy(source.actions[0].name,NOTIFICATION_ACTION_DEFAULT,sizeof(source.actions[0].name));
	strlcpy(source.actions[0].label,"Open",sizeof(source.actions[0].label));
	strlcpy(source.actions[1].name,"later",sizeof(source.actions[1].name));
	strlcpy(source.actions[1].label,"Later",sizeof(source.actions[1].label));
	check(notification_protocol_encode(&source,frame,sizeof(frame),&length)==0&&
		notification_protocol_frame_length(frame,sizeof(*header),&expected)==0&&expected==length&&
		notification_protocol_decode(frame,length,&decoded)==0&&
		!strcmp(decoded.title,source.title)&&!strcmp(decoded.body,source.body)&&
		!strcmp(decoded.icon,"terminal")&&!strcmp(decoded.app_icon,"utilities-terminal")&&
		decoded.flags==source.flags&&decoded.output==49&&decoded.replace_id==9&&
		decoded.action_count==2&&!strcmp(decoded.actions[0].name,NOTIFICATION_ACTION_DEFAULT)&&
		!strcmp(decoded.actions[1].label,"Later"),
		"versioned notification frame round-trips all metadata");
	check(notification_default_action(decoded.actions,decoded.action_count)==0&&
		notification_default_action(decoded.actions+1,1)==NOTIFICATION_ACTION_NONE,
		"default notification action is found without changing its protocol index");
	header->reserved[2]=1;
	errno=0;
	check(notification_protocol_decode(frame,length,&decoded)<0&&errno==EPROTO,
		"nonzero reserved header fields are rejected");
	check(notification_protocol_encode(&source,frame,sizeof(frame),&length)==0,
		"protocol frame is rebuilt after corruption");
	header->icon_length=NOTIFICATION_ICON_MAX+1U;
	errno=0;
	check(notification_protocol_decode(frame,length,&decoded)<0&&errno==EPROTO,
		"oversized icon metadata is rejected");
	check(notification_protocol_encode(&source,frame,sizeof(frame),&length)==0,
		"protocol frame is rebuilt after icon length corruption");
	header->version++;
	check(notification_protocol_decode(frame,length,&decoded)<0&&errno==EPROTO,
		"foreign protocol versions are rejected");
	check(notification_protocol_encode(&source,frame,sizeof(frame),&length)==0,
		"protocol frame is rebuilt after version corruption");
	memcpy(unaligned+1,frame,length);
	check(notification_protocol_frame_length(unaligned+1,length,&expected)==0&&
		expected==length&&notification_protocol_decode(unaligned+1,length,&decoded)==0&&
		!strcmp(decoded.title,source.title),"unaligned protocol frames decode without typed accesses");
	frame[sizeof(*header)]=0;
	errno=0;
	check(notification_protocol_decode(frame,length,&decoded)<0&&errno==EPROTO,
		"embedded NUL payload bytes are rejected");
	errno=0;
	check(notification_protocol_frame_length(frame,sizeof(*header)-1,&expected)<0&&errno==EAGAIN,
		"partial headers remain incomplete instead of being accepted");
	check(notification_protocol_reply_encode(0,42,&reply)==0&&
		notification_protocol_reply_decode(&reply,&status,&id)==0&&status==0&&id==42,
		"reply frame carries a validated assigned ID");
	reply.reserved[0]=1;
	check(notification_protocol_reply_decode(&reply,&status,&id)<0&&errno==EPROTO,
		"reply reserved fields are validated");
	check(notification_protocol_close_encode(
		42,NOTIFICATION_CLOSE_ACTION,1,&close
	)==0&&notification_protocol_close_decode(
		&close,&id,&close_reason,&action_index
	)==0&&id==42&&close_reason==NOTIFICATION_CLOSE_ACTION&&action_index==1,
		"close event carries a selected action index");
	close.action_index=NOTIFICATION_ACTION_NONE;
	check(notification_protocol_close_decode(
		&close,&id,&close_reason,&action_index
	)<0&&errno==EPROTO,"action close event requires a bounded action index");
	check(notification_protocol_request_encode(
		NOTIFICATION_PROTOCOL_LIST,49,0,&request
	)==0&&notification_protocol_frame_length(
		&request,sizeof(request),&expected
	)==0&&expected==sizeof(request)&&notification_protocol_request_decode(
		&request,sizeof(request),&type,&output,&id,&action_index
	)==0&&type==NOTIFICATION_PROTOCOL_LIST&&output==49&&!id&&
		action_index==NOTIFICATION_ACTION_NONE,
		"list request carries only its selected output");
	check(notification_protocol_request_encode(
		NOTIFICATION_PROTOCOL_DISMISS,49,42,&request
	)==0&&notification_protocol_request_decode(
		&request,sizeof(request),&type,&output,&id,&action_index
	)==0&&type==NOTIFICATION_PROTOCOL_DISMISS&&output==49&&id==42&&
		action_index==NOTIFICATION_ACTION_NONE,
		"dismiss request carries its selected output and notification ID");
	check(notification_protocol_activate_encode(
		49,42,1,&request
	)==0&&notification_protocol_request_decode(
		&request,sizeof(request),&type,&output,&id,&action_index
	)==0&&type==NOTIFICATION_PROTOCOL_ACTIVATE&&output==49&&id==42&&
		action_index==1,
		"activate request carries its selected output, ID, and action index");
	errno=0;
	check(notification_protocol_request_encode(
		NOTIFICATION_PROTOCOL_DISMISS,49,0,&request
	)<0&&errno==EINVAL,"dismiss request rejects the reserved zero ID");
	check(notification_protocol_snapshot_encode(
		49,summaries,2,snapshot_frame,sizeof(snapshot_frame),&length
	)==0&&notification_protocol_snapshot_decode(
		snapshot_frame,length,&output,decoded_summaries,1,&count
	)==0&&output==49&&count==2&&decoded_summaries[0].id==41,
		"snapshot reports its full count while copying only caller capacity");
	check(!strcmp(decoded_summaries[0].icon,"terminal")&&
		!strcmp(decoded_summaries[0].app_icon,"utilities-terminal"),
		"snapshot preserves icon and application-icon metadata");
	memmove(snapshot_frame+1,snapshot_frame,length);
	check(notification_protocol_snapshot_decode(
		snapshot_frame+1,length,&output,decoded_summaries,2,&count
	)==0&&count==2&&decoded_summaries[1].id==42,
		"unaligned notification snapshots decode without typed accesses");
	memcpy(
		&corrupt_summary,snapshot_frame+1+sizeof(notification_wire_snapshot_header)+
			sizeof(notification_summary),sizeof(corrupt_summary)
	);
	corrupt_summary.output=50;
	memcpy(
		snapshot_frame+1+sizeof(notification_wire_snapshot_header)+
			sizeof(notification_summary),&corrupt_summary,sizeof(corrupt_summary)
	);
	errno=0;
	check(notification_protocol_snapshot_decode(
		snapshot_frame+1,length,&output,decoded_summaries,2,&count
	)<0&&errno==EPROTO,"snapshot rejects items from a different output");
	corrupt_summary.output=49,corrupt_summary.flags=NOTIFICATION_FLAG_WAIT;
	memcpy(
		snapshot_frame+1+sizeof(notification_wire_snapshot_header)+
			sizeof(notification_summary),&corrupt_summary,sizeof(corrupt_summary)
	);
	errno=0;
	check(notification_protocol_snapshot_decode(
		snapshot_frame+1,length,&output,decoded_summaries,2,&count
	)<0&&errno==EPROTO,"snapshot rejects the client wait transport flag");
}

static bool test_model_has(uint32_t id){
	for(size_t index=0;index<test_model.count;index++)if(test_model.items[index].id==id)return true;
	return false;
}

static void test_queue(void){
	notification_message message=test_message("First");
	uint32_t first,replacement,transient;
	int timeout;
	check(notification_model_init(&test_model,49)==0&&
		notification_model_submit(&test_model,&message,100,&first)==0&&
		test_model.count==1&&test_model.items[0].message.output==49&&
		notification_model_timeout(&test_model,100,&timeout)==0&&timeout==5000,
		"queue resolves a high default output and default timeout");
	message=test_message("Replacement"),message.replace_id=first,message.timeout_ms=100;
	check(notification_model_submit(&test_model,&message,200,&replacement)==0&&
		replacement==first&&test_model.count==1&&!strcmp(test_model.items[0].message.title,"Replacement"),
		"replace-id updates an active item in place");
	check(notification_model_expire(&test_model,299)==0&&
		notification_model_expire(&test_model,300)==1&&test_model.count==0,
		"queue expiration occurs at the exact monotonic deadline");
	message=test_message("Transport flag"),message.flags=NOTIFICATION_FLAG_WAIT;
	errno=0;
	check(notification_model_submit(&test_model,&message,300,NULL)<0&&errno==EINVAL,
		"queue rejects the client wait transport flag");
	errno=0;
	check(notification_model_init(&test_model,UINT32_MAX)<0&&errno==EINVAL,
		"queue rejects the reserved all-ones default output index");
	check(notification_model_init(&test_model,0)==0,"queue resets for eviction test");
	message=test_message("Transient"),message.flags=NOTIFICATION_FLAG_TRANSIENT,message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,1,&transient)==0,
		"transient eviction candidate is queued");
	for(size_t index=1;index<NOTIFICATION_QUEUE_MAX;index++){
		message=test_message("Critical"),message.urgency=NOTIFICATION_URGENCY_CRITICAL;
		message.timeout_ms=0;
		check(notification_model_submit(&test_model,&message,index+1,NULL)==0,
			"persistent critical item fills the bounded queue");
	}
	message=test_message("Newest"),message.urgency=NOTIFICATION_URGENCY_CRITICAL,message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,100,NULL)==0&&
		test_model.count==NOTIFICATION_QUEUE_MAX&&!test_model_has(transient),
		"full queue deterministically evicts the oldest transient item first");
}

static void test_snapshot(void){
	notification_message message=test_message("Older");
	static notification_summary summaries[NOTIFICATION_SNAPSHOT_MAX];
	uint32_t older,transient,other,newer;
	size_t count;
	message.timeout_ms=0;
	strlcpy(message.icon,"terminal",sizeof(message.icon));
	strlcpy(message.app_icon,"utilities-terminal",sizeof(message.app_icon));
	message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	check(notification_model_init(&test_model,49)==0&&
		notification_model_submit(&test_model,&message,1,&older)==0,
		"snapshot model queues its older persistent item");
	message=test_message("Transient"),message.flags=NOTIFICATION_FLAG_TRANSIENT;
	message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,2,&transient)==0,
		"snapshot model queues a transient item");
	message=test_message("Other output"),message.output=3,message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,3,&other)==0,
		"snapshot model queues another output");
	message=test_message("Newer"),message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,4,&newer)==0,
		"snapshot model queues its newer persistent item");
	memset(summaries,0,sizeof(summaries));
	count=notification_model_snapshot(&test_model,49,summaries,1);
	check(count==2&&summaries[0].id==newer&&!strcmp(summaries[0].title,"Newer"),
		"snapshot returns total matches and copies the newest item first");
	count=notification_model_snapshot(
		&test_model,49,summaries,NOTIFICATION_SNAPSHOT_MAX
	);
	check(count==2&&summaries[0].id==newer&&summaries[1].id==older&&
		summaries[0].id!=transient&&summaries[1].id!=other&&
		summaries[1].action_count==1&&!strcmp(summaries[1].actions[0].name,"open")&&
		!strcmp(summaries[1].icon,"terminal")&&
		!strcmp(summaries[1].app_icon,"utilities-terminal"),
		"snapshot excludes transient items and notifications from other outputs");
	errno=0;
	check(notification_model_dismiss_output(&test_model,3,older)<0&&errno==ENOENT&&
		notification_model_dismiss_output(&test_model,49,older)==1,
		"output-scoped dismissal cannot remove another output's notification");
}

static int test_stream_open_client(void*opaque,const char*path){
	notification_test_stream*stream=opaque;
	if(strcmp(path,"/tmp/test-notification.sock")){errno=EINVAL;return -1;}
	stream->opens++;
	return 55;
}

static int test_stream_open_server(void*opaque,const char*path){
	(void)opaque,(void)path;
	errno=ENOTSUP;
	return -1;
}

static int test_stream_accept(void*opaque,int fd){
	(void)opaque,(void)fd;
	errno=EAGAIN;
	return -1;
}

static ssize_t test_stream_read(void*opaque,int fd,void*buffer,size_t length){
	notification_test_stream*stream=opaque;
	size_t available,amount;
	if(fd!=55){errno=EBADF;return -1;}
	if(stream->read_again){stream->read_again=false;errno=EAGAIN;return -1;}
	if(stream->input_offset>=stream->input_size)return 0;
	available=stream->input_size-stream->input_offset;
	amount=length<available?length:available;
	if(amount>stream->chunk)amount=stream->chunk;
	memcpy(buffer,stream->input+stream->input_offset,amount);
	stream->input_offset+=amount;
	return (ssize_t)amount;
}

static ssize_t test_stream_write(void*opaque,int fd,const void*buffer,size_t length){
	notification_test_stream*stream=opaque;
	size_t amount=length;
	if(fd!=55){errno=EBADF;return -1;}
	if(amount>stream->chunk)amount=stream->chunk;
	if(amount>sizeof(stream->output)-stream->output_size){errno=ENOSPC;return -1;}
	memcpy(stream->output+stream->output_size,buffer,amount),stream->output_size+=amount;
	return (ssize_t)amount;
}

static int test_stream_close(void*opaque,int fd){
	notification_test_stream*stream=opaque;
	if(fd!=55){errno=EBADF;return -1;}
	stream->closes++;
	return 0;
}

static int test_stream_wait(void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms){
	notification_test_stream*stream=opaque;
	(void)timeout_ms;
	for(nfds_t index=0;index<count;index++)
		fds[index].revents=stream->wait_revents?:fds[index].events;
	return count?1:0;
}

static int test_stream_remove(void*opaque,const char*path){
	(void)opaque,(void)path;
	return 0;
}

static const notification_transport_ops test_transport={
	.open_server=test_stream_open_server,
	.open_client=test_stream_open_client,
	.accept=test_stream_accept,
	.read=test_stream_read,
	.write=test_stream_write,
	.close=test_stream_close,
	.wait=test_stream_wait,
	.remove=test_stream_remove,
};

static int test_daemon_open_server(void*opaque,const char*path){
	(void)opaque;
	if(strcmp(path,"/tmp/test-daemon.sock")){errno=EINVAL;return -1;}
	return TEST_DAEMON_LISTEN_FD;
}

static int test_daemon_open_client(void*opaque,const char*path){
	(void)opaque,(void)path;
	errno=ENOTSUP;
	return -1;
}

static int test_daemon_accept(void*opaque,int fd){
	notification_test_daemon_transport*transport=opaque;
	if(fd!=TEST_DAEMON_LISTEN_FD){errno=EBADF;return -1;}
	if(transport->accepted>=transport->accept_limit){errno=EAGAIN;return -1;}
	return TEST_DAEMON_CLIENT_FD+(int)transport->accepted++;
}

static ssize_t test_daemon_read(void*opaque,int fd,void*buffer,size_t length){
	notification_test_daemon_transport*transport=opaque;
	size_t available,amount;
	if(fd<TEST_DAEMON_CLIENT_FD||(size_t)(fd-TEST_DAEMON_CLIENT_FD)>=transport->accepted){errno=EBADF;return -1;}
	if(fd!=TEST_DAEMON_CLIENT_FD){errno=EAGAIN;return -1;}
	if(transport->input_offset>=transport->input_size){errno=EAGAIN;return -1;}
	available=transport->input_size-transport->input_offset;
	amount=length<available?length:available;
	memcpy(buffer,transport->input+transport->input_offset,amount);
	transport->input_offset+=amount;
	return (ssize_t)amount;
}

static ssize_t test_daemon_write(void*opaque,int fd,const void*buffer,size_t length){
	notification_test_daemon_transport*transport=opaque;
	if(fd!=TEST_DAEMON_CLIENT_FD){errno=EBADF;return -1;}
	if(length>sizeof(transport->output)-transport->output_size){errno=ENOSPC;return -1;}
	memcpy(transport->output+transport->output_size,buffer,length);
	transport->output_size+=length;
	return (ssize_t)length;
}

static int test_daemon_close(void*opaque,int fd){
	notification_test_daemon_transport*transport=opaque;
	if(fd>=TEST_DAEMON_CLIENT_FD&&(size_t)(fd-TEST_DAEMON_CLIENT_FD)<transport->accepted)
		transport->client_closes++;
	else if(fd==TEST_DAEMON_LISTEN_FD)transport->server_closes++;
	else{errno=EBADF;return -1;}
	return 0;
}

static int test_daemon_wait(void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms){
	notification_test_daemon_transport*transport=opaque;
	int ready=0;
	(void)timeout_ms;
	for(nfds_t index=0;index<count;index++){
		fds[index].revents=0;
		if(fds[index].fd==TEST_DAEMON_LISTEN_FD&&transport->accepted<transport->accept_limit)
			fds[index].revents=POLLIN;
		else if(fds[index].fd==TEST_DAEMON_CLIENT_FD){
			if((fds[index].events&POLLIN)&&transport->input_offset<transport->input_size)
				fds[index].revents|=POLLIN;
			if(fds[index].events&POLLOUT)fds[index].revents|=POLLOUT;
		}
		if(fds[index].revents)ready++;
	}
	return ready;
}

static int test_daemon_remove(void*opaque,const char*path){
	notification_test_daemon_transport*transport=opaque;
	if(strcmp(path,"/tmp/test-daemon.sock")){errno=EINVAL;return -1;}
	transport->removes++;
	return 0;
}

static int test_daemon_clock(void*opaque,uint64_t*milliseconds){
	(void)opaque;
	*milliseconds=test_daemon_now;
	return 0;
}

static const notification_transport_ops test_daemon_transport_ops={
	.open_server=test_daemon_open_server,
	.open_client=test_daemon_open_client,
	.accept=test_daemon_accept,
	.read=test_daemon_read,
	.write=test_daemon_write,
	.close=test_daemon_close,
	.wait=test_daemon_wait,
	.remove=test_daemon_remove,
};

static const notification_clock_ops test_daemon_clock_ops={.now_ms=test_daemon_clock};

static void test_partial_transport(void){
	notification_message message=test_message("Transport");
	notification_wire_reply reply;
	notification_wire_close closed;
	static notification_summary source={
		.created_ms=500,
		.id=93,
		.urgency=NOTIFICATION_URGENCY_NORMAL,
		.output=49,
		.title="Listed",
		.body="Listed body",
		.app="selftest",
	};
	static notification_summary listed[2];
	static notification_message decoded;
	size_t frame_length,count;
	uint32_t id=0,output,request_id,selected_action;
	uint16_t type;
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=3;
	check(notification_protocol_reply_encode(0,77,&reply)==0,"mock reply encodes");
	memcpy(test_stream.input,&reply,sizeof(reply)),test_stream.input_size=sizeof(reply);
	check(notification_client_submit(
		&test_transport,&test_stream,"/tmp/test-notification.sock",&message,&id
	)==0&&id==77&&test_stream.opens==1&&test_stream.closes==1&&
		notification_protocol_frame_length(
			test_stream.output,test_stream.output_size,&frame_length
		)==0&&frame_length==test_stream.output_size&&
		notification_protocol_decode(test_stream.output,frame_length,&decoded)==0&&
		!strcmp(decoded.title,"Transport"),
		"client transport handles repeated short reads and writes");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=3;
	message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	check(notification_protocol_reply_encode(0,78,&reply)==0&&
		notification_protocol_close_encode(
			78,NOTIFICATION_CLOSE_ACTION,0,&closed
		)==0,
		"watched submit replies encode");
	memcpy(test_stream.input,&reply,sizeof(reply));
	memcpy(test_stream.input+sizeof(reply),&closed,sizeof(closed));
	test_stream.input_size=sizeof(reply)+sizeof(closed);
	check(notification_client_submit_wait(
		&test_transport,&test_stream,"/tmp/test-notification.sock",&message,&id,
		&selected_action
	)==0&&id==78&&selected_action==0&&test_stream.opens==1&&test_stream.closes==1&&
		notification_protocol_decode(
			test_stream.output,test_stream.output_size,&decoded
	)==0&&(decoded.flags&NOTIFICATION_FLAG_WAIT),
		"watched submit waits for the matching close reply");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=2,test_stream.input_size=4;
	errno=0;
	check(notification_stream_read_all(
		&test_transport,&test_stream,55,&reply,sizeof(reply)
	)<0&&errno==EPIPE,"peer disconnect during a partial reply is reported");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=sizeof(test_stream.input);
	check(notification_protocol_reply_encode(0,91,&reply)==0,"readable-hangup reply encodes");
	memcpy(test_stream.input,&reply,sizeof(reply)),test_stream.input_size=sizeof(reply);
	test_stream.read_again=true,test_stream.wait_revents=POLLIN|POLLHUP;
	check(notification_stream_read_all(
		&test_transport,&test_stream,55,&reply,sizeof(reply)
	)==0,"readable data is consumed before a simultaneous stream hangup");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=5,test_stream.read_again=true;
	check(notification_protocol_snapshot_encode(
		49,&source,1,test_stream.input,sizeof(test_stream.input),&test_stream.input_size
	)==0&&notification_client_list_with_ops(
		&test_transport,&test_stream,"/tmp/test-notification.sock",49,
		listed,2,&count
	)==0&&count==1&&listed[0].id==93&&notification_protocol_request_decode(
		test_stream.output,test_stream.output_size,&type,&output,&request_id,
		&selected_action
	)==0&&type==NOTIFICATION_PROTOCOL_LIST&&output==49&&!request_id,
		"list transport handles readiness waits and a variable-length snapshot");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=4;
	check(notification_protocol_reply_encode(0,93,&reply)==0,
		"dismiss reply encodes its removed ID");
	memcpy(test_stream.input,&reply,sizeof(reply)),test_stream.input_size=sizeof(reply);
	check(notification_client_dismiss_with_ops(
		&test_transport,&test_stream,"/tmp/test-notification.sock",49,93
	)==0&&notification_protocol_request_decode(
		test_stream.output,test_stream.output_size,&type,&output,&request_id,
		&selected_action
	)==0&&type==NOTIFICATION_PROTOCOL_DISMISS&&output==49&&request_id==93,
		"dismiss transport sends its output-scoped request through short writes");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=4;
	check(notification_protocol_reply_encode(0,93,&reply)==0,
		"activate reply encodes its notification ID");
	memcpy(test_stream.input,&reply,sizeof(reply)),test_stream.input_size=sizeof(reply);
	check(notification_client_activate_with_ops(
		&test_transport,&test_stream,"/tmp/test-notification.sock",49,93,1
	)==0&&notification_protocol_request_decode(
		test_stream.output,test_stream.output_size,&type,&output,&request_id,
		&selected_action
	)==0&&type==NOTIFICATION_PROTOCOL_ACTIVATE&&output==49&&request_id==93&&
		selected_action==1,
		"activate transport sends the output-scoped action request");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=sizeof(test_stream.input);
	check(notification_protocol_reply_encode(ENOENT,0,&reply)==0,
		"dismiss error reply encodes without an assigned ID");
	memcpy(test_stream.input,&reply,sizeof(reply)),test_stream.input_size=sizeof(reply);
	errno=0;
	check(notification_client_dismiss_with_ops(
		&test_transport,&test_stream,"/tmp/test-notification.sock",49,93
	)<0&&errno==ENOENT,"dismiss transport propagates the daemon's status");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=sizeof(test_stream.input);
	source.output=50;
	check(notification_protocol_snapshot_encode(
		50,&source,1,test_stream.input,sizeof(test_stream.input),&test_stream.input_size
	)==0,"mismatched-output snapshot encodes for client validation");
	errno=0;
	check(notification_client_list_with_ops(
		&test_transport,&test_stream,"/tmp/test-notification.sock",49,
		listed,2,&count
	)<0&&errno==EPROTO,"list transport rejects a snapshot for another output");
	memset(&test_stream,0,sizeof(test_stream)),test_stream.chunk=sizeof(test_stream.input);
	check(notification_protocol_reply_encode(0,94,&reply)==0,
		"mismatched dismiss reply encodes for client validation");
	memcpy(test_stream.input,&reply,sizeof(reply)),test_stream.input_size=sizeof(reply);
	errno=0;
	check(notification_client_dismiss_with_ops(
		&test_transport,&test_stream,"/tmp/test-notification.sock",49,93
	)<0&&errno==EPROTO,"dismiss transport rejects a reply for another ID");
}

static void test_window_reset(void){
	memset(&test_window,0,sizeof(test_window));
	test_window.caps=(struct window_ioctl_caps){
		.version=WINDOW_ABI_VERSION,
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
			WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|WINDOW_FEATURE_RESTACK,
		.output_index=49,
		.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
		.width=TEST_WINDOW_WIDTH,
		.height=TEST_WINDOW_HEIGHT,
		.preferred_format=WINDOW_FORMAT_ARGB8888,
	};
}

static int test_window_open(void*opaque,const char*path,int flags){
	notification_test_window*window=opaque;
	if(strcmp(path,"/dev/window49")||(flags&(O_RDWR|O_CLOEXEC|O_NONBLOCK))!=
		(O_RDWR|O_CLOEXEC|O_NONBLOCK)){errno=EINVAL;return -1;}
	window->opens++;
	return TEST_WINDOW_FD;
}

static int test_window_close(void*opaque,int fd){
	notification_test_window*window=opaque;
	if(fd!=TEST_WINDOW_FD){errno=EBADF;return -1;}
	window->closes++;
	return 0;
}

static void test_window_size(notification_test_window*window,uint32_t width,uint32_t height){
	window->info.width=width,window->info.height=height;
	window->info.frame_width=width+2,window->info.frame_height=height+2;
	window->info.stride=(uint64_t)width*4;
	window->info.buffer_size=(uint64_t)width*height*4;
	window->info.map_size=window->info.buffer_size;
}

static int test_window_ioctl(void*opaque,int fd,unsigned long action,void*value){
	notification_test_window*window=opaque;
	if(fd!=TEST_WINDOW_FD){errno=EBADF;return -1;}
	switch(action){
	case WINDOW_IOC_GET_CAPS:*(struct window_ioctl_caps*)value=window->caps;return 0;
	case WINDOW_IOC_SET_TITLE:return 0;
	case WINDOW_IOC_CREATE:{
		struct window_ioctl_create*create=value;
		create->id=31;
		window->info=(struct window_ioctl_info){
			.version=WINDOW_ABI_VERSION,
			.flags=create->flags,
			.id=create->id,
			.desktop_id=create->desktop_id,
			.x=create->x,
			.y=create->y,
			.border_width=create->border_width,
			.format=create->format,
			.border_argb=create->border_argb,
			.opacity=create->opacity,
		};
		test_window_size(window,create->width,create->height),window->creates++;
		return 0;
	}
	case WINDOW_IOC_GET_INFO:*(struct window_ioctl_info*)value=window->info;return 0;
	case WINDOW_IOC_RESIZE:{
		struct window_ioctl_resize*resize=value;
		test_window_size(window,resize->width,resize->height),window->resizes++;
		return 0;
	}
	case WINDOW_IOC_MOVE:{
		struct window_ioctl_position*position=value;
		window->info.x=position->x,window->info.y=position->y,window->moves++;
		return 0;
	}
	case WINDOW_IOC_DAMAGE:window->damages++;return 0;
	case WINDOW_IOC_PRESENT:
		window->presents++;
		((struct window_ioctl_present*)value)->frame=window->presents;
		return 0;
	case WINDOW_IOC_RESTACK:return 0;
	case WINDOW_IOC_DESTROY:window->destroys++;return 0;
	default:errno=ENOTTY;return -1;
	}
}

static void*test_window_map(void*opaque,int fd,size_t length){
	notification_test_window*window=opaque;
	if(fd!=TEST_WINDOW_FD||length>sizeof(window->pixels)){errno=ENOMEM;return MAP_FAILED;}
	window->maps++;
	return window->pixels;
}

static int test_window_unmap(void*opaque,void*address,size_t length){
	notification_test_window*window=opaque;
	(void)length;
	if(address!=window->pixels){errno=EINVAL;return -1;}
	window->unmaps++;
	return 0;
}

static ssize_t test_window_read(void*opaque,int fd,void*buffer,size_t length){
	(void)opaque,(void)buffer,(void)length;
	if(fd!=TEST_WINDOW_FD){errno=EBADF;return -1;}
	errno=EAGAIN;
	return -1;
}

static int test_window_wait(void*opaque,int fd,int timeout_ms){
	(void)opaque,(void)timeout_ms;
	if(fd!=TEST_WINDOW_FD){errno=EBADF;return -1;}
	return 0;
}

static const gui_window_client_ops test_window_ops={
	.open=test_window_open,
	.close=test_window_close,
	.ioctl=test_window_ioctl,
	.map=test_window_map,
	.unmap=test_window_unmap,
	.read=test_window_read,
	.wait=test_window_wait,
};

static void test_daemon_wait_lifecycle(void){
	notification_daemon_config config={
		.clock=&test_daemon_clock_ops,
		.transport=&test_daemon_transport_ops,
		.transport_opaque=&test_daemon_transport,
		.window_ops=&test_window_ops,
		.window_opaque=&test_window,
		.socket_path="/tmp/test-daemon.sock",
		.default_output=49,
	};
	notification_message message=test_message("Wait lifecycle");
	notification_wire_reply submitted;
	notification_wire_close closed;
	size_t frame_length;
	int submitted_status;
	uint32_t submitted_id,closed_id,action_index;
	notification_close_reason close_reason;
	memset(&test_daemon,0,sizeof(test_daemon));
	memset(&test_daemon_transport,0,sizeof(test_daemon_transport));
	test_daemon_transport.accept_limit=1;
	test_window_reset(),test_daemon_now=100;
	message.timeout_ms=10,message.flags|=NOTIFICATION_FLAG_WAIT;
	message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	check(notification_protocol_encode(
		&message,test_daemon_transport.input,sizeof(test_daemon_transport.input),&frame_length
	)==0,"wait lifecycle request encodes");
	test_daemon_transport.input_size=frame_length;
	check(notification_daemon_init(&test_daemon,&config)==0&&
		notification_daemon_open(&test_daemon)==0,
		"wait lifecycle daemon opens its in-memory listener");
	check(notification_daemon_step(&test_daemon,0)==1&&test_daemon_transport.accepted==1,
		"wait lifecycle daemon accepts the submitting client");
	check(notification_daemon_step(&test_daemon,0)==1&&test_daemon.model.count==1&&
		test_daemon.clients[0].watch_id==test_daemon.model.items[0].id&&
		!(test_daemon.model.items[0].message.flags&NOTIFICATION_FLAG_WAIT),
		"wait lifecycle stores the notification without its transport flag");
	check(notification_daemon_step(&test_daemon,0)==1&&test_daemon.clients[0].waiting&&
		test_daemon_transport.output_size==sizeof(notification_wire_reply),
		"wait lifecycle sends the assigned ID and retains the connection");
	check(notification_daemon_activate(
		&test_daemon,test_daemon.model.items[0].id,0
	)==1&&!test_daemon.model.count,"wait lifecycle selects a notification action");
	check(notification_daemon_step(&test_daemon,0)==1&&
		test_daemon.clients[0].replying,
		"wait lifecycle action queues a close reply");
	check(notification_daemon_step(&test_daemon,0)==1&&test_daemon.clients[0].fd<0&&
		test_daemon_transport.output_size==sizeof(notification_wire_reply)*2&&
		test_daemon_transport.client_closes==1,
		"wait lifecycle sends close confirmation and releases the client");
	memcpy(&submitted,test_daemon_transport.output,sizeof(submitted));
	memcpy(&closed,test_daemon_transport.output+sizeof(submitted),sizeof(closed));
	check(notification_protocol_reply_decode(
		&submitted,&submitted_status,&submitted_id
	)==0&&!submitted_status&&notification_protocol_close_decode(
		&closed,&closed_id,&close_reason,&action_index
	)==0&&submitted_id==closed_id&&close_reason==NOTIFICATION_CLOSE_ACTION&&
		action_index==0,
		"wait lifecycle returns the matching selected action");
	check(notification_daemon_destroy(&test_daemon)==0&&
		test_daemon_transport.server_closes==1&&test_daemon_transport.removes==1,
		"wait lifecycle daemon releases its listener and socket path");
}

static void test_daemon_client_growth(void){
	notification_daemon_config config={
		.clock=&test_daemon_clock_ops,
		.transport=&test_daemon_transport_ops,
		.transport_opaque=&test_daemon_transport,
		.socket_path="/tmp/test-daemon.sock",
		.default_output=49,
	};
	memset(&test_daemon,0,sizeof(test_daemon));
	memset(&test_daemon_transport,0,sizeof(test_daemon_transport));
	test_daemon_transport.accept_limit=TEST_DAEMON_MANY_CLIENTS;
	check(notification_daemon_init(&test_daemon,&config)==0&&
		notification_daemon_open(&test_daemon)==0,
		"client-growth daemon opens its in-memory listener");
	check(notification_daemon_step(&test_daemon,0)==1&&
		test_daemon_transport.accepted==TEST_DAEMON_MANY_CLIENTS&&
		test_daemon.client_capacity>=TEST_DAEMON_MANY_CLIENTS&&
		test_daemon.clients[0].fd==TEST_DAEMON_CLIENT_FD&&
		test_daemon.clients[TEST_DAEMON_MANY_CLIENTS-1U].fd==
			TEST_DAEMON_CLIENT_FD+(int)TEST_DAEMON_MANY_CLIENTS-1,
		"daemon grows beyond the former sixteen-client limit without dropping connections");
	check(notification_daemon_step(&test_daemon,0)==1&&
		test_daemon.poll_capacity>=TEST_DAEMON_MANY_CLIENTS+1U,
		"poll storage grows to cover every retained client");
	check(notification_daemon_destroy(&test_daemon)==0&&
		test_daemon_transport.client_closes==TEST_DAEMON_MANY_CLIENTS&&
		!test_daemon.clients&&!test_daemon.poll_fds&&!test_daemon.poll_map&&
		!test_daemon.client_capacity&&!test_daemon.poll_capacity,
		"client-growth teardown closes every connection and releases dynamic storage");
}

static struct window_event test_close_event(notification_output*output,uint32_t type,uint32_t slot,int value){
	gui_rect close=output->close_rects[output->item_count-1];
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=output->window.info.id,
		.input={
			.local_x=close.x+1,
			.local_y=close.y+1,
			.slot=slot,
			.input_code=BTN_LEFT,
			.input_value=value,
		},
	};
}

static void test_output_registry(void){
	static notification_daemon daemon;
	notification_output*first;
	memset(&daemon,0,sizeof(daemon));
	first=notification_output_get(&daemon,100);
	check(first&&first->index==100,"output registry allocates its initial sparse entry");
	for(unsigned index=1;index<64;index++)
		check(notification_output_get(&daemon,100U+index)!=NULL,
			"output registry grows beyond its initial pointer capacity");
	check(daemon.output_count==64&&daemon.output_capacity>=daemon.output_count&&
		notification_output_find(&daemon,100)==first&&first->index==100,
		"output registry growth preserves stable output objects");
	check(notification_output_get(&daemon,WINDOW_OUTPUT_INDEX_MAX)!=NULL&&
		daemon.output_count==65,
		"output registry accepts the highest usable output index");
	check(notification_output_remove(
		&daemon,notification_output_find(&daemon,132)
	)==0&&daemon.output_count==64&&!notification_output_find(&daemon,132),
		"output registry removes an inactive sparse entry");
	notification_output_registry_clear(&daemon);
	check(!daemon.outputs&&!daemon.output_count&&!daemon.output_capacity,
		"output registry cleanup releases every pointer slot");
}

static void test_window_stack(void){
	notification_message message=test_message("Window one");
	notification_output*output;
	const gui_accessibility_node*item_node;
	struct window_event event;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	check(notification_model_init(&test_daemon.model,49)==0,"window test model initializes");
	test_daemon.window_ops=&test_window_ops,test_daemon.window_opaque=&test_window;
	check(notification_model_submit(&test_daemon.model,&message,0,NULL)==0,
		"first window notification queues");
	message=test_message("Window two");
	check(notification_model_submit(&test_daemon.model,&message,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0&&test_window.opens==1&&
		test_window.creates==1&&test_window.damages==1&&test_window.presents==1&&
		test_daemon.output_count==1&&test_daemon.outputs[0]->index==49,
		"one stacked output window maps, damages, and presents two notifications");
	output=test_daemon.outputs[0];
	check(notification_accessibility_build(
		&output->accessibility,&test_daemon,output
	)==0&&output->accessibility.tree.count==5,
		"notification output publishes its window, list, and visible cards");
	item_node=gui_accessibility_find(
		&output->accessibility.tree,NOTIFICATION_ACCESSIBILITY_ITEM_BASE
	);
	check(item_node&&item_node->role==GUI_ACCESSIBILITY_ROLE_LIST_ITEM&&
		item_node->name_length>0,
		"notification semantic cards expose their title and dismiss action");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=output->window.info.id,
		.accessibility={
			.node_id=NOTIFICATION_ACCESSIBILITY_ITEM_BASE,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		output->accessibility.focused_id==NOTIFICATION_ACCESSIBILITY_ITEM_BASE,
		"notification semantic focus selects a visible card");
	event=test_close_event(output,WINDOW_EVENT_POINTER_BUTTON,0,1);
	check(notification_output_handle(&test_daemon,output,&event)==1,
		"directed pointer press captures a close target without keyboard focus");
	event.input.input_value=0;
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		test_daemon.model.count==1&&notification_outputs_refresh(&test_daemon)==0,
		"matching directed pointer release dismisses and relayouts the stack");
	event=test_close_event(output,WINDOW_EVENT_TOUCH_DOWN,4,1);
	check(notification_output_handle(&test_daemon,output,&event)==1&&output->touch_active,
		"first directed touch slot captures a close target");
	event.input.slot=5;
	check(notification_output_handle(&test_daemon,output,&event)==0&&output->touch_slot==4,
		"a second touch slot cannot steal an active close gesture");
	event.type=WINDOW_EVENT_TOUCH_CANCEL;
	check(notification_output_handle(&test_daemon,output,&event)==0&&output->touch_active,
		"cancellation from a non-owning touch slot leaves the active gesture intact");
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.flags|=WINDOW_EVENT_OVERFLOW;
	check(notification_output_handle(&test_daemon,output,&event)==0&&!output->touch_active&&
		output->pressed_id==NOTIFICATION_ID_NONE,
		"event overflow clears stale notification input captures");
	event.flags=WINDOW_EVENT_HAS_TARGET,event.type=WINDOW_EVENT_TOUCH_DOWN,event.input.slot=4;
	check(notification_output_handle(&test_daemon,output,&event)==1&&output->touch_active,
		"touch input can be captured again after overflow recovery");
	event.input.slot=5;
	event.type=WINDOW_EVENT_TOUCH_UP;
	check(notification_output_handle(&test_daemon,output,&event)==0&&test_daemon.model.count==1,
		"release from a non-owning touch slot is ignored");
	event.input.slot=4;
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		test_daemon.model.count==0&&notification_outputs_refresh(&test_daemon)==0&&
		test_window.destroys==1&&test_window.closes==1&&!test_daemon.output_count,
		"owning touch release dismisses the last item and closes the empty output window");
	notification_outputs_destroy(&test_daemon);
	check(!test_daemon.outputs&&!test_daemon.output_capacity,
		"window stack cleanup releases the sparse output registry");
}

static notification_message test_action_message(const char*title){
	notification_message message=test_message(title);
	message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	return message;
}

static void test_window_actions(void){
	notification_message message=test_action_message("Pointer action");
	notification_output*output;
	const gui_accessibility_node*action_node;
	struct window_event event;
	gui_rect action;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	check(notification_model_init(&test_daemon.model,49)==0,"action window model initializes");
	test_daemon.window_ops=&test_window_ops,test_daemon.window_opaque=&test_window;
	check(notification_model_submit(&test_daemon.model,&message,0,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"action notification renders its software card");
	output=test_daemon.outputs[0],action=output->action_rects[0][0];
	check(!gui_rect_empty(&action)&&output->action_targets[0][0].id==
		test_daemon.model.items[0].id,
		"action notification exposes a stable pointer target");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=output->window.info.id,
		.input={
			.local_x=action.x+1,
			.local_y=action.y+1,
			.input_code=BTN_LEFT,
			.input_value=1,
		},
	};
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		output->pressed_action==0,"pointer press captures a notification action");
	event.input.input_value=0;
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		!test_daemon.model.count&&notification_outputs_refresh(&test_daemon)==0,
		"matching pointer release activates and removes the notification");
	message=test_action_message("Accessible action");
	check(notification_model_submit(&test_daemon.model,&message,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"accessible action notification renders");
	output=test_daemon.outputs[0];
	check(notification_accessibility_build(
		&output->accessibility,&test_daemon,output
	)==0,"action accessibility tree builds");
	action_node=gui_accessibility_find(
		&output->accessibility.tree,NOTIFICATION_ACCESSIBILITY_ACTION_BASE
	);
	check(action_node&&action_node->role==GUI_ACCESSIBILITY_ROLE_BUTTON&&
		!strcmp(action_node->name,"Open"),
		"notification action is exposed as a named semantic button");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=output->window.info.id,
		.accessibility={
			.node_id=NOTIFICATION_ACCESSIBILITY_ACTION_BASE,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		!test_daemon.model.count&&notification_outputs_refresh(&test_daemon)==0,
		"semantic activation selects and removes the notification action");
	notification_outputs_destroy(&test_daemon);
	check(!test_daemon.outputs&&!test_daemon.output_capacity,
		"action window cleanup releases its output registry");
}

static void test_window_default_action(void){
	notification_message message=test_action_message("Default action");
	notification_output*output;
	const gui_accessibility_node*item_node,*action_node;
	struct window_event event;
	gui_rect item;
	strlcpy(
		message.actions[0].name,NOTIFICATION_ACTION_DEFAULT,
		sizeof(message.actions[0].name)
	);
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	check(notification_model_init(&test_daemon.model,49)==0,
		"default-action window model initializes");
	test_daemon.window_ops=&test_window_ops,test_daemon.window_opaque=&test_window;
	check(notification_model_submit(&test_daemon.model,&message,0,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"default-action notification renders its software card");
	output=test_daemon.outputs[0],item=output->item_rects[0];
	check(output->default_actions[0]==0&&gui_rect_empty(&output->action_rects[0][0]),
		"default action is attached to the card instead of a visible button");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=output->window.info.id,
		.input={
			.local_x=item.x+item.width/2,
			.local_y=item.y+item.height/2,
			.input_code=BTN_LEFT,
			.input_value=1,
		},
	};
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		output->pressed_action==0,"card press captures the default action");
	event.input.input_value=0;
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		!test_daemon.model.count&&notification_outputs_refresh(&test_daemon)==0,
		"card release activates and removes the default-action notification");
	message=test_action_message("Accessible default action");
	strlcpy(
		message.actions[0].name,NOTIFICATION_ACTION_DEFAULT,
		sizeof(message.actions[0].name)
	);
	check(notification_model_submit(&test_daemon.model,&message,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"accessible default-action notification renders");
	output=test_daemon.outputs[0];
	check(notification_accessibility_build(
		&output->accessibility,&test_daemon,output
	)==0,"default-action accessibility tree builds");
	item_node=gui_accessibility_find(
		&output->accessibility.tree,NOTIFICATION_ACCESSIBILITY_ITEM_BASE
	);
	action_node=gui_accessibility_find(
		&output->accessibility.tree,NOTIFICATION_ACCESSIBILITY_ACTION_BASE
	);
	check(item_node&&item_node->actions&
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE)&&!action_node,
		"default action is exposed on the semantic card without a duplicate button");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=output->window.info.id,
		.accessibility={
			.node_id=NOTIFICATION_ACCESSIBILITY_ITEM_BASE,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	check(notification_output_handle(&test_daemon,output,&event)==1&&
		!test_daemon.model.count&&notification_outputs_refresh(&test_daemon)==0,
		"semantic card activation selects the default action");
	notification_outputs_destroy(&test_daemon);
}

int main(void){
	static notification_daemon empty;
	test_protocol();
	test_queue();
	test_snapshot();
	test_partial_transport();
	test_daemon_wait_lifecycle();
	test_daemon_client_growth();
	test_output_registry();
	test_window_stack();
	test_window_actions();
	test_window_default_action();
	check(notification_daemon_destroy(&empty)==0,
		"destroying an uninitialized daemon is a no-op");
	if(failures){
		printf("notification selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("notification selftest: all checks passed\n");
	return 0;
}
