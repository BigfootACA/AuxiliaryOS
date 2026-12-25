/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm KPSS/APSS watchdog, adapted from Linux qcom-wdt.c. */

#define TAG "qcom-wdt"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<stdio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/core/reboot.h>
#include<kernel/soc/watchdog.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/context.h>
#include<kernel/tty/serial.h>
#include<platform.h>

enum qcom_wdt_reg{
	QCOM_WDT_RST,QCOM_WDT_EN,QCOM_WDT_STS,
	QCOM_WDT_BARK_TIME,QCOM_WDT_BITE_TIME,QCOM_WDT_REG_COUNT,
};

#define QCOM_WDT_ENABLE BIT(0)
#define QCOM_WDT_EXPIRED BIT(0)
#define QCOM_WDT_DEFAULT_TIMEOUT 30U
#define QCOM_WDT_RESTART_MS 128U
#define QCOM_WDT_TRACE_SGI 15U

typedef struct qcom_wdt_cpu_sample{
	uint64_t pc,lr,state;
	unsigned depth;
	int pid;
	unsigned generation;
}qcom_wdt_cpu_sample;

static qcom_wdt_cpu_sample qcom_wdt_samples[64];
static unsigned qcom_wdt_generation;
static bool qcom_wdt_trace_ipi_ready;

static bool qcom_wdt_sample_cpu(unsigned irq,void*arg){
	cpu*c=cpu_get_current();
	(void)irq,(void)arg;
	if(!c||c->index>=ARRAYLEN(qcom_wdt_samples)||!c->irq_frame)return false;
	qcom_wdt_cpu_sample*sample=&qcom_wdt_samples[c->index];
	unsigned generation=__atomic_load_n(&qcom_wdt_generation,__ATOMIC_ACQUIRE);
	if(!generation)return false;
#if defined(__aarch64__)
	sample->pc=c->irq_frame->arm64.elr;
	sample->lr=c->irq_frame->arm64.lr;
	sample->state=c->irq_frame->arm64.spsr;
#else
	return false;
#endif
	sample->depth=c->atomic_depth;
	sample->pid=c->task?(int)c->task->pid:-1;
	__atomic_store_n(&sample->generation,generation,__ATOMIC_RELEASE);
	return true;
}

static void qcom_wdt_dump_cpus(void){
	uint64_t mask=0,received=0;
	char line[224];
	__atomic_add_fetch(&qcom_wdt_generation,1,__ATOMIC_RELEASE);
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c->status==CPU_RUNNING&&c->index<64U)mask|=ULL(1)<<c->index;
	}
	if(qcom_wdt_trace_ipi_ready&&mask)(void)irq_send_ipi(QCOM_WDT_TRACE_SGI,mask);
	for(unsigned spin=0;spin<10000U;spin++){
		for(unsigned i=0;i<64U;i++)if((mask&(ULL(1)<<i))&&
		__atomic_load_n(&qcom_wdt_samples[i].generation,__ATOMIC_ACQUIRE)==qcom_wdt_generation)
			received|=ULL(1)<<i;
		if(received==mask)break;
		cpu_relax();
	}
	for(unsigned i=0;i<64U;i++)if(mask&(ULL(1)<<i)){
		qcom_wdt_cpu_sample*sample=&qcom_wdt_samples[i];
		int length;
		if(received&(ULL(1)<<i))length=snprintf(line,sizeof(line),
			"WARN: watchdog CPU %u live PC %#"FMT_H64" LR %#"FMT_H64" SPSR %#"FMT_H64" pid %d depth %u\n",
			i,sample->pc,sample->lr,sample->state,sample->pid,sample->depth);
		else length=snprintf(line,sizeof(line),"WARN: watchdog CPU %u running: PC/LR unavailable, no diagnostic IPI response\n",i);
		if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
	}
}

typedef struct qcom_wdt_match_data{
	uint32_t offset[QCOM_WDT_REG_COUNT];
	uint32_t max_tick_count;
	bool pretimeout;
}qcom_wdt_match_data;

typedef struct qcom_wdt{
	device*dev;
	uint8_t*base;
	const qcom_wdt_match_data*layout;
	clk*clock;
	uint64_t rate;
	unsigned bark_irq;
	bool bark_irq_registered;
	unsigned reboot_registered;
	unsigned bark_pending,bark_cpu;
	watchdog_pretimeout diagnostic;
	bool diagnostic_registered;
	watchdog_device watchdog;
}qcom_wdt;

static const qcom_wdt_match_data qcom_wdt_apcs_tmr={
	.offset={0x38U,0x40U,0x44U,0x4cU,0x5cU},
	.max_tick_count=0x10000000U,
	.pretimeout=false,
};

static const qcom_wdt_match_data qcom_wdt_kpss={
	.offset={0x04U,0x08U,0x0cU,0x10U,0x14U},
	.max_tick_count=0x000fffffU,
	.pretimeout=true,
};

static uint32_t qcom_wdt_read(qcom_wdt*wdt,enum qcom_wdt_reg reg){
	return mmio_read32(wdt->base+wdt->layout->offset[reg]);
}

static void qcom_wdt_write(qcom_wdt*wdt,enum qcom_wdt_reg reg,uint32_t value){
	mmio_write32(wdt->base+wdt->layout->offset[reg],value);
}

static uint32_t qcom_wdt_ticks(qcom_wdt*wdt,uint32_t seconds){
	uint64_t ticks=(uint64_t)seconds*wdt->rate;
	return (uint32_t)MIN(ticks,(uint64_t)wdt->layout->max_tick_count);
}

static void qcom_wdt_program(qcom_wdt*wdt,uint32_t timeout,bool enable){
	uint32_t pretimeout=wdt->bark_irq_registered&&timeout>1U?1U:0U;
	qcom_wdt_write(wdt,QCOM_WDT_EN,0);
	mem_barrier();
	qcom_wdt_write(wdt,QCOM_WDT_RST,1);
	mem_barrier();
	qcom_wdt_write(wdt,QCOM_WDT_BARK_TIME,qcom_wdt_ticks(wdt,timeout-pretimeout));
	mem_barrier();
	qcom_wdt_write(wdt,QCOM_WDT_BITE_TIME,qcom_wdt_ticks(wdt,timeout));
	mem_barrier();
	if(enable)qcom_wdt_write(wdt,QCOM_WDT_EN,QCOM_WDT_ENABLE);
	mem_barrier();
	if(enable&&wdt->bark_irq_registered)irq_enable(wdt->bark_irq);
}

static int qcom_wdt_start(watchdog_device*watchdog){
	qcom_wdt*wdt=container_of(watchdog,qcom_wdt,watchdog);
	qcom_wdt_program(wdt,watchdog->timeout,true);
	uint32_t enable=qcom_wdt_read(wdt,QCOM_WDT_EN);
	dev_debug(wdt->dev,"watchdog armed: enable %#x bark %#x bite %#x rate %"FMT_U64,
		enable,qcom_wdt_read(wdt,QCOM_WDT_BARK_TIME),qcom_wdt_read(wdt,QCOM_WDT_BITE_TIME),wdt->rate);
	if(!(enable&QCOM_WDT_ENABLE))return EIO;
	return 0;
}

static int qcom_wdt_stop(watchdog_device*watchdog){
	qcom_wdt*wdt=container_of(watchdog,qcom_wdt,watchdog);
	qcom_wdt_write(wdt,QCOM_WDT_EN,0);
	return 0;
}

static int qcom_wdt_ping(watchdog_device*watchdog){
	qcom_wdt*wdt=container_of(watchdog,qcom_wdt,watchdog);
	qcom_wdt_write(wdt,QCOM_WDT_RST,1);
	return 0;
}

static int qcom_wdt_set_timeout(watchdog_device*watchdog,uint32_t seconds){
	qcom_wdt*wdt=container_of(watchdog,qcom_wdt,watchdog);
	if(seconds<watchdog->min_timeout||seconds>watchdog->max_timeout)return ERANGE;
	watchdog->timeout=seconds;
	if(watchdog->running)qcom_wdt_program(wdt,seconds,true);
	return 0;
}

static const watchdog_ops qcom_wdt_ops={
	.start=qcom_wdt_start,
	.stop=qcom_wdt_stop,
	.ping=qcom_wdt_ping,
	.set_timeout=qcom_wdt_set_timeout,
};

static bool qcom_wdt_bark(unsigned irq,void*arg){
	qcom_wdt*wdt=arg;
	(void)irq;
	if(!wdt)return false;
	cpu*c=cpu_get_current();
	__atomic_store_n(&wdt->bark_cpu,c?(unsigned)c->index:UINT_MAX,__ATOMIC_RELAXED);
	__atomic_add_fetch(&wdt->bark_pending,1,__ATOMIC_RELEASE);
	(void)watchdog_pretimeout_notify();
	return true;
}

static int qcom_wdt_diagnostic(void*arg){
	qcom_wdt*wdt=arg;
	unsigned count=__atomic_exchange_n(&wdt->bark_pending,0,__ATOMIC_ACQ_REL);
	if(!count)return 0;
	char line[128];
	int length=snprintf(line,sizeof(line),"WARN: watchdog %s: %u bark events, last CPU %u\n",
		wdt->dev->id,count,__atomic_load_n(&wdt->bark_cpu,__ATOMIC_RELAXED));
	if(length>0){
		(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
		log_print(LOG_WARNING,line);
	}
	qcom_wdt_dump_cpus();
	return 0;
}

static void qcom_wdt_reboot(kern_reboot_notify_data*data){
	qcom_wdt*wdt=data?data->data:NULL;
	if(!wdt)return;
	__atomic_store_n(&wdt->watchdog.supervisor_stop,true,__ATOMIC_RELEASE);
	watchdog_reboot_operation operation=watchdog_reboot_action(data->mode,
		data->priority>=REBOOT_PRIO_POST,data->flags);
	if(operation==WDOG_REBOOT_KEEP)return;
	qcom_wdt_write(wdt,QCOM_WDT_EN,0);
	if(operation==WDOG_REBOOT_RESTART){
		uint32_t ticks=(uint32_t)MAX(wdt->rate*QCOM_WDT_RESTART_MS/1000U,1U);
		qcom_wdt_write(wdt,QCOM_WDT_RST,1);
		qcom_wdt_write(wdt,QCOM_WDT_BARK_TIME,ticks);
		qcom_wdt_write(wdt,QCOM_WDT_BITE_TIME,ticks);
		qcom_wdt_write(wdt,QCOM_WDT_EN,QCOM_WDT_ENABLE);
	}
	mem_barrier();
}

static const uint64_t qcom_wdt_reboot_priorities[]={REBOOT_PRIO_ACTION-1U,REBOOT_PRIO_POST};

static bool qcom_wdt_has_interrupt(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	return tree&&(fdt_getprop(tree,dev->of.node,"interrupts",NULL)||
		fdt_getprop(tree,dev->of.node,"interrupts-extended",NULL));
}

static int qcom_wdt_cleanup(qcom_wdt*wdt){
	int r;
	if(!wdt)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(qcom_wdt_reboot_priorities);i++)if(wdt->reboot_registered&BIT(i)){
		r=kern_reboot_notify_unregister(qcom_wdt_reboot_priorities[i],qcom_wdt_reboot,wdt);
		if(r&&r!=ENOENT)return r;
		wdt->reboot_registered&=~BIT(i);
	}
	if(wdt->bark_irq_registered){
		irq_disable(wdt->bark_irq);
		r=irq_unregister_handler(wdt->bark_irq,qcom_wdt_bark,wdt);
		if(r&&r!=ENOENT)return r;
		wdt->bark_irq_registered=false;
	}
	if(wdt->diagnostic_registered){
		r=watchdog_pretimeout_unregister(&wdt->diagnostic);
		if(r&&r!=ENOENT)return r;
		wdt->diagnostic_registered=false;
	}
	if(wdt->clock)clk_disable_unprepare(wdt->clock);
	clk_put(wdt->clock),wdt->clock=NULL;
	return 0;
}

static int qcom_wdt_remove(device*dev){
	qcom_wdt*wdt=dev?dev->data:NULL;
	int r;
	if(!wdt)return EINVAL;
	if(wdt->watchdog.registered){
		if((r=watchdog_stop(&wdt->watchdog))!=0)return r;
		if((r=watchdog_unregister(&wdt->watchdog))!=0)return r;
	}
	return qcom_wdt_cleanup(wdt);
}

static int qcom_wdt_probe(device*dev){
	qcom_wdt*wdt;
	uint32_t cpu_offset=0,timeout=QCOM_WDT_DEFAULT_TIMEOUT;
	uint32_t enable,status,bark_time,bite_time;
	uint32_t highest_offset;
	irq_type irq_type;
	bool running,expired;
	int r;
	if(unlikely(!dev||!(wdt=dev->data)||!dev->of.match||!(wdt->layout=dev->of.match->data)||!dev->res))return EINVAL;
	wdt->dev=dev;
	(void)of_read_u32(&dev->of,"cpu-offset",&cpu_offset);
	highest_offset=wdt->layout->offset[QCOM_WDT_BITE_TIME];
	if(cpu_offset>dev->res->length||highest_offset+sizeof(uint32_t)>dev->res->length-cpu_offset)
		return ERANGE;
	wdt->base=(uint8_t*)(uintptr_t)dev->res->base+cpu_offset;
	wdt->clock=clk_get_index(dev,0);
	if(wdt->clock){
		if((r=clk_prepare_enable(wdt->clock))!=0)goto fail;
		wdt->rate=clk_get_rate(wdt->clock);
	}else if(of_is_compatible(&dev->of,"qcom,msm-watchdog"))wdt->rate=32765U;
	else return errno?:EPROBE_DEFER;
	if(!wdt->rate||wdt->rate>wdt->layout->max_tick_count){
		r=EINVAL;
		goto fail;
	}
	if(wdt->layout->pretimeout&&qcom_wdt_has_interrupt(dev)){
		r=of_irq_get(&dev->of,0,&wdt->bark_irq,&irq_type);
		if(!r){
			if(irq_type==IRQ_TYPE_NONE)irq_type=IRQ_TYPE_EDGE_RISING;
			r=irq_set_type(wdt->bark_irq,irq_type);
			if(r&&r!=ENOTSUP)goto fail;
			r=irq_register(wdt->bark_irq,qcom_wdt_bark,wdt,"qcom-wdt-bark");
			if(r&&!of_is_compatible(&dev->of,"qcom,msm-watchdog"))goto fail;
			wdt->bark_irq_registered=!r;
		}else if(!of_is_compatible(&dev->of,"qcom,msm-watchdog"))goto fail;
	}
	wdt->watchdog=(watchdog_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qcom_wdt_ops,
		.min_timeout=1,
		.max_timeout=(uint32_t)(wdt->layout->max_tick_count/wdt->rate),
	};
	if(of_read_u32(&dev->of,"timeout-sec",&timeout))timeout=QCOM_WDT_DEFAULT_TIMEOUT;
	wdt->watchdog.timeout=MIN(MAX(timeout,wdt->watchdog.min_timeout),wdt->watchdog.max_timeout);
	enable=qcom_wdt_read(wdt,QCOM_WDT_EN);
	status=qcom_wdt_read(wdt,QCOM_WDT_STS);
	bark_time=qcom_wdt_read(wdt,QCOM_WDT_BARK_TIME);
	bite_time=qcom_wdt_read(wdt,QCOM_WDT_BITE_TIME);
	running=!!(enable&QCOM_WDT_ENABLE);
	expired=!!(status&QCOM_WDT_EXPIRED);
	dev_debug(dev,"watchdog boot state: enable %#x status %#x bark %#x bite %#x",enable,status,bark_time,bite_time);
	if(running)wdt->watchdog.options|=WDOG_ACTIVE;
	if((r=watchdog_register(&wdt->watchdog))!=0)goto fail;
	for(unsigned i=0;i<ARRAY_SIZE(qcom_wdt_reboot_priorities);i++){
		if((r=kern_reboot_notify_register(qcom_wdt_reboot_priorities[i],qcom_wdt_reboot,wdt))!=0){
			(void)watchdog_stop(&wdt->watchdog);
			(void)watchdog_unregister(&wdt->watchdog);
			goto fail;
		}
		wdt->reboot_registered|=BIT(i);
	}
	wdt->diagnostic=(watchdog_pretimeout){.dump=qcom_wdt_diagnostic,.data=wdt};
	if((r=watchdog_pretimeout_register(&wdt->diagnostic))!=0){
		(void)watchdog_stop(&wdt->watchdog);
		(void)watchdog_unregister(&wdt->watchdog);
		goto fail;
	}
	wdt->diagnostic_registered=true;
	if(wdt->bark_irq_registered){
		if(!qcom_wdt_trace_ipi_ready&&irq_register(QCOM_WDT_TRACE_SGI,qcom_wdt_sample_cpu,NULL,"watchdog-cpu-snapshot")==0){
			irq_enable(QCOM_WDT_TRACE_SGI);
			qcom_wdt_trace_ipi_ready=true;
		}
		irq_enable(wdt->bark_irq);
		dev_debug(dev,"watchdog bark IRQ %u enabled, CPU snapshot IPI %u",wdt->bark_irq,qcom_wdt_trace_ipi_ready);
	}
	dev_info(
		dev,
		"Qualcomm watchdog at %"FMT_U64" Hz (%u second max)%s%s",
		wdt->rate,wdt->watchdog.max_timeout,running?", already running":"",expired?", previous reset":""
	);
	return 0;
fail:
	return qcom_wdt_cleanup(wdt)?:r;
}

#define QCOM_APSS_WDT(_soc) {"qcom,apss-wdt-" _soc,&qcom_wdt_kpss}
#define QCOM_KPSS_WDT(_soc) {"qcom,kpss-wdt-" _soc,&qcom_wdt_apcs_tmr}

static of_match qcom_wdt_matches[]={
	QCOM_APSS_WDT("glymur"),QCOM_APSS_WDT("ipq5018"),
	QCOM_APSS_WDT("ipq5332"),QCOM_APSS_WDT("ipq5424"),
	QCOM_APSS_WDT("ipq9574"),QCOM_APSS_WDT("kaanapali"),
	QCOM_APSS_WDT("msm8226"),QCOM_APSS_WDT("msm8974"),
	QCOM_APSS_WDT("msm8994"),QCOM_APSS_WDT("qcm2290"),
	QCOM_APSS_WDT("qcs404"),QCOM_APSS_WDT("qcs615"),
	QCOM_APSS_WDT("qcs8300"),QCOM_APSS_WDT("sa8255p"),
	QCOM_APSS_WDT("sa8775p"),QCOM_APSS_WDT("sc7180"),
	QCOM_APSS_WDT("sc7280"),QCOM_APSS_WDT("sc8180x"),
	QCOM_APSS_WDT("sc8280xp"),QCOM_APSS_WDT("sdm845"),
	QCOM_APSS_WDT("sdx55"),QCOM_APSS_WDT("sdx65"),
	QCOM_APSS_WDT("sm6115"),QCOM_APSS_WDT("sm6350"),
	QCOM_APSS_WDT("sm8150"),QCOM_APSS_WDT("sm8250"),
	QCOM_APSS_WDT("x1e80100"),
	{"qcom,msm-watchdog",&qcom_wdt_kpss},
	{"qcom,kpss-wdt-ipq4019",&qcom_wdt_kpss},
	QCOM_KPSS_WDT("apq8064"),QCOM_KPSS_WDT("ipq8064"),
	QCOM_KPSS_WDT("mdm9615"),QCOM_KPSS_WDT("msm8960"),
	{"qcom,kpss-wdt",&qcom_wdt_kpss},
	{"qcom,kpss-timer",&qcom_wdt_apcs_tmr},
	{"qcom,scss-timer",&qcom_wdt_apcs_tmr},
	{NULL,NULL},
};

static driver qcom_wdt_driver={
	.id="qcom-wdt",
	.name="Qualcomm KPSS/APSS watchdog",
	.type=DRIVER_WATCHDOG,
	.data_size=sizeof(qcom_wdt),
	.probe=qcom_wdt_probe,
	.remove=qcom_wdt_remove,
	.of=qcom_wdt_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_wdt_driver);
