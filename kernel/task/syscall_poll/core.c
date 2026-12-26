/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux poll and ppoll ABI on top of multi-queue waits.
 */

#include"poll-private.h"

#define POLL_QUEUES_INITIAL 32U
#define POLL_ALWAYS (POLLERR|POLLHUP|POLLNVAL)
#define POLL_KEY_DEFAULT UINT32_MAX

static void*poll_file_get(void*owner){
	return file_ref(owner);
}
static void poll_file_put(void*owner){
	file_unref(owner);
}

static int poll_resize_array(void**array,size_t old,size_t count,size_t size){
	void*grown;
	if(unlikely(!array||!size||count>SIZE_MAX/size))return ENOMEM;
	if(unlikely(!(grown=kvrealloc(*array,old*size,count*size))))return ENOMEM;
	*array=grown;
	return 0;
}

static int poll_table_grow(poll_table*table){
	size_t oldcap,newcap;
	if(unlikely(!table))return EINVAL;
	if(unlikely(!table->growable))return ENOSPC;
	oldcap=table->capacity;
	newcap=oldcap?oldcap*2:8;
	if(unlikely(newcap<oldcap||newcap>SIZE_MAX/sizeof(*table->queues)))
		return ENOMEM;
	if(poll_resize_array((void**)&table->queues,oldcap,newcap,sizeof(*table->queues)))
		return ENOMEM;
	if(table->owners&&poll_resize_array(
		(void**)&table->owners,oldcap,newcap,sizeof(*table->owners)))return ENOMEM;
	if(table->owner_get&&poll_resize_array(
		(void**)&table->owner_get,oldcap,newcap,sizeof(*table->owner_get)))return ENOMEM;
	if(table->owner_put&&poll_resize_array(
		(void**)&table->owner_put,oldcap,newcap,sizeof(*table->owner_put)))return ENOMEM;
	if(table->generations&&poll_resize_array(
		(void**)&table->generations,oldcap,newcap,sizeof(*table->generations)))return ENOMEM;
	if(table->keys&&poll_resize_array(
		(void**)&table->keys,oldcap,newcap,sizeof(*table->keys)))return ENOMEM;
	if(table->exclusive&&poll_resize_array(
		(void**)&table->exclusive,oldcap,newcap,sizeof(*table->exclusive)))return ENOMEM;
	if(table->owners)memzero(table->owners+oldcap,(newcap-oldcap)*sizeof(*table->owners));
	if(table->owner_get)memzero(table->owner_get+oldcap,(newcap-oldcap)*sizeof(*table->owner_get));
	if(table->owner_put)memzero(table->owner_put+oldcap,(newcap-oldcap)*sizeof(*table->owner_put));
	if(table->generations)memzero(table->generations+oldcap,(newcap-oldcap)*sizeof(*table->generations));
	if(table->keys)memzero(table->keys+oldcap,(newcap-oldcap)*sizeof(*table->keys));
	if(table->exclusive)memzero(table->exclusive+oldcap,(newcap-oldcap)*sizeof(*table->exclusive));
	table->capacity=newcap;
	return 0;
}

void poll_wait_ref_key(
	wait_queue*queue,poll_table*table,void*owner,
	poll_owner_get_t get,poll_owner_put_t put,bool exclusive,uint32_t key
){
	size_t i,index;
	void*held=NULL;
	if(!queue||!table||table->error)return;
	for(i=0;i<table->count;i++)if(table->queues[i]==queue){
		if(table->exclusive&&!exclusive)table->exclusive[i]=false;
		if(table->keys)table->keys[i]|=key;
		if(table->owners&&!table->owners[i]&&owner){
			held=get?get(owner):owner;
			if(unlikely(!held)){
				table->error=ENOMEM;
				return;
			}
			table->owners[i]=held;
			if(table->owner_get)table->owner_get[i]=get;
			if(table->owner_put)table->owner_put[i]=put;
		}
		return;
	}
	if(unlikely(table->count>=table->capacity)){
		int r=poll_table_grow(table);
		if(unlikely(r)){
			table->error=r;
			return;
		}
	}
	if(owner){
		held=get?get(owner):owner;
		if(unlikely(!held)){
			table->error=ENOMEM;
			return;
		}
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
	if(table->keys)table->keys[index]=key;
	if(table->exclusive)table->exclusive[index]=exclusive;
}

void poll_wait_ref(
	wait_queue*queue,poll_table*table,void*owner,
	poll_owner_get_t get,poll_owner_put_t put,bool exclusive
){
	poll_wait_ref_key(queue,table,owner,get,put,exclusive,POLL_KEY_DEFAULT);
}

void poll_wait(file*fo,wait_queue*queue,poll_table*table){
	poll_wait_key(fo,queue,table,POLL_KEY_DEFAULT);
}

void poll_wait_exclusive(file*fo,wait_queue*queue,poll_table*table){
	poll_wait_exclusive_key(fo,queue,table,POLL_KEY_DEFAULT);
}

void poll_wait_key(file*fo,wait_queue*queue,poll_table*table,uint32_t key){
	poll_wait_ref_key(queue,table,fo,poll_file_get,poll_file_put,false,key);
}

void poll_wait_exclusive_key(
	file*fo,wait_queue*queue,poll_table*table,uint32_t key
){
	poll_wait_ref_key(queue,table,fo,poll_file_get,poll_file_put,true,key);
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
			if(first->exclusive&&second->exclusive&&first->exclusive[i]!=second->exclusive[j])continue;
			if(first->keys&&second->keys&&first->keys[i]!=second->keys[j])continue;
			break;
		}
		if(j==second->count)return false;
	}
	return true;
}

int poll_timeout64(const struct poll_timespec64*ts,poll_timeout*out){
	uint64_t sec,fraction,ms;
	if(unlikely(!ts||!out||ts->tv_sec<0||ts->tv_nsec<0||ts->tv_nsec>=1000000000LL))return EINVAL;
	sec=(uint64_t)ts->tv_sec;
	fraction=(uint64_t)(ts->tv_nsec+999999)/1000000;
	ms=sec>(UINT64_MAX-fraction)/1000?
		UINT64_MAX:sec*1000+fraction;
	out->finite=true;
	out->milliseconds=ms;
	out->seconds=sec;
	out->nanoseconds=(uint64_t)ts->tv_nsec;
	return 0;
}

struct poll_timespec64 poll_now_timespec(void){
	timespec now;
	uint64_t milliseconds;
	if(timer_read_timespec(&now)&&now.tv_sec>=0&&now.tv_nsec>=0&&now.tv_nsec<1000000000LL)
		return (struct poll_timespec64){
			.tv_sec=(int64_t)now.tv_sec,
			.tv_nsec=now.tv_nsec,
		};
	milliseconds=timer_read_milliseconds();
	return (struct poll_timespec64){
		.tv_sec=(int64_t)(milliseconds/1000),
		.tv_nsec=(int64_t)(milliseconds%1000)*1000000,
	};
}

struct poll_timespec64 poll_remaining_timespec(
	const poll_timeout*timeout,struct poll_timespec64 started
){
	struct poll_timespec64 now=poll_now_timespec(),remaining={0};
	uint64_t elapsed_seconds,elapsed_nanoseconds;
	if(unlikely(!timeout||!timeout->finite))return remaining;
	if(now.tv_sec<started.tv_sec||(now.tv_sec==started.tv_sec&&now.tv_nsec<started.tv_nsec))
		return (struct poll_timespec64){
			.tv_sec=(int64_t)timeout->seconds,
			.tv_nsec=(int64_t)timeout->nanoseconds,
		};
	elapsed_seconds=(uint64_t)(now.tv_sec-started.tv_sec);
	if(now.tv_nsec<started.tv_nsec){
		if(elapsed_seconds)elapsed_seconds--;
		elapsed_nanoseconds=(uint64_t)(
			1000000000LL+now.tv_nsec-started.tv_nsec
		);
	}else elapsed_nanoseconds=(uint64_t)(now.tv_nsec-started.tv_nsec);
	if(elapsed_seconds>timeout->seconds||(elapsed_seconds==timeout->seconds&&elapsed_nanoseconds>=timeout->nanoseconds))return remaining;
	remaining.tv_sec=(int64_t)(timeout->seconds-elapsed_seconds);
	if(timeout->nanoseconds<elapsed_nanoseconds){
		remaining.tv_sec--;
		remaining.tv_nsec=(int64_t)(
			1000000000ULL+timeout->nanoseconds-elapsed_nanoseconds
		);
	}else remaining.tv_nsec=(int64_t)(
		timeout->nanoseconds-elapsed_nanoseconds
	);
	return remaining;
}

int poll_timeout_import(
	mm_struct*mm,uintn_t user,bool time32,poll_timeout*timeout,
	struct poll_timespec64*started
){
	struct poll_timespec64 ts;
	struct poll_timespec32 old;
	int r;
	if(!user){
		timeout->finite=false;
		return 0;
	}
	if(time32){
		if(mm_copy_from_user(mm,&old,user,sizeof(old))!=0)RET(EFAULT);
		ts=(struct poll_timespec64){.tv_sec=old.tv_sec,.tv_nsec=old.tv_nsec};
	}else if(mm_copy_from_user(mm,&ts,user,sizeof(ts))!=0)RET(EFAULT);
	if((r=poll_timeout64(&ts,timeout))!=0)return r;
	*started=poll_now_timespec();
	return 0;
}

int poll_timeout_commit(
	mm_struct*mm,uintn_t user,bool time32,
	const poll_timeout*timeout,struct poll_timespec64 started
){
	struct poll_timespec64 remaining;
	struct poll_timespec32 old;
	if(!user||!timeout->finite)return 0;
	remaining=poll_remaining_timespec(timeout,started);
	if(time32){
		if(remaining.tv_sec>INT32_MAX)remaining.tv_sec=INT32_MAX;
		old=(struct poll_timespec32){
			.tv_sec=(int32_t)remaining.tv_sec,
			.tv_nsec=(int32_t)remaining.tv_nsec,
		};
		if(mm_copy_to_user(mm,user,&old,sizeof(old))!=0)RET(EFAULT);
		return 0;
	}
	if(mm_copy_to_user(mm,user,&remaining,sizeof(remaining))!=0)RET(EFAULT);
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

int poll_install_mask(
	mm_struct*mm,uintn_t address,uintn_t size,uint64_t*saved,bool*changed
){
	task*t=task_current();
	signal_state*signals=t?t->signals:NULL;
	uint64_t mask;
	*changed=false;
	if(!address)return 0;
	if(unlikely(size!=sizeof(mask)))return EINVAL;
	if(unlikely(!mm||!signals||mm_copy_from_user(mm,&mask,address,sizeof(mask))!=0))return EFAULT;
	mask&=~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	uintn_t irq_flags=spinlock_lock_irqsave(&signals->lock);
	*saved=signals->blocked;
	signals->blocked=mask;
	spinlock_unlock_irqrestore(&signals->lock,irq_flags);
	*changed=true;
	return 0;
}

void poll_restore_mask(uint64_t saved,bool changed,bool defer){
	task*t=task_current();
	signal_state*signals=t?t->signals:NULL;
	if(!changed||!signals)return;
	if(defer){
		signal_defer_mask_restore(t,saved);
		return;
	}
	uintn_t irq_flags=spinlock_lock_irqsave(&signals->lock);
	signals->blocked=saved;
	spinlock_unlock_irqrestore(&signals->lock,irq_flags);
}

int poll_run(
	struct pollfd*fds,nfds_t nfds,const poll_timeout*timeout
){
	file**files=NULL;
	void**owners=NULL,**verify_owners=NULL;
	poll_owner_get_t*owner_get=NULL,*verify_owner_get=NULL;
	poll_owner_put_t*owner_put=NULL,*verify_owner_put=NULL;
	wait_queue**queues=NULL,**verify_queues=NULL;
	uint64_t*generations=NULL,*verify_generations=NULL;
	uint32_t*keys=NULL,*verify_keys=NULL;
	wait_queue_entry*entries=NULL;
	poll_table table,verify;
	size_t queue_capacity=POLL_QUEUES_INITIAL;
	size_t verify_capacity=POLL_QUEUES_INITIAL;
	size_t entry_capacity=POLL_QUEUES_INITIAL;
	uint64_t deadline=0;
	bool interrupted=false;
	bool allocation_failed;
	int ready=0,r=0;
	if(unlikely(nfds>FD_MAX))return -EINVAL;
	if(nfds){
		files=kvzalloc(sizeof(*files)*nfds);
		if(unlikely(!files))return -ENOMEM;
	}
	queues=zalloc(sizeof(*queues)*POLL_QUEUES_INITIAL);
	verify_queues=zalloc(sizeof(*verify_queues)*POLL_QUEUES_INITIAL);
	owners=zalloc(sizeof(*owners)*POLL_QUEUES_INITIAL);
	verify_owners=zalloc(sizeof(*verify_owners)*POLL_QUEUES_INITIAL);
	owner_get=zalloc(sizeof(*owner_get)*POLL_QUEUES_INITIAL);
	verify_owner_get=zalloc(sizeof(*verify_owner_get)*POLL_QUEUES_INITIAL);
	owner_put=zalloc(sizeof(*owner_put)*POLL_QUEUES_INITIAL);
	verify_owner_put=zalloc(sizeof(*verify_owner_put)*POLL_QUEUES_INITIAL);
	generations=zalloc(sizeof(*generations)*POLL_QUEUES_INITIAL);
	verify_generations=zalloc(sizeof(*verify_generations)*POLL_QUEUES_INITIAL);
	keys=zalloc(sizeof(*keys)*POLL_QUEUES_INITIAL);
	verify_keys=zalloc(sizeof(*verify_keys)*POLL_QUEUES_INITIAL);
	entries=zalloc(sizeof(*entries)*POLL_QUEUES_INITIAL);
	allocation_failed=!queues||!verify_queues||!owners||!verify_owners||!owner_get||!verify_owner_get||!owner_put||!verify_owner_put;
	allocation_failed|=!generations||!verify_generations||!keys||!verify_keys||!entries;
	if(unlikely(allocation_failed)){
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
			.queues=queues,
			.owners=owners,
			.owner_get=owner_get,
			.owner_put=owner_put,
			.generations=generations,
			.keys=keys,
			.capacity=queue_capacity,
			.growable=true,
		};
		ready=poll_scan(fds,files,nfds,&table);
		queue_capacity=table.capacity;
		queues=table.queues;owners=table.owners;
		owner_get=table.owner_get;owner_put=table.owner_put;
		generations=table.generations;keys=table.keys;
		if(ready||table.error){
			if(table.error)r=-table.error;
			poll_table_release(&table);
			break;
		}
		if(unlikely(table.count>entry_capacity)){
			if(unlikely(poll_resize_array(
				(void**)&entries,entry_capacity,table.capacity,sizeof(*entries)
			)!=0)){
				r=-ENOMEM;
				poll_table_release(&table);
				break;
			}
			entry_capacity=table.capacity;
		}
		now=timer_read_milliseconds();
		if(timeout->finite){
			if(now>=deadline){
				poll_table_release(&table);
				break;
			}
			remaining=deadline-now;
		}
		if(interrupted){
			r=-EINTR;
			poll_table_release(&table);
			break;
		}
		r=wait_queue_prepare_many(
			entries,queues,table.count,remaining,timeout->finite
		);
		if(r){
			r=-r;
			poll_table_release(&table);
			break;
		}
		verify=(poll_table){
			.queues=verify_queues,
			.owners=verify_owners,
			.owner_get=verify_owner_get,
			.owner_put=verify_owner_put,
			.generations=verify_generations,
			.keys=verify_keys,
			.capacity=verify_capacity,
			.growable=true,
		};
		ready=poll_scan(fds,files,nfds,&verify);
		verify_capacity=verify.capacity;
		verify_queues=verify.queues;verify_owners=verify.owners;
		verify_owner_get=verify.owner_get;
		verify_owner_put=verify.owner_put;
		verify_generations=verify.generations;verify_keys=verify.keys;
		now=timer_read_milliseconds();
		bool sources_changed=poll_table_sources_changed(&table)||!poll_table_same_sources(&table,&verify);
		if(ready||verify.error||sources_changed||(timeout->finite&&now>=deadline)){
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
	kvfree(entries);
	kvfree(verify_generations);
	kvfree(generations);
	kvfree(verify_keys);
	kvfree(keys);
	kvfree(verify_owners);
	kvfree(owners);
	kvfree(verify_owner_put);
	kvfree(owner_put);
	kvfree(verify_owner_get);
	kvfree(owner_get);
	kvfree(verify_queues);
	kvfree(queues);
	kvfree(files);
	return r?r:ready;
}
