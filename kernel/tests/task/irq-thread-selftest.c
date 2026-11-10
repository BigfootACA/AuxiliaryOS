/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Threaded interrupts on a domain of its own whose chip only notes what
 * is masked: a line enabled once requested, masked while its thread runs
 * and unmasked after, a hard handler that keeps the thread from running,
 * a shared line unmasked by the last of its threads, and freeing one
 * while its thread runs, the line then left to whoever else is on it.
 */
#define TAG "irq-thread-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/irq-thread.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>

#define LINES 3

static unsigned passed,failed;
static bool line_enabled[LINES];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

static void chip_enable(irq_data*data){
	if(data->hwirq<LINES)__atomic_store_n(&line_enabled[data->hwirq],true,__ATOMIC_RELEASE);
}

static void chip_disable(irq_data*data){
	if(data->hwirq<LINES)__atomic_store_n(&line_enabled[data->hwirq],false,__ATOMIC_RELEASE);
}

static bool enabled(unsigned line){
	return __atomic_load_n(&line_enabled[line],__ATOMIC_ACQUIRE);
}

static bool wait_enabled(unsigned line){
	selftest_wait_while(!enabled(line))task_msleep(1);
	return true;
}

typedef struct sink{
	irq_thread_ret answer;
	bool hold,released;
	unsigned entered;
	unsigned runs;
	// whether the line was masked while it ran
	bool masked_while_running;
	unsigned line;
	wait_queue ran;
}sink;

static irq_thread_ret sink_hard(unsigned irq,void*arg){
	(void)irq;
	return ((sink*)arg)->answer;
}

static void sink_thread(unsigned irq,void*arg){
	sink*s=arg;
	(void)irq;
	s->masked_while_running=!enabled(s->line);
	__atomic_add_fetch(&s->entered,1,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&s->ran);
	if(s->hold)(void)selftest_wait_event(&s->ran,__atomic_load_n(&s->released,__ATOMIC_ACQUIRE));
	__atomic_add_fetch(&s->runs,1,__ATOMIC_ACQ_REL);
	(void)wait_queue_wake_all(&s->ran);
}

static unsigned runs(sink*s){
	return __atomic_load_n(&s->runs,__ATOMIC_ACQUIRE);
}

// an interrupt on the line, as the hardware would bring it: whether anyone claimed it
static bool raise(irq_domain*domain,unsigned line){
	uintn_t flags=irq_save();
	bool handled=irq_dispatch_domain(domain,line,0);
	irq_restore(flags);
	return handled;
}

static void sink_init(sink*s,unsigned line,irq_thread_ret answer,bool hold){
	*s=(sink){.answer=answer,.hold=hold,.line=line,.ran=wait_queue_initiator("irq-thread-test")};
}

static void release_sink(sink*s){
	__atomic_store_n(&s->released,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&s->ran);
}

typedef struct irq_remove_fixture{irq_thread*irq;bool done;}irq_remove_fixture;

static int remove_irq(void*arg){
	irq_remove_fixture*f=arg;
	irq_free_threaded(f->irq);
	__atomic_store_n(&f->done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool free_held_irq(irq_thread*irq,sink*s){
	irq_remove_fixture fixture={.irq=irq};
	task*worker=task_create_kernel_ex("irq-thread-remove",remove_irq,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		release_sink(s);
		irq_free_threaded(irq);
		return false;
	}
	selftest_wait_loop("IRQ removal worker sleeps or exits"){
		sched_lock_acquire();
		bool settled=worker->state==TASK_SLEEP||worker->state==TASK_ZOMBIE;
		sched_lock_release();
		if(settled)break;
		task_msleep(1);
	}
	bool blocked=!__atomic_load_n(&fixture.done,__ATOMIC_ACQUIRE);
	release_sink(s);
	return !selftest_task_join(worker,NULL)&&blocked;
}

static int irq_thread_selftest(void){
	static irq_chip chip={.name="irq-thread-test",.enable=chip_enable,.disable=chip_disable};
	irq_domain*domain;
	unsigned irq[LINES];
	irq_thread*t,*u;
	sink a,b;
	passed=failed=0;
	if(!check((domain=irq_domain_create("irq-thread-test",NULL,-1,LINES,&chip,NULL,NULL,NULL,0))!=NULL,"a domain to test on"))
		return EIO;
	for(unsigned i=0;i<LINES;i++)if(!check(!irq_domain_create_mapping(domain,i,IRQ_TYPE_LEVEL_HIGH,&irq[i]),"its lines"))goto out;

	sink_init(&a,0,IRQ_THREAD_WAKE,true);
	t=irq_request_threaded(irq[0],sink_hard,sink_thread,&a,"irq-thread-test",TASK_PRIORITY_DEFAULT);
	if(!check(t!=NULL,"a threaded interrupt is requested"))goto out;
	check(enabled(0),"and its line enabled");
	check(raise(domain,0)&&!enabled(0),"an interrupt is claimed, and the line masked");
	release_sink(&a);
	check(!selftest_wait_event(&a.ran,runs(&a)==1)&&a.masked_while_running,"the thread runs with it masked");
	check(wait_enabled(0),"and unmasks it after");
	a.answer=IRQ_THREAD_HANDLED;
	check(raise(domain,0)&&enabled(0),"one the hard handler deals with is claimed, the line left as it is");
	a.answer=IRQ_THREAD_NONE;
	check(!raise(domain,0),"one that is not its device's is not");
	check(runs(&a)==1,"and neither wakes the thread");
	a.answer=IRQ_THREAD_WAKE;
	a.released=false;
	check(raise(domain,0),"an interrupt for a thread that takes a while");
	(void)selftest_wait_event(&a.ran,__atomic_load_n(&a.entered,__ATOMIC_ACQUIRE)==2);
	bool drained=free_held_irq(t,&a);
	check(drained&&runs(&a)==2&&!enabled(0),"freed while it runs, after it, the line masked with nobody on it");

	sink_init(&a,1,IRQ_THREAD_WAKE,true);
	sink_init(&b,1,IRQ_THREAD_WAKE,false);
	t=irq_request_threaded(irq[1],sink_hard,sink_thread,&a,"irq-thread-test-a",TASK_PRIORITY_DEFAULT);
	u=irq_request_threaded(irq[1],sink_hard,sink_thread,&b,"irq-thread-test-b",TASK_PRIORITY_DEFAULT);
	if(!check(t&&u,"two threaded interrupts on one line"))goto out;
	check(raise(domain,1)&&!enabled(1),"an interrupt on it wakes both");
	check(!selftest_wait_event(&b.ran,runs(&b)==1)&&!enabled(1),"the quicker done, it stays masked");
	release_sink(&a);
	check(!selftest_wait_event(&a.ran,runs(&a)==1)&&wait_enabled(1),
		"until the other is done too");
	a.released=false;
	check(raise(domain,1),"another interrupt on it");
	(void)selftest_wait_event(&a.ran,__atomic_load_n(&a.entered,__ATOMIC_ACQUIRE)==2);
	drained=free_held_irq(t,&a);
	check(drained&&!selftest_wait_event(&b.ran,runs(&b)==2)&&wait_enabled(1),
		"one freed, the line is unmasked for the one left");
	irq_free_threaded(u);

	// one requested on a line another's thread holds masked leaves it masked, for that one to unmask
	sink_init(&a,2,IRQ_THREAD_WAKE,true);
	sink_init(&b,2,IRQ_THREAD_WAKE,false);
	t=irq_request_threaded(irq[2],sink_hard,sink_thread,&a,"irq-thread-test-c",TASK_PRIORITY_DEFAULT);
	if(!check(t!=NULL&&raise(domain,2)&&!enabled(2),"a line masked by its thread"))goto out;
	u=irq_request_threaded(irq[2],sink_hard,sink_thread,&b,"irq-thread-test-d",TASK_PRIORITY_DEFAULT);
	check(u!=NULL&&!enabled(2),"a second one requested on it meanwhile does not unmask it");
	release_sink(&a);
	check(!selftest_wait_event(&a.ran,runs(&a)==1)&&wait_enabled(2),
		"the first done, it is unmasked");
	irq_free_threaded(u);
	irq_free_threaded(t);
out:
	(void)irq_domain_dispose_mappings(domain);
	(void)irq_domain_remove(domain);
	log_info("irq thread self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(irq_thread,"irq-thread","Threaded interrupt self test",irq_thread_selftest,SELFTEST_DEFAULT);
