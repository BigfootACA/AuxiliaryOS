/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "log-irq-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/soc/cpu.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<platform.h>
#include"../../kernel/log/log-private.h"

typedef struct log_irq_test{
	irq_domain*domain;
	uintn_t cpu;
	unsigned irq,hits,checks,failed,outer,inner;
	bool pending,masked,same_cpu,in_irq,synchronous;
	const char*name;
}log_irq_test;

static bool check(log_irq_test*t,bool ok,const char*message){
	t->checks++;
	if(!ok){t->failed++;log_error("FAIL: %s",message);}
	return ok;
}

static bool capture(log_level level,const char*str,size_t len,void*data){
	log_irq_test*t=data;
	(void)level;(void)len;
	if(strstr(str,"log-irq-test: outer line"))t->outer++;
	if(strstr(str,"log-irq-test: interrupt line"))t->inner++;
	return true;
}

static bool interrupt_log(unsigned irq,void*data){
	log_irq_test*t=data;
	(void)irq;
	t->hits++;
	t->same_cpu=cpu_get_number()==t->cpu;
	t->in_irq=cpu_get_current()->irq_frame&&!irq_enabled();
	log_info("interrupt line");
	t->synchronous=t->inner==1;
	errno=EIO;
	return true;
}

static void deliver(log_irq_test*t){
	cpu_context frame={0};
	cpu*c=cpu_get_current();
	cpu_context*outer=c->irq_frame;
	uintn_t flags=irq_save();
	c->irq_frame=&frame;
	(void)irq_dispatch_domain(t->domain,1,1);
	c->irq_frame=outer;
	irq_restore(flags);
	t->pending=false;
}

static void inject(void*data){
	log_irq_test*t=data;
	t->masked=!irq_enabled();
	t->pending=true;
	/* A masked local interrupt remains pending until the lock is released. */
	if(!t->masked)deliver(t);
}

static int run(unsigned stage){
	irq_chip chip={.name="log-irq-test"};
	log_irq_test t={.cpu=cpu_get_number(),.irq=IRQ_SPURIOUS,
		.name=stage==LOG_TEST_OWNER?"owner":stage==LOG_TEST_FLUSH?"flush":"buffer"};
	log_backend*backend=NULL;
	unsigned depth=cpu_get_current()->atomic_depth;
	bool registered=false;
	if(!check(&t,irq_enabled()&&!depth&&!cpu_get_current()->irq_frame,
		"begin outside IRQ and atomic context"))return EIO;
	t.domain=irq_domain_create("log-irq-test",&t,0,2,&chip,NULL,&t,NULL,0);
	if(!check(&t,t.domain!=NULL,"create private simulated IRQ domain"))return EIO;
	if(!check(&t,!irq_domain_create_mapping(t.domain,1,IRQ_TYPE_LEVEL_HIGH,&t.irq),"map local test IRQ"))goto out;
	if(!check(&t,!irq_register(t.irq,interrupt_log,&t,"log-irq-test"),"register logging IRQ action"))goto unmap;
	registered=true;
	irq_enable(t.irq);
	backend=log_register_flush_cb("log-irq-test",LOG_INFO,capture,&t);
	if(!check(&t,backend!=NULL,"register synchronous line observer"))goto unmap;
	t.outer=t.inner=0;
	log_debug("inject same-CPU IRQ while %s lock is held",t.name);
	log_test_set_irq_hook(stage,inject,&t);
	log_info("outer line");
	check(&t,stage==LOG_TEST_OWNER?!t.masked&&!t.pending&&t.hits==1:t.masked&&t.pending&&!t.hits,
		"local IRQ defers before ownership and appends after ownership");
	check(&t,t.outer==1,"outer line reaches backend before logging returns");
	check(&t,irq_enabled()&&cpu_get_current()->atomic_depth==depth,"writer restores caller IRQ and atomic state");
	if(t.pending)deliver(&t);
	check(&t,t.hits==1&&t.same_cpu&&t.in_irq,"deliver pending logging IRQ on the interrupted CPU");
	check(&t,t.inner==1&&(stage==LOG_TEST_OWNER||t.synchronous),"flusher synchronously drains the IRQ line");
	uintn_t flags=irq_save();
	log_debug("masked caller line");
	check(&t,!irq_enabled(),"logging preserves an already masked caller");
	irq_restore(flags);
	check(&t,irq_enabled()&&cpu_get_current()->atomic_depth==depth&&!cpu_get_current()->irq_frame,
		"nested logging leaves IRQ context and atomic depth balanced");
unmap:
	log_test_set_irq_hook(false,NULL,NULL);
	if(backend)check(&t,!log_unregister_flush_cb(backend),"remove observer after synchronous flush");
	if(registered){irq_disable(t.irq);check(&t,!irq_unregister_handler(t.irq,interrupt_log,&t),"remove logging IRQ action");}
	if(t.irq!=IRQ_SPURIOUS)check(&t,!irq_domain_dispose_mapping(t.irq),"dispose test IRQ mapping");
out:
	check(&t,!irq_domain_remove(t.domain),"remove private IRQ domain");
	log_info("=== Logger IRQ %s self test: %u passed, %u failed ===",t.name,t.checks-t.failed,t.failed);
	return t.failed?EIO:0;
}

typedef struct slow_test{
	uint64_t delay;
	unsigned records,gaps,slow,burst,max_burst;
	bool masked;
}slow_test;

static void record_begin(void*data);

static void record_gap(void*data){
	slow_test*t=data;
	if(irq_enabled()){
		t->burst=0;t->gaps++;
	}
	t->records++;
	log_test_set_irq_hook(LOG_TEST_RECORD_BEGIN,record_begin,t);
}

static void record_end(void*data){
	slow_test*t=data;
	log_test_set_irq_hook(LOG_TEST_RECORD_GAP,record_gap,t);
}

static void record_begin(void*data){
	slow_test*t=data;
	t->burst++;
	t->max_burst=MAX(t->max_burst,t->burst);
	log_test_set_irq_hook(LOG_TEST_RECORD_END,record_end,t);
}

static bool slow_backend(log_level level,const char*str,size_t len,void*data){
	slow_test*t=data;
	uint64_t start;
	(void)level;(void)len;
	if(!strstr(str,"log-slow-test-record"))return true;
	t->masked&=!irq_enabled();t->slow++;
	start=timer_read_tick();
	while(timer_read_tick()-start<t->delay)cpu_relax();
	return true;
}

static int span_test(void){
	uint64_t frequency=timer_read_freq();
	slow_test t={.delay=frequency/100U,.masked=true};
	log_irq_test result={0};
	log_backend*backend;
	unsigned depth=cpu_get_current()->atomic_depth;
	if(!frequency||!irq_enabled())return ENOTSUP;
	backend=log_register_flush_cb("log-irq-slow",LOG_INFO,slow_backend,&t);
	if(!backend)return errno?:ENOMEM;
	for(unsigned i=0;i<6;i++)log_printf_buffered_for_test(LOG_INFO,"log-slow-test-record %u",i);
	log_test_set_irq_hook(LOG_TEST_RECORD_BEGIN,record_begin,&t);
	log_flush_sync();
	log_test_set_irq_hook(LOG_TEST_BUFFER,NULL,NULL);
	check(&result,t.slow==6&&t.masked,"slow backend drains all six records synchronously");
	check(&result,t.records>=6&&t.gaps==t.records,"IRQs are restored between every emitted record");
	check(&result,t.max_burst==1&&!t.burst,"each masked span contains exactly one record before IRQ delivery");
	check(&result,irq_enabled()&&cpu_get_current()->atomic_depth==depth,"slow flush restores IRQ and atomic state");
	check(&result,!log_unregister_flush_cb(backend),"remove slow backend");
	log_info("slow backend records=%u gaps=%u max_masked_records=%u",t.records,t.gaps,t.max_burst);
	log_info("=== Logger IRQ span self test: %u passed, %u failed ===",result.checks-result.failed,result.failed);
	return result.failed?EIO:0;
}

static int errno_test(void){
	irq_chip chip={.name="log-irq-errno-test"};
	int saved_errno=errno;
	log_irq_test t={.cpu=cpu_get_number(),.irq=IRQ_SPURIOUS,
		.name="errno"};
	bool registered=false;
	t.domain=irq_domain_create("log-irq-errno-test",&t,0,2,&chip,NULL,&t,NULL,0);
	if(!check(&t,t.domain!=NULL,"create simulated IRQ domain for errno test"))return EIO;
	if(!check(&t,!irq_domain_create_mapping(t.domain,1,IRQ_TYPE_LEVEL_HIGH,&t.irq),"map errno test IRQ"))goto out;
	if(!check(&t,!irq_register(t.irq,interrupt_log,&t,"log-irq-errno-test"),"register errno test IRQ action"))goto unmap;
	registered=true;
	irq_enable(t.irq);
	errno=E2BIG;
	deliver(&t);
	check(&t,errno==E2BIG,"task errno survives a same-CPU interrupt");
	errno=saved_errno;
	if(registered){irq_disable(t.irq);check(&t,!irq_unregister_handler(t.irq,interrupt_log,&t),"remove errno test IRQ action");}
unmap:
	if(t.irq!=IRQ_SPURIOUS)check(&t,!irq_domain_dispose_mapping(t.irq),"dispose errno test IRQ mapping");
out:
	check(&t,!irq_domain_remove(t.domain),"remove errno test IRQ domain");
	log_info("=== Logger IRQ errno self test: %u passed, %u failed ===",t.checks-t.failed,t.failed);
	return t.failed?EIO:0;
}

static int buffer_test(void){return run(LOG_TEST_BUFFER);}
static int flush_test(void){return run(LOG_TEST_FLUSH);}
static int owner_test(void){return run(LOG_TEST_OWNER);}

typedef struct replay_test{
	unsigned history,current;
}replay_test;

static bool replay_capture(log_level level,const char*str,size_t len,void*data){
	replay_test*t=data;
	(void)level;(void)len;
	if(strstr(str,"log-replay-test-history"))t->history++;
	if(strstr(str,"log-replay-test-current"))t->current++;
	return true;
}

static int replay_test_run(void){
	replay_test t={0};
	log_irq_test result={0};
	log_backend*backend;
	log_info("log-replay-test-history");
	backend=log_register_flush_cb_no_replay("log-replay-test",LOG_INFO,replay_capture,&t);
	if(!backend){check(&result,false,"register a backend without replaying history");goto out;}
	check(&result,t.history==0,"registration leaves retained records for ramoops and dmesg");
	log_info("log-replay-test-current");
	check(&result,t.current==1&&t.history==0,"the new backend receives records produced after registration");
	log_backend_reflush(backend);
	check(&result,t.history>=1,"an explicit reflush still replays the retained history");
	check(&result,!log_unregister_flush_cb(backend),"remove the replay test backend");
out:
	log_info("=== Logger replay self test: %u passed, %u failed ===",result.checks-result.failed,result.failed);
	return result.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(log_irq_errno,"log-irq-errno","Logger task errno IRQ self test",errno_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_buffer,"log-irq-buffer","Logger buffer IRQ self test",buffer_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_flush,"log-irq-flush","Logger flush IRQ self test",flush_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_owner,"log-irq-owner","Logger owner IRQ self test",owner_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_span,"log-irq-span","Logger IRQ span self test",span_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_replay,"log-replay","Logger backend replay self test",replay_test_run,SELFTEST_DEFAULT);

static int serial_logger_errno_selftest(void){
	static const serial_driver model={
		.driver={.id="serial-logger-errno-model",.type=DRIVER_SERIAL,
			.features.logger=true},
	};
	log_irq_test t={0};
	device*dev=device_create_by_driver(&model.driver);
	int result=EIO;
	if(!check(&t,dev!=NULL,"create a serial logger model"))goto out;
	strlcpy(dev->id,"serial-logger-errno-test",sizeof(dev->id));
	dev->status=DEVICE_STARTED;
	dev->features.logger=true;
	check(&t,!serial_logger_register(dev,LOG_INFO),"register the model logger");
	errno=0;
	check(&t,serial_logger_register(dev,LOG_INFO)==EEXIST&&errno==EEXIST,
		"preserve duplicate logger registration errors across diagnostics");
	(void)log_unregister_flush_cb_by_name(dev->id);
	result=t.failed?EIO:0;
out:
	free(dev);
	log_info("=== Serial logger errno self test: %u passed, %u failed ===",t.checks-t.failed,t.failed);
	return result;
}

REGISTER_DRIVER_SELFTEST(serial_logger_errno,"serial-logger-errno",
	"Serial logger errno self test",serial_logger_errno_selftest,SELFTEST_DEFAULT);
