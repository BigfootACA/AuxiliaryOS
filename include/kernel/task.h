#ifndef _KERNEL_TASK_H
#define _KERNEL_TASK_H
#ifdef __cplusplus
extern "C"{
#endif
typedef enum task_scope task_scope;
typedef enum task_state task_state;
typedef struct task task;

enum task_scope{
	TASK_KERN,
	TASK_USER,
};

enum task_state{
	TASK_RUNNING,
	TASK_UNINTERRUPT,
	TASK_SLEEP,
};

#if defined(HAVE_pid_t)&&defined(HAVE_size_t)&&defined(HAVE_cpu_context)
struct task{
	pid_t pid;
	list_ext*mem;
	char*name;
	void*stack;
	size_t stack_len;
	task_scope scope;
	task_state state;
	void*entrypoint;
	cpu_context ctx;
};
#define HAVE_task
#endif

#if defined(HAVE_task)
extern task*task_new(void);
#if defined(HAVE_runnable_t)
extern int task_init_kernel(task*task,char*name,runnable_t*entry,void*arg);
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
