/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mm-str-copy-selftest"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/vma.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/exec.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

#define STR_ADDRESS 0x1500000

typedef struct str_copy_probe{
	const char*source;
	size_t length;
	size_t reads;
	bool delegated;
}str_copy_probe;

static str_copy_probe str_probe;

static int delegated_memory_access(exec_binding*binding,task*owner,mm_struct*mm,const exec_memory_access*access){
	const char*source;
	(void)binding;
	(void)owner;
	(void)mm;
	if(
		access->operation!=EXEC_MEMORY_READ||access->size!=1||
		access->address<STR_ADDRESS||access->address-STR_ADDRESS>=str_probe.length
	)
		return EINVAL;
	source=str_probe.source;
	str_probe.reads++;
	*(char*)access->buffer=source[access->address-STR_ADDRESS];
	return 0;
}

static void binding_release(exec_binding*binding,task*owner){
	(void)binding;
	(void)owner;
}

static int copy_case(
	mm_struct*mm,bool use_binding,size_t len,const char*source,const char*description
){
	static const exec_binding_ops ops={.release=binding_release,.memory_access=delegated_memory_access};
	exec_binding binding={.ops=&ops};
	char output[17],expected[17];
	cpu*current=cpu_get_current();
	task*owner=current?current->task:NULL;
	exec_binding*saved_binding=owner?owner->exec_binding:NULL;
	unsigned expected_reads=use_binding?len:0;
	int expected_result;
	int result;
	memset(output,0xa5,sizeof(output));
	memcpy(expected,source,len);
	if(use_binding&&owner)owner->exec_binding=&binding;
	str_probe=(str_copy_probe){.source=source,.length=len,.delegated=use_binding};
	result=mm_copy_str_from_user(mm,output,STR_ADDRESS,len);
	if(use_binding&&owner)owner->exec_binding=saved_binding;
	expected_result=memchr(source,0,len)?0:ENAMETOOLONG;
	if(use_binding&&!owner)return ENOTSUP;
	if(use_binding&&!expected_result)
		expected_reads=(size_t)((char*)memchr(source,0,len)-source)+1;
	if(str_probe.reads!=expected_reads){
		log_error("FAIL: %s made %u delegated reads, expected %u",
			description,(unsigned)str_probe.reads,expected_reads);
		return EIO;
	}
	if(result!=expected_result){
		log_error("FAIL: %s returned %d, expected %d",description,result,expected_result);
		return EIO;
	}
	size_t output_len=expected_result?len:(size_t)((char*)memchr(source,0,len)-source+1);
	if(memcmp(output,source,output_len)){
		log_error("FAIL: %s copied %zu bytes incorrectly",description,output_len);
		return EIO;
	}
	for(size_t i=output_len;i<sizeof(output);i++)if((uint8_t)output[i]!=0xa5){
		log_error("FAIL: %s wrote beyond its expected string",description);
		return EIO;
	}
	return 0;
}

static int mm_str_copy_selftest(void){
	static const char one[]={0};
	static const char one_nonzero[]={'a'};
	static const char early_nul[]={'a','b',0,'x','x'};
	static const char exact[]={'a','b','c','d','e','f','g','h','i','j','k','l','m','n','o',0};
	static const char overflow[]={'a','b','c','d','e'};
	mm_struct*mm=mm_new();
	int r=0;
	if(!mm)return ENOMEM;
	if((r=mm_map_area(mm,STR_ADDRESS,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)))goto done;
	if((r=mm_write_user(mm,STR_ADDRESS,one,sizeof(one))))goto done;
	if((r=copy_case(mm,true,1,one,"delegated length one NUL")))goto done;
	if((r=copy_case(mm,false,1,one,"ordinary length one NUL")))goto done;
	if((r=mm_write_user(mm,STR_ADDRESS,one_nonzero,sizeof(one_nonzero))))goto done;
	if((r=copy_case(mm,true,1,one_nonzero,"delegated length one overflow")))goto done;
	if((r=copy_case(mm,false,1,one_nonzero,"ordinary length one overflow")))goto done;
	if((r=mm_write_user(mm,STR_ADDRESS,early_nul,5)))goto done;
	if((r=copy_case(mm,true,5,early_nul,"delegated early NUL")))goto done;
	if((r=copy_case(mm,false,5,early_nul,"ordinary early NUL")))goto done;
	if((r=mm_write_user(mm,STR_ADDRESS,exact,sizeof(exact))))goto done;
	if((r=copy_case(mm,true,sizeof(exact),exact,"delegated exact limit")))goto done;
	if((r=copy_case(mm,false,sizeof(exact),exact,"ordinary exact limit")))goto done;
	if((r=mm_write_user(mm,STR_ADDRESS,overflow,sizeof(overflow))))goto done;
	if((r=copy_case(mm,true,sizeof(overflow),overflow,"delegated missing terminator")))goto done;
	if((r=copy_case(mm,false,sizeof(overflow),overflow,"ordinary missing terminator")))goto done;
done:
	mm_unref(mm);
	return r;
}

REGISTER_DRIVER_SELFTEST(mm_str_copy,"mm-str-copy","user string copy contract",mm_str_copy_selftest,SELFTEST_DEFAULT);
