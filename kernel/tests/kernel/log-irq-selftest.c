/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "log-irq-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/core/driver.h>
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

typedef struct serial_replay_capture{
	const char(*markers)[80];
	unsigned lines[5];
	log_backend*backend;
	bool irq_output;
}serial_replay_capture;

typedef struct serial_replay_test{
	log_irq_test irq;
	device*uart,*screen,*irq_screen;
	serial_replay_capture uart_output,screen_output,irq_screen_output;
	char markers[5][80];
	int registration;
	unsigned marker;
	bool register_screen,irq_synchronous;
}serial_replay_test;

static ssize_t serial_replay_write(device*dev,bool nonblock,uint8_t*bytes,size_t length,uint32_t flags){
	serial_replay_capture*output=dev->data;
	(void)nonblock;(void)flags;
	for(unsigned marker=0;marker<ARRAY_SIZE(output->lines);marker++)
		if(memmem(bytes,length,output->markers[marker],strlen(output->markers[marker]))){
			output->lines[marker]++;
			if(cpu_get_current()->irq_frame&&!irq_enabled())output->irq_output=true;
		}
	return length;
}

static ssize_t serial_replay_log_write(device*dev,const char*str,size_t len){
	return serial_replay_write(dev,false,(uint8_t*)str,len,0);
}

static log_backend**serial_replay_slot(device*dev){
	serial_replay_capture*output=dev?dev->data:NULL;
	return output?&output->backend:NULL;
}

static void serial_replay_wake(device*dev){(void)dev;}

static void serial_replay_drain(log_backend**slot){
	while(log_backend_replay_pending(slot)){
		int r=log_backend_replay_one(slot);
		if(r<=0)break;
	}
}

static const serial_driver serial_replay_driver={
	.driver={.id="serial-replay-model",.name="Serial replay model",.type=DRIVER_SERIAL,
		.features.logger=true},
	.write=serial_replay_write,
	.log_write=serial_replay_log_write,
	.log_replay_slot=serial_replay_slot,
	.log_replay_wake=serial_replay_wake,
};

static bool serial_replay_interrupt(unsigned irq,void*data){
	serial_replay_test*t=data;
	(void)irq;
	t->irq.hits++;
	t->irq.same_cpu=cpu_get_number()==t->irq.cpu;
	t->irq.in_irq=cpu_get_current()->irq_frame&&!irq_enabled();
	if(t->register_screen)t->registration=serial_logger_register(t->irq_screen,LOG_INFO);
	unsigned before=t->uart_output.lines[t->marker];
	log_info("%s",t->markers[t->marker]);
	t->irq_synchronous=t->uart_output.lines[t->marker]==before+1;
	return true;
}

static device*serial_replay_device(const char*name,device*parent,serial_replay_capture*output){
	device*dev=device_create_by_driver(&serial_replay_driver.driver);
	if(!dev)return NULL;
	strlcpy(dev->id,name,sizeof(dev->id));
	dev->parent=parent;
	dev->data=output;
	dev->status=DEVICE_STARTED;
	dev->features.logger=true;
	return dev;
}

static int serial_replay_test_run(void){
	static const driver display_driver={.id="replay-display-model",.type=DRIVER_DISPLAY};
	device display={.driver=&display_driver,.status=DEVICE_STARTED};
	irq_chip chip={.name="serial-replay-test"};
	serial_replay_test t={.irq={.cpu=cpu_get_number(),.irq=IRQ_SPURIOUS}};
	unsigned depth=cpu_get_current()->atomic_depth;
	bool registered=false;
	for(unsigned marker=0;marker<ARRAY_SIZE(t.markers);marker++)
		snprintf(t.markers[marker],sizeof(t.markers[marker]),"serial-replay-%llu-%u",
			(unsigned long long)timer_read_tick(),marker);
	t.uart_output.markers=t.screen_output.markers=t.irq_screen_output.markers=t.markers;
	t.uart=serial_replay_device("replay-uart",drv_system,&t.uart_output);
	t.screen=serial_replay_device("replay-screen",&display,&t.screen_output);
	t.irq_screen=serial_replay_device("replay-irq-screen",&display,&t.irq_screen_output);
	if(!check(&t.irq,t.uart&&t.screen&&t.irq_screen,"create ordinary serial and display-backed serial models"))goto out;
	t.irq.domain=irq_domain_create("serial-replay-test",&t,0,2,&chip,NULL,&t,NULL,0);
	if(!check(&t.irq,t.irq.domain!=NULL,"create replay IRQ domain"))goto out;
	if(!check(&t.irq,!irq_domain_create_mapping(t.irq.domain,1,IRQ_TYPE_LEVEL_HIGH,&t.irq.irq),"map replay IRQ"))goto out;
	if(!check(&t.irq,!irq_register(t.irq.irq,serial_replay_interrupt,&t,"serial-replay-test"),"register replay IRQ action"))goto out;
	registered=true;
	irq_enable(t.irq.irq);
	log_info("%s",t.markers[0]);
	check(&t.irq,!serial_logger_register(t.uart,LOG_INFO)&&!t.uart_output.lines[0],"UART registration does not replay old lines");
	check(&t.irq,serial_logger_register(t.uart,LOG_INFO)==EEXIST,
		"preserve duplicate logger registration errors across diagnostics");
	log_info("%s",t.markers[1]);
	check(&t.irq,t.uart_output.lines[1]==1,"UART prints each live line synchronously");
	t.marker=2;
	log_test_set_irq_hook(LOG_TEST_OWNER,inject,&t.irq);
	check(&t.irq,!serial_logger_register(t.screen,LOG_INFO),"register screen without replaying under its lock");
	serial_replay_drain(&t.screen_output.backend);
	log_test_set_irq_hook(LOG_TEST_BUFFER,NULL,NULL);
	log_flush_all();
	serial_replay_drain(&t.screen_output.backend);
	check(&t.irq,t.irq.hits==1&&t.irq.in_irq&&t.irq.same_cpu&&!t.irq_synchronous,
		"IRQ writer appends while display registration owns only its short cursor locks");
	check(&t.irq,!t.uart_output.lines[0]&&t.uart_output.lines[1]==1&&t.uart_output.lines[2]==1,
		"screen history replay never duplicates an already printed UART line");
	check(&t.irq,t.screen_output.lines[0]==1&&t.screen_output.lines[1]==1&&t.screen_output.lines[2]==1,
		"the display worker replays history and the concurrent IRQ line exactly once");
	check(&t.irq,serial_logger_register(t.screen,LOG_INFO)==EEXIST&&
		t.screen_output.lines[0]==1&&t.screen_output.lines[1]==1&&t.screen_output.lines[2]==1,
		"registering an existing console cannot replay its printed history again");
	t.marker=3;
	deliver(&t.irq);
	serial_replay_drain(&t.screen_output.backend);
	check(&t.irq,t.irq_synchronous&&t.uart_output.lines[3]==1&&t.screen_output.lines[3]==1&&
		t.uart_output.irq_output,"UART output stays synchronous while the display worker catches up");
	t.marker=4;
	t.register_screen=true;
	deliver(&t.irq);
	check(&t.irq,!t.registration&&t.irq_synchronous&&!t.irq_screen_output.irq_output,
		"display logger registration leaves replay to its worker in IRQ context");
	serial_replay_drain(&t.screen_output.backend);
	serial_replay_drain(&t.irq_screen_output.backend);
	for(unsigned marker=0;marker<ARRAY_SIZE(t.markers);marker++){
		check(&t.irq,t.screen_output.lines[marker]==1&&t.irq_screen_output.lines[marker]==1,
			"each screen receives every retained and live line exactly once");
		check(&t.irq,t.uart_output.lines[marker]==(marker?1U:0U),"UART remains live-only across both screen registrations");
	}
	check(&t.irq,irq_enabled()&&cpu_get_current()->atomic_depth==depth&&!cpu_get_current()->irq_frame,
		"replay restores IRQ state, lock depth and interrupt frame");
out:
	log_test_set_irq_hook(LOG_TEST_BUFFER,NULL,NULL);
	if(t.uart)(void)log_unregister_flush_cb_by_name(t.uart->id);
	if(t.screen)(void)log_unregister_flush_cb_by_name(t.screen->id);
	if(t.irq_screen)(void)log_unregister_flush_cb_by_name(t.irq_screen->id);
	if(registered){irq_disable(t.irq.irq);(void)irq_unregister_handler(t.irq.irq,serial_replay_interrupt,&t);}
	if(t.irq.irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(t.irq.irq);
	if(t.irq.domain)(void)irq_domain_remove(t.irq.domain);
	free(t.uart);free(t.screen);free(t.irq_screen);
	log_info("=== Serial display replay IRQ self test: %u passed, %u failed ===",t.irq.checks-t.irq.failed,t.irq.failed);
	return t.irq.failed?EIO:0;
}

#define SERIAL_REPLAY_RECORDS 96U
#define SERIAL_REPLAY_QUEUE_SIZE (32U*1024U)

typedef struct serial_replay_bounded{
	const char(*markers)[80];
	size_t queued;
	unsigned order[SERIAL_REPLAY_RECORDS];
	unsigned accepted,refused;
	unsigned lost_markers;
	uint64_t lost_count;
	uint64_t delay;
	log_backend*backend;
	bool unlocked;
}serial_replay_bounded;

static ssize_t serial_replay_bounded_write(device*dev,const char*str,size_t len){
	serial_replay_bounded*q=dev->data;
	uintn_t flags;
	unsigned marker;
	bool lost;
	const char*digits;
	uint64_t lost_count=0;
	lost=strstr(str,"records lost")!=NULL;
	if(lost)marker=SERIAL_REPLAY_RECORDS;
	else{
		for(marker=0;marker<SERIAL_REPLAY_RECORDS;marker++)
			if(memmem(str,len,q->markers[marker],strlen(q->markers[marker])))break;
	}
	if(!lost&&marker==SERIAL_REPLAY_RECORDS)return (ssize_t)len;
	if(!lost){
		uint64_t start=timer_read_tick();
		while(timer_read_tick()-start<q->delay)cpu_relax();
	}
	flags=irq_save();
	if(spinlock_trylock(&dev->lock)==0){
		q->unlocked=true;
		spinlock_unlock(&dev->lock);
	}
	irq_restore(flags);
	if(len>SERIAL_REPLAY_QUEUE_SIZE-q->queued){
		q->refused++;
		return -EAGAIN;
	}
	q->queued+=len;
	if(lost){
		digits=strstr(str,"screen log: ");
		if(digits){
			digits+=strlen("screen log: ");
			while(*digits>='0'&&*digits<='9')
				lost_count=lost_count*10+(uint64_t)(*digits++-'0');
		}
		if(lost_count){
			q->lost_markers++;
			q->lost_count=lost_count;
		}
	}else q->order[q->accepted++]=marker;
	return (ssize_t)len;
}

static log_backend**serial_replay_bounded_slot(device*dev){
	serial_replay_bounded*q=dev?dev->data:NULL;
	return q?&q->backend:NULL;
}

static const serial_driver serial_replay_bounded_driver={
	.driver={.id="serial-replay-bounded-model",.name="Bounded serial replay model",
		.type=DRIVER_SERIAL,.features.logger=true},
	.log_write=serial_replay_bounded_write,
	.log_replay_slot=serial_replay_bounded_slot,
	.log_replay_wake=serial_replay_wake,
};

static int serial_replay_backpressure_test(void){
	static const driver display_driver={.id="replay-bounded-display",.type=DRIVER_DISPLAY};
	static char markers[SERIAL_REPLAY_RECORDS][80];
	static char history[512];
	device display={.driver=&display_driver,.status=DEVICE_STARTED};
	serial_replay_bounded q={.markers=markers,.delay=timer_read_freq()/200U};
	log_irq_test result={0};
	device*dev;
	uint64_t start,elapsed,frequency=timer_read_freq();
	log_state before,overwritten;
	if(!check(&result,frequency!=0,"read timer frequency for replay duration"))return EIO;
	memset(history,'x',sizeof(history));
	history[sizeof(history)-1]=0;
	for(unsigned i=0;i<SERIAL_REPLAY_RECORDS;i++){
		snprintf(markers[i],sizeof(markers[i]),"bounded-replay-record-%03u",i);
		log_printf_buffered_for_test(LOG_INFO,"%s %s",markers[i],history);
	}
	dev=device_create_by_driver(&serial_replay_bounded_driver.driver);
	if(!check(&result,dev!=NULL,"create bounded display serial model"))return EIO;
	strlcpy(dev->id,"replay-bounded-screen",sizeof(dev->id));
	dev->parent=&display;
	dev->data=&q;
	dev->status=DEVICE_STARTED;
	dev->features.logger=true;
	start=timer_read_tick();
	check(&result,!serial_logger_register(dev,LOG_INFO),"register bounded display console");
	elapsed=timer_read_tick()-start;
	check(&result,q.accepted==0,"registration defers retained history to the console worker");
	check(&result,q.backend!=NULL,"attach the replay cursor to the display console");
	while(log_backend_replay_pending(&q.backend)){
		int r=log_backend_replay_one(&q.backend);
		if(r==-EAGAIN){q.queued=0;continue;}
		if(r<=0)break;
	}
	check(&result,q.accepted==SERIAL_REPLAY_RECORDS,
		"deliver every retained record through the bounded writer");
	for(unsigned i=0;i<q.accepted;i++)
		check(&result,q.order[i]==i,"replay retained records in sequence order");
	check(&result,q.unlocked,"run replay callbacks outside the console device lock");
	check(&result,q.refused>0,"retry records rejected by the bounded display queue");
	check(&result,elapsed<frequency/4,"return from console registration without draining its history");
	q.queued=SERIAL_REPLAY_QUEUE_SIZE;
	log_state_get(&before);
	for(unsigned i=0;i<400;i++)
		log_printf_buffered_for_test(LOG_INFO,"overflow-replay-record-%03u %s",i,history);
	check(&result,log_backend_replay_one(&q.backend)==-EAGAIN,
		"keep the ring-overrun marker pending when the bounded writer refuses it");
	for(unsigned i=0;i<80;i++)
		log_printf_buffered_for_test(LOG_INFO,"overflow-retry-record-%03u %s",i,history);
	log_state_get(&overwritten);
	q.queued=0;
	check(&result,log_backend_replay_one(&q.backend)==1&&q.lost_markers==1&&
		q.lost_count==overwritten.oldest_sequence-before.next_sequence,
		"report the exact retained-history sequence gap after ring overwrite");
	check(&result,!serial_logger_unregister(dev),"unregister bounded display console");
	free(dev);
	log_info("=== Bounded display replay self test: %u passed, %u failed (%u refused) ===",
		result.checks-result.failed,result.failed,q.refused);
	return result.failed?EIO:0;
}

typedef struct panic_emit_test{
	char marker[80];
	unsigned lines,formatted;
}panic_emit_test;

static bool panic_emit_capture(log_level level,const char*str,size_t len,void*data){
	panic_emit_test*t=data;
	(void)level;(void)len;
	if(strstr(str,t->marker)){
		t->lines++;
		if(str[0]=='['&&strstr(str,"EMERG: "))t->formatted++;
	}
	return true;
}

static int panic_emit_test_run(void){
	panic_emit_test t={0};
	log_irq_test result={0};
	log_backend*backend;
	snprintf(t.marker,sizeof(t.marker),"panic-emit-selftest-%llu",
		(unsigned long long)timer_read_tick());
	backend=log_register_flush_cb_panic_safe("panic-emit-test",LOG_EMERG,
		panic_emit_capture,&t);
	if(!check(&result,backend!=NULL,"register panic-safe test backend"))return EIO;
	log_test_panic_skip_serial(false);
	kern_panic_test_force(true);
	log_emerg("%s",t.marker);
	kern_panic_test_force(false);
	check(&result,t.lines==1,"panic log reaches a panic-safe backend exactly once");
	check(&result,t.formatted==1,"panic log keeps its timestamp and level header");
	check(&result,!log_unregister_flush_cb(backend),"remove panic-safe test backend");
	log_info("=== Logger panic emission self test: %u passed, %u failed ===",
		result.checks-result.failed,result.failed);
	return result.failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(log_serial_replay,"log-serial-replay","Serial and display replay IRQ self test",serial_replay_test_run,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_serial_replay_backpressure,"log-serial-replay-backpressure","Bounded display replay self test",serial_replay_backpressure_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_panic_emit,"log-panic-emit","Panic log emission self test",panic_emit_test_run,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_errno,"log-irq-errno","Logger task errno IRQ self test",errno_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_buffer,"log-irq-buffer","Logger buffer IRQ self test",buffer_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_flush,"log-irq-flush","Logger flush IRQ self test",flush_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_owner,"log-irq-owner","Logger owner IRQ self test",owner_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_irq_span,"log-irq-span","Logger IRQ span self test",span_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(log_replay,"log-replay","Logger backend replay self test",replay_test_run,SELFTEST_DEFAULT);
