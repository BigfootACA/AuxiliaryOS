/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<coro-bus.h>
#include"private.h"

struct coro_diag{
	coro_diag*next;
	int bus,property;
	coro_deadline last;
};

void __coro_diag_bus_close(coro_loop*l,int bus){
	coro_diag**p=&l->diagnostics;
	while(*p){
		coro_diag*d=*p;
		if(d->bus!=bus){p=&d->next;continue;}
		*p=d->next;
		free(d);
	}
}

static void stats(coro_loop*l,ipcbus_writer*w){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"tasks");ipcbus_write_int(w,l->tasks);
	ipcbus_write_key(w,"stack_bytes");ipcbus_write_int(w,l->stack_bytes);
	ipcbus_write_key(w,"rejected_tasks");ipcbus_write_int(w,l->rejected_tasks);
	ipcbus_write_key(w,"timeouts");ipcbus_write_int(w,l->timeouts);
	ipcbus_write_key(w,"slow_slices");ipcbus_write_int(w,l->slow_slices);
	ipcbus_write_map_end(w);
}

void __coro_diag_poll(coro_loop*l){
	coro_deadline now=coro_now();
	for(coro_diag*d=l->diagnostics;d;d=d->next){
		if(now-d->last<1000000000)continue;
		d->last=now;
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		stats(l,&w);
		if(!w.error)ipcbus_property_set_writer(d->property,&w);
		ipcbus_writer_fini(&w);
	}
}

static int32_t dump(int bus,ipcbus_call*call,const ipcbus_message*msg,void*arg){
	coro_loop*l=arg;
	coro_deadline now=coro_now();
	if(l->last_dump&&now-l->last_dump<10000000)return -EAGAIN;
	l->last_dump=now;
	int64_t cursor=0,limit=64;
	ipcbus_view_int(ipcbus_view_get(msg->value,"cursor"),&cursor);
	ipcbus_view_int(ipcbus_view_get(msg->value,"limit"),&limit);
	if(cursor<0||limit<1||limit>64)return -EINVAL;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	unsigned count=0;
	/* IDs are stable; list order is deliberately not exposed as a cursor. */
	uint64_t after=(uint64_t)cursor;
	while(count<(unsigned)limit){
		coro_task*next=NULL;
		for(coro_task*t=l->all;t;t=t->all_next)
			if(t->id>after&&(!next||t->id<next->id))next=t;
		if(!next)break;
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,next->id);
		ipcbus_write_key(&w,"parent");ipcbus_write_int(&w,next->scope->owner?next->scope->owner->id:0);
		ipcbus_write_key(&w,"name");ipcbus_write_string(&w,next->name);
		ipcbus_write_key(&w,"state");ipcbus_write_int(&w,next->state);
		ipcbus_write_key(&w,"wait");ipcbus_write_int(&w,next->wait);
		ipcbus_write_key(&w,"deadline_remaining_ns");
		ipcbus_write_int(&w,next->deadline==CORO_NEVER?-1:next->deadline>now?(int64_t)(next->deadline-now):0);
		if(next->state==CORO_WAITING&&next->wait==CORO_WAIT_FD){
			coro_fd*f=next->wait_object;
			ipcbus_write_key(&w,"descriptor_generation");ipcbus_write_int(&w,f->id);
		}
		ipcbus_write_key(&w,"stack_bytes");ipcbus_write_int(&w,next->stack.size);
		ipcbus_write_key(&w,"last_checkpoint_ns");ipcbus_write_int(&w,next->last_checkpoint);
		ipcbus_write_key(&w,"cancelled");ipcbus_write_bool(&w,next->cancelled);
		ipcbus_write_map_end(&w);
		after=next->id,count++;
	}
	ipcbus_write_array_end(&w);
	int r=w.error?-w.error:ipcbus_reply_writer(call,0,&w)<0?-errno:0;
	ipcbus_writer_fini(&w);
	(void)bus;
	return r;
}

int coro_bus_diagnostics(coro_bus*b,const char*path){
	coro_loop*l=__coro_loop();
	int bus=coro_bus_number(b);
	if(bus<0||!l||!path)return __coro_fail(EINVAL);
	unsigned count=0;
	for(coro_diag*d=l->diagnostics;d;d=d->next)count++;
	if(count>=16)return __coro_fail(EAGAIN);
	int method=ipcbus_create_method_mode(bus,path,"DumpCoroutines",0600,dump,l);
	if(method<0)return -1;
	if(ipcbus_chmod(method,0700)<0){int error=errno;ipcbus_close(method);return __coro_fail(error);}
	coro_diag*d=calloc(1,sizeof(*d));
	if(!d){ipcbus_close(method);return -1;}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	stats(l,&w);
	d->property=ipcbus_create_property_writer(bus,path,"CoroutineStats",IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	if(d->property<0){free(d);ipcbus_close(method);return -1;}
	if(ipcbus_chmod(d->property,0600)<0){
		int error=errno;ipcbus_close(d->property);free(d);ipcbus_close(method);return __coro_fail(error);
	}
	d->bus=bus,d->last=coro_now();
	d->next=l->diagnostics,l->diagnostics=d;
	return method;
}
