/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible epoll built on file poll callbacks and multi-queue waits.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<sys/epoll.h>
#include<sys/stat.h>
#include<reference/esr.h>
#include<context.h>
#include"task.h"
#include<kernel/filesystem.h>
#include<kernel/fd.h>
#include<kernel/poll.h>
#include<kernel/signal.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/syscall.h>

#define EPOLL_SOURCE_MAX (FD_MAX*8U)
#define EPOLL_NEST_MAX 4U
#define EPOLL_ALWAYS (EPOLLERR|EPOLLHUP)
#define EPOLL_PRIVATE (EPOLLEXCLUSIVE|EPOLLWAKEUP|EPOLLONESHOT|EPOLLET)
#define EPOLL_EXCLUSIVE_ALLOWED \
	(EPOLLIN|EPOLLOUT|EPOLLERR|EPOLLHUP|EPOLLWAKEUP|EPOLLET|EPOLLEXCLUSIVE)

typedef struct epoll_instance epoll_instance;
typedef struct epoll_watch epoll_watch;

struct epoll_watch{
	epoll_watch*next;
	file*target;
	int fd;
	struct epoll_event event;
	uint64_t signature;
	bool edge_ready;
	bool disabled;
};

struct epoll_instance{
	epoll_instance*next;
	file*owner;
	epoll_watch*watches;
	wait_queue control_wait;
	bool closed;
};

typedef struct epoll_snapshot{
	file*target;
	int fd;
	struct epoll_event event;
	uint64_t signature;
	bool edge_ready;
	bool disabled;
}epoll_snapshot;

struct epoll_timespec64{
	int64_t tv_sec;
	int64_t tv_nsec;
};

static spinlock epoll_lock=spinlock_initiator;
static epoll_instance*epoll_instances;
static const file_operations epoll_file_ops;

static epoll_instance*epoll_from_file(file*fo){
	if(!fo||fo->ops!=&epoll_file_ops)return NULL;
	return fo->private;
}

static epoll_watch*epoll_find_locked(
	epoll_instance*ep,file*target,int fd
){
	epoll_watch*watch;
	for(watch=ep?ep->watches:NULL;watch;watch=watch->next)
		if(watch->target==target&&watch->fd==fd)return watch;
	return NULL;
}

static bool epoll_reaches_locked(
	epoll_instance*from,epoll_instance*goal,unsigned depth
){
	epoll_watch*watch;
	if(from==goal)return true;
	if(!from||depth>=EPOLL_NEST_MAX)return false;
	for(watch=from->watches;watch;watch=watch->next){
		epoll_instance*next=epoll_from_file(watch->target);
		if(next&&epoll_reaches_locked(next,goal,depth+1))return true;
	}
	return false;
}

static bool epoll_depth_exceeded_locked(epoll_instance*ep,unsigned depth){
	epoll_watch*watch;
	if(depth>EPOLL_NEST_MAX)return true;
	for(watch=ep?ep->watches:NULL;watch;watch=watch->next){
		epoll_instance*next=epoll_from_file(watch->target);
		if(next&&epoll_depth_exceeded_locked(next,depth+1))return true;
	}
	return false;
}

static uint64_t epoll_source_signature(poll_table*table){
	uint64_t hash=1469598103934665603ULL;
	size_t i;
	for(i=0;i<table->count;i++){
		uint64_t pointer=(uint64_t)(uintptr_t)table->queues[i];
		uint64_t generation=table->generations?
			table->generations[i]:__atomic_load_n(
				&table->queues[i]->generation,__ATOMIC_ACQUIRE
			);
		hash^=pointer;
		hash*=1099511628211ULL;
		hash^=generation;
		hash*=1099511628211ULL;
	}
	return hash^(uint64_t)table->count;
}

static size_t epoll_snapshot_locked(
	epoll_instance*ep,epoll_snapshot*out,size_t capacity
){
	epoll_watch*watch;
	size_t count=0;
	for(watch=ep->watches;watch&&count<capacity;watch=watch->next){
		out[count]=(epoll_snapshot){
			.target=file_ref(watch->target),.fd=watch->fd,
			.event=watch->event,.signature=watch->signature,
			.edge_ready=watch->edge_ready,.disabled=watch->disabled,
		};
		count++;
	}
	return count;
}

static void epoll_snapshot_release(epoll_snapshot*out,size_t count){
	for(size_t i=0;i<count;i++)file_unref(out[i].target);
}

static int epoll_scan(
	epoll_instance*ep,poll_table*outer,struct epoll_event*events,
	int maxevents,bool consume
){
	epoll_snapshot*snapshot=NULL;
	void**source_owners=NULL;
	poll_owner_get_t*source_owner_get=NULL;
	poll_owner_put_t*source_owner_put=NULL;
	wait_queue**sources=NULL;
	uint64_t*source_generations=NULL;
	bool*sources_exclusive=NULL;
	size_t count=0,i;
	int ready=0;
	if(unlikely(!ep))return -EINVAL;
	if(unlikely(!(snapshot=zalloc(sizeof(*snapshot)*FD_MAX))||
	   !(sources=zalloc(sizeof(*sources)*EPOLL_SOURCE_MAX))||
	   !(source_owners=zalloc(sizeof(*source_owners)*EPOLL_SOURCE_MAX))||
	   !(source_owner_get=zalloc(
		   sizeof(*source_owner_get)*EPOLL_SOURCE_MAX
	   ))||
	   !(source_owner_put=zalloc(
		   sizeof(*source_owner_put)*EPOLL_SOURCE_MAX
	   ))||
	   !(source_generations=zalloc(
		   sizeof(*source_generations)*EPOLL_SOURCE_MAX
	   ))||
	   !(sources_exclusive=zalloc(sizeof(*sources_exclusive)*EPOLL_SOURCE_MAX)))){
		free(snapshot);
		free(sources);
		free(source_owners);
		free(source_owner_get);
		free(source_owner_put);
		free(source_generations);
		free(sources_exclusive);
		if(outer)outer->error=ENOMEM;
		return -ENOMEM;
	}
	spinlock_lock(&epoll_lock);
	if(!ep->closed)count=epoll_snapshot_locked(ep,snapshot,FD_MAX);
	spinlock_unlock(&epoll_lock);
	if(outer)poll_wait(ep->owner,&ep->control_wait,outer);
	for(i=0;i<count;i++){
		poll_table local={
			.queues=sources,.owners=source_owners,
			.owner_get=source_owner_get,.owner_put=source_owner_put,
			.generations=source_generations,.exclusive=sources_exclusive,
			.capacity=EPOLL_SOURCE_MAX,
		};
		uint32_t mask,reported;
		uint64_t signature;
		bool deliver;
		if(snapshot[i].disabled)continue;
		mask=file_poll(snapshot[i].target,&local);
		if(local.error){
			if(outer)outer->error=local.error;
			ready=-local.error;
			poll_table_release(&local);
			break;
		}
		if(outer)for(size_t j=0;j<local.count;j++){
			poll_wait_ref(
				local.queues[j],outer,local.owners[j],
				local.owner_get[j],local.owner_put[j],
				(snapshot[i].event.events&EPOLLEXCLUSIVE)!=0
			);
		}
		signature=epoll_source_signature(&local);
		reported=mask&(snapshot[i].event.events|EPOLL_ALWAYS);
		deliver=reported!=0;
		if(deliver&&(snapshot[i].event.events&EPOLLET))
			deliver=!snapshot[i].edge_ready||
				snapshot[i].signature!=signature;
		spinlock_lock(&epoll_lock);
		epoll_watch*watch=epoll_find_locked(
			ep,snapshot[i].target,snapshot[i].fd
		);
		if(watch&&watch->event.events==snapshot[i].event.events&&
		   watch->event.data.u64==snapshot[i].event.data.u64){
			if(!reported)watch->edge_ready=false;
			if(consume&&deliver){
				watch->signature=signature;
				watch->edge_ready=true;
				if(watch->event.events&EPOLLONESHOT)watch->disabled=true;
			}
		}
		spinlock_unlock(&epoll_lock);
		poll_table_release(&local);
		if(!deliver)continue;
		if(events&&ready<maxevents){
			events[ready]=snapshot[i].event;
			events[ready].events=reported;
		}
		ready++;
		if(events&&ready>=maxevents)break;
	}
	epoll_snapshot_release(snapshot,count);
	free(source_generations);
	free(source_owner_put);
	free(source_owner_get);
	free(source_owners);
	free(sources);
	free(sources_exclusive);
	free(snapshot);
	return ready;
}

static uint32_t epoll_file_poll(file*fo,poll_table*table){
	epoll_instance*ep=epoll_from_file(fo);
	int ready;
	if(unlikely(!ep))return POLLNVAL;
	spinlock_lock(&epoll_lock);
	if(ep->closed){spinlock_unlock(&epoll_lock);return POLLHUP;}
	spinlock_unlock(&epoll_lock);
	ready=epoll_scan(ep,table,NULL,0,false);
	return ready>0?POLLIN|POLLRDNORM:(ready<0?POLLERR:0);
}

static void epoll_free_watches(epoll_watch*watch){
	while(watch){
		epoll_watch*next=watch->next;
		file_unref(watch->target);
		free(watch);
		watch=next;
	}
}

static epoll_watch*epoll_detach_locked(epoll_instance*ep){
	epoll_instance**at;
	epoll_watch*watches;
	if(!ep||ep->closed)return NULL;
	for(at=&epoll_instances;*at&&*at!=ep;at=&(*at)->next);
	if(*at)*at=ep->next;
	ep->next=NULL;
	ep->closed=true;
	watches=ep->watches;
	ep->watches=NULL;
	return watches;
}

static int epoll_file_close(file*fo){
	epoll_instance*ep=fo?fo->private:NULL;
	epoll_watch*watches;
	if(!ep)return 0;
	spinlock_lock(&epoll_lock);
	watches=epoll_detach_locked(ep);
	spinlock_unlock(&epoll_lock);
	wait_queue_wake(&ep->control_wait);
	epoll_free_watches(watches);
	fo->private=NULL;
	free(ep);
	return 0;
}

static const file_operations epoll_file_ops={
	.close=epoll_file_close,
	.poll=epoll_file_poll,
};

/* Called when the last installed descriptor for f is closed. */
void epoll_release_file(file*f){
	epoll_watch*dead=NULL;
	epoll_instance*ep,*target_ep;
	epoll_watch*watches=NULL;
	if(unlikely(!f))return;
	spinlock_lock(&epoll_lock);
	for(ep=epoll_instances;ep;ep=ep->next){
		epoll_watch**at=&ep->watches;
		while(*at){
			epoll_watch*watch=*at;
			if(watch->target!=f){at=&watch->next;continue;}
			*at=watch->next;
			watch->next=dead;
			dead=watch;
		}
	}
	for(ep=epoll_instances;ep;ep=ep->next)
		wait_queue_wake(&ep->control_wait);
	target_ep=epoll_from_file(f);
	if(target_ep){
		watches=epoll_detach_locked(target_ep);
		wait_queue_wake(&target_ep->control_wait);
	}
	spinlock_unlock(&epoll_lock);
	epoll_free_watches(dead);
	epoll_free_watches(watches);
}

static int epoll_create_file(int flags,file**out){
	epoll_instance*ep;
	file*fo;
	if(unlikely(!out||flags&~O_CLOEXEC))return EINVAL;
	*out=NULL;
	if(unlikely(!(ep=zalloc(sizeof(*ep)))||!(fo=file_new()))){
		free(ep);
		return ENOMEM;
	}
	ep->owner=fo;
	ep->control_wait=wait_queue_initiator("epoll-control");
	fo->ops=&epoll_file_ops;
	fo->private=ep;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR|S_IWUSR;
	strlcpy(fo->name,"anon_inode:[eventpoll]",sizeof(fo->name));
	spinlock_lock(&epoll_lock);
	ep->next=epoll_instances;
	epoll_instances=ep;
	spinlock_unlock(&epoll_lock);
	*out=fo;
	return 0;
}

static intn_t sys_epoll_create1(
	uintn_t flags,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	int fd,r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if((r=epoll_create_file((int)flags,&fo))!=0)return -r;
	fd=fd_install(fo,0,has_bit(flags,O_CLOEXEC)?FD_CLOEXEC:0);
	if(fd<0)file_unref(fo);
	return fd;
}

static intn_t sys_epoll_create_compat(
	uintn_t size,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	if((intn_t)size<=0)return -EINVAL;
	return sys_epoll_create1(0,a1,a2,a3,a4,a5);
}

static intn_t sys_epoll_ctl(
	uintn_t epfd_value,uintn_t op_value,uintn_t fd_value,uintn_t event_ptr,
	uintn_t a4,uintn_t a5
){
	file*epfile=NULL,*target=NULL;
	epoll_instance*ep;
	epoll_watch*watch=NULL,**at;
	epoll_watch*candidate=NULL;
	struct epoll_event event;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	int epfd=(int)(intn_t)epfd_value,fd=(int)(intn_t)fd_value;
	int op=(int)(intn_t)op_value,r=0;
	(void)a4;(void)a5;
	if(unlikely(!(epfile=fd_get(epfd))))return -EBADF;
	if(unlikely(!(ep=epoll_from_file(epfile)))){r=EINVAL;goto done;}
	if(unlikely(!(target=fd_get(fd)))){r=EBADF;goto done;}
	if(unlikely(target==epfile)){r=EINVAL;goto done;}
	if(op==EPOLL_CTL_ADD||op==EPOLL_CTL_MOD){
		if(unlikely(!event_ptr||!mm||mm_copy_from_user(
			mm,&event,event_ptr,sizeof(event)
		)!=0)){r=EFAULT;goto done;}
		if((event.events&EPOLLEXCLUSIVE)&&
		   (op!=EPOLL_CTL_ADD||epoll_from_file(target)||
		    (event.events&~EPOLL_EXCLUSIVE_ALLOWED))){r=EINVAL;goto done;}
	}else if(op!=EPOLL_CTL_DEL){r=EINVAL;goto done;}
	if(op==EPOLL_CTL_ADD){
		if(unlikely(!(candidate=zalloc(sizeof(*candidate))))){r=ENOMEM;goto done;}
		candidate->target=file_ref(target);
		candidate->fd=fd;
		candidate->event=event;
	}
	spinlock_lock(&epoll_lock);
	if(ep->closed){r=EBADF;goto unlock;}
	watch=epoll_find_locked(ep,target,fd);
	switch(op){
		case EPOLL_CTL_ADD:
			if(watch){r=EEXIST;break;}
			if((epoll_instance*)epoll_from_file(target)&&
			   (epoll_reaches_locked(epoll_from_file(target),ep,0)||
			    epoll_depth_exceeded_locked(epoll_from_file(target),1))){
				r=ELOOP;
				break;
			}
			watch=candidate;
			candidate=NULL;
			watch->next=ep->watches;
			ep->watches=watch;
			break;
		case EPOLL_CTL_MOD:
			if(!watch){r=ENOENT;break;}
			if(event.events&EPOLLEXCLUSIVE){r=EINVAL;break;}
			watch->event=event;
			watch->disabled=false;
			watch->edge_ready=false;
			watch->signature=0;
			break;
		case EPOLL_CTL_DEL:
			if(!watch){r=ENOENT;break;}
			for(at=&ep->watches;*at&&*at!=watch;at=&(*at)->next);
			if(*at)*at=watch->next;
			break;
	}
	unlock:
	spinlock_unlock(&epoll_lock);
	if(!r)wait_queue_wake(&ep->control_wait);
	if(!r&&op==EPOLL_CTL_DEL){
		file_unref(watch->target);
		free(watch);
	}
	done:
	if(candidate){file_unref(candidate->target);free(candidate);}
	if(target)file_unref(target);
	file_unref(epfile);
	return r?-r:0;
}

static int epoll_install_mask(
	mm_struct*mm,uintn_t address,uintn_t size,uint64_t*saved,bool*changed
){
	task*t=task_current();
	signal_state*signals=t?t->signals:NULL;
	uint64_t mask;
	*changed=false;
	if(!address)return 0;
	if(unlikely(size!=sizeof(mask)))return EINVAL;
	if(unlikely(!mm||!signals||
	   mm_copy_from_user(mm,&mask,address,sizeof(mask))!=0))return EFAULT;
	mask&=~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	spinlock_lock(&signals->lock);
	*saved=signals->blocked;
	signals->blocked=mask;
	spinlock_unlock(&signals->lock);
	*changed=true;
	return 0;
}

static void epoll_restore_mask(uint64_t saved,bool changed){
	task*t=task_current();
	signal_state*signals=t?t->signals:NULL;
	if(!changed||!signals)return;
	spinlock_lock(&signals->lock);
	signals->blocked=saved;
	spinlock_unlock(&signals->lock);
}

static int epoll_wait_run(
	epoll_instance*ep,struct epoll_event*events,int maxevents,
	bool finite,uint64_t milliseconds
){
	void**owners=NULL,**verify_owners=NULL;
	poll_owner_get_t*owner_get=NULL,*verify_owner_get=NULL;
	poll_owner_put_t*owner_put=NULL,*verify_owner_put=NULL;
	wait_queue**queues=NULL,**verify_queues=NULL;
	uint64_t*generations=NULL,*verify_generations=NULL;
	bool*exclusive=NULL,*verify_exclusive=NULL;
	wait_queue_entry*entries=NULL;
	poll_table table,verify;
	uint64_t deadline=0;
	bool interrupted=false;
	int ready=0,r=0;
	if(unlikely(!(queues=zalloc(sizeof(*queues)*EPOLL_SOURCE_MAX))||
	   !(verify_queues=zalloc(sizeof(*verify_queues)*EPOLL_SOURCE_MAX))||
	   !(owners=zalloc(sizeof(*owners)*EPOLL_SOURCE_MAX))||
	   !(verify_owners=zalloc(sizeof(*verify_owners)*EPOLL_SOURCE_MAX))||
	   !(owner_get=zalloc(sizeof(*owner_get)*EPOLL_SOURCE_MAX))||
	   !(verify_owner_get=zalloc(
		   sizeof(*verify_owner_get)*EPOLL_SOURCE_MAX
	   ))||
	   !(owner_put=zalloc(sizeof(*owner_put)*EPOLL_SOURCE_MAX))||
	   !(verify_owner_put=zalloc(
		   sizeof(*verify_owner_put)*EPOLL_SOURCE_MAX
	   ))||
	   !(generations=zalloc(sizeof(*generations)*EPOLL_SOURCE_MAX))||
	   !(verify_generations=zalloc(
		   sizeof(*verify_generations)*EPOLL_SOURCE_MAX
	   ))||
	   !(entries=zalloc(sizeof(*entries)*EPOLL_SOURCE_MAX))||
	   !(exclusive=zalloc(sizeof(*exclusive)*EPOLL_SOURCE_MAX))||
	   !(verify_exclusive=zalloc(
		   sizeof(*verify_exclusive)*EPOLL_SOURCE_MAX
	   )))){
		r=-ENOMEM;
		goto done;
	}
	if(finite){
		uint64_t now=timer_read_milliseconds();
		deadline=milliseconds>UINT64_MAX-now?UINT64_MAX:now+milliseconds;
	}
	for(;;){
		uint64_t now,remaining=0;
		table=(poll_table){
			.queues=queues,.owners=owners,.owner_get=owner_get,
			.owner_put=owner_put,.generations=generations,
			.exclusive=exclusive,.capacity=EPOLL_SOURCE_MAX,
		};
		ready=epoll_scan(ep,&table,events,maxevents,true);
		if(ready||table.error){
			if(ready<0)r=ready;
			else if(table.error)r=-table.error;
			poll_table_release(&table);
			break;
		}
		now=timer_read_milliseconds();
		if(finite){
			if(now>=deadline){poll_table_release(&table);break;}
			remaining=deadline-now;
		}
		if(interrupted){r=-EINTR;poll_table_release(&table);break;}
		r=wait_queue_prepare_many_exclusive(
			entries,queues,exclusive,table.count,remaining,finite
		);
		if(r){r=-r;poll_table_release(&table);break;}
		verify=(poll_table){
			.queues=verify_queues,.owners=verify_owners,
			.owner_get=verify_owner_get,.owner_put=verify_owner_put,
			.generations=verify_generations,.exclusive=verify_exclusive,
			.capacity=EPOLL_SOURCE_MAX,
		};
		ready=epoll_scan(ep,&verify,events,maxevents,true);
		now=timer_read_milliseconds();
		if(ready||verify.error||poll_table_sources_changed(&table)||
		   !poll_table_same_sources(&table,&verify)||
		   (finite&&now>=deadline)){
			wait_queue_cancel_prepared();
			if(ready<0)r=ready;
			else if(verify.error)r=-verify.error;
			poll_table_release(&verify);
			poll_table_release(&table);
			if(ready||r||(finite&&now>=deadline))break;
			continue;
		}
		poll_table_release(&verify);
		interrupted=wait_queue_sleep_prepared()==EINTR;
		poll_table_release(&table);
	}
	done:
	free(entries);
	free(verify_exclusive);
	free(queues);
	free(verify_queues);
	free(owners);
	free(verify_owners);
	free(owner_get);
	free(verify_owner_get);
	free(owner_put);
	free(verify_owner_put);
	free(generations);
	free(verify_generations);
	free(exclusive);
	return r?r:ready;
}

static intn_t do_epoll_wait(
	uintn_t epfd_value,uintn_t events_ptr,uintn_t maxevents_value,
	bool finite,uint64_t milliseconds,uintn_t mask,uintn_t mask_size
){
	file*epfile;
	epoll_instance*ep;
	struct epoll_event*events;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	uint64_t saved=0;
	bool changed=false;
	int epfd=(int)(intn_t)epfd_value,maxevents=(int)(intn_t)maxevents_value;
	int r;
	if(unlikely(maxevents<=0||maxevents>INT_MAX/(int)sizeof(*events)))return -EINVAL;
	if(unlikely(!events_ptr||!mm))return -EFAULT;
	if(unlikely(!(epfile=fd_get(epfd))))return -EBADF;
	if(unlikely(!(ep=epoll_from_file(epfile)))){file_unref(epfile);return -EINVAL;}
	if(unlikely(!(events=malloc((size_t)maxevents*sizeof(*events))))){
		file_unref(epfile);
		return -ENOMEM;
	}
	if((r=epoll_install_mask(mm,mask,mask_size,&saved,&changed))!=0){r=-r;goto done;}
	r=epoll_wait_run(ep,events,maxevents,finite,milliseconds);
	epoll_restore_mask(saved,changed);
	if(r>0&&mm_copy_to_user(
		mm,events_ptr,events,(size_t)r*sizeof(*events)
	)!=0)r=-EFAULT;
	done:
	free(events);
	file_unref(epfile);
	return r;
}

static intn_t sys_epoll_pwait(
	uintn_t epfd,uintn_t events,uintn_t maxevents,uintn_t timeout_value,
	uintn_t mask,uintn_t mask_size
){
	int timeout=(int)(intn_t)timeout_value;
	return do_epoll_wait(
		epfd,events,maxevents,timeout>=0,
		timeout>=0?(uint64_t)timeout:0,mask,mask_size
	);
}

static intn_t sys_epoll_wait_compat(
	uintn_t epfd,uintn_t events,uintn_t maxevents,uintn_t timeout,
	uintn_t a4,uintn_t a5
){
	(void)a4;(void)a5;
	return sys_epoll_pwait(epfd,events,maxevents,timeout,0,0);
}

static intn_t sys_epoll_pwait2(
	uintn_t epfd,uintn_t events,uintn_t maxevents,uintn_t timeout_ptr,
	uintn_t mask,uintn_t mask_size
){
	struct epoll_timespec64 timeout;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	uint64_t milliseconds=0,seconds;
	bool finite=timeout_ptr!=0;
	if(finite){
		if(unlikely(!mm||mm_copy_from_user(
			mm,&timeout,timeout_ptr,sizeof(timeout)
		)!=0))return -EFAULT;
		if(unlikely(timeout.tv_sec<0||timeout.tv_nsec<0||
		   timeout.tv_nsec>=1000000000LL))return -EINVAL;
		seconds=(uint64_t)timeout.tv_sec;
		if(unlikely(seconds>UINT64_MAX/1000))return -EINVAL;
		milliseconds=seconds*1000+
			(uint64_t)(timeout.tv_nsec+999999)/1000000;
	}
	return do_epoll_wait(
		epfd,events,maxevents,finite,milliseconds,mask,mask_size
	);
}

REGISTER_SYSCALL(
	epoll_create1,SYS_epoll_create1,"epoll_create1",sys_epoll_create1
);
REGISTER_SYSCALL(epoll_ctl,SYS_epoll_ctl,"epoll_ctl",sys_epoll_ctl);
REGISTER_SYSCALL(
	epoll_pwait,SYS_epoll_pwait,"epoll_pwait",sys_epoll_pwait
);
REGISTER_SYSCALL(
	epoll_pwait2,SYS_epoll_pwait2,"epoll_pwait2",sys_epoll_pwait2
);
REGISTER_SYSCALL(
	epoll_create_compat,SYS_epoll_create_compat,
	"epoll_create",sys_epoll_create_compat
);
REGISTER_SYSCALL(
	epoll_wait_compat,SYS_epoll_wait_compat,
	"epoll_wait",sys_epoll_wait_compat
);
