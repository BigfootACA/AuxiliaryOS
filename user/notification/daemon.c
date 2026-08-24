/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<string.h>

#define NOTIFICATION_POLL_MAX (1U+NOTIFICATION_CLIENT_MAX+WINDOW_DEVICE_MAX)

typedef enum notification_poll_kind notification_poll_kind;
typedef struct notification_poll_map notification_poll_map;

enum notification_poll_kind{
	NOTIFICATION_POLL_LISTENER,
	NOTIFICATION_POLL_CLIENT,
	NOTIFICATION_POLL_OUTPUT,
};

struct notification_poll_map{
	notification_poll_kind kind;
	unsigned index;
};

static bool notification_transport_valid(const notification_transport_ops*ops){
	return ops&&ops->open_server&&ops->open_client&&ops->accept&&ops->read&&
		ops->write&&ops->close&&ops->wait&&ops->remove;
}

int notification_daemon_init(
	notification_daemon*daemon,const notification_daemon_config*config
){
	const notification_clock_ops*clock;
	const notification_transport_ops*transport;
	if(!daemon||!config||config->default_output>=WINDOW_DEVICE_MAX){errno=EINVAL;return -1;}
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
	for(unsigned index=0;index<WINDOW_DEVICE_MAX;index++)daemon->outputs[index].index=index;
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
	if(notification_protocol_reply_encode(status,id,&connection->reply)<0)return -1;
	connection->replying=true,connection->sent=0;
	return 0;
}

static int notification_connection_submit(
	notification_daemon*daemon,notification_connection*connection
){
	notification_message message;
	uint64_t now_ms;
	uint32_t output;
	uint32_t id;
	bool prepared;
	if(notification_protocol_decode(connection->receive,connection->expected,&message)<0)
		return notification_connection_reply(connection,errno,0);
	if(daemon->clock->now_ms(daemon->clock_opaque,&now_ms)<0)
		return notification_connection_reply(connection,errno,0);
	output=message.output==NOTIFICATION_OUTPUT_DEFAULT?daemon->model.default_output:message.output;
	prepared=!daemon->outputs[output].active;
	if(notification_output_prepare(daemon,output)<0)
		return notification_connection_reply(connection,errno,0);
	if(notification_model_submit(&daemon->model,&message,now_ms,&id)<0){
		int saved=errno;
		if(prepared)(void)notification_output_disconnect(daemon,&daemon->outputs[output]);
		errno=saved;
		return notification_connection_reply(connection,errno,0);
	}
	daemon->dirty=true;
	if(notification_protocol_reply_encode(0,id,&connection->reply)<0)return -1;
	connection->replying=true,connection->sent=0;
	return 0;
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
				return notification_connection_submit(daemon,connection);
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
	const uint8_t*reply=(const uint8_t*)&connection->reply;
	while(connection->sent<sizeof(connection->reply)){
		ssize_t result=daemon->transport->write(
			daemon->transport_opaque,connection->fd,reply+connection->sent,
			sizeof(connection->reply)-connection->sent
		);
		if(result>0){connection->sent+=(size_t)result;continue;}
		if(result==0){notification_connection_close(daemon,connection);return 0;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
		return -1;
	}
	notification_connection_close(daemon,connection);
	return 0;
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
	for(unsigned index=0;index<WINDOW_DEVICE_MAX;index++){
		notification_output*output=&daemon->outputs[index];
		if(!output->active)continue;
		fds[count]=(struct pollfd){.fd=output->window.fd,.events=POLLIN};
		map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_OUTPUT,.index=index};
	}
	return count;
}

static int notification_output_drain(
	notification_daemon*daemon,notification_output*output
){
	struct window_event event;
	int result;
	while((result=gui_window_client_next_event(&output->window,&event))>0)
		if(notification_output_handle(daemon,output,&event)<0)return -1;
	return result;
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
			if(events&POLLIN&&notification_connection_read(daemon,connection)<0)
				notification_connection_close(daemon,connection);
			if(connection->fd>=0&&events&POLLOUT&&notification_connection_write(daemon,connection)<0)
				notification_connection_close(daemon,connection);
			if(connection->fd>=0&&events&(POLLERR|POLLNVAL))
				notification_connection_close(daemon,connection);
			else if(connection->fd>=0&&events&(POLLHUP|POLLRDHUP)&&!connection->replying)
				notification_connection_close(daemon,connection);
			continue;
		}
		if(map[index].kind==NOTIFICATION_POLL_OUTPUT){
			notification_output*output=&daemon->outputs[map[index].index];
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
