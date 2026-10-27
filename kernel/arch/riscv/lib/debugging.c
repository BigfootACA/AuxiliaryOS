#include<defines.h>
typedef int log_level;
#include<kernel/core/debugging.h>
#include<kernel/task/context.h>
int stack_backtrace(int skip,uintn_t*buffer,size_t size){
	(void)skip;(void)buffer;(void)size;return 0;
}
int stack_backtrace_context(cpu_context*ctx,int skip,uintn_t*buffer,size_t size){
	(void)ctx;(void)skip;(void)buffer;(void)size;return 0;
}
void arch_exception_backtrace(log_level level,cpu_context*ctx){(void)level;(void)ctx;}
