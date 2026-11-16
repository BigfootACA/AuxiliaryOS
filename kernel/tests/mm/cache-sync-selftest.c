/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "cache-sync-test"
#include<kernel/task/rwsem.h>
#include<kernel/core/seqcount.h>
#include<kernel/core/errseq.h>
#include<kernel/task/wait-bit.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool good,const char*text){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",text);
	return good;
}

typedef struct sem_fixture{
	struct rw_semaphore sem;
	completion entered,release,finished;
	unsigned order,writer_order,reader_order;
	unsigned active_readers,active_writers,violations;
}sem_fixture;

static task*start(const char*name,runnable_t*entry,void*arg){
	task*t=task_create_kernel_ex(name,entry,arg,TASK_PRIORITY_DEFAULT,false);
	if(t&&task_start(t)){task_free(t);t=NULL;}
	return t;
}

static int holding_reader(void*arg){
	sem_fixture*f=arg;
	if(down_read(&f->sem))return EIO;
	__atomic_add_fetch(&f->active_readers,1,__ATOMIC_SEQ_CST);
	if(__atomic_load_n(&f->active_writers,__ATOMIC_SEQ_CST))f->violations++;
	complete(&f->entered);
	selftest_wait_completion(&f->release);
	__atomic_sub_fetch(&f->active_readers,1,__ATOMIC_SEQ_CST);
	up_read(&f->sem);
	return 0;
}

static int queued_writer(void*arg){
	sem_fixture*f=arg;
	if(down_write(&f->sem))return EIO;
	if(__atomic_add_fetch(&f->active_writers,1,__ATOMIC_SEQ_CST)!=1||
		__atomic_load_n(&f->active_readers,__ATOMIC_SEQ_CST))f->violations++;
	f->writer_order=__atomic_add_fetch(&f->order,1,__ATOMIC_SEQ_CST);
	complete(&f->entered);
	selftest_wait_completion(&f->release);
	__atomic_sub_fetch(&f->active_writers,1,__ATOMIC_SEQ_CST);
	up_write(&f->sem);
	return 0;
}

static int late_reader(void*arg){
	sem_fixture*f=arg;
	if(down_read(&f->sem))return EIO;
	if(__atomic_load_n(&f->active_writers,__ATOMIC_SEQ_CST))f->violations++;
	f->reader_order=__atomic_add_fetch(&f->order,1,__ATOMIC_SEQ_CST);
	up_read(&f->sem);
	complete(&f->finished);
	return 0;
}

static unsigned queued(sem_fixture*f){
	unsigned n=0;
	spinlock_lock(&f->sem.lock);
	for(list*p=f->sem.waiters.head;p;p=p->next)n++;
	spinlock_unlock(&f->sem.lock);
	return n;
}

static void sem_test(void){
	for(unsigned loop=0;loop<20;loop++){
		sem_fixture f={0};
		task*readers[2]={0},*writer=NULL,*late=NULL;
		init_rwsem(&f.sem);
		completion_init(&f.entered,"rwsem-entered");
		completion_init(&f.release,"rwsem-release");
		completion_init(&f.finished,"rwsem-finished");
		readers[0]=start("rwsem-reader",holding_reader,&f);
		readers[1]=start("rwsem-reader",holding_reader,&f);
		if(!check(readers[0]&&readers[1],"start concurrent readers"))goto done;
		selftest_wait_completion(&f.entered);
		selftest_wait_completion(&f.entered);
		int read_try=down_read_trylock(&f.sem);
		check(f.active_readers==2&&!read_try,
			"readers hold the semaphore concurrently");
		if(!read_try)up_read(&f.sem);
		check(down_write_trylock(&f.sem)==EBUSY,"writer excludes active readers");
		writer=start("rwsem-writer",queued_writer,&f);
		if(!check(writer!=NULL,"start a waiting writer"))goto done;
		selftest_wait_while(queued(&f)!=1)task_yield();
		check(down_read_trylock(&f.sem)==EBUSY,
			"new readers cannot bypass a waiting writer");
		late=start("rwsem-late-reader",late_reader,&f);
		if(!check(late!=NULL,"start a later reader"))goto done;
		selftest_wait_while(queued(&f)!=2)task_yield();
		complete(&f.release);
		complete(&f.release);
		selftest_task_join(readers[0],NULL);readers[0]=NULL;
		selftest_task_join(readers[1],NULL);readers[1]=NULL;
		selftest_wait_completion(&f.entered);
		check(f.active_writers==1&&!f.reader_order&&
			down_read_trylock(&f.sem)==EBUSY&&down_write_trylock(&f.sem)==EBUSY,
			"a writer holds exclusive ownership ahead of later readers");
done:
		complete_all(&f.release);
		for(unsigned i=0;i<2;i++)if(readers[i])selftest_task_join(readers[i],NULL);
		if(writer)selftest_task_join(writer,NULL);
		if(late)selftest_task_join(late,NULL);
		if(writer&&late)check(f.writer_order==1&&f.reader_order==2&&!f.violations,
			"FIFO admission prevents writer starvation");
	}
	struct rw_semaphore sem;
	init_rwsem(&sem);
	check(!down_write(&sem),"acquire an uncontended writer");
	downgrade_write(&sem);
	int r=down_read_trylock(&sem);
	check(!r&&down_write_trylock(&sem)==EBUSY,"downgrade admits readers and excludes writers");
	if(!r)up_read(&sem);
	up_read(&sem);
	check(!down_write_trylock(&sem),"last reader releases a downgraded semaphore");
	up_write(&sem);
}

typedef struct bit_fixture{
	unsigned long word;
	completion entered,begin,done;
}bit_fixture;

static int bit_waiter(void*arg){
	bit_fixture*f=arg;
	complete(&f->entered);
	selftest_wait_completion(&f->begin);
	int r=wait_on_bit(&f->word,3);
	complete(&f->done);
	return r;
}

static bool bit_sleeping(task*t){
	task_info_snapshot info;
	return !task_info_get(task_get_pid(t),&info)&&info.state==TASK_UNINTERRUPT;
}

static void bit_test(void){
	bit_fixture f={.word=1UL<<3};
	completion_init(&f.entered,"bit-entered");
	completion_init(&f.begin,"bit-begin");
	completion_init(&f.done,"bit-done");
	complete_all(&f.begin);
	task*t=start("bit-waiter",bit_waiter,&f);
	if(!check(t!=NULL,"start hashed bit waiter"))return;
	selftest_wait_completion(&f.entered);
	selftest_wait_while(!bit_sleeping(t))task_yield();
	unsigned long colliders[65]={0};
	unsigned long*collision=NULL;
	for(unsigned i=0;i<65;i++){
		if(bit_waitqueue(&colliders[i],3)==bit_waitqueue(&f.word,3)){
			collision=&colliders[i];break;
		}
	}
	/* All bit positions cover every bucket, even if these addresses do not. */
	unsigned collision_bit=0;
	if(!collision){
		collision=&colliders[0];
		while(collision_bit<sizeof(*collision)*8&&
			bit_waitqueue(collision,collision_bit)!=bit_waitqueue(&f.word,3))
			collision_bit++;
	}else collision_bit=3;
	check(collision_bit<sizeof(*collision)*8,"find a different key in the same hash bucket");
	wake_up_bit(collision,collision_bit);
	selftest_wait_while(!bit_sleeping(t))task_yield();
	spinlock_lock(&f.done.lock);
	check(!f.done.done,"hash collisions never satisfy another key's condition");
	spinlock_unlock(&f.done.lock);
	__atomic_fetch_and(&f.word,~(1UL<<3),__ATOMIC_RELEASE);
	wake_up_bit(&f.word,3);
	selftest_wait_completion(&f.done);
	int result=-1;
	selftest_task_join(t,&result);
	check(!result&&!wait_on_bit(&f.word,3),"bit clearing wakes a waiter without lost wakes");
	check(wait_on_bit(&f.word,sizeof(f.word)*8)==EINVAL,"bit waits reject invalid shifts");
	completion_reinit(&f.entered);
	completion_reinit(&f.begin);
	completion_reinit(&f.done);
	f.word=1UL<<3;
	t=start("bit-early-wake",bit_waiter,&f);
	if(!check(t!=NULL,"start an early bit wake fixture"))return;
	selftest_wait_completion(&f.entered);
	__atomic_store_n(&f.word,0,__ATOMIC_RELEASE);
	wake_up_bit(&f.word,3);
	complete_all(&f.begin);
	selftest_wait_completion(&f.done);
	selftest_task_join(t,&result);
	check(!result,"a clear before wait registration needs no second wake");
}

typedef struct seq_fixture{
	seqcount_t seq;
	spinlock lock;
	completion ready,start;
	unsigned first,second,samples,errors;
	bool stop;
}seq_fixture;

static int seq_reader(void*arg){
	seq_fixture*f=arg;
	complete(&f->ready);
	selftest_wait_completion(&f->start);
	do{
		unsigned sample,first,second;
		do{
			sample=read_seqcount_begin(&f->seq);
			first=__atomic_load_n(&f->first,__ATOMIC_RELAXED);
			second=__atomic_load_n(&f->second,__ATOMIC_RELAXED);
		}while(read_seqcount_retry(&f->seq,sample));
		if(second!=~first)__atomic_add_fetch(&f->errors,1,__ATOMIC_RELAXED);
		__atomic_add_fetch(&f->samples,1,__ATOMIC_RELAXED);
		task_yield();
	}while(!__atomic_load_n(&f->stop,__ATOMIC_ACQUIRE));
	return 0;
}

static void sequence_race(void){
	seq_fixture f={.second=~0U};
	task*readers[2]={0};
	seqcount_init(&f.seq);
	spinlock_init(&f.lock);
	completion_init(&f.ready,"seq-ready");
	completion_init(&f.start,"seq-start");
	for(unsigned i=0;i<2;i++){
		readers[i]=start("seq-reader",seq_reader,&f);
		if(readers[i])selftest_wait_completion(&f.ready);
	}
	complete_all(&f.start);
	for(unsigned i=1;i<=20000;i++){
		uintn_t flags=spinlock_lock_irqsave(&f.lock);
		write_seqcount_begin(&f.seq);
		__atomic_store_n(&f.first,i,__ATOMIC_RELAXED);
		__atomic_store_n(&f.second,~i,__ATOMIC_RELAXED);
		write_seqcount_end(&f.seq);
		spinlock_unlock_irqrestore(&f.lock,flags);
		if(!(i%64))task_yield();
	}
	__atomic_store_n(&f.stop,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<2;i++)if(readers[i])selftest_task_join(readers[i],NULL);
	check(readers[0]&&readers[1]&&f.samples&&!f.errors,
		"concurrent sequence readers never accept a torn pair");
}

static void sequence_test(void){
	seqcount_t seq;
	seqcount_init(&seq);
	unsigned sample=read_seqcount_begin(&seq);
	check(!read_seqcount_retry(&seq,sample),"stable sequence validates a read");
	write_seqcount_begin(&seq);
	check(read_seqcount_retry(&seq,sample),"in-progress write invalidates a read");
	write_seqcount_end(&seq);
	check(read_seqcount_retry(&seq,sample),"completed write invalidates an older read");
	sample=read_seqcount_begin(&seq);
	check(!(sample&1)&&!read_seqcount_retry(&seq,sample),
		"finished sequence is even and stable");
	errseq_t errors=0,a=errseq_sample(&errors),b=a;
	errseq_set(&errors,-EIO);
	check(!errseq_sample(&errors),"new descriptors retain an unseen pending error");
	check(errseq_check(&errors,a)==-EIO&&errseq_check(&errors,a)==-EIO,
		"non-advancing error checks preserve the cursor");
	check(errseq_check_and_advance(&errors,&a)==-EIO&&
		!errseq_check_and_advance(&errors,&a),"one descriptor sees an error once");
	check(errseq_check_and_advance(&errors,&b)==-EIO&&
		!errseq_check_and_advance(&errors,&b),
		"another descriptor observes the same error independently");
	errseq_t c=errseq_sample(&errors);
	check(!errseq_check(&errors,c),"a new descriptor skips a previously observed error");
	errseq_set(&errors,-EIO);
	check(errseq_check_and_advance(&errors,&a)==-EIO&&
		errseq_check_and_advance(&errors,&b)==-EIO&&errseq_check(&errors,c)==-EIO,
		"a repeated errno after observation is a new event");
	errseq_t old=errors;
	errseq_set(&errors,0);errseq_set(&errors,1);errseq_set(&errors,-4096);
	check(errors==old,"invalid error values leave the sequence unchanged");
	errseq_t wrap=0xfffff000U|EIO,since=wrap;
	errseq_set(&wrap,-ENOSPC);
	check(errseq_check_and_advance(&wrap,&since)==-ENOSPC&&
		!errseq_check_and_advance(&wrap,&since),
		"counter wrap preserves error and seen bits");
}

static int cache_sync_selftest(void){
	passed=failed=0;
	sequence_test();
	sequence_race();
	sem_test();
	bit_test();
	log_info("cache sync self test done: %u passed, %u failed (rwsem loops=20)",passed,failed);
	return failed?EIO:0;
}

REGISTER_SELFTEST(cache_sync,"cache-sync","mm_selftest","cache synchronization",
	cache_sync_selftest,SELFTEST_DEFAULT);
