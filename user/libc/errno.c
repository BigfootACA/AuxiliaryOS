#include<defines.h>

weak_func int log_trace_errno(int err,const char*file,int line,const char*func){
	(void)err;
	(void)file;
	(void)line;
	(void)func;
	return err;
}
