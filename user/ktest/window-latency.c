/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<time.h>
#include<unistd.h>

#define WINDOW_LATENCY_WIDTH 1904U
#define WINDOW_LATENCY_HEIGHT 3040U
#define WINDOW_LATENCY_BYTES \
	((size_t)WINDOW_LATENCY_WIDTH*WINDOW_LATENCY_HEIGHT*4U)
#define WINDOW_LATENCY_PATH "/kernel/window/0"
#define WINDOW_LATENCY_TIMER_PERIOD_BOUND_MS 50U
typedef struct window_latency_clock{
	volatile uint64_t maximum;
	volatile uint64_t samples;
	volatile bool stop;
}window_latency_clock;

static uint64_t monotonic_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000U+(uint64_t)ts.tv_nsec/1000000U;
}

static uint64_t timer_irq_count_bus(int bus){
	ipcbus_result result={0};
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_view entries;
	uint64_t count=0;
	if(!args||ipcbus_value_set(args,"property",ipcbus_value_string("Interrupts"))||
		ipcbus_call_method(bus,"/kernel/system","Snapshot",args,&result)<0){
		ipcbus_value_free(args);
		return 0;
	}
	entries=ipcbus_view_get(result.value,"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		ipcbus_view counts=ipcbus_view_get(row,"counts");
		int64_t value;
		if(name&&strcmp(name,"arch_sys_timer")==0&&ipcbus_view_int(ipcbus_view_at(counts,0),&value)&&value>=0){
			count=(uint64_t)value;
			break;
		}
	}
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args);
	return count;
}

static void clock_worker(window_latency_clock*clock){
	struct timespec delay={.tv_sec=0,.tv_nsec=1000000};
	uint64_t previous=monotonic_ms();
	while(!clock->stop){
		uint64_t current,delta;
		nanosleep(&delay,NULL);
		current=monotonic_ms();
		delta=current-previous;
		previous=current;
		if(delta>clock->maximum)clock->maximum=delta;
		clock->samples++;
	}
}

static ipcbus_value*client_args(int64_t client){
	ipcbus_value*args=ipcbus_value_map();
	if(!args||ipcbus_value_set(args,"client",ipcbus_value_int(client))){
		ipcbus_value_free(args);
		return NULL;
	}
	return args;
}

static int result_int(const ipcbus_result*result,const char*key,int64_t*value){
	return result&&value&&ipcbus_view_int(ipcbus_view_get(result->value,key),value)?0:-1;
}

static bool timer_cadence_exceeded(uint64_t elapsed,uint64_t interrupts){
	return elapsed>=100U&&interrupts<elapsed/WINDOW_LATENCY_TIMER_PERIOD_BOUND_MS;
}

static uint64_t call_timed(
	int bus,const char*method,const ipcbus_value*args,ipcbus_result*result,
	int*status,int*latency_failures,uint64_t*timer_irqs_total
){
	uint64_t started=monotonic_ms();
	uint64_t interrupts=timer_irq_count_bus(bus);
	int r=ipcbus_call_method(bus,WINDOW_LATENCY_PATH,method,args,result);
	uint64_t elapsed=monotonic_ms()-started;
	if(status)*status=r?errno:result->status;
	interrupts=timer_irq_count_bus(bus)-interrupts;
	if(timer_irqs_total)*timer_irqs_total+=interrupts;
	printf("window-timer-latency: %s elapsed_ms=%llu timer_irqs=%llu status=%d errno=%d\n",
		method,(unsigned long long)elapsed,(unsigned long long)interrupts,
		r?errno:result->status,r?errno:0);
	if(latency_failures&&timer_cadence_exceeded(elapsed,interrupts)){
		printf("window-timer-latency: FAIL: %s timer IRQ cadence exceeded %u ms\n",
			method,WINDOW_LATENCY_TIMER_PERIOD_BOUND_MS);
		(*latency_failures)++;
	}
	return elapsed;
}

int main(int argc,char**argv){
	ipcbus_result result={0};
	ipcbus_value*args=NULL;
	int bus,fd=-1,r=0;
	int64_t client=0,id=0,birth=0,bo=0;
	int status=0,method_failures=0,latency_failures=0;
	uint64_t timer_irqs_total=0;
	void*memory=NULL;
	window_latency_clock*clock=MAP_FAILED;
	pid_t worker=-1;
	(void)argc;
	(void)argv;
	bus=ipcbus_create();
	if(bus<0){
		printf("window-timer-latency: skipped errno=%d\n",errno);
		return 0;
	}
	if(ipcbus_call_method(bus,WINDOW_LATENCY_PATH,"Open",NULL,&result)<0){
		printf("window-timer-latency: skipped Open errno=%d\n",errno);
		ipcbus_destroy(bus);
		return 0;
	}
	if(result_int(&result,"client",&client))r=EPROTO;
	ipcbus_result_release(bus,&result);
	if(r){
		printf("window-timer-latency: Open reply invalid\n");
		ipcbus_destroy(bus);
		return 1;
	}
	clock=mmap(NULL,sizeof(*clock),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
	if(clock==MAP_FAILED){
		printf("window-timer-latency: timer setup failed errno=%d\n",errno);
		goto out;
	}
	memset(clock,0,sizeof(*clock));
	worker=fork();
	if(worker==0){
		clock_worker(clock);
		_exit(0);
	}
	if(worker<0){
		printf("window-timer-latency: timer worker failed errno=%d\n",errno);
		r=errno?:EIO;
		goto stop;
	}
	args=client_args(client);
	if(!args){r=ENOMEM;goto stop;}
	ipcbus_value_set(args,"width",ipcbus_value_int(WINDOW_LATENCY_WIDTH));
	ipcbus_value_set(args,"height",ipcbus_value_int(WINDOW_LATENCY_HEIGHT));
	ipcbus_value_set(args,"format",ipcbus_value_int(WINDOW_FORMAT_RGBA8888));
	ipcbus_value_set(args,"visible",ipcbus_value_bool(false));
	call_timed(bus,"Create",args,&result,&status,&latency_failures,&timer_irqs_total);
	if(status)method_failures++;
	if(!result_int(&result,"id",&id))result_int(&result,"birth",&birth);
	else method_failures++;
	ipcbus_result_release(bus,&result);
	ipcbus_value_free(args),args=NULL;
	if(id){
		args=client_args(client);
		call_timed(bus,"Info",args,&result,&status,&latency_failures,&timer_irqs_total);
		if(status)method_failures++;
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args),args=NULL;
	}
	fd=ipcbus_shm_create("window-latency",WINDOW_LATENCY_BYTES,&memory);
	if(fd>=0){
		args=client_args(client);
		ipcbus_value_set(args,"width",ipcbus_value_int(WINDOW_LATENCY_WIDTH));
		ipcbus_value_set(args,"height",ipcbus_value_int(WINDOW_LATENCY_HEIGHT));
		ipcbus_value_set(args,"stride",ipcbus_value_int(WINDOW_LATENCY_WIDTH*4U));
		ipcbus_value_set(args,"format",ipcbus_value_int(WINDOW_FORMAT_RGBA8888));
		ipcbus_value_set(args,"shm",ipcbus_value_shm(fd,0,WINDOW_LATENCY_BYTES,true));
		call_timed(bus,"BoImport",args,&result,&status,&latency_failures,&timer_irqs_total);
		if(status)method_failures++;
		result_int(&result,"bo",&bo);
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args),args=NULL;
	}
	if(id){
		args=client_args(client);
		ipcbus_value_set(args,"full",ipcbus_value_bool(true));
		call_timed(bus,"Present",args,&result,&status,&latency_failures,&timer_irqs_total);
		if(status)method_failures++;
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args),args=NULL;
		args=client_args(client);
		ipcbus_value_set(args,"id",ipcbus_value_int(id));
		ipcbus_value_set(args,"birth",ipcbus_value_int(birth));
		call_timed(bus,"ManagerClaim",args,&result,&status,&latency_failures,&timer_irqs_total);
		if(status)method_failures++;
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args),args=NULL;
		args=client_args(client);
		ipcbus_value_set(args,"id",ipcbus_value_int(id));
		ipcbus_value_set(args,"birth",ipcbus_value_int(birth));
		call_timed(bus,"ManagerWindow",args,&result,&status,&latency_failures,&timer_irqs_total);
		if(status)method_failures++;
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args),args=NULL;
	}
	if(bo){
		args=client_args(client);
		ipcbus_value_set(args,"bo",ipcbus_value_int(bo));
		(void)ipcbus_call_method(bus,WINDOW_LATENCY_PATH,"BoRelease",args,&result);
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args),args=NULL;
	}
	if(memory)munmap(memory,WINDOW_LATENCY_BYTES);
	if(fd>=0)close(fd);
stop:
	if(args)ipcbus_value_free(args);
	if(worker>0){
		clock->stop=true;
		(void)kill(worker,SIGTERM);
		(void)waitpid(worker,NULL,0);
	}
	if(clock!=MAP_FAILED){
		printf("window-timer-latency: max_timer_gap_ms=%llu samples=%llu\n",
			(unsigned long long)clock->maximum,
			(unsigned long long)clock->samples);
		/* Cadence checks prove nothing when the monitor or the timer never ran. */
		if(worker>0&&(!clock->samples||!timer_irqs_total)){
			printf("window-timer-latency: FAIL: timer monitor made no progress\n");
			r=ETIMEDOUT;
		}
		munmap(clock,sizeof(*clock));
	}
out:
	args=client_args(client);
	if(args){
		(void)ipcbus_call_method(bus,WINDOW_LATENCY_PATH,"Destroy",args,&result);
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args);
	}
	args=client_args(client);
	if(args){
		(void)ipcbus_call_method(bus,WINDOW_LATENCY_PATH,"Close",args,&result);
		ipcbus_result_release(bus,&result);
		ipcbus_value_free(args);
	}
	ipcbus_destroy(bus);
	if(method_failures){
		printf("window-timer-latency: FAIL: %d IPCBUS methods\n",method_failures);
		r=EIO;
	}
	if(latency_failures)r=ETIMEDOUT;
	return r?1:0;
}
