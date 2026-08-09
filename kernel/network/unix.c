/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Unix-domain sockets.
 */

#define TAG "unix"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<list.h>
#include<sys/stat.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/atomic.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/poll.h>
#include<kernel/sync.h>
#include<kernel/signal.h>
#include<kernel/filesystem.h>
#include<kernel/fd.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/socket.h>

#define UNIX_BUFFER_SIZE (64U*1024U)
#define UNIX_STREAM_CHUNK 4096U
#define UNIX_BACKLOG_MAX 128U

typedef struct unix_endpoint unix_endpoint;
typedef struct unix_packet unix_packet;
typedef struct unix_rights_edge unix_rights_edge;

static const socket_operations unix_operations;

typedef struct unix_name{
	socket_address address;
	bool abstract;
	char path[UNIX_PATH_MAX+1];
}unix_name;

struct unix_packet{
	list node;
	size_t length;
	size_t offset;
	size_t charge;
	file**files;
	size_t file_count;
	unix_rights_edge*edges;
	size_t edge_count;
	struct ucred credentials;
	socket_address source;
	bool control_consumed;
	bool edges_linked;
	uint8_t data[];
};

struct unix_rights_edge{
	unix_rights_edge*next;
	unix_endpoint*from;
	unix_endpoint*to;
};

struct unix_endpoint{
	atomic_t refs;
	spinlock lock;
	mutex receive_lock;
	wait_queue read_wait;
	wait_queue write_wait;
	wait_queue accept_wait;
	list_queue receive;
	list_queue pending;
	list pending_node;
	unix_endpoint*registry_next;
	unix_endpoint*peer;
	file*bound_node;
	socket_address local;
	socket_address peer_name;
	struct ucred owner_credentials;
	struct ucred peer_credentials;
	size_t queued_bytes;
	unsigned backlog;
	int type;
	bool abstract;
	bool in_registry;
	bool bound;
	bool listening;
	bool connecting;
	bool closed;
	bool read_shutdown;
	bool write_shutdown;
	bool peer_write_closed;
	bool passcred;
	bool has_peer_credentials;
};

static spinlock unix_global_lock=spinlock_initiator;
static unix_endpoint*unix_registry;
static unix_rights_edge*unix_rights_edges;

static struct ucred unix_current_credentials(void){
	task*t=task_current();
	return (struct ucred){.pid=t?(int32_t)task_get_pid(t):0,.uid=0,.gid=0};
}

static void unix_address_unnamed(socket_address*address){
	struct sockaddr_un un={.sun_family=AF_UNIX};
	memzero(address,sizeof(*address));
	address->length=offsetof(struct sockaddr_un,sun_path);
	memcpy(address->data,&un,address->length);
}

static int unix_address_parse(
	const socket_address*address,bool allow_unspec,unix_name*name
){
	struct sockaddr_un un;
	sa_family_t family;
	size_t offset=offsetof(struct sockaddr_un,sun_path),bytes,length;
	if(unlikely(!address||!name))RET(EINVAL);
	memzero(name,sizeof(*name));
	if(unlikely(address->length<sizeof(family)))RET(EINVAL);
	memcpy(&family,address->data,sizeof(family));
	if(allow_unspec&&family==AF_UNSPEC){
		name->address.length=sizeof(family);
		memcpy(name->address.data,&family,sizeof(family));
		return 0;
	}
	if(unlikely(family!=AF_UNIX))RET(EAFNOSUPPORT);
	if(unlikely(address->length<=offset))RET(EINVAL);
	bytes=address->length-offset;
	if(unlikely(bytes>UNIX_PATH_MAX))RET(EINVAL);
	memzero(&un,sizeof(un));
	memcpy(&un,address->data,address->length);
	if(un.sun_path[0]==0){
		name->abstract=true;
		name->address.length=address->length;
		memcpy(name->address.data,&un,address->length);
		return 0;
	}
	length=strnlen(un.sun_path,bytes);
	if(unlikely(length==0))RET(EINVAL);
	memcpy(name->path,un.sun_path,length);
	name->path[length]=0;
	if(length<UNIX_PATH_MAX)un.sun_path[length]=0;
	name->address.length=(socklen_t)(
		offset+length+(length<bytes?1:0)
	);
	memcpy(name->address.data,&un,name->address.length);
	return 0;
}

static unix_endpoint*unix_get(unix_endpoint*endpoint){
	if(endpoint)atomic_inc(&endpoint->refs);
	return endpoint;
}

/* Existing edges are acyclic; exceeding the depth bound is rejected safely. */
static bool unix_rights_reaches(
	unix_endpoint*from,unix_endpoint*target,unsigned depth
){
	unix_rights_edge*edge;
	if(from==target)return true;
	if(depth>=64)return true;
	for(edge=unix_rights_edges;edge;edge=edge->next){
		if(edge->from!=from)continue;
		if(unix_rights_reaches(edge->to,target,depth+1))return true;
	}
	return false;
}

static int unix_rights_link(unix_packet*packet,unix_endpoint*destination){
	size_t i;
	if(!packet->edge_count)return 0;
	spinlock_lock(&unix_global_lock);
	for(i=0;i<packet->edge_count;i++){
		if(unix_rights_reaches(packet->edges[i].to,destination,0)){
			spinlock_unlock(&unix_global_lock);
			RET(ETOOMANYREFS);
		}
	}
	for(i=0;i<packet->edge_count;i++){
		packet->edges[i].from=destination;
		packet->edges[i].next=unix_rights_edges;
		unix_rights_edges=&packet->edges[i];
	}
	packet->edges_linked=true;
	spinlock_unlock(&unix_global_lock);
	return 0;
}

static void unix_rights_unlink(unix_packet*packet){
	unix_rights_edge**at;
	size_t i;
	if(!packet||!packet->edges_linked)return;
	spinlock_lock(&unix_global_lock);
	for(i=0;i<packet->edge_count;i++){
		for(at=&unix_rights_edges;*at&&*at!=&packet->edges[i];
		    at=&(*at)->next);
		if(*at)*at=packet->edges[i].next;
		packet->edges[i].next=NULL;
	}
	packet->edges_linked=false;
	spinlock_unlock(&unix_global_lock);
}

static void unix_packet_free(unix_packet*packet){
	size_t i;
	if(!packet)return;
	unix_rights_unlink(packet);
	for(i=0;i<packet->file_count;i++)
		if(packet->files[i])file_unref(packet->files[i]);
	free(packet->files);
	free(packet->edges);
	free(packet);
}

static void unix_endpoint_put(unix_endpoint*endpoint){
	list*l;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	WARN_ON(endpoint->in_registry||endpoint->peer||endpoint->pending.head);
	while((l=list_queue_pop(&endpoint->receive))){
		container_val(packet,l,unix_packet,node);
		unix_packet_free(packet);
	}
	if(endpoint->bound_node)file_unref(endpoint->bound_node);
	free(endpoint);
}

static void*unix_poll_owner_get(void*owner){
	return unix_get(owner);
}

static void unix_poll_owner_put(void*owner){
	unix_endpoint_put(owner);
}

static unix_endpoint*unix_endpoint_new(int type){
	unix_endpoint*endpoint;
	if(unlikely(!(endpoint=zalloc(sizeof(*endpoint)))))return NULL;
	atomic_set(&endpoint->refs,1);
	spinlock_init(&endpoint->lock);
	mutex_init(&endpoint->receive_lock,"unix-receive");
	endpoint->read_wait=(wait_queue)wait_queue_initiator("unix-read");
	endpoint->write_wait=(wait_queue)wait_queue_initiator("unix-write");
	endpoint->accept_wait=(wait_queue)wait_queue_initiator("unix-accept");
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->pending=(list_queue)list_queue_initiator;
	endpoint->type=type;
	endpoint->owner_credentials=unix_current_credentials();
	unix_address_unnamed(&endpoint->local);
	unix_address_unnamed(&endpoint->peer_name);
	return endpoint;
}

static file*unix_path_base(const char*path){
	task*t=task_current();
	file*base;
	if(unlikely(!path))return NULL;
	if(path[0]=='/')return file_ref(filesystem_get_root());
	if(t&&(base=task_get_cwd(t)))return base;
	return file_ref(filesystem_get_root());
}

static int unix_path_create(const char*path,file**out){
	char copy[UNIX_PATH_MAX+1],*slash,*leaf,*directory;
	file*base=NULL,*parent=NULL,*node=NULL;
	int r;
	if(unlikely(!path||!path[0]||!out))RET(EINVAL);
	*out=NULL;
	strlcpy(copy,path,sizeof(copy));
	slash=strrchr(copy,'/');
	if(!slash){
		if(unlikely(!(parent=unix_path_base(path))))RET(ENOENT);
		leaf=copy;
	}else{
		if(unlikely(!slash[1]))RET(ENOENT);
		leaf=slash+1;
		if(slash==copy)directory="/";
		else *slash=0,directory=copy;
		if(unlikely(!(base=unix_path_base(path))))RET(ENOENT);
		r=file_open(base,&parent,directory,FILE_PATH|FILE_DIR);
		file_unref(base);
		if(unlikely(r!=0))RET(r);
	}
	r=file_mknod(parent,&node,leaf,FILE_SOCKET,0777,0);
	file_unref(parent);
	if(unlikely(r!=0))RET(r);
	*out=node;
	return 0;
}

static bool unix_registry_matches(
	unix_endpoint*endpoint,const unix_name*name,const file*node
){
	if(endpoint->abstract!=name->abstract)return false;
	if(name->abstract)
		return endpoint->local.length==name->address.length&&
			!memcmp(endpoint->local.data,name->address.data,name->address.length);
	return endpoint->bound_node&&node&&
		endpoint->bound_node->fs==node->fs&&endpoint->bound_node->ino==node->ino;
}

static int unix_registry_add(
	unix_endpoint*endpoint,const unix_name*name,file*node
){
	unix_endpoint*it;
	if(unlikely(!endpoint||!name))RET(EINVAL);
	spinlock_lock(&unix_global_lock);
	for(it=unix_registry;it;it=it->registry_next)
		if(unix_registry_matches(it,name,node))break;
	if(it||endpoint->in_registry){
		spinlock_unlock(&unix_global_lock);
		RET(EADDRINUSE);
	}
	endpoint->abstract=name->abstract;
	endpoint->bound_node=node;
	endpoint->local=name->address;
	endpoint->bound=true;
	endpoint->in_registry=true;
	endpoint->registry_next=unix_registry;
	unix_registry=endpoint;
	unix_get(endpoint); /* registry ownership */
	spinlock_unlock(&unix_global_lock);
	return 0;
}

static void unix_registry_remove(unix_endpoint*endpoint){
	unix_endpoint**at;
	file*node=NULL;
	bool removed=false;
	if(!endpoint)return;
	spinlock_lock(&unix_global_lock);
	for(at=&unix_registry;*at&&*at!=endpoint;at=&(*at)->registry_next);
	if(*at){
		*at=endpoint->registry_next;
		endpoint->registry_next=NULL;
		endpoint->in_registry=false;
		node=endpoint->bound_node;
		endpoint->bound_node=NULL;
		removed=true;
	}
	spinlock_unlock(&unix_global_lock);
	if(node)file_unref(node);
	if(removed)unix_endpoint_put(endpoint);
}

static unix_endpoint*unix_registry_lookup(const unix_name*name,int*error){
	unix_endpoint*endpoint=NULL,*it;
	file*base=NULL,*node=NULL;
	int r=0;
	if(unlikely(!name)){r=EINVAL;goto done;}
	if(!name->abstract){
		if(unlikely(!(base=unix_path_base(name->path)))){r=ENOENT;goto done;}
		r=file_open(base,&node,name->path,FILE_PATH);
		file_unref(base),base=NULL;
		if(r)goto done;
		if(node->type!=FILE_SOCKET){r=ECONNREFUSED;goto done;}
	}
	spinlock_lock(&unix_global_lock);
	for(it=unix_registry;it;it=it->registry_next)
		if(unix_registry_matches(it,name,node)){endpoint=unix_get(it);break;}
	spinlock_unlock(&unix_global_lock);
	if(!endpoint)r=ECONNREFUSED;
	done:
	if(node)file_unref(node);
	if(base)file_unref(base);
	if(error)*error=r;
	if(r)SETERR(r);
	return endpoint;
}

static unix_endpoint*unix_peer_get(unix_endpoint*endpoint){
	unix_endpoint*peer;
	spinlock_lock(&unix_global_lock);
	peer=unix_get(endpoint?endpoint->peer:NULL);
	spinlock_unlock(&unix_global_lock);
	return peer;
}

static int unix_peer_link(
	unix_endpoint*first,unix_endpoint*second,bool reciprocal
){
	if(unlikely(!first||!second))RET(EINVAL);
	spinlock_lock(&unix_global_lock);
	if(first->peer||(reciprocal&&second->peer)){
		spinlock_unlock(&unix_global_lock);
		RET(EISCONN);
	}
	first->peer=unix_get(second);
	if(reciprocal)second->peer=unix_get(first);
	spinlock_unlock(&unix_global_lock);
	return 0;
}

static void unix_peer_replace(unix_endpoint*endpoint,unix_endpoint*replacement){
	unix_endpoint*old;
	spinlock_lock(&unix_global_lock);
	old=endpoint->peer;
	endpoint->peer=unix_get(replacement);
	spinlock_unlock(&unix_global_lock);
	if(old)unix_endpoint_put(old);
}

static void unix_peer_notify_closed(unix_endpoint*peer){
	if(!peer)return;
	spinlock_lock(&peer->lock);
	peer->peer_write_closed=true;
	wait_queue_wake(&peer->read_wait);
	wait_queue_wake(&peer->write_wait);
	spinlock_unlock(&peer->lock);
}

static void unix_peer_disconnect(unix_endpoint*endpoint){
	unix_endpoint*peer,*back=NULL;
	bool reciprocal;
	if(!endpoint)return;
	reciprocal=endpoint->type==SOCK_STREAM||endpoint->type==SOCK_SEQPACKET;
	spinlock_lock(&unix_global_lock);
	peer=endpoint->peer;
	endpoint->peer=NULL;
	if(reciprocal&&peer&&peer->peer==endpoint){
		back=peer->peer;
		peer->peer=NULL;
	}
	spinlock_unlock(&unix_global_lock);
	if(reciprocal&&peer)unix_peer_notify_closed(peer);
	if(peer)unix_endpoint_put(peer);
	if(back)unix_endpoint_put(back);
}

static void unix_endpoint_close(unix_endpoint*endpoint){
	list_queue packets=list_queue_initiator,pending=list_queue_initiator;
	list*l;
	if(!endpoint)return;
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		return;
	}
	endpoint->closed=true;
	endpoint->read_shutdown=true;
	endpoint->write_shutdown=true;
	packets=endpoint->receive;
	pending=endpoint->pending;
	endpoint->receive=(list_queue)list_queue_initiator;
	endpoint->pending=(list_queue)list_queue_initiator;
	endpoint->queued_bytes=0;
	wait_queue_wake(&endpoint->read_wait);
	wait_queue_wake(&endpoint->write_wait);
	wait_queue_wake(&endpoint->accept_wait);
	spinlock_unlock(&endpoint->lock);
	unix_registry_remove(endpoint);
	unix_peer_disconnect(endpoint);
	while((l=list_queue_pop(&packets))){
		container_val(packet,l,unix_packet,node);
		unix_packet_free(packet);
	}
	while((l=list_queue_pop(&pending))){
		container_val(child,l,unix_endpoint,pending_node);
		unix_endpoint_close(child);
		unix_endpoint_put(child); /* pending queue ownership */
	}
}

static void unix_file_array_free(file**files,size_t count){
	size_t i;
	if(!files)return;
	for(i=0;i<count;i++)if(files[i])file_unref(files[i]);
	free(files);
}

static int unix_control_import(
	const socket_message*message,file***files_out,size_t*count_out
){
	struct cmsghdr header;
	struct ucred credentials;
	file**files=NULL;
	file*fo;
	size_t offset=0,next,payload,count=0,i;
	int fd,r=0;
	if(unlikely(!message||!files_out||!count_out))RET(EINVAL);
	*files_out=NULL,*count_out=0;
	if(!message->control_length)return 0;
	if(unlikely(message->control_length>message->control.length))RET(EINVAL);
	while(offset<message->control_length){
		if(unlikely(message->control_length-offset<sizeof(header))){r=EINVAL;goto fail;}
		if(unlikely(socket_buffer_read(
			&message->control,offset,&header,sizeof(header)
		)!=0)){r=EFAULT;goto fail;}
		if(unlikely(header.cmsg_len<CMSG_LEN(0)||
			header.cmsg_len>message->control_length-offset)){
			r=EINVAL;
			goto fail;
		}
		payload=header.cmsg_len-CMSG_ALIGN(sizeof(header));
		if(header.cmsg_level!=SOL_SOCKET){r=EINVAL;goto fail;}
		switch(header.cmsg_type){
			case SCM_RIGHTS:
				if(unlikely(payload==0||payload%sizeof(fd))){r=EINVAL;goto fail;}
				if(unlikely(payload/sizeof(fd)>FD_MAX-count)){r=EMSGSIZE;goto fail;}
				if(!files&&unlikely(!(files=zalloc(FD_MAX*sizeof(*files))))){
					r=ENOMEM;
					goto fail;
				}
				for(i=0;i<payload/sizeof(fd);i++){
					if(unlikely(socket_buffer_read(
						&message->control,
						offset+CMSG_ALIGN(sizeof(header))+i*sizeof(fd),
						&fd,sizeof(fd)
					)!=0)){r=EFAULT;goto fail;}
					if(unlikely(!(fo=fd_get(fd)))){r=errno?:EBADF;goto fail;}
					files[count++]=fo;
				}
				break;
			case SCM_CREDENTIALS:
				if(unlikely(payload!=sizeof(credentials))){r=EINVAL;goto fail;}
				if(unlikely(socket_buffer_read(
					&message->control,offset+CMSG_ALIGN(sizeof(header)),
					&credentials,sizeof(credentials)
				)!=0)){r=EFAULT;goto fail;}
				if(unlikely((credentials.pid&&
					credentials.pid!=unix_current_credentials().pid)||
					credentials.uid||credentials.gid)){
					r=EPERM;
					goto fail;
				}
				break;
			default:r=EINVAL;goto fail;
		}
		next=offset+CMSG_ALIGN(header.cmsg_len);
		if(next>message->control_length){
			if(unlikely(offset+header.cmsg_len!=message->control_length)){
				r=EINVAL;
				goto fail;
			}
			next=message->control_length;
		}
		if(unlikely(next<=offset)){r=EINVAL;goto fail;}
		offset=next;
	}
	if(!count){free(files);files=NULL;}
	*files_out=files,*count_out=count;
	return 0;
	fail:
	unix_file_array_free(files,count);
	return SETERR(r);
}

static int unix_packet_build_edges(unix_packet*packet){
	socket*passed;
	size_t i,count=0;
	if(unlikely(!packet))RET(EINVAL);
	for(i=0;i<packet->file_count;i++){
		passed=socket_from_file(packet->files[i]);
		if(passed&&passed->domain==AF_UNIX&&
		   passed->ops==&unix_operations&&passed->private)count++;
	}
	if(!count)return 0;
	if(unlikely(!(packet->edges=zalloc(count*sizeof(*packet->edges)))))
		RET(ENOMEM);
	for(i=0,count=0;i<packet->file_count;i++){
		passed=socket_from_file(packet->files[i]);
		if(!passed||passed->domain!=AF_UNIX||
		   passed->ops!=&unix_operations||!passed->private)continue;
		packet->edges[count++].to=passed->private;
	}
	packet->edge_count=count;
	return 0;
}

static unix_packet*unix_packet_new(
	unix_endpoint*source,const socket_message*message,
	size_t offset,size_t length,file**files,size_t file_count
){
	unix_packet*packet;
	if(unlikely(length>SIZE_MAX-sizeof(*packet)))EPRET(EOVERFLOW);
	if(unlikely(!(packet=zalloc(sizeof(*packet)+length))))return NULL;
	packet->length=length;
	packet->charge=length?:1;
	packet->files=files;
	packet->file_count=file_count;
	if(unlikely(unix_packet_build_edges(packet)!=0)){
		/* The caller still owns its descriptor references on failure. */
		packet->files=NULL;
		packet->file_count=0;
		unix_packet_free(packet);
		return NULL;
	}
	packet->credentials=unix_current_credentials();
	spinlock_lock(&source->lock);
	packet->source=source->local;
	spinlock_unlock(&source->lock);
	if(length&&unlikely(socket_message_read(
		message,offset,packet->data,length
	)!=0)){
		/* The caller retains ancillary references when data import fails. */
		packet->files=NULL;
		packet->file_count=0;
		unix_packet_free(packet);
		SETERR(EFAULT);
		return NULL;
	}
	return packet;
}

static int unix_enqueue(
	unix_endpoint*destination,unix_packet*packet,bool nonblock
){
	int r=0;
	bool connection;
	if(unlikely(!destination||!packet))RET(EINVAL);
	connection=destination->type==SOCK_STREAM||
		destination->type==SOCK_SEQPACKET;
	if(unlikely(packet->charge>UNIX_BUFFER_SIZE))RET(EMSGSIZE);
	spinlock_lock(&destination->lock);
	while(destination->queued_bytes>UNIX_BUFFER_SIZE-packet->charge){
		if(destination->closed||destination->read_shutdown){
			r=connection?EPIPE:ECONNREFUSED;
			goto done;
		}
		if(nonblock){r=EAGAIN;goto done;}
		if((r=wait_queue_wait_guarded(
			&destination->write_wait,&destination->lock
		))!=0)goto done;
	}
	if(destination->closed||destination->read_shutdown){
		r=connection?EPIPE:ECONNREFUSED;
		goto done;
	}
	if((r=unix_rights_link(packet,destination))!=0)goto done;
	list_queue_push(&destination->receive,&packet->node);
	destination->queued_bytes+=packet->charge;
	wait_queue_wake(&destination->read_wait);
	done:
	spinlock_unlock(&destination->lock);
	return r?SETERR(r):0;
}

static unix_endpoint*unix_send_target(
	unix_endpoint*source,const socket_message*message,int*error
){
	unix_endpoint*destination=NULL,*filter=NULL;
	unix_name name;
	int r=0;
	if(source->type==SOCK_STREAM||source->type==SOCK_SEQPACKET){
		if(message->has_name){r=EISCONN;goto done;}
		if(!(destination=unix_peer_get(source))){
			spinlock_lock(&source->lock);
			r=source->peer_write_closed?EPIPE:ENOTCONN;
			spinlock_unlock(&source->lock);
		}
		goto done;
	}
	if(message->has_name){
		if((r=unix_address_parse(&message->name,false,&name))!=0)goto done;
		destination=unix_registry_lookup(&name,&r);
	}else if(!(destination=unix_peer_get(source)))r=EDESTADDRREQ;
	if(!destination)goto done;
	if(destination->type!=SOCK_DGRAM){r=EPROTOTYPE;goto fail;}
	/* A connected datagram receiver only accepts its selected peer. */
	filter=unix_peer_get(destination);
	if(filter&&filter!=source){r=ECONNREFUSED;goto fail;}
	done:
	if(filter)unix_endpoint_put(filter);
	if(error)*error=r;
	if(r)SETERR(r);
	return destination;
	fail:
	if(filter)unix_endpoint_put(filter),filter=NULL;
	unix_endpoint_put(destination);
	destination=NULL;
	goto done;
}

static int unix_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	unix_endpoint*source=sock?sock->private:NULL,*destination=NULL;
	unix_packet*packet=NULL;
	file**files=NULL;
	size_t file_count=0,done=0,chunk;
	int r=0;
	bool nonblock;
	if(sent)*sent=0;
	if(unlikely(!source||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_NOSIGNAL|MSG_EOR
	)))RET(EOPNOTSUPP);
	spinlock_lock(&source->lock);
	if(source->closed||source->write_shutdown)r=EPIPE;
	spinlock_unlock(&source->lock);
	if(r)goto done;
	if((r=unix_control_import(message,&files,&file_count))!=0)goto done;
	destination=unix_send_target(source,message,&r);
	if(r)goto done;
	nonblock=has_bit(message->flags,MSG_DONTWAIT);
	if(source->type==SOCK_STREAM){
		/* Stream ancillary data must accompany data, as on Linux. */
		if(!message->length)goto done;
		while(done<message->length){
			chunk=MIN(message->length-done,(size_t)UNIX_STREAM_CHUNK);
			packet=unix_packet_new(
				source,message,done,chunk,files,file_count
			);
			if(unlikely(!packet)){r=errno?:ENOMEM;goto done;}
			files=NULL,file_count=0;
			if((r=unix_enqueue(destination,packet,nonblock))!=0)goto done;
			packet=NULL;
			done+=chunk;
		}
	}else{
		if(unlikely(message->length>UNIX_BUFFER_SIZE)){r=EMSGSIZE;goto done;}
		packet=unix_packet_new(
			source,message,0,message->length,files,file_count
		);
		if(unlikely(!packet)){r=errno?:ENOMEM;goto done;}
		files=NULL,file_count=0;
		if((r=unix_enqueue(destination,packet,nonblock))!=0)goto done;
		packet=NULL;
		done=message->length;
	}
	done:
	if(packet)unix_packet_free(packet);
	unix_file_array_free(files,file_count);
	if(destination)unix_endpoint_put(destination);
	if(sent)*sent=done;
	if(done)return 0;
	if(r==EPIPE&&!has_bit(message->flags,MSG_NOSIGNAL))
		signal_raise(SIGPIPE,SI_KERNEL,0);
	return r?SETERR(r):0;
}

static int unix_control_write(
	socket_message*message,size_t*offset,int type,const void*data,size_t length
){
	struct cmsghdr header={
		.cmsg_len=CMSG_LEN(length),.cmsg_level=SOL_SOCKET,.cmsg_type=type,
	};
	static const uint8_t zero[sizeof(size_t)]={0};
	size_t space=CMSG_SPACE(length),padding=space-header.cmsg_len;
	if(unlikely(!message||!offset||space>message->control.length-*offset))
		RET(ENOSPC);
	if(socket_buffer_write(
		&message->control,*offset,&header,sizeof(header)
	)!=0)RET(EFAULT);
	if(length&&socket_buffer_write(
		&message->control,*offset+CMSG_ALIGN(sizeof(header)),data,length
	)!=0)RET(EFAULT);
	if(padding&&socket_buffer_write(
		&message->control,*offset+header.cmsg_len,zero,padding
	)!=0)RET(EFAULT);
	*offset+=space;
	return 0;
}

static int unix_control_emit(
	unix_endpoint*receiver,socket_message*message,const unix_packet*packet
){
	int installed[FD_MAX],values[FD_MAX];
	size_t used=0,count=0,i,fit,available;
	uint32_t fdflags;
	int fd,r;
	if(unlikely(!receiver||!message||!packet))RET(EINVAL);
	message->control_length=0;
	if(packet->control_consumed)return 0;
	if(__atomic_load_n(&receiver->passcred,__ATOMIC_ACQUIRE)){
		if(CMSG_SPACE(sizeof(packet->credentials))>
			message->control.length-used)message->result_flags|=MSG_CTRUNC;
		else if((r=unix_control_write(
			message,&used,SCM_CREDENTIALS,
			&packet->credentials,sizeof(packet->credentials)
		))!=0)return r;
	}
	if(!packet->file_count){message->control_length=used;return 0;}
	available=message->control.length-used;
	fit=packet->file_count;
	while(fit&&CMSG_SPACE(fit*sizeof(int))>available)fit--;
	if(fit<packet->file_count)message->result_flags|=MSG_CTRUNC;
	if(!fit){message->control_length=used;return 0;}
	fdflags=has_bit(message->flags,MSG_CMSG_CLOEXEC)?FD_CLOEXEC:0;
	for(i=0;i<fit;i++){
		fd=fd_install(file_ref(packet->files[i]),0,fdflags);
		if(fd<0){
			r=-fd;
			goto rollback;
		}
		installed[count]=fd;
		values[count++]=fd;
	}
	if((r=unix_control_write(
		message,&used,SCM_RIGHTS,values,count*sizeof(values[0])
	))!=0)goto rollback;
	message->control_length=used;
	return 0;
	rollback:
	for(i=0;i<count;i++)fd_close(installed[i]);
	return SETERR(r);
}

static int unix_recv_packet(
	unix_endpoint*endpoint,socket_message*message,size_t*received
){
	unix_packet*packet;
	list*l;
	size_t take,reported;
	int r=0;
	bool peek=has_bit(message->flags,MSG_PEEK);
	if(received)*received=0;
	if(unlikely((r=mutex_lock(&endpoint->receive_lock))!=0))return r;
	spinlock_lock(&endpoint->lock);
	while(!(l=endpoint->receive.head)){
		if(endpoint->read_shutdown||endpoint->closed||
		   (endpoint->type==SOCK_SEQPACKET&&endpoint->peer_write_closed))
			goto empty;
		if(has_bit(message->flags,MSG_DONTWAIT)){r=EAGAIN;goto empty;}
		if((r=wait_queue_wait_guarded(
			&endpoint->read_wait,&endpoint->lock
		))!=0)goto empty;
	}
	container_val(found,l,unix_packet,node);
	packet=found;
	take=MIN(message->length,packet->length-packet->offset);
	if(take<packet->length-packet->offset)message->result_flags|=MSG_TRUNC;
	if(endpoint->type==SOCK_SEQPACKET)message->result_flags|=MSG_EOR;
	if(message->has_name)message->name=packet->source;
	spinlock_unlock(&endpoint->lock);
	if(take&&unlikely(socket_message_write(
		message,0,packet->data+packet->offset,take
	)!=0)){r=EFAULT;goto unlocked;}
	if((r=unix_control_emit(endpoint,message,packet))!=0)goto unlocked;
	reported=has_bit(message->flags,MSG_TRUNC)?
		packet->length-packet->offset:take;
	if(!peek){
		spinlock_lock(&endpoint->lock);
		list_queue_remove(&endpoint->receive,&packet->node);
		if(endpoint->queued_bytes>=packet->charge)
			endpoint->queued_bytes-=packet->charge;
		else endpoint->queued_bytes=0;
		wait_queue_wake(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		unix_packet_free(packet);
	}
	if(received)*received=reported;
	mutex_unlock(&endpoint->receive_lock);
	return 0;
	empty:
	spinlock_unlock(&endpoint->lock);
	unlocked:
	mutex_unlock(&endpoint->receive_lock);
	return r?SETERR(r):0;
}

static int unix_recv_stream(
	unix_endpoint*endpoint,socket_message*message,size_t*received
){
	unix_packet*packet;
	file**consumed_files;
	size_t consumed_count;
	list*l;
	size_t done=0,take;
	int r=0;
	bool peek=has_bit(message->flags,MSG_PEEK);
	bool waitall=has_bit(message->flags,MSG_WAITALL);
	if(received)*received=0;
	if(!message->length)return 0;
	if(unlikely((r=mutex_lock(&endpoint->receive_lock))!=0))return r;
	while(done<message->length){
		spinlock_lock(&endpoint->lock);
		while(!(l=endpoint->receive.head)){
			if(endpoint->read_shutdown||endpoint->closed||
			   endpoint->peer_write_closed)goto eof;
			if(done&&!waitall)goto eof;
			if(has_bit(message->flags,MSG_DONTWAIT)){
				r=EAGAIN;
				goto eof;
			}
			if((r=wait_queue_wait_guarded(
				&endpoint->read_wait,&endpoint->lock
			))!=0)goto eof;
		}
		container_val(found,l,unix_packet,node);
		packet=found;
		/* Leave a later ancillary record for the next recvmsg call. */
		if(done&&!packet->control_consumed&&
		   (packet->file_count||endpoint->passcred))goto eof;
		take=MIN(message->length-done,packet->length-packet->offset);
		if(done==0&&message->has_name)message->name=packet->source;
		spinlock_unlock(&endpoint->lock);
		if(take&&unlikely(socket_message_write(
			message,done,packet->data+packet->offset,take
		)!=0)){r=EFAULT;break;}
		if(done==0&&(r=unix_control_emit(endpoint,message,packet))!=0)break;
		done+=take;
		if(peek)break;
		consumed_files=NULL,consumed_count=0;
		spinlock_lock(&endpoint->lock);
		packet->offset+=take;
		if(endpoint->queued_bytes>=take)endpoint->queued_bytes-=take;
		else endpoint->queued_bytes=0;
		if(packet->offset==packet->length){
			list_queue_remove(&endpoint->receive,&packet->node);
		}else if(!packet->control_consumed){
			consumed_files=packet->files;
			consumed_count=packet->file_count;
			packet->files=NULL;
			packet->file_count=0;
			packet->control_consumed=true;
		}
		wait_queue_wake(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		if(consumed_files)unix_rights_unlink(packet);
		unix_file_array_free(consumed_files,consumed_count);
		if(packet->offset==packet->length)unix_packet_free(packet);
		if(!waitall){
			spinlock_lock(&endpoint->lock);
			if(!endpoint->receive.head){
				spinlock_unlock(&endpoint->lock);
				break;
			}
			spinlock_unlock(&endpoint->lock);
		}
	}
	goto out;
	eof:
	spinlock_unlock(&endpoint->lock);
	out:
	mutex_unlock(&endpoint->receive_lock);
	if(received)*received=done;
	if(done)return 0;
	return r?SETERR(r):0;
}

static int unix_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	if(received)*received=0;
	if(unlikely(!endpoint||!message))RET(EINVAL);
	if(unlikely(message->flags&~(
		MSG_DONTWAIT|MSG_PEEK|MSG_TRUNC|MSG_WAITALL|MSG_CMSG_CLOEXEC
	)))RET(EOPNOTSUPP);
	if(endpoint->type==SOCK_STREAM)
		return unix_recv_stream(endpoint,message,received);
	return unix_recv_packet(endpoint,message,received);
}

static uint32_t unix_poll(socket*sock,poll_table*table){
	unix_endpoint*endpoint=sock?sock->private:NULL,*peer=NULL;
	uint32_t mask=0;
	bool listening,type_dgram;
	if(unlikely(!endpoint))return POLLNVAL;
	poll_wait(sock->file,&endpoint->read_wait,table);
	poll_wait(sock->file,&endpoint->accept_wait,table);
	spinlock_lock(&endpoint->lock);
	listening=endpoint->listening;
	type_dgram=endpoint->type==SOCK_DGRAM;
	if((listening&&endpoint->pending.head)||
	   (!listening&&endpoint->receive.head)||endpoint->read_shutdown||
	   endpoint->peer_write_closed)
		mask|=POLLIN|POLLRDNORM;
	if(endpoint->peer_write_closed)mask|=POLLRDHUP;
	if(endpoint->closed)mask|=POLLHUP;
	if(!endpoint->closed&&!endpoint->write_shutdown&&!listening)
		peer=unix_get(endpoint->peer);
	if(type_dgram&&!endpoint->closed&&!endpoint->write_shutdown)
		mask|=POLLOUT|POLLWRNORM;
	spinlock_unlock(&endpoint->lock);
	if(peer){
		poll_wait_ref(
			&peer->write_wait,table,peer,
			unix_poll_owner_get,unix_poll_owner_put,false
		);
		spinlock_lock(&peer->lock);
		if(!peer->closed&&!peer->read_shutdown&&
		   peer->queued_bytes<UNIX_BUFFER_SIZE)
			mask|=POLLOUT|POLLWRNORM;
		else if(peer->closed||peer->read_shutdown)mask|=POLLERR;
		spinlock_unlock(&peer->lock);
		unix_endpoint_put(peer);
	}
	return mask;
}

static int unix_release(socket*sock){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	if(!endpoint)return 0;
	sock->private=NULL;
	unix_endpoint_close(endpoint);
	unix_endpoint_put(endpoint); /* socket ownership */
	return 0;
}

static int unix_bind(socket*sock,const socket_address*address){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	unix_name name;
	file*node=NULL;
	int r;
	if(unlikely(!endpoint))RET(EINVAL);
	if((r=unix_address_parse(address,false,&name))!=0)return r;
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed||endpoint->bound||endpoint->connecting){
		spinlock_unlock(&endpoint->lock);
		RET(endpoint->closed?EBADF:EINVAL);
	}
	/* Reserve this socket against a concurrent bind while path creation runs. */
	endpoint->bound=true;
	endpoint->abstract=name.abstract;
	endpoint->local=name.address;
	spinlock_unlock(&endpoint->lock);
	if(!name.abstract&&(r=unix_path_create(name.path,&node))!=0)goto fail;
	if((r=unix_registry_add(endpoint,&name,node))!=0){
		if(node){file_remove(node);file_unref(node);}
		goto fail;
	}
	return 0;
	fail:
	spinlock_lock(&endpoint->lock);
	endpoint->bound=false;
	endpoint->abstract=false;
	unix_address_unnamed(&endpoint->local);
	spinlock_unlock(&endpoint->lock);
	return SETERR(r);
}

static int unix_listen(socket*sock,int backlog){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	unix_endpoint*peer;
	if(unlikely(!endpoint))RET(EINVAL);
	if(unlikely(endpoint->type!=SOCK_STREAM&&endpoint->type!=SOCK_SEQPACKET))
		RET(EOPNOTSUPP);
	peer=unix_peer_get(endpoint);
	if(peer){unix_endpoint_put(peer);RET(EINVAL);}
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){spinlock_unlock(&endpoint->lock);RET(EBADF);}
	if(!endpoint->bound){spinlock_unlock(&endpoint->lock);RET(EINVAL);}
	if(endpoint->connecting){spinlock_unlock(&endpoint->lock);RET(EINVAL);}
	if(backlog<1)backlog=1;
	if((unsigned)backlog>UNIX_BACKLOG_MAX)backlog=UNIX_BACKLOG_MAX;
	endpoint->backlog=(unsigned)backlog;
	endpoint->owner_credentials=unix_current_credentials();
	endpoint->listening=true;
	wait_queue_wake(&endpoint->write_wait);
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static void unix_connecting_set(unix_endpoint*endpoint,bool value){
	spinlock_lock(&endpoint->lock);
	endpoint->connecting=value;
	spinlock_unlock(&endpoint->lock);
}

static int unix_connect_connection(
	unix_endpoint*source,unix_endpoint*listener,int flags
){
	unix_endpoint*server=NULL,*existing;
	socket_address listener_name,source_name;
	struct ucred listener_credentials;
	int r=0;
	if(unlikely(source==listener))RET(EINVAL);
	existing=unix_peer_get(source);
	if(existing){unix_endpoint_put(existing);RET(EISCONN);}
	spinlock_lock(&source->lock);
	if(source->connecting){spinlock_unlock(&source->lock);RET(EALREADY);}
	if(source->listening){spinlock_unlock(&source->lock);RET(EINVAL);}
	source->connecting=true;
	source_name=source->local;
	spinlock_unlock(&source->lock);
	if(unlikely(!(server=unix_endpoint_new(source->type)))){
		r=ENOMEM;
		goto done;
	}
	spinlock_lock(&listener->lock);
	while(listener->pending.count>=listener->backlog){
		if(listener->closed||!listener->listening){r=ECONNREFUSED;goto unlock;}
		if(has_bit(flags,SOCK_NONBLOCK)){r=EAGAIN;goto unlock;}
		if((r=wait_queue_wait_guarded(
			&listener->write_wait,&listener->lock
		))!=0)goto unlock;
	}
	if(listener->closed||!listener->listening){r=ECONNREFUSED;goto unlock;}
	if(listener->type!=source->type){r=EPROTOTYPE;goto unlock;}
	listener_name=listener->local;
	listener_credentials=listener->owner_credentials;
	server->local=listener_name;
	server->owner_credentials=listener_credentials;
	server->peer_name=source_name;
	server->peer_credentials=unix_current_credentials();
	server->has_peer_credentials=true;
	if((r=unix_peer_link(source,server,true))!=0)goto unlock;
	list_queue_push(&listener->pending,&server->pending_node);
	wait_queue_wake(&listener->accept_wait);
	server=NULL; /* the pending queue owns its initial reference */
	unlock:
	spinlock_unlock(&listener->lock);
	if(!r){
		spinlock_lock(&source->lock);
		source->peer_name=listener_name;
		source->peer_credentials=listener_credentials;
		source->has_peer_credentials=true;
		spinlock_unlock(&source->lock);
	}
	done:
	unix_connecting_set(source,false);
	if(server){unix_endpoint_close(server);unix_endpoint_put(server);}
	return r?SETERR(r):0;
}

static int unix_connect(
	socket*sock,const socket_address*address,int flags
){
	unix_endpoint*source=sock?sock->private:NULL,*destination=NULL;
	unix_name name;
	socket_address destination_name;
	struct ucred destination_credentials;
	sa_family_t family;
	int r=0;
	if(unlikely(!source||!address))RET(EINVAL);
	if((r=unix_address_parse(address,true,&name))!=0)return r;
	memcpy(&family,name.address.data,sizeof(family));
	if(family==AF_UNSPEC){
		if(source->type!=SOCK_DGRAM)RET(EINVAL);
		unix_peer_replace(source,NULL);
		spinlock_lock(&source->lock);
		unix_address_unnamed(&source->peer_name);
		source->has_peer_credentials=false;
		spinlock_unlock(&source->lock);
		spinlock_lock(&sock->lock);
		sock->state=SOCKET_UNCONNECTED;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	destination=unix_registry_lookup(&name,&r);
	if(r)return r;
	if(destination->type!=source->type){r=EPROTOTYPE;goto done;}
	if(source->type==SOCK_DGRAM){
		spinlock_lock(&destination->lock);
		if(destination->closed)r=ECONNREFUSED;
		else{
			destination_name=destination->local;
			destination_credentials=destination->owner_credentials;
		}
		spinlock_unlock(&destination->lock);
		if(!r){
			spinlock_lock(&source->lock);
			source->peer_name=destination_name;
			source->peer_credentials=destination_credentials;
			source->has_peer_credentials=true;
			spinlock_unlock(&source->lock);
			unix_peer_replace(source,destination);
		}
	}else r=unix_connect_connection(source,destination,flags);
	done:
	unix_endpoint_put(destination);
	return r?SETERR(r):0;
}

static int unix_socketpair(socket*first,socket*second){
	unix_endpoint*a=first?first->private:NULL,*b=second?second->private:NULL;
	struct ucred credentials=unix_current_credentials();
	int r;
	if(unlikely(!a||!b||a->type!=b->type))RET(EINVAL);
	if((r=unix_peer_link(a,b,true))!=0)return r;
	spinlock_lock(&a->lock);
	a->peer_credentials=credentials;
	a->has_peer_credentials=true;
	spinlock_unlock(&a->lock);
	spinlock_lock(&b->lock);
	b->peer_credentials=credentials;
	b->has_peer_credentials=true;
	spinlock_unlock(&b->lock);
	return 0;
}

static int unix_accept(
	socket*sock,socket*accepted,int flags,socket_address*peer
){
	unix_endpoint*listener=sock?sock->private:NULL,*child;
	list*l;
	int r=0;
	if(unlikely(!listener||!accepted||accepted->private))RET(EINVAL);
	spinlock_lock(&listener->lock);
	while(!(l=listener->pending.head)){
		if(listener->closed||!listener->listening){r=EINVAL;goto done;}
		if(has_bit(flags,SOCK_NONBLOCK)){r=EAGAIN;goto done;}
		if((r=wait_queue_wait_guarded(
			&listener->accept_wait,&listener->lock
		))!=0)goto done;
	}
	l=list_queue_pop(&listener->pending);
	container_val(found,l,unix_endpoint,pending_node);
	child=found;
	accepted->private=child; /* transfer pending ownership to the socket */
	if(peer)*peer=child->peer_name;
	wait_queue_wake(&listener->write_wait);
	done:
	spinlock_unlock(&listener->lock);
	return r?SETERR(r):0;
}

static int unix_getname(
	socket*sock,socket_address*address,bool peer
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(peer&&!endpoint->has_peer_credentials){
		spinlock_unlock(&endpoint->lock);
		RET(ENOTCONN);
	}
	*address=peer?endpoint->peer_name:endpoint->local;
	spinlock_unlock(&endpoint->lock);
	return 0;
}

static int unix_option_copy(
	socket_buffer*value,socklen_t*length,const void*data,size_t size
){
	size_t copy;
	if(unlikely(!value||!length||(!data&&size)))RET(EINVAL);
	copy=MIN((size_t)*length,size);
	if(copy&&socket_buffer_write(value,0,data,copy)!=0)RET(EFAULT);
	*length=(socklen_t)size;
	return 0;
}

static int unix_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	int enabled;
	if(unlikely(!endpoint||!value))RET(EINVAL);
	if(level!=SOL_SOCKET||option!=SO_PASSCRED)RET(ENOPROTOOPT);
	if(unlikely(value->length<sizeof(enabled)))RET(EINVAL);
	if(socket_buffer_read(value,0,&enabled,sizeof(enabled))!=0)RET(EFAULT);
	__atomic_store_n(&endpoint->passcred,enabled!=0,__ATOMIC_RELEASE);
	return 0;
}

static int unix_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	unix_endpoint*endpoint=sock?sock->private:NULL;
	struct ucred credentials;
	int enabled;
	if(unlikely(!endpoint||!value||!length))RET(EINVAL);
	if(level!=SOL_SOCKET)RET(ENOPROTOOPT);
	spinlock_lock(&endpoint->lock);
	switch(option){
		case SO_PASSCRED:
			enabled=__atomic_load_n(&endpoint->passcred,__ATOMIC_ACQUIRE)?1:0;
			spinlock_unlock(&endpoint->lock);
			return unix_option_copy(value,length,&enabled,sizeof(enabled));
		case SO_PEERCRED:
			if(!endpoint->has_peer_credentials){
				spinlock_unlock(&endpoint->lock);
				RET(ENOTCONN);
			}
			credentials=endpoint->peer_credentials;
			spinlock_unlock(&endpoint->lock);
			return unix_option_copy(
				value,length,&credentials,sizeof(credentials)
			);
		default:
			spinlock_unlock(&endpoint->lock);
			RET(ENOPROTOOPT);
	}
}

static int unix_shutdown(socket*sock,int how){
	unix_endpoint*endpoint=sock?sock->private:NULL,*peer;
	list_queue packets=list_queue_initiator;
	list*l;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	if(unlikely(!(peer=unix_peer_get(endpoint))))RET(ENOTCONN);
	if(how==SHUT_RD||how==SHUT_RDWR){
		if((r=mutex_lock(&endpoint->receive_lock))!=0)goto done;
		spinlock_lock(&endpoint->lock);
		endpoint->read_shutdown=true;
		packets=endpoint->receive;
		endpoint->receive=(list_queue)list_queue_initiator;
		endpoint->queued_bytes=0;
		wait_queue_wake(&endpoint->read_wait);
		wait_queue_wake(&endpoint->write_wait);
		spinlock_unlock(&endpoint->lock);
		mutex_unlock(&endpoint->receive_lock);
		while((l=list_queue_pop(&packets))){
			container_val(packet,l,unix_packet,node);
			unix_packet_free(packet);
		}
	}
	if(how==SHUT_WR||how==SHUT_RDWR){
		spinlock_lock(&endpoint->lock);
		endpoint->write_shutdown=true;
		spinlock_unlock(&endpoint->lock);
		unix_peer_notify_closed(peer);
	}
	done:
	unix_endpoint_put(peer);
	return r?SETERR(r):0;
}

static const socket_operations unix_operations={
	.release=unix_release,
	.bind=unix_bind,
	.connect=unix_connect,
	.socketpair=unix_socketpair,
	.listen=unix_listen,
	.accept=unix_accept,
	.getname=unix_getname,
	.sendmsg=unix_sendmsg,
	.recvmsg=unix_recvmsg,
	.setsockopt=unix_setsockopt,
	.getsockopt=unix_getsockopt,
	.shutdown=unix_shutdown,
	.poll=unix_poll,
};

static int unix_create(socket*sock,int protocol){
	unix_endpoint*endpoint;
	if(unlikely(!sock))RET(EINVAL);
	if(unlikely(protocol!=0))RET(EPROTONOSUPPORT);
	if(unlikely(sock->type!=SOCK_STREAM&&sock->type!=SOCK_DGRAM&&
		sock->type!=SOCK_SEQPACKET))RET(ESOCKTNOSUPPORT);
	if(unlikely(!(endpoint=unix_endpoint_new(sock->type))))RET(ENOMEM);
	sock->private=endpoint;
	sock->ops=&unix_operations;
	return 0;
}

static socket_family unix_family={
	.family=AF_UNIX,
	.create=unix_create,
};
REGISTER_SOCKET_FAMILY(unix_family);
