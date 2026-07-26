#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<errno.h>
#include<list.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<kernel/memory.h>


pid_t _task_assign_pid(void){
	static pid_t pid=0;
	pid_t use;
	use=pid+1;
	if(pid>use)RET(ENOMEM);
	pid=use;
	return pid;
}

pid_t task_assign_pid(void){
	static spinlock lock;
	spinlock_lock(&lock);
	pid_t use=_task_assign_pid();
	spinlock_unlock(&lock);
	return use;
}

task*task_new(void){
	task*task;
	task=mm_mem_alloc(sizeof(struct task));
	if(unlikely(!task))EPRET(ENOMEM);
	task->pid=task_assign_pid();
	if(unlikely(task->pid)<=0)EPRET(ENOMEM);
	return task;
}

weak_func int arch_task_init_kernel(task*task,char*name,runnable_t*entry,void*arg){
	(void)task;
	(void)name;
	(void)entry;
	(void)arg;
	return 0;
}

int task_init_kernel(task*task,char*name,runnable_t*entry,void*arg){
	if(unlikely(!task))RET(EINVAL);
	if(unlikely(task->name||task->stack))RET(EINVAL);
	if(unlikely(!name))name="kthread";
	task->name=strdup(name);
	if(unlikely(!task->name))RET(ENOMEM);
	if(task->stack_len==0)
		task->stack_len=KERNEL_STACK_SIZE;
	if(WARN_WITH(
		task->stack_len%PAGE_SIZE!=0,
		"stack size misaligned"
	))RET(EINVAL);
	//list_free_all_def(task->mem);
	task->scope=TASK_KERN;
	task->state=TASK_SLEEP;
	task->mem=NULL;
	task->stack=mm_mem_alloc_align(PAGE_SIZE,task->stack_len);
	if(unlikely(!task->stack))RET(ENOMEM);
	return arch_task_init_kernel(task,name,entry,arg);
}
