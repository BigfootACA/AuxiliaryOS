#include "unix-private.h"
#include<kernel/task/perm.h>

void unix_endpoint_put(unix_endpoint*endpoint){
	list*l;
	if(!endpoint||!atomic_dec_and_test(&endpoint->refs))return;
	WARN_ON(
		endpoint->in_registry||endpoint->peer||endpoint->pending.head||
		endpoint->listener
	);
	while((l=list_queue_pop(&endpoint->receive))){
		container_val(packet,l,unix_packet,node);
		unix_packet_free(packet);
	}
	if(endpoint->bound_node)file_unref(endpoint->bound_node);
	free(endpoint);
}

void*unix_poll_owner_get(void*owner){
	return unix_get(owner);
}

void unix_poll_owner_put(void*owner){
	unix_endpoint_put(owner);
}

unix_endpoint*unix_endpoint_new(int type){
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
	security_subject_capture(task_current(),&endpoint->security);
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

extern int syscall_file_url_authorize(const char*path);

static int unix_path_authorize(const char*path){
	return file_path_is_url(path)?syscall_file_url_authorize(path):0;
}

int unix_path_create(const char*path,file**out){
	char copy[UNIX_PATH_MAX+1],*slash,*leaf,*directory;
	file*base=NULL,*parent=NULL,*node=NULL;
	int r;
	if(unlikely(!path||!path[0]||!out))RET(EINVAL);
	if(unlikely((r=unix_path_authorize(path))!=0))return r;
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
		else{
			*slash=0;
			directory=copy;
		}
		if(unlikely(!(base=unix_path_base(path))))RET(ENOENT);
		r=file_open(base,&parent,directory,FILE_PATH|FILE_DIR|
			(file_path_is_url(directory)?FILE_URL:0));
		file_unref(base);
		if(unlikely(r!=0))RET(r);
	}
	// as on Linux, the binder's umask takes from it, so a socket meant for few is never open to more
	r=file_mknod(parent,&node,leaf,FILE_SOCKET,0777&~(task_current()?task_get_umask(task_current()):0),0);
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

int unix_registry_add(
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

void unix_registry_remove(unix_endpoint*endpoint){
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

unix_endpoint*unix_registry_lookup(const unix_name*name,int*error){
	unix_endpoint*endpoint=NULL,*it;
	file*base=NULL,*node=NULL;
	int r=0;
	if(unlikely(!name)){
		r=EINVAL;
		goto done;
	}
	if(!name->abstract){
		if((r=unix_path_authorize(name->path))!=0)goto done;
		base=unix_path_base(name->path);
		if(unlikely(!base)){
			r=ENOENT;
			goto done;
		}
		r=file_open(base,&node,name->path,FILE_PATH|
			(file_path_is_url(name->path)?FILE_URL:0));
		file_unref(base);
		base=NULL;
		if(r)goto done;
		if((r=file_permission(node,PERM_WRITE)))goto done;
		if(node->type!=FILE_SOCKET){
			r=ECONNREFUSED;
			goto done;
		}
	}
	spinlock_lock(&unix_global_lock);
	for(it=unix_registry;it;it=it->registry_next)
		if(unix_registry_matches(it,name,node)){
			endpoint=unix_get(it);
			break;
		}
	spinlock_unlock(&unix_global_lock);
	if(!endpoint)r=ECONNREFUSED;
	done:
	if(node)file_unref(node);
	if(base)file_unref(base);
	if(error)*error=r;
	if(r)SETERR(r);
	return endpoint;
}

unix_endpoint*unix_peer_get(unix_endpoint*endpoint){
	unix_endpoint*peer;
	spinlock_lock(&unix_global_lock);
	peer=unix_get(endpoint?endpoint->peer:NULL);
	spinlock_unlock(&unix_global_lock);
	return peer;
}

int unix_peer_link_locked(
	unix_endpoint*first,unix_endpoint*second,bool reciprocal
){
	if(unlikely(!first||!second))RET(EINVAL);
	if(first->peer||(reciprocal&&second->peer))RET(EISCONN);
	first->peer=unix_get(second);
	if(reciprocal)second->peer=unix_get(first);
	return 0;
}

void unix_peer_link_notify(
	unix_endpoint*first,unix_endpoint*second,bool reciprocal
){
	spinlock_lock(&first->lock);
	first->peer_write_closed=false;
	first->peer_closed=false;
	wait_queue_wake_all(&first->write_wait);
	spinlock_unlock(&first->lock);
	if(reciprocal){
		spinlock_lock(&second->lock);
		second->peer_write_closed=false;
		second->peer_closed=false;
		wait_queue_wake_all(&second->write_wait);
		spinlock_unlock(&second->lock);
	}
}

int unix_peer_link(
	unix_endpoint*first,unix_endpoint*second,bool reciprocal
){
	int r;
	if(unlikely(!first||!second))RET(EINVAL);
	spinlock_lock(&unix_global_lock);
	r=unix_peer_link_locked(first,second,reciprocal);
	spinlock_unlock(&unix_global_lock);
	if(r)return SETERR(r);
	unix_peer_link_notify(first,second,reciprocal);
	return 0;
}

void unix_peer_replace(unix_endpoint*endpoint,unix_endpoint*replacement){
	unix_endpoint*old;
	spinlock_lock(&unix_global_lock);
	old=endpoint->peer;
	endpoint->peer=unix_get(replacement);
	spinlock_unlock(&unix_global_lock);
	spinlock_lock(&endpoint->lock);
	wait_queue_wake_all(&endpoint->write_wait);
	spinlock_unlock(&endpoint->lock);
	if(old)unix_endpoint_put(old);
}

void unix_peer_notify_closed(unix_endpoint*peer,bool closed){
	if(!peer)return;
	spinlock_lock(&peer->lock);
	peer->peer_write_closed=true;
	if(closed)peer->peer_closed=true;
	wait_queue_wake(&peer->read_wait);
	wait_queue_wake(&peer->write_wait);
	spinlock_unlock(&peer->lock);
}

void unix_peer_disconnect(unix_endpoint*endpoint){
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
		/* With the link: once that is gone, the peer knows why, and may connect again. */
		spinlock_lock(&peer->lock);
		peer->peer_write_closed=true;
		peer->peer_closed=true;
		spinlock_unlock(&peer->lock);
	}
	spinlock_unlock(&unix_global_lock);
	spinlock_lock(&endpoint->lock);
	wait_queue_wake_all(&endpoint->write_wait);
	spinlock_unlock(&endpoint->lock);
	if(back){
		spinlock_lock(&peer->lock);
		wait_queue_wake(&peer->read_wait);
		wait_queue_wake(&peer->write_wait);
		spinlock_unlock(&peer->lock);
	}
	if(peer)unix_endpoint_put(peer);
	if(back)unix_endpoint_put(back);
}

void unix_endpoint_close(unix_endpoint*endpoint){
	list_queue packets=list_queue_initiator,pending=list_queue_initiator;
	unix_endpoint*listener=NULL;
	list*l;
	if(!endpoint)return;
	mutex_lock_uninterruptible(&endpoint->receive_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		mutex_unlock(&endpoint->receive_lock);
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
	/* Queue ownership is detached before global lifecycle operations. */
	mutex_unlock(&endpoint->receive_lock);
	/* A pending stream child owns a reference to its listener. */
	spinlock_lock(&unix_global_lock);
	listener=endpoint->listener;
	endpoint->listener=NULL;
	spinlock_unlock(&unix_global_lock);
	if(listener)unix_endpoint_put(listener);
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

static int unix_packet_build_edges(unix_packet*packet){
	socket*passed;
	size_t i,count=0;
	if(unlikely(!packet))RET(EINVAL);
	for(i=0;i<packet->file_count;i++){
		passed=socket_from_file(packet->files[i]);
		if(
			passed&&passed->domain==AF_UNIX&&
			passed->ops==&unix_operations&&passed->private
		)count++;
	}
	if(!count)return 0;
	packet->edges=zalloc(count*sizeof(*packet->edges));
	if(unlikely(!packet->edges))RET(ENOMEM);
	count=0;
	for(i=0;i<packet->file_count;i++){
		passed=socket_from_file(packet->files[i]);
		if(
			!passed||passed->domain!=AF_UNIX||
			passed->ops!=&unix_operations||!passed->private
		)continue;
		packet->edges[count].to=passed->private;
		packet->edges[count++].fo=packet->files[i];
	}
	packet->edge_count=count;
	return 0;
}

int unix_packet_charge(
	file*const*files,size_t file_count,size_t length,size_t*charge_out
){
	socket*passed;
	size_t charge=sizeof(unix_packet),edges=0;
	if(unlikely(!charge_out))RET(EINVAL);
	if(length>SIZE_MAX-charge)RET(EOVERFLOW);
	charge+=length;
	if(files){
		if(
			FD_MAX>SIZE_MAX/sizeof(*files)||
			FD_MAX*sizeof(*files)>SIZE_MAX-charge
		)RET(EOVERFLOW);
		charge+=FD_MAX*sizeof(*files);
	}
	for(size_t i=0;i<file_count;i++){
		passed=socket_from_file(files[i]);
		if(
			passed&&passed->domain==AF_UNIX&&
			passed->ops==&unix_operations&&passed->private
		)edges++;
	}
	if(
		edges>SIZE_MAX/sizeof(unix_rights_edge)||
		edges*sizeof(unix_rights_edge)>SIZE_MAX-charge
	)RET(EOVERFLOW);
	charge+=edges*sizeof(unix_rights_edge);
	if(
		file_count>SIZE_MAX/UNIX_RIGHTS_CHARGE||
		file_count*UNIX_RIGHTS_CHARGE>SIZE_MAX-charge
	)RET(EOVERFLOW);
	charge+=file_count*UNIX_RIGHTS_CHARGE;
	*charge_out=charge;
	return 0;
}

unix_packet*unix_packet_new(
	unix_endpoint *source, const socket_message *message,
	size_t offset, size_t length, file **files, size_t file_count,
	uid_t rights_owner
){
	unix_packet*packet;
	if(unlikely(length>SIZE_MAX-sizeof(*packet)))EPRET(EOVERFLOW);
	packet=zalloc(sizeof(*packet)+length);
	if(unlikely(!packet))return NULL;
	packet->length=length;
	packet->files=files;
	packet->file_count=file_count;
	packet->rights_owner = rights_owner;
	if(unlikely(unix_packet_build_edges(packet)!=0)){
		/* The caller still owns its descriptor references on failure. */
		packet->files=NULL;
		packet->file_count=0;
		unix_packet_free(packet);
		return NULL;
	}
	if(unlikely(unix_packet_charge(
		files,file_count,length,&packet->charge
	)!=0)){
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
