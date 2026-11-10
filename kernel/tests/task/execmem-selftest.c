/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "execmem-test"
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/task/exec.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

#define READER_CODE 0x2200000
#define TEST_CODE   0x2210000
#define TEST_DATA   0x2220000
#define TEST_STACK  0x2230000

extern const char execmem_reader_start[],execmem_reader_end[];
typedef struct execmem_probe{ int reader;unsigned mode; }execmem_probe;

static int wait_signal(mm_struct*mm,unsigned offset,uint32_t expected){
	selftest_wait wait=selftest_wait_begin("execmem reader acknowledges the published code",__FILE__,__LINE__);
	for(;;){
		uint32_t value;
		int error=mm_copy_from_user(mm,&value,TEST_DATA+offset,sizeof(value));
		if(error)return error;
		if(value==expected){ mem_barrier();return 0; }
		selftest_wait_check(&wait,true,"offset=%u observed=%u expected=%u",offset,value,expected);
		task_yield();
	}
}

static int publish_test(void*data){
	execmem_probe*probe=data;
	mm_struct*mm=mm_new();
	task*reader=NULL;
	mm_pinned_region*pinned=NULL;
	bool started=false;
	int error=ENOMEM,code=0;
	exec_image image={0};
	if(!mm)return error;
	if(mm_map_area(mm,READER_CODE,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)||
		mm_map_area(mm,TEST_DATA,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)||
		mm_map_area(mm,TEST_STACK,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0))goto done;
	if(probe->mode==1){
		if(!(pinned=mm_pinned_alloc(0))||mm_map_pinned(mm,TEST_CODE,pinned,0,PAGE_SIZE,VM_READ|VM_WRITE))goto done;
	}else{
		error=mm_map_area(
			mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0
		);
		if(error) goto done;
	}
	size_t len=execmem_reader_end-execmem_reader_start;
	if(len>PAGE_SIZE||mm_copy_to_user(mm,READER_CODE,execmem_reader_start,len)||
		mm_protect_area(mm,READER_CODE,PAGE_SIZE,VM_READ|VM_EXEC))goto done;
	uint32_t signal[4]={0};
	if(mm_copy_to_user(mm,TEST_DATA,signal,sizeof(signal)))goto done;
	image=(exec_image){.mm=mm_ref(mm),.entry=READER_CODE,.stack=TEST_STACK+PAGE_SIZE,
		.args={TEST_DATA,TEST_CODE},.type=EXEC_EXECUTABLE};
	reader=user_task_create_image("execmem-reader",&image);
	if(!reader)goto done;
	if((error=task_bind_cpu(reader,probe->reader))||(error=task_start(reader)))goto done;
	started=true;
	if((error=wait_signal(mm,12,1)))goto done;
	for(unsigned i=1;i<=32;i++){
		uint32_t words[]={0x52800000|(i<<5),0xd65f03c0};
		if(probe->mode==2){
			error=mm_protect_area(mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_WRITE);
			if(!error) error=mm_zero_user(mm,TEST_CODE,sizeof(words));
			if(!error) error=mm_write_user(mm,TEST_CODE,words,sizeof(words));
			if(!error) error=mm_protect_area(mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_EXEC);
			if(error) break;
		}else if(pinned){
			if((error=mm_protect_pinned(mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_WRITE)))break;
			memcpy(mm_pinned_data(pinned),words,sizeof(words));
			if((error=mm_protect_pinned(mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_EXEC)))break;
		}else if((error=mm_protect_area(mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_WRITE))||
			(error=mm_copy_to_user(mm,TEST_CODE,words,sizeof(words)))||
			(error=mm_protect_area(mm,TEST_CODE,PAGE_SIZE,VM_READ|VM_EXEC)))break;
		mem_barrier();
		if((error=mm_copy_to_user(mm,TEST_DATA,&i,sizeof(i))))break;
		if((error=wait_signal(mm,8,i)))break;
		uint32_t result;
		error=mm_copy_from_user(mm,&result,TEST_DATA+4,sizeof(result));
		if(!error&&result!=i)error=EIO;
		if(error)break;
	}
done:
	if(started){
		uint32_t stop=UINT32_MAX;
		mm_copy_to_user(mm,TEST_DATA,&stop,sizeof(stop));
		mem_barrier();
		int joined=selftest_task_join(reader,&code);
		if(!error)error=joined?joined:code;
	}else if(reader)user_task_discard(reader);
	exec_image_discard(&image);
	mm_unref(mm);
	mm_pinned_unref(pinned);
	return error;
}

static int execmem_selftest(void){
	int first=-1,second=-1;
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING){
			if(first<0)first=(int)i;else{ second=(int)i;break; }
		}
	if(second<0)return ENODEV;
	for(unsigned mode=0;mode<3;mode++){
		execmem_probe probe={.reader=second,.mode=mode};
		task*writer=task_create_kernel_ex("execmem-publisher",publish_test,&probe,TASK_PRIORITY_DEFAULT,false);
		if(!writer)return ENOMEM;
		int error=task_bind_cpu(writer,first),code=0;
		if(!error)error=task_start(writer);
		if(error){ task_free(writer);return error; }
		error=selftest_task_join(writer,&code);
		if(!error)error=code;
		const char*name=mode==2?"kernel-write":mode==1?"pinned":"SMP";
		log_info("execmem %s self test done: %u passed, %u failed",name,error?0:32,error?1:0);
		if(error)return error;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(execmem,"execmem","cross-CPU user code publication",execmem_selftest,SELFTEST_ALLOW_ENODEV);
