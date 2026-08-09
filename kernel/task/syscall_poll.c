/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux poll and ppoll ABI on top of multi-queue waits.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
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

#define POLL_QUEUES_MAX (FD_MAX*8U)
#define POLL_ALWAYS (POLLERR|POLLHUP|POLLNVAL)

typedef struct poll_timeout{
	bool finite;
	uint64_t milliseconds;
}poll_timeout;

struct poll_timespec64{
	int64_t tv_sec;
	int64_t tv_nsec;
};

struct poll_timespec32{
	int32_t tv_sec;
	int32_t tv_nsec;
};

static void*poll_file_get(void*owner){return file_ref(owner);}
static void poll_file_put(void*owner){file_unref(owner);}

void poll_wait_ref(
	wait_queue*queue,poll_table*table,void*owner,
	poll_owner_get_t get,poll_owner_put_t put,bool exclusive
){
	size_t i,index;
	void*held=NULL;
	if(!queue||!table||table->error)return;
	for(i=0;i<table->count;i++)if(table->queues[i]==queue){
		if(table->exclusive&&!exclusive)table->exclusive[i]=false;
		if(table->owners&&!table->owners[i]&&owner){
			held=get?get(owner):owner;
			if(unlikely(!held)){table->error=ENOMEM;return;}
			table->owners[i]=held;
			if(table->owner_get)table->owner_get[i]=get;
			if(table->owner_put)table->owner_put[i]=put;
		}
		return;
	}
	if(unlikely(table->count>=table->capacity)){
		table->error=ENOSPC;
		return;
	}
	if(owner){
		held=get?get(owner):owner;
		if(unlikely(!held)){table->error=ENOMEM;return;}
	}
	index=table->count++;
	table->queues[index]=queue;
	if(table->owners)table->owners[index]=held;
	else if(held&&put)put(held);
	if(table->owner_get)table->owner_get[index]=get;
	if(table->owner_put)table->owner_put[index]=put;
	if(table->generations)table->generations[index]=__atomic_load_n(
		&queue->generation,__ATOMIC_ACQUIRE
	);
	if(table->exclusive)table->exclusive[index]=exclusive;
}

void poll_wait(file*fo,wait_queue*queue,poll_table*table){
	poll_wait_ref(
		queue,table,fo,poll_file_get,poll_file_put,false
	);
}

void poll_wait_exclusive(file*fo,wait_queue*queue,poll_table*table){
	poll_wait_ref(
		queue,table,fo,poll_file_get,poll_file_put,true
	);
}

void poll_table_release(poll_table*table){
	size_t i;
	if(unlikely(!table))return;
	if(table->owners)for(i=0;i<table->count;i++){
		if(table->owners[i]&&table->owner_put&&table->owner_put[i])
			table->owner_put[i](table->owners[i]);
		table->owners[i]=NULL;
		if(table->owner_get)table->owner_get[i]=NULL;
		if(table->owner_put)table->owner_put[i]=NULL;
	}
	table->count=0;
}

bool poll_table_sources_changed(const poll_table*table){
	size_t i;
	if(unlikely(!table||!table->generations))return false;
	for(i=0;i<table->count;i++)if(__atomic_load_n(
		&table->queues[i]->generation,__ATOMIC_ACQUIRE
	)!=table->generations[i])return true;
	return false;
}

bool poll_table_same_sources(
	const poll_table*first,const poll_table*second
){
	size_t i,j;
	if(unlikely(!first||!second||first->count!=second->count))return false;
	for(i=0;i<first->count;i++){
		for(j=0;j<second->count;j++){
			if(first->queues[i]!=second->queues[j])continue;
			if(first->exclusive&&second->exclusive&&
			   first->exclusive[i]!=second->exclusive[j])continue;
			break;
		}
		if(j==second->count)return false;
	}
	return true;
}

static int poll_timeout64(const struct poll_timespec64*ts,poll_timeout*out){
	uint64_t sec,ms;
	if(unlikely(!ts||!out||ts->tv_sec<0||ts->tv_nsec<0||
	   ts->tv_nsec>=1000000000LL))return EINVAL;
	sec=(uint64_t)ts->tv_sec;
	if(unlikely(sec>UINT64_MAX/1000))return EINVAL;
	ms=sec*1000+(uint64_t)(ts->tv_nsec+999999)/1000000;
	out->finite=true;
	out->milliseconds=ms;
	return 0;
}

static int poll_collect_files(
	struct pollfd*fds,nfds_t nfds,file**files
){
	nfds_t i;
	for(i=0;i<nfds;i++){
		files[i]=NULL;
		if(fds[i].fd<0)continue;
		files[i]=fd_get(fds[i].fd);
		if(!files[i])errno=0;
	}
	return 0;
}

static void poll_release_files(file**files,nfds_t nfds){
	nfds_t i;
	for(i=0;i<nfds;i++)if(files[i])file_unref(files[i]);
}

static int poll_scan(
	struct pollfd*fds,file**files,nfds_t nfds,poll_table*table
){
	nfds_t i;
	int ready=0;
	for(i=0;i<nfds;i++){
		uint32_t mask,requested;
		fds[i].revents=0;
		if(fds[i].fd<0)continue;
		if(!files[i]){
			fds[i].revents=POLLNVAL;
			ready++;
			continue;
		}
		mask=file_poll(files[i],table);
		requested=(uint16_t)fds[i].events|POLL_ALWAYS;
		fds[i].revents=(short)(mask&requested);
		if(fds[i].revents)ready++;
	}
	return ready;
}

static int poll_install_mask(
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

static void poll_restore_mask(uint64_t saved,bool changed){
	task*t=task_current();
	signal_state*signals=t?t->signals:NULL;
	if(!changed||!signals)return;
	spinlock_lock(&signals->lock);
	signals->blocked=saved;
	spinlock_unlock(&signals->lock);
}

static int poll_run(
	struct pollfd*fds,nfds_t nfds,const poll_timeout*timeout
){
	file**files=NULL;
	void**owners=NULL,**verify_owners=NULL;
	poll_owner_get_t*owner_get=NULL,*verify_owner_get=NULL;
	poll_owner_put_t*owner_put=NULL,*verify_owner_put=NULL;
	wait_queue**queues=NULL,**verify_queues=NULL;
	uint64_t*generations=NULL,*verify_generations=NULL;
	wait_queue_entry*entries=NULL;
	poll_table table,verify;
	uint64_t deadline=0;
	bool interrupted=false;
	int ready=0,r=0;
	if(unlikely(nfds>FD_MAX))return -EINVAL;
	if(nfds&&unlikely(!(files=zalloc(sizeof(*files)*nfds))))return -ENOMEM;
	if(unlikely(!(queues=zalloc(sizeof(*queues)*POLL_QUEUES_MAX))||
	   !(verify_queues=zalloc(sizeof(*verify_queues)*POLL_QUEUES_MAX))||
	   !(owners=zalloc(sizeof(*owners)*POLL_QUEUES_MAX))||
	   !(verify_owners=zalloc(sizeof(*verify_owners)*POLL_QUEUES_MAX))||
	   !(owner_get=zalloc(sizeof(*owner_get)*POLL_QUEUES_MAX))||
	   !(verify_owner_get=zalloc(
		   sizeof(*verify_owner_get)*POLL_QUEUES_MAX
	   ))||
	   !(owner_put=zalloc(sizeof(*owner_put)*POLL_QUEUES_MAX))||
	   !(verify_owner_put=zalloc(
		   sizeof(*verify_owner_put)*POLL_QUEUES_MAX
	   ))||
	   !(generations=zalloc(sizeof(*generations)*POLL_QUEUES_MAX))||
	   !(verify_generations=zalloc(
		   sizeof(*verify_generations)*POLL_QUEUES_MAX
	   ))||
	   !(entries=zalloc(sizeof(*entries)*POLL_QUEUES_MAX)))){
		r=-ENOMEM;
		goto done;
	}
	poll_collect_files(fds,nfds,files);
	if(timeout->finite){
		uint64_t now=timer_read_milliseconds();
		deadline=timeout->milliseconds>UINT64_MAX-now?
			UINT64_MAX:now+timeout->milliseconds;
	}
	for(;;){
		uint64_t remaining=0,now;
		table=(poll_table){
			.queues=queues,.owners=owners,.owner_get=owner_get,
			.owner_put=owner_put,.generations=generations,
			.capacity=POLL_QUEUES_MAX,
		};
		ready=poll_scan(fds,files,nfds,&table);
		if(ready||table.error){
			if(table.error)r=-table.error;
			poll_table_release(&table);
			break;
		}
		now=timer_read_milliseconds();
		if(timeout->finite){
			if(now>=deadline){poll_table_release(&table);break;}
			remaining=deadline-now;
		}
		if(interrupted){r=-EINTR;poll_table_release(&table);break;}
		r=wait_queue_prepare_many(
			entries,queues,table.count,remaining,timeout->finite
		);
		if(r){r=-r;poll_table_release(&table);break;}
		verify=(poll_table){
			.queues=verify_queues,.owners=verify_owners,
			.owner_get=verify_owner_get,.owner_put=verify_owner_put,
			.generations=verify_generations,.capacity=POLL_QUEUES_MAX,
		};
		ready=poll_scan(fds,files,nfds,&verify);
		now=timer_read_milliseconds();
		if(ready||verify.error||poll_table_sources_changed(&table)||
		   !poll_table_same_sources(&table,&verify)||
		   (timeout->finite&&now>=deadline)){
			wait_queue_cancel_prepared();
			if(verify.error)r=-verify.error;
			poll_table_release(&verify);
			poll_table_release(&table);
			if(ready||r||(timeout->finite&&now>=deadline))break;
			continue;
		}
		poll_table_release(&verify);
		interrupted=wait_queue_sleep_prepared()==EINTR;
		poll_table_release(&table);
	}
	done:
	if(files)poll_release_files(files,nfds);
	free(entries);
	free(verify_generations);
	free(generations);
	free(verify_owners);
	free(owners);
	free(verify_owner_put);
	free(owner_put);
	free(verify_owner_get);
	free(owner_get);
	free(verify_queues);
	free(queues);
	free(files);
	return r?r:ready;
}

static intn_t do_ppoll(
	uintn_t user_fds,uintn_t nfds_value,const poll_timeout*timeout,
	uintn_t mask,uintn_t mask_size
){
	struct pollfd*fds=NULL;
	mm_struct*mm;
	task*t=task_current();
	nfds_t nfds=(nfds_t)nfds_value;
	uint64_t saved=0;
	bool changed=false;
	int r;
	if(unlikely((uintn_t)nfds!=nfds_value||nfds>FD_MAX))return -EINVAL;
	if(unlikely(!t||!(mm=t->mm)))return -EFAULT;
	if(nfds){
		if(unlikely(!user_fds||nfds>SIZE_MAX/sizeof(*fds)))return -EFAULT;
		if(unlikely(!(fds=malloc(nfds*sizeof(*fds)))))return -ENOMEM;
		if(mm_copy_from_user(mm,fds,user_fds,nfds*sizeof(*fds))!=0){
			free(fds);
			return -EFAULT;
		}
	}
	if((r=poll_install_mask(mm,mask,mask_size,&saved,&changed))!=0){
		r=-r;
		goto done;
	}
	r=poll_run(fds,nfds,timeout);
	poll_restore_mask(saved,changed);
	if(r>=0&&nfds&&mm_copy_to_user(
		mm,user_fds,fds,nfds*sizeof(*fds)
	)!=0)r=-EFAULT;
	done:
	free(fds);
	return r;
}

static intn_t sys_ppoll(
	uintn_t fds,uintn_t nfds,uintn_t timeout_ptr,
	uintn_t mask,uintn_t mask_size,uintn_t unused
){
	struct poll_timespec64 ts;
	poll_timeout timeout={.finite=false};
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	int r;
	(void)unused;
	if(timeout_ptr){
		if(unlikely(!mm||mm_copy_from_user(mm,&ts,timeout_ptr,sizeof(ts))!=0))
			return -EFAULT;
		if((r=poll_timeout64(&ts,&timeout))!=0)return -r;
	}
	r=(int)do_ppoll(fds,nfds,&timeout,mask,mask_size);
	return r;
}

static intn_t sys_ppoll_time32(
	uintn_t fds,uintn_t nfds,uintn_t timeout_ptr,
	uintn_t mask,uintn_t mask_size,uintn_t unused
){
	struct poll_timespec32 old;
	struct poll_timespec64 ts;
	poll_timeout timeout={.finite=false};
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	int r;
	(void)unused;
	if(timeout_ptr){
		if(unlikely(!mm||mm_copy_from_user(mm,&old,timeout_ptr,sizeof(old))!=0))
			return -EFAULT;
		ts=(struct poll_timespec64){.tv_sec=old.tv_sec,.tv_nsec=old.tv_nsec};
		if((r=poll_timeout64(&ts,&timeout))!=0)return -r;
	}
	return do_ppoll(fds,nfds,&timeout,mask,mask_size);
}

static intn_t sys_poll_compat(
	uintn_t fds,uintn_t nfds,uintn_t timeout_value,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	int timeout_ms=(int)(intn_t)timeout_value;
	poll_timeout timeout={
		.finite=timeout_ms>=0,
		.milliseconds=timeout_ms>=0?(uint64_t)timeout_ms:0,
	};
	(void)a3;(void)a4;(void)a5;
	return do_ppoll(fds,nfds,&timeout,0,0);
}

REGISTER_SYSCALL(ppoll,SYS_ppoll,"ppoll",sys_ppoll);
REGISTER_SYSCALL(ppoll_time64,SYS_ppoll_time64,"ppoll_time64",sys_ppoll);
REGISTER_SYSCALL(
	ppoll_time32_compat,SYS_ppoll_time32_compat,
	"ppoll_time32",sys_ppoll_time32
);
REGISTER_SYSCALL(poll_compat,SYS_poll_compat,"poll",sys_poll_compat);
