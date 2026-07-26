#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<list.h>
#include<context.h>
#include<kernel/kernel.h>
#include<kernel/context.h>
#include<kernel/task.h>


int arch_task_init_kernel(task*task,char*name,runnable_t*entry,void*arg){
	(void)name;
	memset(&task->ctx,0,sizeof(task->ctx));
	task->entrypoint=entry;
	task->ctx.arch=ARCH_ARM64;
	task->ctx.arm64.x0=(uint64_t)arg;	
	return 0;
}
