/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../../include/stdc/script-sys.h"
#include"../../../libs/tinycc/upstream/libtcc.h"
#include<stdarg.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static int marker;
static int bridge(sys_context*c,const char*name,size_t n,sys_value*const*a,sys_value**out){
	(void)a;
	if(c!=(sys_context*)&marker||strcmp(name,"compiler-test")||n)return -1;
	*out=(sys_value*)c;return 0;
}
static sys_api_v1 api={.version=SYS_ABI_VERSION,.size=sizeof(sys_api_v1),.call=bridge};
static double host_sum(int n,...){
	va_list args;double sum=0;
	va_start(args,n);
	for(int i=0;i<n;i++)sum+=va_arg(args,double);
	va_end(args);return sum;
}
static long double host_quad(long double x){ return x*2.0L; }
static int64_t host_integer(int64_t x){ return x; }
static int host_callback(int(*fn)(int)){ return fn(91); }

int main(int argc,char**argv){
	if(argc!=4)return 2;
	FILE*f=fopen(argv[3],"rb");
	if(!f)return 2;
	char source[8192];
	size_t n=fread(source,1,sizeof(source)-1,f);
	bool ok=!ferror(f)&&feof(f);fclose(f);source[n]=0;
	if(!ok)return 2;
	TCCState*t=tcc_new();
	if(!t)return 2;
	tcc_set_options(t,"-nostdlib -nostdinc -std=c11");
	tcc_define_symbol(t,"USER","1");
	tcc_add_sysinclude_path(t,argv[1]);
	int result=1;
	if(tcc_set_output_type(t,TCC_OUTPUT_MEMORY)<0||tcc_compile_string(t,source)<0)goto done;
#define SYMBOL(x) if(tcc_add_symbol(t,#x,&x)<0)goto done
	SYMBOL(host_sum);SYMBOL(host_quad);SYMBOL(host_integer);SYMBOL(host_callback);
	SYMBOL(memset);SYMBOL(memcpy);SYMBOL(memmove);
	SYMBOL(abort);
#undef SYMBOL
	if(tcc_add_symbol(t,"sys",&api)<0||tcc_add_file(t,argv[2])<0||tcc_relocate(t)<0)goto done;
	int(*entry)(sys_context*)=tcc_get_symbol(t,"script_main");
	if(entry){
		api.version++;
		if(entry((sys_context*)&marker)!=1)goto done;
		api.version--;api.size--;
		if(entry((sys_context*)&marker)!=1)goto done;
		api.size++;
		result=entry((sys_context*)&marker);
	}
done:
	tcc_delete(t);
	printf("compiler ABI: %s (%d)\n",result?"FAIL":"ok",result);
	return result?1:0;
}
