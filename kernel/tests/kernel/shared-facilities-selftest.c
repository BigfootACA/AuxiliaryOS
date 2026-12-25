/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "shared-facilities-test"
#include<errno.h>
#include<kernel/core/idr.h>
#include<kernel/core/kref.h>
#include<kernel/core/rculist.h>
#include<kernel/core/skbuff.h>
#include<kernel/core/log.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

static task*start_task(const char*name,runnable_t*fn,void*arg){
	task*t=task_create_kernel_ex(name,fn,arg,TASK_PRIORITY_DEFAULT,false);
	if(t&&task_start(t)){
		task_free(t);
		t=NULL;
	}
	return t;
}

static void test_skb(void){
	struct sk_buff_head queue;
	struct sk_buff*skb=alloc_skb(64,GFP_KERNEL),*clone=NULL,*copy=NULL;
	skb_queue_head_init(&queue);
	if(!check(skb!=NULL,"allocate a linear packet"))return;
	skb_reserve(skb,8);
	skb_put_data(skb,"payload",7);
	memcpy(skb_push(skb,4),"head",4);
	skb->cb[0]=23;
	check(skb->len==11&&skb_headroom(skb)==4&&skb_tailroom(skb)==49,
		"packet geometry includes reserved and pushed headers");
	check(!skb_pull(skb,12)&&skb->len==11,"pull rejects a truncated packet without changing it");
	check(skb_pull(skb,4)&&!memcmp(skb->data,"payload",7),"pull exposes the payload");
	clone=skb_clone(skb,GFP_ATOMIC);
	copy=skb_copy(skb,GFP_KERNEL);
	if(!check(clone&&copy,"clone and copy allocate independent descriptors"))goto done;
	check(skb_cloned(skb)&&clone->data==skb->data&&copy->data!=skb->data,
		"clone shares storage and copy owns storage");
	clone->cb[0]=42;
	skb_trim(clone,3);
	check(clone->len==3&&skb->len==7&&skb->cb[0]==23,"clone metadata is private");
	kfree_skb(skb);
	skb=NULL;
	check(!skb_cloned(clone)&&!memcmp(clone->data,"pay",3),"clone survives original release");
	clone->data[0]='P';
	check(copy->data[0]=='p',"copy payload stays independent");
	skb_queue_tail(&queue,clone);
	skb_queue_head(&queue,copy);
	check(skb_queue_len(&queue)==2&&skb_peek(&queue)==copy&&skb_peek_tail(&queue)==clone,
		"queue insertion preserves head and tail order");
	check(skb_dequeue_tail(&queue)==clone&&skb_dequeue(&queue)==copy&&
		!skb_dequeue(&queue)&&skb_queue_empty(&queue),"dequeue restores the empty sentinel");
	skb_queue_tail(&queue,clone);
	skb_queue_tail(&queue,copy);
	skb_unlink(copy,&queue);
	check(skb_queue_len(&queue)==1&&!copy->next&&!copy->prev,"unlink detaches a queued packet");
	skb_queue_purge(&queue);
	clone=NULL;
	check(skb_queue_empty(&queue),"purge frees all queued references");
done:
	kfree_skb(skb);
	kfree_skb(clone);
	kfree_skb(copy);
	skb=alloc_skb(0,GFP_ATOMIC);
	check(skb&&!skb->len&&!skb_tailroom(skb),"empty packets have valid zero geometry");
	kfree_skb(skb);
	check(!alloc_skb(UINT_MAX,GFP_KERNEL),"allocation rejects overflowing storage sizes");
}

struct ref_test{
	struct kref ref;
	unsigned releases;
};

static void ref_release(struct kref*ref){
	struct ref_test*t=container_of(ref,struct ref_test,ref);
	__atomic_add_fetch(&t->releases,1,__ATOMIC_RELAXED);
}

static int ref_worker(void*arg){
	struct ref_test*t=arg;
	for(unsigned i=0;i<2000;i++){
		kref_get(&t->ref);
		kref_put(&t->ref,ref_release);
	}
	return 0;
}

static void test_kref(void){
	struct ref_test t={0};
	task*workers[4]={0};
	kref_init(&t.ref);
	for(unsigned i=0;i<ARRAY_SIZE(workers);i++){
		workers[i]=start_task("kref-test",ref_worker,&t);
		check(workers[i]!=NULL,"start concurrent reference holder");
	}
	for(unsigned i=0;i<ARRAY_SIZE(workers);i++)if(workers[i])
		check(!task_join(workers[i],NULL),"join concurrent reference holder");
	check(kref_read(&t.ref)==1&&!t.releases,"parallel puts preserve the owner's reference");
	check(kref_put(&t.ref,ref_release)==1&&t.releases==1,"last put releases exactly once");
	check(!kref_get_unless_zero(&t.ref),"a dead reference cannot be resurrected");
	t.ref=(struct kref)KREF_INIT(UINT_MAX-1);
	kref_get(&t.ref);
	kref_get(&t.ref);
	check(kref_read(&t.ref)==UINT_MAX&&!kref_put(&t.ref,ref_release)&&t.releases==1,
		"overflow saturates instead of freeing a live object");
}

struct id_test{
	struct idr*idr;
	int ids[64];
};

static int id_worker(void*arg){
	struct id_test*t=arg;
	for(unsigned i=0;i<ARRAY_SIZE(t->ids);i++)t->ids[i]=idr_alloc(t->idr,t,0,0,GFP_KERNEL);
	return 0;
}

static int id_visit(int id,void*ptr,void*data){
	unsigned*count=data;
	(void)id;
	(void)ptr;
	(*count)++;
	return 0;
}

static void test_idr(void){
	DEFINE_IDR(ids);
	DEFINE_IDA(numbers);
	int a=1,b=2,next=0;
	unsigned count=0;
	check(idr_alloc(&ids,&a,3,5,GFP_KERNEL)==3&&idr_alloc(&ids,&b,3,5,GFP_ATOMIC)==4&&
		idr_alloc(&ids,&a,3,5,GFP_KERNEL)==-ENOSPC,"exclusive ID range and exhaustion");
	check(idr_find(&ids,3)==&a&&idr_remove(&ids,3)==&a&&
		idr_alloc(&ids,&a,3,5,GFP_KERNEL)==3,"removed IDs are reusable");
	check(idr_replace(&ids,&b,3)==&a&&idr_find(&ids,3)==&b,"replace returns previous value");
	check(!idr_replace(&ids,&a,2)&&errno==ENOENT,"replace distinguishes an absent ID");
	check(idr_get_next(&ids,&next)==&b&&next==3,"iteration finds the first occupied ID");
	check(!idr_for_each(&ids,id_visit,&count)&&count==2,"iteration visits each value once");
	idr_destroy(&ids);
	check(idr_is_empty(&ids)&&idr_alloc(&ids,NULL,0,1,GFP_KERNEL)==0&&
		idr_alloc(&ids,&a,0,1,GFP_KERNEL)==-ENOSPC,"NULL values reserve IDs");
	idr_destroy(&ids);
	check(idr_alloc_cyclic(&ids,&a,10,12,GFP_KERNEL)==10&&
		idr_alloc_cyclic(&ids,&b,10,12,GFP_KERNEL)==11,"cyclic allocation advances");
	idr_remove(&ids,10);
	check(idr_alloc_cyclic(&ids,&a,10,12,GFP_KERNEL)==10,"cyclic allocation wraps to a hole");
	idr_destroy(&ids);
	check(idr_alloc(&ids,&a,INT_MAX,0,GFP_KERNEL)==INT_MAX&&
		idr_alloc(&ids,&b,INT_MAX,0,GFP_KERNEL)==-ENOSPC,"INT_MAX remains a valid ID");
	idr_destroy(&ids);
	check(ida_alloc_range(&numbers,7,7,GFP_KERNEL)==7&&
		ida_alloc_range(&numbers,7,7,GFP_KERNEL)==-ENOSPC,"IDA upper bound is inclusive");
	ida_free(&numbers,7);
	check(ida_alloc_max(&numbers,7,GFP_KERNEL)==0&&
		ida_alloc_range(&numbers,UINT_MAX,UINT_MAX,GFP_KERNEL)==-ENOSPC,"IDA bounds do not wrap");
	ida_destroy(&numbers);
	struct id_test tests[2]={{.idr=&ids},{.idr=&ids}};
	task*workers[2]={0};
	for(unsigned i=0;i<2;i++){
		workers[i]=start_task("idr-test",id_worker,&tests[i]);
		check(workers[i]!=NULL,"start concurrent ID allocator");
	}
	for(unsigned i=0;i<2;i++)if(workers[i])
		check(!task_join(workers[i],NULL),"join concurrent ID allocator");
	bool unique=true;
	for(unsigned i=0;i<2;i++)if(workers[i]){
		for(unsigned j=0;j<ARRAY_SIZE(tests[i].ids);j++){
			int id=tests[i].ids[j];
			if(id<0||idr_remove(&ids,id)!=&tests[i])unique=false;
		}
	}
	check(unique&&idr_is_empty(&ids),"concurrent allocations produce distinct live IDs");
	idr_destroy(&ids);
}

struct rcu_test{
	struct rcu_head reclaim;
	struct rcu_head followup;
	struct list_head node;
	struct list_head list;
	completion entered,proceed,done;
	unsigned callbacks;
	unsigned value;
	bool reader_good;
};

static void rcu_followup(struct rcu_head*head){
	struct rcu_test*t=container_of(head,struct rcu_test,followup);
	__atomic_add_fetch(&t->callbacks,1,__ATOMIC_RELEASE);
	complete(&t->done);
}

static void rcu_reclaim(struct rcu_head*head){
	struct rcu_test*t=container_of(head,struct rcu_test,reclaim);
	__atomic_add_fetch(&t->callbacks,1,__ATOMIC_RELEASE);
	call_rcu(&t->followup,rcu_followup);
}

static int rcu_reader(void*arg){
	struct rcu_test*t=arg;
	rcu_read_lock();
	rcu_read_lock();
	struct list_head*node=rcu_dereference(t->list.next);
	complete(&t->entered);
	int r=wait_for_completion(&t->proceed);
	t->reader_good=!r&&node==&t->node&&t->value==42&&
		!__atomic_load_n(&t->callbacks,__ATOMIC_ACQUIRE)&&rcu_dereference(node->next)==&t->list;
	rcu_read_unlock();
	t->reader_good&=!__atomic_load_n(&t->callbacks,__ATOMIC_ACQUIRE);
	rcu_read_unlock();
	return 0;
}

static int rcu_synchronizer(void*arg){
	struct rcu_test*t=arg;
	complete(&t->entered);
	synchronize_rcu();
	complete(&t->done);
	return 0;
}

static void test_rcu(void){
	struct rcu_test t={.value=42};
	completion_init(&t.entered,"rcu-entered");
	completion_init(&t.proceed,"rcu-proceed");
	completion_init(&t.done,"rcu-done");
	INIT_LIST_HEAD(&t.list);
	list_add_tail_rcu(&t.node,&t.list);
	task*reader=start_task("rcu-reader",rcu_reader,&t);
	if(!check(reader!=NULL,"start preemptible RCU reader"))return;
	check(!selftest_wait_completion(&t.entered),"reader holds the published list node");
	list_del_rcu(&t.node);
	call_rcu(&t.reclaim,rcu_reclaim);
	check(list_empty(&t.list)&&!__atomic_load_n(&t.callbacks,__ATOMIC_ACQUIRE),
		"unlinked objects remain alive for an existing reader");
	complete(&t.proceed);
	check(!task_join(reader,NULL),"join RCU reader before destroying its state");
	check(t.reader_good,"nested readers retain removed links until the outer unlock");
	check(!selftest_wait_completion(&t.done),"callback can queue another callback");
	rcu_barrier();
	check(t.callbacks==2,"barrier drains callbacks after a real grace period");
	struct list_head replacement,*pos;
	list_add_rcu(&t.node,&t.list);
	list_replace_rcu(&t.node,&replacement);
	unsigned count=0;
	rcu_read_lock();
	list_for_each_rcu(pos,&t.list)count+=pos==&replacement;
	rcu_read_unlock();
	list_del_rcu(&replacement);
	synchronize_rcu();
	check(count==1&&list_empty(&t.list),"RCU list replacement preserves traversal");
	completion_reinit(&t.entered);
	completion_reinit(&t.done);
	rcu_read_lock();
	task*sync=start_task("rcu-sync",rcu_synchronizer,&t);
	if(check(sync!=NULL,"start a concurrent grace-period waiter")){
		check(!selftest_wait_completion(&t.entered),"grace-period waiter starts");
		check(wait_for_completion_timeout(&t.done,20)==ETIMEDOUT,
			"synchronize cannot finish while an older reader is active");
	}
	rcu_read_unlock();
	if(sync){
		check(!task_join(sync,NULL),"grace-period waiter finishes after the reader exits");
	}
}

struct rcu_locked_test{
	struct rcu_head head;
	completion done;
	unsigned callbacks;
};

static void rcu_locked_callback(struct rcu_head*head){
	struct rcu_locked_test*t=container_of(head,struct rcu_locked_test,head);
	__atomic_add_fetch(&t->callbacks,1,__ATOMIC_RELEASE);
	complete(&t->done);
}

/*
 * Security hooks read under sched_lock, which the wake of the RCU worker
 * takes. Getting that wrong stops the CPU with IRQs masked, which the
 * watchdog of another CPU or the runner's time limit reports.
 */
static void test_rcu_sched_lock(void){
	struct rcu_locked_test t={0};
	completion_init(&t.done,"rcu-locked-done");
	selftest_watchdog_arm(selftest_wait_budget());

	log_info("RCU under sched_lock: last reader leaves with a callback queued before");
	rcu_read_lock();
	call_rcu(&t.head,rcu_locked_callback);
	sched_lock_acquire();
	rcu_read_unlock();
	sched_lock_release();
	check(!selftest_wait_completion(&t.done)&&t.callbacks==1,
		"the last reader leaves under sched_lock and the callback still runs");

	log_info("RCU under sched_lock: callback queued inside a reader");
	completion_reinit(&t.done);
	sched_lock_acquire();
	rcu_read_lock();
	call_rcu(&t.head,rcu_locked_callback);
	rcu_read_unlock();
	sched_lock_release();
	check(!selftest_wait_completion(&t.done)&&t.callbacks==2,
		"a whole read section under sched_lock runs the callback it queued");

	log_info("RCU under sched_lock: callback queued with no reader");
	completion_reinit(&t.done);
	sched_lock_acquire();
	call_rcu(&t.head,rcu_locked_callback);
	sched_lock_release();
	check(!selftest_wait_completion(&t.done)&&t.callbacks==3,
		"call_rcu under sched_lock runs its callback with no reader to do it");
	rcu_barrier();
	selftest_watchdog_disarm();
}

static int shared_facilities_selftest(void){
	passed=failed=0;
	test_skb();
	test_kref();
	test_idr();
	test_rcu();
	test_rcu_sched_lock();
	log_info("Shared facilities self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(shared_facilities,"shared-facilities","skb, RCU, IDR and kref",shared_facilities_selftest,SELFTEST_DEFAULT);
