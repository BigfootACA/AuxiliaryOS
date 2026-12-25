/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"tty-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/task/wait-event.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/core/kernel.h>

list*tty_ports;
spinlock tty_ports_lock=spinlock_initiator;
static list*tty_endpoints;
static mutex inventory_mutex=mutex_initiator("tty-inventory");
static uint64_t next_endpoint_id=1,next_backend_id=1,inventory_generation;

bool tty_console_backend_selected(const char*name,device*backend,bool*known){
	bool selected=false;
	if(!name||!backend||!known)return false;
	*known=false;
	spinlock_lock(&tty_ports_lock);
	for(list*entry=list_first(tty_endpoints);entry;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(!endpoint->published||strcmp(endpoint->name,name))continue;
		spinlock_lock(&endpoint->port->lock);
		*known=true;
		selected=endpoint->port->backend==backend;
		spinlock_unlock(&endpoint->port->lock);
		break;
	}
	spinlock_unlock(&tty_ports_lock);
	return selected;
}

/* Whether name is taken, and by which backend; NULL once that one is disconnected. */
bool tty_endpoint_find(const char*name,device**backend){
	bool found=false;
	*backend=NULL;
	spinlock_lock(&tty_ports_lock);
	for(list*entry=list_first(tty_endpoints);entry&&!found;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(strcmp(endpoint->name,name))continue;
		spinlock_lock(&endpoint->port->lock);
		if(!endpoint->port->disconnected)*backend=endpoint->port->backend;
		spinlock_unlock(&endpoint->port->lock);
		found=true;
	}
	spinlock_unlock(&tty_ports_lock);
	return found;
}

/* The next connected console port after *id, which starts at 0, in the order they came. */
device*tty_console_port_next(uint64_t*id){
	device*found=NULL;
	spinlock_lock(&tty_ports_lock);
	for(list*entry=list_first(tty_ports);entry&&!found;entry=list_next(entry)){
		tty_port*port=container_of(entry,tty_port,node);
		if(port->id<=*id)continue;
		spinlock_lock(&port->lock);
		device*dev=port->disconnected?NULL:port->backend;
		if(dev&&dev->features.console&&!dev->features.tty_restricted&&!dev->features.private_tty){
			*id=port->id;
			found=dev;
		}
		spinlock_unlock(&port->lock);
	}
	spinlock_unlock(&tty_ports_lock);
	return found;
}

static void notify_inventory(uint64_t generation){
	FOREACH_INITDATA(INITDATA_TTY_OBSERVER,item){
		tty_inventory_observer observer=(tty_inventory_observer)item.data->value;
		if(observer)observer(generation);
	}
}

void tty_port_ref(tty_port*port){
	spinlock_lock(&port->lock);
	port->references++;
	spinlock_unlock(&port->lock);
}

void tty_port_put(tty_port*port){
	bool release;
	spinlock_lock(&port->lock);
	release=--port->references==0;
	spinlock_unlock(&port->lock);
	if(release)free(port);
}

tty_endpoint*tty_endpoint_ref(tty_endpoint*endpoint){
	if(!endpoint)return NULL;
	spinlock_lock(&tty_ports_lock);
	if(endpoint->references==UINT_MAX)endpoint=NULL;
	else endpoint->references++;
	spinlock_unlock(&tty_ports_lock);
	return endpoint;
}

void tty_endpoint_put(tty_endpoint*endpoint){
	bool release;
	if(!endpoint)return;
	spinlock_lock(&tty_ports_lock);
	release=--endpoint->references==0;
	spinlock_unlock(&tty_ports_lock);
	if(release){
		tty_port_put(endpoint->port);
		free(endpoint);
	}
}

static void record_locked(tty_endpoint*endpoint,tty_record*record){
	tty_port*port=endpoint->port;
	memzero(record,sizeof(*record));
	record->id=endpoint->id;
	record->backend_id=port->id;
	record->generation=endpoint->generation;
	record->dev=endpoint->dev;
	strlcpy(record->name,endpoint->name,sizeof(record->name));
	strlcpy(record->backend_name,port->backend_name,sizeof(record->backend_name));
	strlcpy(record->driver_name,port->driver_name,sizeof(record->driver_name));
	record->input=port->input_capable;
	record->output=port->output_capable;
	record->console=endpoint->console;
	spinlock_lock(&port->lock);
	record->connected=!port->disconnected&&port->backend;
	spinlock_unlock(&port->lock);
}

int tty_inventory_snapshot(tty_record*records,size_t capacity,size_t*written,size_t*total){
	size_t count=0,used=0;
	list*entry;
	if(!written||!total||(!records&&capacity))RET(EINVAL);
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_endpoints);entry;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(!endpoint->published)continue;
		if(used<capacity)record_locked(endpoint,&records[used++]);
		count++;
	}
	spinlock_unlock(&tty_ports_lock);
	*written=used;
	*total=count;
	return 0;
}

uint64_t tty_inventory_generation(void){
	uint64_t generation;
	spinlock_lock(&tty_ports_lock);
	generation=inventory_generation;
	spinlock_unlock(&tty_ports_lock);
	return generation;
}

void tty_inventory_port_changed(tty_port*port){
	uint64_t generation=0;
	list*entry;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_endpoints);entry;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(endpoint->port!=port||!endpoint->published)continue;
		if(!generation){
			if(inventory_generation!=UINT64_MAX)inventory_generation++;
			generation=inventory_generation;
		}
		endpoint->generation=generation;
	}
	spinlock_unlock(&tty_ports_lock);
	if(generation)notify_inventory(generation);
}

tty_endpoint*tty_endpoint_get_by_id(uint64_t id){
	tty_endpoint*found=NULL;
	list*entry;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_endpoints);entry;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(endpoint->id!=id||!endpoint->published||endpoint->references==UINT_MAX)continue;
		endpoint->references++;
		found=endpoint;
		break;
	}
	spinlock_unlock(&tty_ports_lock);
	return found;
}

/* True when one of the backend's register windows contains physical. */
static bool backend_window(tty_port*port,uint64_t physical,tty_mmio_window*window){
	device*dev;
	bool found=false;
	if(tty_backend_enter(port,&dev))return false;
	for(device_mem*res=dev->res;res&&!found;res=res->next){
		if(physical<res->real||physical-res->real>=res->length)continue;
		*window=(tty_mmio_window){.physical=res->real,.registers=(void*)(uintptr_t)res->base,.length=res->length};
		found=true;
	}
	tty_backend_exit(port);
	return found;
}

tty_endpoint*tty_endpoint_get_by_mmio(uint64_t physical,tty_mmio_window*window){
	tty_endpoint*candidates[16];
	size_t count=0;
	list*entry;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_endpoints);entry&&count<ARRAY_SIZE(candidates);entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(!endpoint->published||endpoint->references==UINT_MAX)continue;
		endpoint->references++;
		candidates[count++]=endpoint;
	}
	spinlock_unlock(&tty_ports_lock);
	/* Backends are entered outside the inventory lock. */
	tty_endpoint*found=NULL;
	for(size_t i=0;i<count;i++){
		if(!found&&backend_window(candidates[i]->port,physical,window))found=candidates[i];
		else tty_endpoint_put(candidates[i]);
	}
	return found;
}

tty_endpoint*tty_endpoint_get_for_file(file*fo){
	tty_endpoint*found=NULL;
	list*entry;
	if(!fo||fo->ops!=&tty_ops||!fo->private)return NULL;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_endpoints);entry;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(endpoint->port!=fo->private||endpoint->dev!=fo->rdev||!endpoint->published||endpoint->references==UINT_MAX)continue;
		endpoint->references++;
		found=endpoint;
		break;
	}
	spinlock_unlock(&tty_ports_lock);
	return found;
}

int tty_endpoint_record_get(tty_endpoint*endpoint,tty_record*record){
	int r=0;
	if(!endpoint||!record)RET(EINVAL);
	spinlock_lock(&tty_ports_lock);
	if(!endpoint->published)r=ENODEV;
	else record_locked(endpoint,record);
	spinlock_unlock(&tty_ports_lock);
	return r;
}

int tty_register_port(const char*name,unsigned major_no,unsigned minor_no,device*backend){
	return tty_register_port_mode(name,major_no,minor_no,backend,0660);
}

int tty_register_port_mode(const char*name,unsigned major_no,unsigned minor_no,device*backend,uint32_t mode){
	tty_endpoint*endpoint=NULL;
	tty_port*port=NULL;
	list*entry;
	uint64_t generation=0;
	bool created=false;
	int r;
	if(!name||!name[0]||strlen(name)>=TTY_STREAM_NAME_MAX||!backend)RET(EINVAL);
	if((r=mutex_lock(&inventory_mutex)))return r;
	spinlock_lock(&backend->lock);
	r=backend->status==DEVICE_STARTED&&backend->driver&&backend->driver->type==DRIVER_SERIAL?0:ENODEV;
	spinlock_unlock(&backend->lock);
	if(r)goto done;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_ports);entry;entry=list_next(entry)){
		tty_port*at=container_of(entry,tty_port,node);
		if(at->backend==backend){
			port=at;
			break;
		}
	}
	spinlock_unlock(&tty_ports_lock);
	if(port){
		spinlock_lock(&port->lock);
		r=port->disconnected||port->removing?ENODEV:0;
		spinlock_unlock(&port->lock);
		if(r)goto done;
	}else{
		if(!next_backend_id||!(port=zalloc(sizeof(*port)))){
			r=next_backend_id?ENOMEM:EOVERFLOW;
			goto done;
		}
		tty_port_init(port,backend);
		port->id=next_backend_id++;
		port->references=1;
		spinlock_lock(&tty_ports_lock);
		list_obj_add(&tty_ports,&port->node);
		spinlock_unlock(&tty_ports_lock);
		created=true;
	}
	if(!next_endpoint_id||inventory_generation==UINT64_MAX){
		r=EOVERFLOW;
		goto fail_port;
	}
	if(!(endpoint=zalloc(sizeof(*endpoint)))){
		r=ENOMEM;
		goto fail_port;
	}
	endpoint->port=port;
	endpoint->references=1;
	endpoint->dev=makedev(major_no,minor_no);
	endpoint->console=!strcmp(name,"console");
	strlcpy(endpoint->name,name,sizeof(endpoint->name));
	tty_port_ref(port);
	r=devfs_register(name,FILE_CHAR,endpoint->dev,mode,&tty_ops,endpoint);
	if(r){
		tty_endpoint_put(endpoint);
		goto fail_port;
	}
	spinlock_lock(&tty_ports_lock);
	endpoint->id=next_endpoint_id++;
	endpoint->generation=++inventory_generation;
	endpoint->published=endpoint->devfs_registered=true;
	list_obj_add(&tty_endpoints,&endpoint->node);
	port->aliases++;
	generation=inventory_generation;
	spinlock_unlock(&tty_ports_lock);
	goto done;
fail_port:
	if(created){
		spinlock_lock(&tty_ports_lock);
		list_obj_strip(&tty_ports,&port->node);
		spinlock_unlock(&tty_ports_lock);
		tty_port_put(port);
	}
done:
	mutex_unlock(&inventory_mutex);
	if(generation)notify_inventory(generation);
	return r;
}

/* How long a removal waits for the receiver and other users to leave the backend. */
#define TTY_IDLE_WAIT_MS 5000U

static bool port_idle(tty_port*port){
	bool idle;
	spinlock_lock(&port->lock);
	idle=!port->receiver_started&&!port->receiver_starting&&!port->in_flight;
	spinlock_unlock(&port->lock);
	return idle;
}

int tty_unregister_port(device*backend){
	tty_port*port=NULL;
	list*entry,*next;
	uint64_t generation=0;
	int r=0;
	if(!backend)RET(EINVAL);
	if((r=mutex_lock(&inventory_mutex)))return r;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_ports);entry;entry=list_next(entry)){
		tty_port*at=container_of(entry,tty_port,node);
		if(at->backend==backend)port=at;
	}
	if(!port){
		spinlock_unlock(&tty_ports_lock);
		goto done;
	}
	spinlock_lock(&port->lock);
	if(!port->removing){
		port->disconnected=port->removing=true;
		tty_rx_disconnect_locked(port);
		if(inventory_generation!=UINT64_MAX)inventory_generation++;
		generation=inventory_generation;
	}
	spinlock_unlock(&port->lock);
	for(entry=list_first(tty_endpoints);entry;entry=list_next(entry)){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		if(endpoint->port==port)endpoint->published=false;
	}
	spinlock_unlock(&tty_ports_lock);
	wait_queue_wake_all(&port->wait);
	wait_queue_wake_all(&port->receiver_wait);
	(void)serial_call_rx_cancel(backend);
	/* A removal frees the backend's data whatever this returns, so they must be gone first. */
	if(wait_event_uninterruptible_timeout(&port->idle_wait,port_idle(port),TTY_IDLE_WAIT_MS)){
		r=EBUSY;
		goto done;
	}
	for(entry=list_first(tty_endpoints);entry;entry=next){
		tty_endpoint*endpoint=container_of(entry,tty_endpoint,node);
		next=list_next(entry);
		if(endpoint->port!=port)continue;
		if(endpoint->devfs_registered){
			int result=devfs_unregister(endpoint->name,FILE_CHAR,endpoint->dev);
			if(result&&result!=ENODEV){
				if(!r)r=result;
				continue;
			}
			endpoint->devfs_registered=false;
		}
		spinlock_lock(&tty_ports_lock);
		list_obj_strip(&tty_endpoints,&endpoint->node);
		port->aliases--;
		spinlock_unlock(&tty_ports_lock);
		tty_endpoint_put(endpoint);
	}
	if(!r){
		spinlock_lock(&port->lock);
		port->backend=NULL;
		spinlock_unlock(&port->lock);
		spinlock_lock(&tty_ports_lock);
		list_obj_strip(&tty_ports,&port->node);
		spinlock_unlock(&tty_ports_lock);
		tty_port_put(port);
	}
done:
	mutex_unlock(&inventory_mutex);
	if(generation)notify_inventory(generation);
	return r;
}
