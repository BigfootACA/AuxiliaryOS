/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Pipes
 *
 * A pipe is an ordinary fs_driver rather than a special case in the
 * descriptor layer. The two ends are two file handles sharing one struct
 * pipe, told apart by FILE_READ and FILE_WRITE in file.flags, so refcounting,
 * file_unref, dup, fork and close all work on a pipe without knowing it is
 * one. The filesystem is anonymous: it is never mounted and no path resolves
 * to it, so pipe2 is the only way to get a handle on one.
 *
 * This is also the first user visible blocking path in the kernel, which is
 * why it is where interruptible waiting gets exercised: a reader blocked on
 * an empty pipe must come back with EINTR when a signal arrives.
 *
 */

#define TAG "pipe"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task.h>
#include<kernel/task/signal.h>
#include<kernel/task/fd.h>
#include<kernel/fs/pipe.h>
#include<kernel/task/poll.h>

// one page, the same as Linux's minimum and enough for PIPE_BUF atomicity
#define PIPE_SIZE PAGE_SIZE

struct pipe{
	spinlock lock;
	// how many file handles still refer to this pipe, 2 when both ends live
	int refcnt;
	int readers;
	int writers;
	// a ring: head is where the next byte is written, tail where it is read
	size_t head;
	size_t tail;
	size_t used;
	size_t capacity;
	// between pipe_take_begin() and pipe_take_end(), and pipe_put_begin() and pipe_put()
	bool taking;
	bool putting;
	char*buf;
	wait_queue rwait;
	wait_queue wwait;
};

static filesystem*pipe_fs=NULL;

static struct pipe*pipe_new(size_t capacity){
	struct pipe*p;
	if(unlikely(!(p=zalloc(sizeof(struct pipe)))))EPRET(ENOMEM);
	if(unlikely(!(p->buf=mm_mem_alloc(capacity)))){
		free(p);
		EPRET(ENOMEM);
	}
	p->lock=(spinlock)spinlock_initiator;
	p->capacity=capacity;
	p->rwait=(wait_queue)wait_queue_initiator("pipe-read");
	p->wwait=(wait_queue)wait_queue_initiator("pipe-write");
	p->refcnt=0;
	return p;
}

/*
 * Called with the pipe lock held, and returns having dropped it. The last
 * handle to go frees the buffer.
 */
static void pipe_put_locked(struct pipe*p){
	int left=--p->refcnt;
	spinlock_unlock(&p->lock);
	if(left>0)return;
	mm_mem_free(p->buf);
	free(p);
}

static int pipe_close(file*fo){
	struct pipe*p;
	if(unlikely(!fo||!(p=fo->userdata)))return 0;
	fo->userdata=NULL;
	spinlock_lock(&p->lock);
	if(has_bit(fo->flags,FILE_READ)&&p->readers>0)p->readers--;
	if(has_bit(fo->flags,FILE_WRITE)&&p->writers>0)p->writers--;
	/*
	 * Wake both sides. A reader waiting on a pipe whose last writer just
	 * left has to see end of file, and a writer waiting on a pipe whose
	 * last reader left has to see EPIPE; neither will ever be woken by
	 * data again.
	 */
	wait_queue_wake(&p->rwait);
	wait_queue_wake(&p->wwait);
	pipe_put_locked(p);
	return 0;
}

/*
 * Block on one of the pipe's queues. wait_queue_wait_guarded registers this
 * task while the pipe lock is still held, so a wake up from the other end
 * cannot slip between observing the condition and going to sleep, and it
 * reports EINTR when a signal arrives instead of data.
 */
static int pipe_wait(struct pipe*p,wait_queue*wq){
	return wait_queue_wait_guarded(wq,&p->lock);
}

static int pipe_copy(file*fo,void*buff,size_t to_read,size_t*reads,bool consume,bool wait,bool hold){
	int r=0;
	size_t got=0,chunk,tail,available;
	char*dst=buff;
	struct pipe*p;
	if(unlikely(!fo||!(p=fo->userdata)))RET(EBADF);
	if(reads)*reads=0;
	if(unlikely(to_read==0))return 0;
	spinlock_lock(&p->lock);
	while(p->used==0||p->taking){
		// no data and nobody left to produce any is end of file, not an error
		if(p->used==0&&p->writers==0)goto done;
		if(!wait||has_bit(fo->flags,FILE_NONBLOCK)){
			r=EAGAIN;
			goto done;
		}
		if((r=pipe_wait(p,&p->rwait))!=0)goto done;
	}
	tail=p->tail;
	available=p->used;
	/*
	 * A read takes whatever is there rather than waiting for the full
	 * request, which is what makes a pipe usable as a stream.
	 */
	while(got<to_read&&got<available){
		chunk=MIN(to_read-got,p->capacity-tail);
		if(chunk>available-got)chunk=available-got;
		memcpy(dst+got,p->buf+tail,chunk);
		tail=(tail+chunk)%p->capacity;
		got+=chunk;
	}
	if(consume){
		p->tail=tail;
		p->used-=got;
	}
	if(hold)p->taking=true;
	done:
	spinlock_unlock(&p->lock);
	// space came free, so a blocked writer can make progress
	if(got>0&&consume)wait_queue_wake(&p->wwait);
	if(reads)*reads=got;
	// bytes that did reach the caller count, whatever happened after them
	if(got>0)return 0;
	if(r==0)return 0;
	if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	return SETERR(r);
}

static int pipe_read(file*fo,void*buff,size_t to_read,size_t*reads,off_t*pos){
	(void)pos;
	return pipe_copy(fo,buff,to_read,reads,true,true,false);
}

static int pipe_peek(file*fo,void*buff,size_t to_read,size_t*reads){
	return pipe_copy(fo,buff,to_read,reads,false,true,false);
}

int pipe_take_begin(file*fo,void*buffer,size_t size,bool wait,size_t*got){
	return pipe_copy(fo,buffer,size,got,false,wait,true);
}

void pipe_take_end(file*fo,size_t taken){
	struct pipe*p=fo->userdata;
	spinlock_lock(&p->lock);
	p->tail=(p->tail+taken)%p->capacity;
	p->used-=taken;
	p->taking=false;
	spinlock_unlock(&p->lock);
	wait_queue_wake_all(&p->rwait);
	if(taken)wait_queue_wake_all(&p->wwait);
}

// as much of src as there is room for; called with the pipe lock held
static size_t pipe_fill_locked(struct pipe*p,const char*src,size_t size){
	size_t put=0,chunk;
	while(put<size&&p->used<p->capacity){
		chunk=MIN(size-put,MIN(p->capacity-p->used,p->capacity-p->head));
		memcpy(p->buf+p->head,src+put,chunk);
		p->head=(p->head+chunk)%p->capacity;
		p->used+=chunk;
		put+=chunk;
	}
	return put;
}

int pipe_put_begin(file*fo,size_t size,bool wait,bool hold,size_t*room){
	int r=0;
	struct pipe*p;
	if(unlikely(!fo||!(p=fo->userdata)))RET(EBADF);
	spinlock_lock(&p->lock);
	for(;;){
		if(p->readers==0)r=EPIPE;
		else if(!p->putting&&p->used<p->capacity){
			*room=MIN(size,p->capacity-p->used);
			p->putting=hold;
			break;
		}else if(!wait||has_bit(fo->flags,FILE_NONBLOCK))r=EAGAIN;
		else r=pipe_wait(p,&p->wwait);
		if(r)break;
	}
	spinlock_unlock(&p->lock);
	if(r==EPIPE)signal_raise(SIGPIPE,SI_KERNEL,0);
	if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	return r;
}

size_t pipe_put(file*fo,const void*buffer,size_t size,bool held){
	struct pipe*p=fo->userdata;
	size_t put=0;
	spinlock_lock(&p->lock);
	if(held||!p->putting)put=pipe_fill_locked(p,buffer,size);
	if(held)p->putting=false;
	spinlock_unlock(&p->lock);
	if(put)wait_queue_wake_all(&p->rwait);
	if(held)wait_queue_wake_all(&p->wwait);
	return put;
}

bool pipe_same(file*a,file*b){
	return a->userdata==b->userdata;
}

static int pipe_write(
	file*fo,const void*buff,size_t to_write,size_t*writes,off_t*pos
){
	int r=0;
	size_t put=0;
	bool atomic;
	const char*src=buff;
	struct pipe*p;
	(void)pos;
	if(unlikely(!fo||!(p=fo->userdata)))RET(EBADF);
	if(writes)*writes=0;
	if(unlikely(to_write==0))return 0;
	atomic=to_write<=PIPE_BUF_SIZE;
	spinlock_lock(&p->lock);
	while(put<to_write){
		/*
		 * Writing to a pipe nobody is reading is EPIPE, and on a real
		 * system also SIGPIPE. Both, in that order: the signal is what
		 * ends a program that ignores the return value.
		 */
		if(p->readers==0){
			r=EPIPE;
			break;
		}
		if(p->putting||(atomic&&!put&&p->capacity-p->used<to_write)||p->used>=p->capacity){
			if(has_bit(fo->flags,FILE_NONBLOCK)){
				r=EAGAIN;
				break;
			}
			/* Readers must consume this prefix before a large write can finish. */
			if (put)
				wait_queue_wake(&p->rwait);
			if((r=pipe_wait(p,&p->wwait))!=0)break;
			continue;
		}
		put+=pipe_fill_locked(p,src+put,to_write-put);
	}
	spinlock_unlock(&p->lock);
	if(put>0)wait_queue_wake(&p->rwait);
	if(writes)*writes=put;
	if(put>0)return 0;
	if(r==EPIPE)signal_raise(SIGPIPE,SI_KERNEL,0);
	if(r==0)return 0;
	if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	return SETERR(r);
}

static int pipe_tee(file*in,file*out,size_t len,size_t*copied){
	size_t cap=MIN(len,(size_t)PIPE_SIZE),got=0,put=0;
	char*buf;
	int r;
	if(copied)*copied=0;
	if(!cap)return 0;
	if(unlikely(!(buf=malloc(cap))))RET(ENOMEM);
	if((r=pipe_peek(in,buf,cap,&got))==0&&got)
		r=pipe_write(out,buf,got,&put,NULL);
	free(buf);
	if(copied)*copied=put;
	return r;
}

// a pipe has no position, which is what makes lseek on one fail correctly
static int pipe_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static int pipe_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

static int pipe_get_size(file*fo,size_t*size){
	(void)fo;
	if(size)*size=0;
	RET(ESPIPE);
}

static uint32_t pipe_poll(file*fo,poll_table*table){
	struct pipe*p=fo?fo->userdata:NULL;
	uint32_t mask=0;
	if(unlikely(!p))return POLLNVAL;
	if(has_bit(fo->flags,FILE_READ))poll_wait_key(
		fo,&p->rwait,table,POLLIN|POLLRDNORM|POLLHUP
	);
	if(has_bit(fo->flags,FILE_WRITE))poll_wait_key(
		fo,&p->wwait,table,POLLOUT|POLLWRNORM|POLLERR
	);
	spinlock_lock(&p->lock);
	if(has_bit(fo->flags,FILE_READ)){
		if(p->used&&!p->taking)mask|=POLLIN|POLLRDNORM;
		if(!p->writers)mask|=POLLHUP;
	}
	if(has_bit(fo->flags,FILE_WRITE)){
		if(!p->readers)mask|=POLLERR;
		else if(p->used<p->capacity&&!p->putting)mask|=POLLOUT|POLLWRNORM;
	}
	spinlock_unlock(&p->lock);
	return mask;
}

static fs_driver pipe_driver={
	.name       = "pipefs",
	.is_pipe    = true,
	.fs_read    = pipe_read,
	.fs_write   = pipe_write,
	.fs_tee     = pipe_tee,
	.fs_close   = pipe_close,
	.fs_set_pos = pipe_set_pos,
	.fs_get_pos = pipe_get_pos,
	.fs_get_size = pipe_get_size,
	.fs_poll     = pipe_poll,
};

void pipe_init(void){
	if(unlikely(pipe_fs))return;
	if(unlikely(!(pipe_fs=filesystem_new()))){
		log_error("cannot create the pipe filesystem: %s",strerr);
		return;
	}
	pipe_fs->drv=&pipe_driver;
	strlcpy(pipe_fs->name,"pipefs",sizeof(pipe_fs->name));
}

static file*pipe_end(struct pipe*p,file_flag flag){
	file*f;
	if(unlikely(!(f=file_new())))return NULL;
	strlcpy(f->name,has_bit(flag,FILE_READ)?"pipe:read":"pipe:write",sizeof(f->name));
	f->type=FILE_PIPE;
	f->mode=S_IRUSR|S_IWUSR;
	f->flags=flag;
	f->userdata=p;
	f->fs=filesystem_ref(pipe_fs);
	p->refcnt++;
	if(has_bit(flag,FILE_READ))p->readers++;
	if(has_bit(flag,FILE_WRITE))p->writers++;
	return f;
}

int pipe_create_sized(file**read_end,file**write_end,file_flag extra,size_t capacity){
	struct pipe*p;
	file*rd,*wr;
	if(unlikely(!read_end||!write_end))RET(EINVAL);
	*read_end=*write_end=NULL;
	if(unlikely(capacity<PIPE_SIZE))RET(EINVAL);
	if(unlikely(!pipe_fs))RET(ENODEV);
	if(unlikely(capacity<PIPE_BUF_SIZE))RET(EINVAL);
	if(unlikely(!(p=pipe_new(capacity))))RET(ENOMEM);
	if(unlikely(!(rd=pipe_end(p,FILE_READ|extra)))){
		mm_mem_free(p->buf);
		free(p);
		RET(ENOMEM);
	}
	if(unlikely(!(wr=pipe_end(p,FILE_WRITE|extra)))){
		// releasing the read end takes the pipe with it
		file_unref(rd);
		RET(ENOMEM);
	}
	*read_end=rd,*write_end=wr;
	return 0;
}

int pipe_create(file**read_end,file**write_end,file_flag extra){
	return pipe_create_sized(read_end,write_end,extra,PIPE_SIZE);
}
