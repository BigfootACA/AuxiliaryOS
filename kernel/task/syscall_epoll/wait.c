#include"epoll-private.h"
#ifdef CONFIG_SCHED_SELFTEST
#include"../signal/signal-lock-test.h"
#include"epoll-test.h"
#endif

static void epoll_store_mask(signal_state*signals,uint64_t mask,uint64_t*saved){
	uintn_t irq_flags=spinlock_lock_irqsave(&signals->lock);
#ifdef CONFIG_SCHED_SELFTEST
	signal_lock_test_notify(NULL,signals);
#endif
	if(saved)*saved=signals->blocked;
	signals->blocked=mask;
	spinlock_unlock_irqrestore(&signals->lock,irq_flags);
}

#ifdef CONFIG_SCHED_SELFTEST
void epoll_test_store_mask(signal_state*signals,uint64_t mask,uint64_t*saved){
	epoll_store_mask(signals,mask,saved);
}
#endif

static int epoll_install_mask(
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
	epoll_store_mask(signals,mask,saved);
	*changed=true;
	return 0;
}

static void epoll_restore_mask(uint64_t saved,bool changed,bool defer){
	task*t=task_current();
	signal_state*signals=t?t->signals:NULL;
	if(!changed||!signals)return;
	if(defer){
		signal_defer_mask_restore(t,saved);
		return;
	}
	epoll_store_mask(signals,saved,NULL);
}

static int epoll_wait_run(
	epoll_instance*ep,struct epoll_event*events,int maxevents,
	uint64_t*delivery_ids,bool finite,uint64_t milliseconds
){
	void**owners=NULL,**verify_owners=NULL;
	poll_owner_get_t*owner_get=NULL,*verify_owner_get=NULL;
	poll_owner_put_t*owner_put=NULL,*verify_owner_put=NULL;
	wait_queue**queues=NULL,**verify_queues=NULL;
	uint64_t*generations=NULL,*verify_generations=NULL;
	uint32_t*keys=NULL,*verify_keys=NULL;
	bool*exclusive=NULL,*verify_exclusive=NULL;
	wait_queue_entry*entries=NULL;
	poll_table table,verify;
	size_t queue_capacity=EPOLL_SOURCE_INITIAL;
	size_t verify_capacity=EPOLL_SOURCE_INITIAL;
	size_t entry_capacity=EPOLL_SOURCE_INITIAL;
	uint64_t deadline=0;
	bool interrupted=false;
	bool allocation_failed;
	int ready=0,r=0;
	queues=zalloc(sizeof(*queues)*EPOLL_SOURCE_INITIAL);
	verify_queues=zalloc(sizeof(*verify_queues)*EPOLL_SOURCE_INITIAL);
	owners=zalloc(sizeof(*owners)*EPOLL_SOURCE_INITIAL);
	verify_owners=zalloc(sizeof(*verify_owners)*EPOLL_SOURCE_INITIAL);
	owner_get=zalloc(sizeof(*owner_get)*EPOLL_SOURCE_INITIAL);
	verify_owner_get=zalloc(sizeof(*verify_owner_get)*EPOLL_SOURCE_INITIAL);
	owner_put=zalloc(sizeof(*owner_put)*EPOLL_SOURCE_INITIAL);
	verify_owner_put=zalloc(sizeof(*verify_owner_put)*EPOLL_SOURCE_INITIAL);
	generations=zalloc(sizeof(*generations)*EPOLL_SOURCE_INITIAL);
	verify_generations=zalloc(sizeof(*verify_generations)*EPOLL_SOURCE_INITIAL);
	keys=zalloc(sizeof(*keys)*EPOLL_SOURCE_INITIAL);
	verify_keys=zalloc(sizeof(*verify_keys)*EPOLL_SOURCE_INITIAL);
	entries=zalloc(sizeof(*entries)*EPOLL_SOURCE_INITIAL);
	exclusive=zalloc(sizeof(*exclusive)*EPOLL_SOURCE_INITIAL);
	verify_exclusive=zalloc(sizeof(*verify_exclusive)*EPOLL_SOURCE_INITIAL);
	allocation_failed=!queues||!verify_queues||!owners||!verify_owners||!owner_get||!verify_owner_get||!owner_put||!verify_owner_put;
	allocation_failed|=!generations||!verify_generations||!keys||!verify_keys||!entries||!exclusive||!verify_exclusive;
	if(unlikely(allocation_failed)){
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
			.queues=queues,
			.owners=owners,
			.owner_get=owner_get,
			.owner_put=owner_put,
			.generations=generations,
			.keys=keys,
			.exclusive=exclusive,
			.capacity=queue_capacity,
			.growable=true,
		};
		ready=epoll_scan(
			ep,&table,events,delivery_ids,maxevents,true,NULL
		);
		queue_capacity=table.capacity;
		queues=table.queues;owners=table.owners;
		owner_get=table.owner_get;owner_put=table.owner_put;
		generations=table.generations;keys=table.keys;
		exclusive=table.exclusive;
		if(ready||table.error){
			if(ready<0)r=ready;
			else if(table.error)r=-table.error;
			poll_table_release(&table);
			break;
		}
		if(unlikely(table.count>entry_capacity)){
			if(unlikely(epoll_resize_array(
				(void**)&entries,entry_capacity,table.capacity,sizeof(*entries)
			)!=0)){
				r=-ENOMEM;
				poll_table_release(&table);
				break;
			}
			entry_capacity=table.capacity;
		}
		now=timer_read_milliseconds();
		if(finite){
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
		r=wait_queue_prepare_many_exclusive(
			entries,queues,exclusive,table.count,remaining,finite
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
			.exclusive=verify_exclusive,
			.capacity=verify_capacity,
			.growable=true,
		};
		ready=epoll_scan(
			ep,&verify,events,delivery_ids,maxevents,true,NULL
		);
		verify_capacity=verify.capacity;
		verify_queues=verify.queues;verify_owners=verify.owners;
		verify_owner_get=verify.owner_get;verify_owner_put=verify.owner_put;
		verify_generations=verify.generations;verify_keys=verify.keys;
		verify_exclusive=verify.exclusive;
		now=timer_read_milliseconds();
		bool sources_changed=poll_table_sources_changed(&table)||!poll_table_same_sources(&table,&verify);
		if(ready||verify.error||sources_changed||(finite&&now>=deadline)){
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
	kvfree(entries);
	kvfree(verify_exclusive);
	kvfree(queues);
	kvfree(verify_queues);
	kvfree(owners);
	kvfree(verify_owners);
	kvfree(owner_get);
	kvfree(verify_owner_get);
	kvfree(owner_put);
	kvfree(verify_owner_put);
	kvfree(generations);
	kvfree(verify_generations);
	kvfree(keys);
	kvfree(verify_keys);
	kvfree(exclusive);
	return r?r:ready;
}

static intn_t do_epoll_wait(
	uintn_t epfd_value,uintn_t events_ptr,uintn_t maxevents_value,
	bool finite,uint64_t milliseconds,uintn_t mask,uintn_t mask_size
){
	file*epfile;
	epoll_instance*ep;
	struct epoll_event*events;
	uint64_t*delivery_ids;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	uint64_t saved=0;
	bool changed=false;
	int epfd=(int)(intn_t)epfd_value,maxevents=(int)(intn_t)maxevents_value;
	int capacity;
	int r;
	if(unlikely(maxevents<=0||maxevents>INT_MAX/(int)sizeof(*events)))return -EINVAL;
	if(unlikely(!events_ptr||!mm))return -EFAULT;
	if(unlikely(!(epfile=fd_get(epfd))))return -EBADF;
	if(unlikely(!(ep=epoll_from_file(epfile)))){
		file_unref(epfile);
		return -EINVAL;
	}
	capacity=MIN(maxevents,FD_MAX);
	events=kvmalloc((size_t)capacity*sizeof(*events));
	delivery_ids=kvzalloc((size_t)capacity*sizeof(*delivery_ids));
	if(unlikely(!events||!delivery_ids)){
		kvfree(events);
		kvfree(delivery_ids);
		file_unref(epfile);
		return -ENOMEM;
	}
	if((r=epoll_install_mask(mm,mask,mask_size,&saved,&changed))!=0){
		r=-r;
		goto done;
	}
	r=epoll_wait_run(ep,events,capacity,delivery_ids,finite,milliseconds);
	epoll_restore_mask(saved,changed,r==-EINTR);
	if(r>0){
		int copied;
		for(copied=0;copied<r;copied++)if(mm_copy_to_user(
			mm,events_ptr+(size_t)copied*sizeof(*events),
			&events[copied],sizeof(*events)
		)!=0)break;
		if(copied<r){
			epoll_restore_deliveries(
				ep,delivery_ids+copied,(size_t)(r-copied)
			);
			r=copied?:-EFAULT;
		}
	}
done:
	kvfree(delivery_ids);
	kvfree(events);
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
	uint64_t milliseconds=0,seconds,fraction;
	bool finite=timeout_ptr!=0;
	if(finite){
		if(unlikely(!mm||mm_copy_from_user(
			mm,&timeout,timeout_ptr,sizeof(timeout)
		)!=0))return -EFAULT;
		if(unlikely(timeout.tv_sec<0||timeout.tv_nsec<0||timeout.tv_nsec>=1000000000LL))return -EINVAL;
		seconds=(uint64_t)timeout.tv_sec;
		fraction=(uint64_t)(timeout.tv_nsec+999999)/1000000;
		milliseconds=seconds>(UINT64_MAX-fraction)/1000?
			UINT64_MAX:seconds*1000+fraction;
	}
	return do_epoll_wait(
		epfd,events,maxevents,finite,milliseconds,mask,mask_size
	);
}

REGISTER_SYSCALL(
	epoll_pwait,SYS_epoll_pwait,"epoll_pwait",sys_epoll_pwait
);
REGISTER_SYSCALL(
	epoll_pwait2,SYS_epoll_pwait2,"epoll_pwait2",sys_epoll_pwait2
);
REGISTER_SYSCALL_INTERNAL(
	epoll_wait_compat,SYS_compat_epoll_wait,
	"epoll_wait",sys_epoll_wait_compat
);
