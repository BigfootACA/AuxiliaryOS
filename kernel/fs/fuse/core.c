/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"fuse-private.h"
#include<stdlib.h>
#include<string.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>

bool fuse_force(uint32_t opcode){
	return opcode==FUSE_INIT||opcode==FUSE_RELEASE||opcode==FUSE_RELEASEDIR||
		opcode==FUSE_FORGET||opcode==FUSE_DESTROY;
}

bool fuse_fatal_signal(void){
	task*t=task_current();
	signal_state*s=t?t->signals:NULL;
	uint64_t pending;
	bool fatal=false;
	if(!s)return false;
	spinlock_lock(&s->lock);
	pending=s->pending&~s->blocked;
	spinlock_unlock(&s->lock);
	if(!pending)return false;
	spinlock_lock(&s->handlers->lock);
	for(int sig=1;sig<=NSIG&&!fatal;sig++)
		fatal=(pending&sigmask(sig))&&s->handlers->action[sig-1].handler==SIG_DFL&&
			signal_default_is_fatal(sig);
	spinlock_unlock(&s->handlers->lock);
	return fatal;
}

int fuse_accessible(fuse_super*super){
	task*t=task_current();
	if(!super->local||super->allow_other||!t)return 0;
	if(t->uid!=super->uid||t->euid!=super->uid||t->suid!=super->uid||
		t->gid!=super->gid||t->egid!=super->gid||t->sgid!=super->gid)return EACCES;
	return 0;
}

uint64_t fuse_next_unique(fuse_super*super){
	uint64_t id=__atomic_fetch_add(&super->next_unique,1,__ATOMIC_RELAXED);
	return id?:__atomic_fetch_add(&super->next_unique,1,__ATOMIC_RELAXED);
}

static int fuse_encode(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size,const void*tail,size_t tail_size,
	fuse_in_header**out
){
	fuse_in_header*in;
	task*t=task_current();
	size_t length;
	if(!super||!super->transport||(!payload&&size)||(!tail&&tail_size))return EINVAL;
	if(size>FUSE_MAX_REQUEST-sizeof(*in)||tail_size>FUSE_MAX_REQUEST-sizeof(*in)-size)return E2BIG;
	length=sizeof(*in)+size+tail_size;
	if(!(in=zalloc(length)))return ENOMEM;
	*in=(fuse_in_header){.len=length,.opcode=opcode,
		.unique=fuse_next_unique(super),.nodeid=nodeid,
		.uid=t&&opcode!=FUSE_INIT?t->euid:0,.gid=t&&opcode!=FUSE_INIT?t->egid:0,
		.pid=t&&opcode!=FUSE_INIT?t->pid:0};
	if(size)memcpy((char*)in+sizeof(*in),payload,size);
	if(tail_size)memcpy((char*)in+sizeof(*in)+size,tail,tail_size);
	*out=in;
	return 0;
}

int fuse_call(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size,const void*tail,size_t tail_size,
	void*out,size_t capacity,size_t*used
){
	fuse_in_header*in;
	fuse_out_header*header=out;
	size_t length=0;
	int r;
	if(used)*used=0;
	if(!out||capacity<sizeof(*header))return EINVAL;
	if(!super)return EINVAL;
	if(!fuse_force(opcode)&&(r=fuse_accessible(super)))return r;
	if(super&&opcode!=FUSE_INIT&&(r=fuse_ensure_init(super)))return r;
	if((r=fuse_encode(super,opcode,nodeid,payload,size,tail,tail_size,&in)))return r;
	r=super->transport->rpc(super,in,in->len,out,capacity,&length);
	if(!r){
		if(length<sizeof(*header)||length>capacity||header->len!=length||
			header->unique!=in->unique||header->error>0||header->error<-4095||
			(header->error&&length!=sizeof(*header)))r=EPROTO;
		else if(header->error)r=-header->error;
		else if(used)*used=length;
	}
	free(in);
	return r;
}

int fuse_no_reply(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size
){
	fuse_in_header*in;
	int r=fuse_encode(super,opcode,nodeid,payload,size,NULL,0,&in);
	if(r)return r;
	r=super->transport->forget(super,in,in->len);
	free(in);
	return r;
}

int fuse_background(fuse_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t size
){
	fuse_in_header*in;
	int r=fuse_encode(super,opcode,nodeid,payload,size,NULL,0,&in);
	if(r)return r;
	if(!super->transport->background)r=ENOTSUP;
	else r=super->transport->background(super,in,in->len);
	free(in);
	return r;
}
