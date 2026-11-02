#ifndef KERNEL_TASK_ENVIRONMENT_H
#define KERNEL_TASK_ENVIRONMENT_H

#include<stddef.h>

typedef struct task_environment{
	unsigned refs;
	size_t length;
	char data[];
}task_environment;

extern task_environment*task_environment_new(char*const strings[]);
extern task_environment*task_environment_get(task_environment*env);
extern void task_environment_put(task_environment*env);

#endif
