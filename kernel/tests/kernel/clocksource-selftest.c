/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include<kernel/time/clockevent.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
#ifdef CONFIG_QCOM_SOC
#include<kernel/ipc/ipcbus.h>
#include"../../drivers/soc/qcom/qcom-stats/qcom-stats.h"
#endif

#ifndef CLOCKSOURCE_TICK_HZ
#define CLOCKSOURCE_TICK_HZ UINT64_C(1000000000)
#endif
#ifndef CLOCKSOURCE_MAX_HZ
#define CLOCKSOURCE_MAX_HZ UINT64_C(1000000000000)
#endif

#define WATCH_SLACK_NS UINT64_C(10000000)

static clocksource*source_before_fake;
static uint64_t inactive_probe_raw;

static uint64_t inactive_probe_read(clocksource*source){
	(void)source;
	return __atomic_load_n(&inactive_probe_raw,__ATOMIC_RELAXED);
}

static uint64_t clocksource_raw_cycles(clocksource*source){
	return source->read(source)&source->mask;
}

static uint64_t clocksource_cycles_ns(uint64_t cycles,uint64_t frequency){
	clocksource source={.name="watch-conversion",.frequency=frequency};
	clocksource_timebase tb={0};
	if(!frequency||!cycles)return 0;
	clocksource_timebase_add(&tb,&source,cycles);
	return tb.nanoseconds;
}

typedef struct clocksource_watch{
	clocksource*source;
	uint64_t raw_start;
	uint64_t ns_start;
	uint64_t frequency;
	uint64_t mask;
}clocksource_watch;

static void clocksource_watch_init(clocksource_watch*watch,clocksource*source){
	*watch=(clocksource_watch){
		.source=source,
		.raw_start=clocksource_raw_cycles(source),
		.ns_start=timer_read_nanoseconds(),
		.frequency=source->frequency,
		.mask=source->mask,
	};
}

static bool clocksource_watch_check(clocksource_watch*watch,const char*where){
	clocksource*current=clocksource_get_current();
	uint64_t raw_before,raw_after,ns,elapsed,min_cycles,max_cycles,min_ns,max_ns;
	if(current!=watch->source){
		log_error("FAIL: clocksource source changed at %s: expected=%s current=%s",
			where,watch->source->name,current?current->name:"none");
		return false;
	}
	raw_before=clocksource_raw_cycles(watch->source);
	ns=timer_read_nanoseconds();
	raw_after=clocksource_raw_cycles(watch->source);
	if(ns<watch->ns_start){
		log_error("FAIL: clocksource rewound at %s: before=%llu after=%llu",
			where,(unsigned long long)watch->ns_start,
			(unsigned long long)ns);
		return false;
	}
	elapsed=ns-watch->ns_start;
	min_cycles=(raw_before-watch->raw_start)&watch->mask;
	max_cycles=(raw_after-watch->raw_start)&watch->mask;
	min_ns=clocksource_cycles_ns(min_cycles,watch->frequency);
	max_ns=clocksource_cycles_ns(max_cycles,watch->frequency);
	if(elapsed+WATCH_SLACK_NS<min_ns||elapsed>max_ns+WATCH_SLACK_NS){
		log_error("FAIL: clocksource diverged from raw counter at %s: elapsed_ns=%llu raw_ns=[%llu,%llu]",
			where,(unsigned long long)elapsed,
			(unsigned long long)min_ns,(unsigned long long)max_ns);
		return false;
	}
	return true;
}

static int clocksource_other_cpu(void){
	cpu*self=cpu_get_current();
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c!=self&&c->status==CPU_RUNNING)return (int)i;
	}
	return -1;
}

static bool clocksource_max_rate_test(void){
	clocksource over={
		.name="clocksource-over-limit-register",.read=inactive_probe_read,
		.frequency=CLOCKSOURCE_MAX_HZ+1ULL,.rating=0,.mask_bits=64,
	};
	clocksource probe={
		.name="clocksource-rate-limit-probe",.read=inactive_probe_read,
		.frequency=50000000ULL,.rating=0,.mask_bits=64,
	};
	bool success=true,registered=false;
	int r;
	__atomic_store_n(&inactive_probe_raw,0,__ATOMIC_RELAXED);
	r=clocksource_register(&over);
	if(r==0){
		log_error("FAIL: clocksource register accepted rate above limit");
		success=false;
		if(clocksource_unregister(&over))success=false;
	}else if(r!=EINVAL){
		log_error("FAIL: clocksource over-limit register returned %d",r);
		success=false;
	}
	__atomic_store_n(&inactive_probe_raw,0,__ATOMIC_RELAXED);
	r=clocksource_register(&probe);
	if(r){
		log_error("FAIL: clocksource low-rating source register failed: %d",r);
		return false;
	}
	registered=true;
	r=clocksource_set_frequency(&probe,CLOCKSOURCE_MAX_HZ+1ULL);
	if(r==0){
		log_error("FAIL: clocksource set_frequency accepted rate above limit");
		success=false;
	}else if(r!=EINVAL){
		log_error("FAIL: clocksource over-limit set frequency returned %d",r);
		success=false;
	}
	r=clocksource_set_frequency(&probe,CLOCKSOURCE_MAX_HZ);
	if(r){
		log_error("FAIL: clocksource set_frequency rejected max rate: %d",r);
		success=false;
	}
	if(clocksource_get_current()!=source_before_fake){
		log_error("FAIL: clocksource low-rating rate probe became selected");
		success=false;
	}
	if(registered&&clocksource_unregister(&probe)){
		log_error("FAIL: clocksource rate-limit probe unregister failed");
		success=false;
	}
	return success;
}

static volatile bool lock_probe_inside;
static volatile bool lock_probe_reader_done;
static volatile bool lock_probe_timed_out;
static volatile int lock_probe_result;
static clocksource*lock_probe_real;
static uint64_t lock_probe_raw;

static uint64_t lock_probe_read(clocksource*source){
	clocksource*real=lock_probe_real;
	uint64_t frequency=real?real->frequency:0;
	uint64_t start,limit,now;
	(void)source;
	__atomic_store_n(&lock_probe_inside,true,__ATOMIC_RELEASE);
	if(!real||!frequency){
		__atomic_store_n(&lock_probe_timed_out,true,__ATOMIC_RELEASE);
		return lock_probe_raw;
	}
	limit=frequency/20U;
	if(!limit)limit=1;
	start=real->read(real)&real->mask;
	for(;;){
		if(__atomic_load_n(&lock_probe_reader_done,__ATOMIC_ACQUIRE))break;
		now=real->read(real)&real->mask;
		if(((now-start)&real->mask)>=limit){
			__atomic_store_n(&lock_probe_timed_out,true,__ATOMIC_RELEASE);
			break;
		}
		cpu_relax();
	}
	return lock_probe_raw;
}

static clocksource lock_probe_source={
	.name="clocksource-lock-probe",.read=lock_probe_read,
	.frequency=50000000ULL,.rating=0,.mask_bits=32,
};

static int lock_probe_task(void*arg){
	(void)arg;
	__atomic_store_n(&lock_probe_result,
		clocksource_register(&lock_probe_source),__ATOMIC_RELEASE);
	return 0;
}

static bool clocksource_lock_freedom_test(void){
	task*worker=NULL;
	int other=clocksource_other_cpu();
	uint64_t start,now,limit;
	bool success=true;
	int r,joined;
	if(other<0)return true;
	lock_probe_real=source_before_fake;
	lock_probe_raw=1;
	__atomic_store_n(&lock_probe_inside,false,__ATOMIC_RELAXED);
	__atomic_store_n(&lock_probe_reader_done,false,__ATOMIC_RELAXED);
	__atomic_store_n(&lock_probe_timed_out,false,__ATOMIC_RELAXED);
	__atomic_store_n(&lock_probe_result,-1,__ATOMIC_RELAXED);
	worker=task_create_kernel_ex("clocksource-lock-probe",lock_probe_task,
		NULL,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return false;
	r=task_bind_cpu(worker,other);
	if(r){
		log_error("FAIL: clocksource lock probe bind failed: %d",r);
		task_free(worker);
		return false;
	}
	if(task_start(worker)){
		task_free(worker);
		return false;
	}
	limit=source_before_fake->frequency/10U;
	if(!limit)limit=1;
	start=clocksource_raw_cycles(source_before_fake);
	for(;;){
		if(__atomic_load_n(&lock_probe_inside,__ATOMIC_ACQUIRE))break;
		now=clocksource_raw_cycles(source_before_fake);
		if(((now-start)&source_before_fake->mask)>=limit){
			log_error("FAIL: clocksource lock probe did not enter register read");
			success=false;
			break;
		}
		cpu_relax();
	}
	if(success){
		(void)timer_read_tick();
		__atomic_store_n(&lock_probe_reader_done,true,__ATOMIC_RELEASE);
	}
	joined=selftest_task_join(worker,NULL);
	if(joined){
		log_error("FAIL: clocksource lock probe join failed: %d",joined);
		success=false;
	}
	if(success){
		if(__atomic_load_n(&lock_probe_result,__ATOMIC_ACQUIRE)!=0){
			log_error("FAIL: clocksource lock probe register failed: %d",
				__atomic_load_n(&lock_probe_result,__ATOMIC_ACQUIRE));
			success=false;
		}
		if(__atomic_load_n(&lock_probe_timed_out,__ATOMIC_ACQUIRE)){
			log_error("FAIL: clocksource read took time_lock with interrupts saved: probe timed out while timer_read_tick was blocked");
			success=false;
		}
		if(clocksource_get_current()!=source_before_fake){
			log_error("FAIL: clocksource lock probe changed selected source");
			success=false;
		}
	}
	if(__atomic_load_n(&lock_probe_result,__ATOMIC_ACQUIRE)==0)
		if(clocksource_unregister(&lock_probe_source)){
			log_error("FAIL: clocksource lock probe unregister failed");
			success=false;
		}
	return success;
}

#ifdef CONFIG_QCOM_SOC
#define QCOM_TEST_RECORD_SIZE 0x30U
#define QCOM_TEST_RECORDS 2U

static uint8_t qcom_test_buffer[QCOM_TEST_RECORDS*QCOM_TEST_RECORD_SIZE]
	__attribute__((aligned(8)));

static void qcom_buf_write32(uint8_t*base,size_t offset,uint32_t value){
	base[offset]=value;
	base[offset+1]=value>>8;
	base[offset+2]=value>>16;
	base[offset+3]=value>>24;
}

static void qcom_buf_write64(uint8_t*base,size_t offset,uint64_t value){
	qcom_buf_write32(base,offset,(uint32_t)value);
	qcom_buf_write32(base,offset+4,(uint32_t)(value>>32));
}

static bool clocksource_qcom_stats_check(qcom_stats*stats,const char*label,
	uint64_t span,uint64_t frequency,uint64_t origin,uint64_t recorded,
	uint64_t completed){
	uint64_t entered,exited_done,raw_before,raw_after,min_add,max_add;
	uint8_t*rec0=qcom_test_buffer;
	uint8_t*rec1=qcom_test_buffer+QCOM_TEST_RECORD_SIZE;
	ipcbus_writer writer;
	const void*data=NULL;
	size_t length=0;
	ipcbus_view root,item0,item1;
	int64_t value=0,completed_value=0;
	int r;
	bool success=true;
	if(!span||origin<span*2U){
		log_error("FAIL: qcom-stats %s origin too small: origin=%llu span=%llu",
			label,(unsigned long long)origin,(unsigned long long)span);
		return false;
	}
	entered=origin-span;
	exited_done=origin-span;
	memzero(qcom_test_buffer,sizeof(qcom_test_buffer));
	qcom_buf_write32(rec0,0,('i')|('d'<<8)|('l'<<16)|('e'<<24));
	qcom_buf_write32(rec0,4,7);
	qcom_buf_write64(rec0,8,entered);
	qcom_buf_write64(rec0,16,0);
	qcom_buf_write64(rec0,24,recorded);
	qcom_buf_write32(rec0,0x20,3);
	qcom_buf_write32(rec1,0,('d')|('o'<<8)|('n'<<16)|('e'<<24));
	qcom_buf_write32(rec1,4,2);
	qcom_buf_write64(rec1,8,origin-span*2U);
	qcom_buf_write64(rec1,16,exited_done);
	qcom_buf_write64(rec1,24,completed);
	raw_before=clocksource_read_counter();
	ipcbus_writer_init(&writer,NULL,0);
	r=qcom_stats_read_field(stats,QCOM_STATS_FIELD_SOC,&writer);
	raw_after=clocksource_read_counter();
	if(r){
		log_error("FAIL: qcom-stats %s read_field failed: %d",label,r);
		ipcbus_writer_fini(&writer);
		return false;
	}
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(r){
		log_error("FAIL: qcom-stats %s value finish failed: %d",label,r);
		ipcbus_writer_fini(&writer);
		return false;
	}
	root=ipcbus_view_root(data,length,NULL);
	item0=ipcbus_view_at(root,0);
	item1=ipcbus_view_at(root,1);
	if(raw_before<entered||raw_after<entered){
		log_error("FAIL: qcom-stats %s raw counter moved behind entered: raw=[%llu,%llu] entered=%llu",
			label,
			(unsigned long long)raw_before,(unsigned long long)raw_after,
			(unsigned long long)entered);
		success=false;
	}else{
		min_add=raw_before-entered;
		max_add=raw_after-entered;
		if(!ipcbus_view_int(ipcbus_view_get(item0,"accumulated"),&value)){
			log_error("FAIL: qcom-stats %s in-progress accumulated missing",
				label);
			success=false;
		}else if((uint64_t)value<recorded+min_add||
			(uint64_t)value>recorded+max_add){
			log_error("FAIL: qcom-stats %s in-progress accumulated=%lld expected=[%llu,%llu] entered=%llu frequency=%llu raw=[%llu,%llu]",
				label,
				(long long)value,
				(unsigned long long)(recorded+min_add),
				(unsigned long long)(recorded+max_add),
				(unsigned long long)entered,
				(unsigned long long)frequency,
				(unsigned long long)raw_before,
				(unsigned long long)raw_after);
			success=false;
		}else{
			log_info("qcom-stats in-progress (%s): added=%llu cycles at %llu Hz span=%llu (entered=%llu raw=%llu..%llu)",
				label,
				(unsigned long long)((uint64_t)value-recorded),
				(unsigned long long)frequency,
				(unsigned long long)span,
				(unsigned long long)entered,
				(unsigned long long)raw_before,
				(unsigned long long)raw_after);
		}
	}
	if(!ipcbus_view_int(ipcbus_view_get(item1,"accumulated"),&completed_value)){
		log_error("FAIL: qcom-stats %s completed accumulated missing",label);
		success=false;
	}else if((uint64_t)completed_value!=completed){
		log_error("FAIL: qcom-stats %s completed accumulated=%lld expected=%llu",
			label,
			(long long)completed_value,(unsigned long long)completed);
		success=false;
	}
	ipcbus_writer_fini(&writer);
	return success;
}

static bool clocksource_qcom_stats_test(void){
	const qcom_stats_config config={
		.stats_offset=0,
		.records=QCOM_TEST_RECORDS,
		.appended=true,
	};
	qcom_stats stats={
		.config=&config,
		.base=qcom_test_buffer,
		.size=sizeof(qcom_test_buffer),
	};
	uint64_t frequency=clocksource_counter_frequency();
	uint64_t raw,recorded=UINT64_C(1000000);
	uint64_t completed=UINT64_C(123456789);
	bool success=true;
	if(!frequency){
		log_info("qcom-stats test skipped: raw counter unavailable");
		return true;
	}
	{
		selftest_wait wait=selftest_wait_begin(
			"qcom-stats raw counter origin",__FILE__,__LINE__);
		for(;;){
			raw=clocksource_read_counter();
			if(raw>frequency*2U)break;
			selftest_wait_check(&wait,true,"raw=%llu frequency=%llu",
				(unsigned long long)raw,(unsigned long long)frequency);
			task_yield();
		}
	}
	if(!clocksource_qcom_stats_check(&stats,"rate",frequency,frequency,raw,
		recorded,completed))success=false;
	if(frequency!=CLOCKSOURCE_TICK_HZ){
		raw=clocksource_read_counter();
		if(raw>CLOCKSOURCE_TICK_HZ*2U){
			if(!clocksource_qcom_stats_check(&stats,"1GHz-span",
				CLOCKSOURCE_TICK_HZ,frequency,raw,recorded,completed))
				success=false;
		}else{
			log_info("qcom-stats 1GHz-span check skipped: raw epoch too small (%llu)",
				(unsigned long long)raw);
		}
	}
	return success;
}
#endif

#if defined(CLOCKSOURCE_CONVERSION_API)
static bool clocksource_conversion_check(bool condition,const char*message,
	uint64_t got,uint64_t expected){
	if(condition)return true;
	log_error("FAIL: %s: got=%llu expected=%llu",message,
		(unsigned long long)got,(unsigned long long)expected);
	return false;
}

static bool clocksource_conversion_test(void){
	clocksource_timebase tb;
	clocksource_conversion conv;
	uint64_t ns,year_ns=UINT64_C(31536000000000000),fraction=0;
	bool success=true;
	clocksource_timebase_init(&tb,50000000ULL);
	clocksource_timebase_fold(&tb,55000000ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_C(1100000000),
		"private timebase 50MHz 1.1s",tb.nanoseconds,UINT64_C(1100000000));
	clocksource_timebase_rescale(&tb,1ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_C(1100000000),
		"private timebase coarse rescale",tb.nanoseconds,UINT64_C(1100000000));
	clocksource_timebase_fold(&tb,1ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_C(2100000000),
		"private timebase coarse tick",tb.nanoseconds,UINT64_C(2100000000));
	clocksource_timebase_init(&tb,20000000000ULL);
	ns=clocksource_timebase_convert(&tb,18446744074ULL,&fraction);
	success&=clocksource_conversion_check(ns==UINT64_C(922337203),
		"private timebase 20GHz fraction",ns,UINT64_C(922337203));
	ns=clocksource_timebase_convert(&tb,18446744080ULL,&fraction);
	success&=clocksource_conversion_check(ns==UINT64_C(922337204),
		"private timebase 20GHz carry",ns,UINT64_C(922337204));
	clocksource_timebase_fold(&tb,18446744074ULL);
	clocksource_timebase_fold(&tb,6ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_C(922337204),
		"private timebase 20GHz folded carry",tb.nanoseconds,
		UINT64_C(922337204));
	clocksource_timebase_init(&tb,19200000ULL);
	clocksource_timebase_fold(&tb,19200000ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_C(1000000000),
		"private timebase 19.2MHz one second",tb.nanoseconds,
		UINT64_C(1000000000));
	ns=clocksource_timebase_convert(&tb,19200000ULL,&fraction);
	success&=clocksource_conversion_check(ns==UINT64_C(2000000000),
		"private timebase 19.2MHz sample at two seconds",ns,
		UINT64_C(2000000000));
	clocksource_timebase_init(&tb,50000000ULL);
	clocksource_timebase_fold(&tb,1576800000000000ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==year_ns,
		"private timebase year at 50MHz",tb.nanoseconds,year_ns);
	clocksource_timebase_rescale(&tb,CLOCKSOURCE_MAX_HZ);
	success&=clocksource_conversion_check(tb.nanoseconds==year_ns,
		"private timebase max-rate rescale",tb.nanoseconds,year_ns);
	clocksource_timebase_fold(&tb,1000ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==year_ns+1ULL,
		"private timebase max-rate increment",tb.nanoseconds,year_ns+1ULL);
	clocksource_timebase_init(&tb,CLOCKSOURCE_MAX_HZ);
	clocksource_timebase_fold(&tb,1ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==0,
		"private timebase max-rate first cycle",tb.nanoseconds,0);
	clocksource_timebase_fold(&tb,999ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==1,
		"private timebase max-rate carry",tb.nanoseconds,1);
	clocksource_timebase_init(&tb,1ULL);
	clocksource_timebase_fold(&tb,UINT64_MAX);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_MAX,
		"private timebase saturation",tb.nanoseconds,UINT64_MAX);
	clocksource_timebase_fold(&tb,1ULL);
	success&=clocksource_conversion_check(tb.nanoseconds==UINT64_MAX,
		"private timebase saturated fold",tb.nanoseconds,UINT64_MAX);
	success&=clocksource_conversion_check(
		clocksource_cycle_delta(UINT64_C(0x1fffffffe),5ULL,
		UINT64_C(0xffffffff))==7ULL,
		"private wrap cycle delta",
		clocksource_cycle_delta(UINT64_C(0x1fffffffe),5ULL,
		UINT64_C(0xffffffff)),7ULL);
	clocksource_timebase_init(&tb,50000000ULL);
	ns=clocksource_timebase_convert(&tb,7ULL,&fraction);
	success&=clocksource_conversion_check(ns==140ULL,
		"private wrap elapsed",ns,140ULL);
	clocksource_calc_mult_shift(&conv,50000000ULL,CLOCKSOURCE_TICK_HZ,
		1000ULL);
	success&=clocksource_conversion_check(conv.max_delta==1000ULL,
		"private conversion max-delta bound",conv.max_delta,1000ULL);
	return success;
}

static bool clocksource_boundary_test(void){
	static const uint64_t frequencies[]={
		UINT64_C(32000),UINT64_C(19200000),
		UINT64_C(1000000000),CLOCKSOURCE_MAX_HZ,
	};
	bool success=true;
	for(size_t i=0;i<ARRAYLEN(frequencies);i++){
		uint64_t frequency=frequencies[i];
		clocksource_timebase tb,step,rescaled;
		uint64_t limit,delta,frac,read_limit,prev_ns=0,prev_fold=0;
		clocksource_timebase_init(&tb,frequency);
		limit=tb.conv.max_delta;
		if(!tb.conv.mult||!limit){
			log_error("FAIL: boundary %llu Hz invalid conversion: mult=%llu max_delta=%llu",
				(unsigned long long)frequency,
				(unsigned long long)tb.conv.mult,
				(unsigned long long)limit);
			success=false;
			continue;
		}
		for(delta=limit-1;delta<=limit+1;delta++){
			clocksource_timebase folded=tb;
			uint64_t ns=clocksource_timebase_convert(&tb,delta,&frac);
			clocksource_timebase_fold(&folded,delta);
			if(ns<prev_ns){
				log_error("FAIL: boundary convert went backwards at %llu Hz: delta=%llu prev=%llu ns=%llu",
					(unsigned long long)frequency,
					(unsigned long long)delta,
					(unsigned long long)prev_ns,
					(unsigned long long)ns);
				success=false;
			}
			if(folded.nanoseconds<prev_fold){
				log_error("FAIL: boundary fold went backwards at %llu Hz: delta=%llu prev=%llu ns=%llu",
					(unsigned long long)frequency,
					(unsigned long long)delta,
					(unsigned long long)prev_fold,
					(unsigned long long)folded.nanoseconds);
				success=false;
			}
			prev_ns=ns;
			prev_fold=folded.nanoseconds;
		}
		read_limit=clocksource_timebase_convert(&tb,limit,NULL);
		step=tb;
		clocksource_timebase_fold(&step,limit+1ULL);
		if(step.nanoseconds<read_limit){
			log_error("FAIL: boundary read(D)/fold(D+1) went backwards at %llu Hz: read=%llu fold=%llu max_delta=%llu",
				(unsigned long long)frequency,
				(unsigned long long)read_limit,
				(unsigned long long)step.nanoseconds,
				(unsigned long long)limit);
			success=false;
		}
		step=tb;
		clocksource_timebase_fold(&step,limit);
		clocksource_timebase_fold(&step,1ULL);
		if(step.nanoseconds<read_limit){
			log_error("FAIL: boundary step fold went backwards at %llu Hz: read=%llu step=%llu",
				(unsigned long long)frequency,
				(unsigned long long)read_limit,
				(unsigned long long)step.nanoseconds);
			success=false;
		}
		rescaled=tb;
		clocksource_timebase_fold(&rescaled,limit+1ULL);
		{
			uint64_t before=rescaled.nanoseconds;
			clocksource_timebase_rescale(&rescaled,CLOCKSOURCE_TICK_HZ);
			if(rescaled.nanoseconds!=before||rescaled.nanoseconds<read_limit){
				log_error("FAIL: boundary rescale changed time at %llu Hz: before=%llu after=%llu read=%llu",
					(unsigned long long)frequency,
					(unsigned long long)before,
					(unsigned long long)rescaled.nanoseconds,
					(unsigned long long)read_limit);
				success=false;
			}
			clocksource_timebase_fold(&rescaled,1ULL);
			if(rescaled.nanoseconds<before){
				log_error("FAIL: boundary post-rescale fold went backwards at %llu Hz: before=%llu after=%llu",
					(unsigned long long)frequency,
					(unsigned long long)before,
					(unsigned long long)rescaled.nanoseconds);
				success=false;
			}
		}
	}
	return success;
}

static uint64_t deadline_probe_cycles;
static unsigned deadline_probe_calls;

static int deadline_probe_set(uint64_t cycles,clockevent_device*event){
	(void)event;
	deadline_probe_cycles=cycles;
	deadline_probe_calls++;
	return 0;
}

static bool clocksource_deadline_test(void){
	clockevent_device event={
		.name="private-event-50mhz",.frequency=50000000ULL,
		.min_delta=1,.max_delta=INT32_MAX,
		.set_next_event=deadline_probe_set,
	};
	clockevent_device fast={
		.name="private-event-20ghz",.frequency=20000000000ULL,
		.min_delta=1,.max_delta=UINT64_MAX,
		.set_next_event=deadline_probe_set,
	};
	clockevent_device qcom={
		.name="private-event-19m2hz",.frequency=19200000ULL,
		.min_delta=1,.max_delta=UINT64_MAX,
		.set_next_event=deadline_probe_set,
	};
	clockevent_cpu state={0};
	clocksource_timebase tb;
	uint64_t cycles;
	bool success=true;
	clockevent_configure(&event);
	if(!event.tick_cycles||!event.tick_ns||!event.arm_mult){
		log_error("FAIL: private clockevent configure failed");
		return false;
	}
	cycles=clockevent_deadline_cycles(&event,1000000000ULL,1250000000ULL);
	if(cycles!=12500000ULL){
		log_error("FAIL: private deadline 250ms at 50MHz cycles=%llu expected=12500000",
			(unsigned long long)cycles);
		success=false;
	}
	cycles=clockevent_deadline_cycles(&event,1000000000ULL,1000000001ULL);
	if(cycles!=1ULL){
		log_error("FAIL: private deadline ceil at 50MHz cycles=%llu expected=1",
			(unsigned long long)cycles);
		success=false;
	}
	cycles=clockevent_deadline_cycles(&event,1000000000ULL,1000000000ULL);
	if(cycles!=0){
		log_error("FAIL: private expired deadline cycles=%llu expected=0",
			(unsigned long long)cycles);
		success=false;
	}
	deadline_probe_cycles=0;
	deadline_probe_calls=0;
	clockevent_arm(&event,&state,1000000000ULL,1250000000ULL);
	if(deadline_probe_cycles!=12500000ULL||deadline_probe_calls!=1||
		state.armed_at!=1250000000ULL){
		log_error("FAIL: private clockevent arm cycles=%llu calls=%u armed_at=%llu",
			(unsigned long long)deadline_probe_cycles,deadline_probe_calls,
			(unsigned long long)state.armed_at);
		success=false;
	}
	clocksource_timebase_init(&tb,50000000ULL);
	clocksource_timebase_fold(&tb,50000000ULL);
	clocksource_timebase_rescale(&tb,1ULL);
	clocksource_timebase_fold(&tb,1ULL);
	if(tb.nanoseconds!=2000000000ULL||state.armed_at!=1250000000ULL){
		log_error("FAIL: private pending deadline changed across rate fold: ns=%llu armed_at=%llu",
			(unsigned long long)tb.nanoseconds,
			(unsigned long long)state.armed_at);
		success=false;
	}
	deadline_probe_cycles=0;
	clockevent_arm(&event,&state,2000000000ULL,1250000000ULL);
	if(deadline_probe_cycles!=1ULL){
		log_error("FAIL: private expired arming did not clamp to min_delta: cycles=%llu",
			(unsigned long long)deadline_probe_cycles);
		success=false;
	}
	clockevent_configure(&fast);
	cycles=clockevent_deadline_cycles(&fast,1000000000ULL,1000000001ULL);
	if(cycles!=20ULL){
		log_error("FAIL: private 20GHz 1ns deadline cycles=%llu expected=20",
			(unsigned long long)cycles);
		success=false;
	}
	clockevent_configure(&qcom);
	cycles=clockevent_deadline_cycles(&qcom,0,1000000000ULL);
	if(cycles!=19200000ULL){
		log_error("FAIL: private 19.2MHz 1s deadline cycles=%llu expected=19200000",
			(unsigned long long)cycles);
		success=false;
	}
	return success;
}

static bool clocksource_raw_counter_test(void){
	clocksource probe={
		.name="clocksource-raw-counter-probe",.read=inactive_probe_read,
		.frequency=19200000ULL,.rating=0,.mask_bits=64,
	};
	uint64_t before,after,frequency,delta;
	bool success=true;
	if(!source_before_fake->raw_counter)return true;
	frequency=clocksource_counter_frequency();
	if(frequency!=source_before_fake->frequency){
		log_error("FAIL: raw counter frequency=%llu expected=%llu",
			(unsigned long long)frequency,
			(unsigned long long)source_before_fake->frequency);
		return false;
	}
	__atomic_store_n(&inactive_probe_raw,UINT64_C(0xdeadbeef),__ATOMIC_RELAXED);
	before=clocksource_read_counter();
	if(clocksource_register(&probe)){
		log_error("FAIL: raw counter low-rating probe register failed");
		return false;
	}
	after=clocksource_read_counter();
	if(clocksource_counter_frequency()!=frequency||
		clocksource_get_current()!=source_before_fake||
		clocksource_frequency()!=source_before_fake->frequency){
		log_error("FAIL: raw counter changed with low-rating source");
		success=false;
	}
	delta=(after-before)&source_before_fake->mask;
	if(delta>frequency){
		log_error("FAIL: raw counter jumped with low-rating source: before=%llu after=%llu delta=%llu",
			(unsigned long long)before,(unsigned long long)after,
			(unsigned long long)delta);
		success=false;
	}
	if(clocksource_unregister(&probe)){
		log_error("FAIL: raw counter low-rating probe unregister failed");
		success=false;
	}
	return success;
}
#endif

static void clocksource_read_perf_probe(void){
	const unsigned iterations=100000;
	volatile uint64_t sink=0;
	clocksource*source=source_before_fake;
	uint64_t start,timer_ticks,raw_ticks;
	unsigned i;
	if(!source||!source->frequency)return;
	for(i=0;i<100;i++)sink+=timer_read_nanoseconds();
	start=clocksource_raw_cycles(source);
	for(i=0;i<iterations;i++)sink+=timer_read_nanoseconds();
	timer_ticks=(clocksource_raw_cycles(source)-start)&source->mask;
	start=clocksource_raw_cycles(source);
	for(i=0;i<iterations;i++)sink+=source->read(source);
	raw_ticks=(clocksource_raw_cycles(source)-start)&source->mask;
	log_info("clocksource read perf: iterations=%u timer_raw_ticks=%llu raw_read_ticks=%llu",
		iterations,(unsigned long long)timer_ticks,
		(unsigned long long)raw_ticks);
	(void)sink;
}

static int run(void){
	int failed=0;
	clocksource_watch watch;
	if(clocksource_wrap_test(0xffffffff,1,0xffffffff)!=
		0x100000001ULL)return EIO;
	if(clocksource_wrap_test(1,0xfffffffe,0xffffffff)!=
		0xfffffffeULL)return EIO;
	if(timer_timespec_ms(2,500000)!=2001)return EIO;
	if(timer_timespec_ms(INT64_MAX,999999999)!=UINT64_MAX)return EIO;
	if(timer_timeval_ms(INT64_MAX,999999)!=UINT64_MAX)return EIO;
	source_before_fake=clocksource_get_current();
	if(!source_before_fake)return EIO;
	if(timer_read_freq()!=CLOCKSOURCE_TICK_HZ){
		log_error("FAIL: timer_read_freq=%llu expected=%llu",
			(unsigned long long)timer_read_freq(),
			(unsigned long long)CLOCKSOURCE_TICK_HZ);
		failed=1;
	}
	if(clocksource_frequency()!=source_before_fake->frequency){
		log_error("FAIL: clocksource_frequency=%llu expected=%llu",
			(unsigned long long)clocksource_frequency(),
			(unsigned long long)source_before_fake->frequency);
		failed=1;
	}
	clocksource_watch_init(&watch,source_before_fake);
	if(!clocksource_watch_check(&watch,"start"))failed=1;
	if(!clocksource_max_rate_test())failed=1;
	if(!clocksource_watch_check(&watch,"max-rate validation"))failed=1;
	if(!clocksource_lock_freedom_test())failed=1;
	if(!clocksource_watch_check(&watch,"lock freedom"))failed=1;
#ifdef CONFIG_QCOM_SOC
	if(!clocksource_qcom_stats_test())failed=1;
	if(!clocksource_watch_check(&watch,"qcom-stats"))failed=1;
#endif
#if defined(CLOCKSOURCE_CONVERSION_API)
	if(!clocksource_conversion_test())failed=1;
	if(!clocksource_boundary_test())failed=1;
	if(!clocksource_deadline_test())failed=1;
	if(!clocksource_raw_counter_test())failed=1;
	if(!clocksource_watch_check(&watch,"private state"))failed=1;
#endif
	clocksource_read_perf_probe();
	if(!clocksource_watch_check(&watch,"end"))failed=1;
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(clocksource_wrap,"clocksource",
	"clocksource wraparound self test",run,SELFTEST_DEFAULT);
