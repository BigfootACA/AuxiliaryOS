#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/memory.h>
#include<kernel/task/environment.h>

task_environment*task_environment_new(char*const strings[]){
	size_t length=0,offset=0;
	if(strings)for(size_t index=0;strings[index];index++){
		size_t size=strlen(strings[index])+1;
		if(size>SIZE_MAX-sizeof(task_environment)-length){errno=E2BIG;return NULL;}
		length+=size;
	}
	task_environment*env=kvmalloc(sizeof(*env)+length);
	if(!env)return NULL;
	env->refs=1;
	env->length=length;
	if(strings)for(size_t index=0;strings[index];index++){
		size_t size=strlen(strings[index])+1;
		memcpy(env->data+offset,strings[index],size);
		offset+=size;
	}
	return env;
}

task_environment*task_environment_get(task_environment*env){
	if(env)__atomic_add_fetch(&env->refs,1,__ATOMIC_RELAXED);
	return env;
}

void task_environment_put(task_environment*env){
	if(env&&__atomic_sub_fetch(&env->refs,1,__ATOMIC_ACQ_REL)==0)kvfree(env);
}
