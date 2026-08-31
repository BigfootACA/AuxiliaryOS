/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define NOTIFICATION_OUTPUT_INITIAL_CAPACITY 4U
#define NOTIFICATION_POLL_MAX (1U+NOTIFICATION_CLIENT_MAX+NOTIFICATION_QUEUE_MAX)

typedef enum notification_poll_kind notification_poll_kind;
typedef struct notification_poll_map notification_poll_map;

enum notification_poll_kind{
	NOTIFICATION_POLL_LISTENER,
	NOTIFICATION_POLL_CLIENT,
	NOTIFICATION_POLL_OUTPUT,
};

struct notification_poll_map{
	notification_poll_kind kind;
	size_t index;
};

static bool notification_transport_valid(const notification_transport_ops*ops){
	return ops&&ops->open_server&&ops->open_client&&ops->accept&&ops->read&&
		ops->write&&ops->close&&ops->wait&&ops->remove;
}

notification_output*notification_output_find(
	notification_daemon*daemon,unsigned index
){
	if(!daemon||index>WINDOW_OUTPUT_INDEX_MAX)return NULL;
	for(size_t slot=0;slot<daemon->output_count;slot++)
		if(daemon->outputs[slot]->index==index)return daemon->outputs[slot];
	return NULL;
}

notification_output*notification_output_get(
	notification_daemon*daemon,unsigned index
){
	notification_output**outputs;
	notification_output*output;
	size_t capacity;
	if(!daemon||index>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return NULL;}
	if((output=notification_output_find(daemon,index)))return output;
	if(daemon->output_count==daemon->output_capacity){
		capacity=daemon->output_capacity?:NOTIFICATION_OUTPUT_INITIAL_CAPACITY;
		if(capacity<=daemon->output_count){
			if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return NULL;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*outputs)){errno=EOVERFLOW;return NULL;}
		outputs=realloc(daemon->outputs,capacity*sizeof(*outputs));
		if(!outputs)return NULL;
		daemon->outputs=outputs,daemon->output_capacity=capacity;
	}
	if(!(output=calloc(1,sizeof(*output))))return NULL;
	output->index=index;
	daemon->outputs[daemon->output_count++]=output;
	return output;
}

int notification_output_remove(
	notification_daemon*daemon,notification_output*output
){
	size_t slot;
	if(!daemon||!output||output->active){errno=EINVAL;return -1;}
	for(slot=0;slot<daemon->output_count;slot++)if(daemon->outputs[slot]==output)break;
	if(slot==daemon->output_count){errno=ENOENT;return -1;}
	free(output);
	if(slot+1U<daemon->output_count)memmove(
		&daemon->outputs[slot],&daemon->outputs[slot+1U],
		(daemon->output_count-slot-1U)*sizeof(daemon->outputs[0])
	);
	daemon->outputs[--daemon->output_count]=NULL;
	return 0;
}

void notification_output_registry_clear(notification_daemon*daemon){
	if(!daemon)return;
	for(size_t index=0;index<daemon->output_count;index++)free(daemon->outputs[index]);
	free(daemon->outputs);
	daemon->outputs=NULL,daemon->output_count=0,daemon->output_capacity=0;
}

int notification_daemon_init(
	notification_daemon*daemon,const notification_daemon_config*config
){
	const notification_clock_ops*clock;
	const notification_transport_ops*transport;
	if(!daemon||!config||config->default_output>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	clock=config->clock?:&notification_posix_clock;
	transport=config->transport?:&notification_posix_transport;
	if(!clock->now_ms||!notification_transport_valid(transport)){errno=EINVAL;return -1;}
	memset(daemon,0,sizeof(*daemon));
	if(notification_model_init(&daemon->model,config->default_output)<0)return -1;
	daemon->clock=clock,daemon->clock_opaque=config->clock_opaque;
	daemon->transport=transport,daemon->transport_opaque=config->transport_opaque;
	daemon->window_ops=config->window_ops,daemon->window_opaque=config->window_opaque;
	daemon->socket_path=config->socket_path?:NOTIFICATION_SOCKET_DEFAULT;
	daemon->listen_fd=-1;
	for(unsigned index=0;index<NOTIFICATION_CLIENT_MAX;index++)daemon->clients[index].fd=-1;
	daemon->initialized=true;
	return 0;
}

int notification_daemon_open(notification_daemon*daemon){
	if(!daemon||!daemon->initialized){errno=EINVAL;return -1;}
	if(daemon->listen_fd>=0){errno=EBUSY;return -1;}
	daemon->listen_fd=daemon->transport->open_server(daemon->transport_opaque,daemon->socket_path);
	if(daemon->listen_fd<0)return -1;
	daemon->running=true,daemon->socket_owned=true;
	return 0;
}

static void notification_connection_close(
	notification_daemon*daemon,notification_connection*connection
){
	if(connection->fd>=0)
		(void)daemon->transport->close(daemon->transport_opaque,connection->fd);
	memset(connection,0,sizeof(*connection));
	connection->fd=-1;
}

static notification_connection*notification_connection_free(notification_daemon*daemon){
	for(unsigned index=0;index<NOTIFICATION_CLIENT_MAX;index++)
		if(daemon->clients[index].fd<0)return &daemon->clients[index];
	return NULL;
}

static int notification_daemon_accept(notification_daemon*daemon){
	for(;;){
		notification_connection*connection;
		int fd=daemon->transport->accept(daemon->transport_opaque,daemon->listen_fd);
		if(fd<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
			return -1;
		}
		connection=notification_connection_free(daemon);
		if(!connection){
			(void)daemon->transport->close(daemon->transport_opaque,fd);
			continue;
		}
		memset(connection,0,sizeof(*connection));
		connection->fd=fd;
	}
}

static int notification_connection_reply(notification_connection*connection,int status,uint32_t id){
	if(status<=0)status=EPROTO;
	if(notification_protocol_reply_encode(status,id,&connection->response.reply)<0)return -1;
	connection->watch_id=0,connection->waiting=false;
	connection->close_reason=NOTIFICATION_CLOSE_CLOSED;
	connection->action_index=NOTIFICATION_ACTION_NONE;
	connection->replying=true,connection->sent=0;
	connection->response_size=sizeof(connection->response.reply);
	return 0;
}

static int notification_connection_success(notification_connection*connection,uint32_t id){
	if(notification_protocol_reply_encode(0,id,&connection->response.reply)<0)return -1;
	connection->replying=true,connection->sent=0;
	connection->response_size=sizeof(connection->response.reply);
	return 0;
}

static int notification_request_output(
	const notification_daemon*daemon,uint32_t requested,uint32_t*output
){
	if(requested==NOTIFICATION_OUTPUT_DEFAULT)requested=daemon->model.default_output;
	if(requested>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	*output=requested;
	return 0;
}

static int notification_connection_submit(
	notification_daemon*daemon,notification_connection*connection
){
	notification_message message;
	uint64_t now_ms;
	uint32_t output;
	uint32_t id;
	notification_output*output_state;
	bool prepared,wait;
	if(notification_protocol_decode(connection->receive,connection->expected,&message)<0)
		return notification_connection_reply(connection,errno,0);
	wait=message.flags&NOTIFICATION_FLAG_WAIT;
	message.flags&=~NOTIFICATION_FLAG_WAIT;
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0)
		return notification_connection_reply(connection,errno,0);
	output=message.output==NOTIFICATION_OUTPUT_DEFAULT?daemon->model.default_output:message.output;
	output_state=notification_output_find(daemon,output);
	prepared=!output_state||!output_state->active;
	if(notification_output_prepare(daemon,output)<0)
		return notification_connection_reply(connection,errno,0);
	if(!(output_state=notification_output_find(daemon,output)))
		return notification_connection_reply(connection,EIO,0);
	if(notification_model_submit(&daemon->model,&message,now_ms,&id)<0){
		int saved=errno;
		if(prepared)(void)notification_output_disconnect(daemon,output_state);
		errno=saved;
		return notification_connection_reply(connection,errno,0);
	}
	daemon->dirty=true;
	if(wait){
		connection->watch_id=id;
		connection->close_reason=NOTIFICATION_CLOSE_CLOSED;
		connection->action_index=NOTIFICATION_ACTION_NONE;
	}
	return notification_connection_success(connection,id);
}

static int notification_connection_list(
	notification_daemon*daemon,notification_connection*connection,
	uint32_t requested_output
){
	notification_summary*items=(notification_summary*)(connection->response.bytes+
		sizeof(notification_wire_snapshot_header));
	uint32_t output;
	size_t count;
	if(notification_request_output(daemon,requested_output,&output)<0)
		return notification_connection_reply(connection,errno,0);
	count=notification_model_snapshot(
		&daemon->model,output,items,NOTIFICATION_SNAPSHOT_MAX
	);
	if(notification_protocol_snapshot_encode(
		output,items,count,connection->response.bytes,
		sizeof(connection->response),&connection->response_size
	)<0)return notification_connection_reply(connection,errno,0);
	connection->replying=true,connection->sent=0;
	return 0;
}

static int notification_connection_dismiss(
	notification_daemon*daemon,notification_connection*connection,
	uint32_t requested_output,uint32_t id
){
	uint32_t output;
	if(notification_request_output(daemon,requested_output,&output)<0)
		return notification_connection_reply(connection,errno,0);
	if(notification_model_dismiss_output(&daemon->model,output,id)<0)
		return notification_connection_reply(connection,errno,0);
	daemon->dirty=true;
	return notification_connection_success(connection,id);
}

static int notification_connection_activate(
	notification_daemon*daemon,notification_connection*connection,
	uint32_t requested_output,uint32_t id,uint32_t action_index
){
	uint32_t output;
	if(notification_request_output(daemon,requested_output,&output)<0)
		return notification_connection_reply(connection,errno,0);
	for(size_t index=0;index<daemon->model.count;index++)
		if(daemon->model.items[index].id==id&&
			daemon->model.items[index].message.output!=output)
			return notification_connection_reply(connection,ENOENT,0);
	if(notification_daemon_activate(daemon,id,action_index)<0)
		return notification_connection_reply(connection,errno,0);
	return notification_connection_success(connection,id);
}

static int notification_connection_dispatch(
	notification_daemon*daemon,notification_connection*connection
){
	notification_wire_header header;
	uint16_t type;
	uint32_t output,id,action_index;
	memcpy(&header,connection->receive,sizeof(header));
	if(header.type==NOTIFICATION_PROTOCOL_SUBMIT)
		return notification_connection_submit(daemon,connection);
	if(notification_protocol_request_decode(
		connection->receive,connection->expected,&type,&output,&id,&action_index
	)<0)return notification_connection_reply(connection,errno,0);
	if(type==NOTIFICATION_PROTOCOL_LIST)
		return notification_connection_list(daemon,connection,output);
	if(type==NOTIFICATION_PROTOCOL_ACTIVATE)
		return notification_connection_activate(
			daemon,connection,output,id,action_index
		);
	return notification_connection_dismiss(daemon,connection,output,id);
}

static int notification_connection_read(
	notification_daemon*daemon,notification_connection*connection
){
	while(!connection->replying){
		size_t capacity=(connection->expected?:sizeof(connection->receive))-connection->received;
		ssize_t result;
		if(!capacity)return notification_connection_reply(connection,EMSGSIZE,0);
		result=daemon->transport->read(
			daemon->transport_opaque,connection->fd,
			connection->receive+connection->received,capacity
		);
		if(result>0){
			connection->received+=(size_t)result;
			if(!connection->expected&&connection->received>=sizeof(notification_wire_header)){
				if(notification_protocol_frame_length(
					connection->receive,connection->received,&connection->expected
				)<0)return notification_connection_reply(connection,errno,0);
				if(connection->received>connection->expected)
					return notification_connection_reply(connection,EPROTO,0);
			}
			if(connection->expected&&connection->received==connection->expected)
				return notification_connection_dispatch(daemon,connection);
			continue;
		}
		if(result==0){notification_connection_close(daemon,connection);return 0;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
		return -1;
	}
	return 0;
}

static int notification_connection_write(
	notification_daemon*daemon,notification_connection*connection
){
	const uint8_t*response=connection->response.bytes;
	while(connection->sent<connection->response_size){
		ssize_t result=daemon->transport->write(
			daemon->transport_opaque,connection->fd,response+connection->sent,
			connection->response_size-connection->sent
		);
		if(result>0){connection->sent+=(size_t)result;continue;}
		if(result==0){notification_connection_close(daemon,connection);return 0;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
		return -1;
	}
	if(connection->watch_id&&!connection->waiting){
		connection->received=0,connection->expected=0,connection->sent=0;
		connection->response_size=0,connection->replying=false,connection->waiting=true;
		return 0;
	}
	notification_connection_close(daemon,connection);
	return 0;
}

static int notification_connection_wait_read(
	notification_daemon*daemon,notification_connection*connection
){
	uint8_t byte;
	ssize_t result;
	do result=daemon->transport->read(
		daemon->transport_opaque,connection->fd,&byte,sizeof(byte)
	);while(result<0&&errno==EINTR);
	if(result<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return 0;
	notification_connection_close(daemon,connection);
	return 0;
}

static int notification_connection_close_event(notification_connection*connection){
	if(notification_protocol_close_encode(
		connection->watch_id,connection->close_reason,
		connection->action_index,&connection->response.close
	)<0)return -1;
	connection->replying=true,connection->sent=0;
	connection->response_size=sizeof(connection->response.close);
	return 0;
}

static int notification_waiters_refresh(notification_daemon*daemon){
	for(unsigned index=0;index<NOTIFICATION_CLIENT_MAX;index++){
		notification_connection*connection=&daemon->clients[index];
		if(connection->fd<0||!connection->waiting||connection->replying||
			notification_model_contains(&daemon->model,connection->watch_id))continue;
		if(notification_connection_close_event(connection)<0)return -1;
	}
	return 0;
}

int notification_daemon_activate(
	notification_daemon*daemon,uint32_t id,uint32_t action_index
){
	notification_item*item=NULL;
	if(!daemon||!id){errno=EINVAL;return -1;}
	for(size_t index=0;index<daemon->model.count;index++)
		if(daemon->model.items[index].id==id){item=&daemon->model.items[index];break;}
	if(!item){errno=ENOENT;return -1;}
	if(action_index>=item->message.action_count){errno=EINVAL;return -1;}
	for(unsigned index=0;index<NOTIFICATION_CLIENT_MAX;index++){
		notification_connection*connection=&daemon->clients[index];
		if(connection->fd<0||connection->watch_id!=id)continue;
		connection->close_reason=NOTIFICATION_CLOSE_ACTION;
		connection->action_index=action_index;
	}
	if(notification_model_dismiss(&daemon->model,id)<0)return -1;
	daemon->dirty=true;
	return 1;
}

static size_t notification_poll_build(
	notification_daemon*daemon,struct pollfd*fds,notification_poll_map*map
){
	size_t count=0;
	fds[count]=(struct pollfd){.fd=daemon->listen_fd,.events=POLLIN};
	map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_LISTENER};
	for(unsigned index=0;index<NOTIFICATION_CLIENT_MAX;index++){
		notification_connection*connection=&daemon->clients[index];
		if(connection->fd<0)continue;
		fds[count]=(struct pollfd){
			.fd=connection->fd,
			.events=(short)(connection->replying?POLLOUT:POLLIN),
		};
		map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_CLIENT,.index=index};
	}
	for(size_t index=0;index<daemon->output_count;index++){
		notification_output*output=daemon->outputs[index];
		if(!output->active)continue;
		fds[count]=(struct pollfd){.fd=output->window.fd,.events=POLLIN};
		map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_OUTPUT,.index=index};
	}
	return count;
}

static int notification_output_drain(
	notification_daemon*daemon,notification_output*output
){
	return notification_output_poll(daemon,output);
}

static int notification_poll_dispatch(
	notification_daemon*daemon,struct pollfd*fds,
	const notification_poll_map*map,size_t count
){
	for(size_t index=0;index<count;index++){
		short events=fds[index].revents;
		if(!events)continue;
		if(map[index].kind==NOTIFICATION_POLL_LISTENER){
			if(events&POLLIN&&notification_daemon_accept(daemon)<0)return -1;
			if(events&(POLLERR|POLLHUP|POLLNVAL)){errno=EIO;return -1;}
			continue;
		}
		if(map[index].kind==NOTIFICATION_POLL_CLIENT){
			notification_connection*connection=&daemon->clients[map[index].index];
			if(events&POLLIN){
				int read_result=connection->waiting&&!connection->replying?
					notification_connection_wait_read(daemon,connection):
					notification_connection_read(daemon,connection);
				if(read_result<0)notification_connection_close(daemon,connection);
			}
			if(connection->fd>=0&&events&POLLOUT&&notification_connection_write(daemon,connection)<0)
				notification_connection_close(daemon,connection);
			if(connection->fd>=0&&events&(POLLERR|POLLNVAL))
				notification_connection_close(daemon,connection);
			else if(connection->fd>=0&&events&(POLLHUP|POLLRDHUP)&&!connection->replying)
				notification_connection_close(daemon,connection);
			continue;
		}
		if(map[index].kind==NOTIFICATION_POLL_OUTPUT){
			notification_output*output=daemon->outputs[map[index].index];
			if(events&POLLIN&&notification_output_drain(daemon,output)<0)return -1;
			if(events&(POLLERR|POLLHUP|POLLNVAL)){
				if(notification_output_disconnect(daemon,output)<0)return -1;
			}
		}
	}
	return 0;
}

int notification_daemon_step(notification_daemon*daemon,int timeout_ms){
	struct pollfd fds[NOTIFICATION_POLL_MAX];
	notification_poll_map map[NOTIFICATION_POLL_MAX];
	uint64_t now_ms;
	int expiry_timeout,result;
	size_t count;
	if(!daemon||!daemon->running||daemon->listen_fd<0){errno=EINVAL;return -1;}
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0||
		notification_model_timeout(&daemon->model,now_ms,&expiry_timeout)<0)return -1;
	if(expiry_timeout>=0&&(timeout_ms<0||expiry_timeout<timeout_ms))timeout_ms=expiry_timeout;
	count=notification_poll_build(daemon,fds,map);
	do result=daemon->transport->wait(daemon->transport_opaque,fds,count,timeout_ms);
	while(result<0&&errno==EINTR&&daemon->running);
	if(result<0&&errno==EINTR&&!daemon->running)return 0;
	if(result<0)return -1;
	if(result>0&&notification_poll_dispatch(daemon,fds,map,count)<0)return -1;
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0)return -1;
	if(notification_model_expire(&daemon->model,now_ms))daemon->dirty=true;
	if(notification_waiters_refresh(daemon)<0)return -1;
	if(daemon->dirty&&notification_outputs_refresh(daemon)<0)return -1;
	return daemon->running?1:0;
}

int notification_daemon_destroy(notification_daemon*daemon){
	int saved=0;
	if(!daemon||!daemon->initialized)return 0;
	daemon->running=false;
	for(unsigned index=0;index<NOTIFICATION_CLIENT_MAX;index++)
		if(daemon->clients[index].fd>=0)notification_connection_close(daemon,&daemon->clients[index]);
	notification_outputs_destroy(daemon);
	if(daemon->listen_fd>=0&&daemon->transport->close(
		daemon->transport_opaque,daemon->listen_fd
	)<0)saved=errno;
	daemon->listen_fd=-1;
	if(daemon->socket_owned&&daemon->socket_path&&daemon->transport->remove(
		daemon->transport_opaque,daemon->socket_path
	)<0&&errno!=ENOENT&&!saved)saved=errno;
	daemon->initialized=false,daemon->socket_owned=false;
	if(saved){errno=saved;return -1;}
	return 0;
}
