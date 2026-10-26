/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* POSIX dlfcn wrappers over the running dynamic linker. */

#include<dlfcn.h>
#include<link.h>

extern void*__ldso_dlopen(
	const char*file,int mode,char*error,size_t error_size
);
extern int __ldso_dlsym(
	void*handle,const char*name,void**result,char*error,size_t error_size
);
extern int __ldso_dlclose(void*handle,char*error,size_t error_size);
extern int __ldso_dladdr(
	const void*address,void*info,char*error,size_t error_size
);
extern int __ldso_dl_iterate_phdr(
	int(*callback)(struct dl_phdr_info*,size_t,void*),
	void*data,char*error,size_t error_size
);
extern void __dl_error_clear(void);
extern void __dl_error_set(const char*message);
extern char*__dl_error_get(void);

#define DL_ERROR_MAX 512

static void failed(char*error){
	__dl_error_set(error[0]?error:"dynamic loader error");
}

void*dlopen(const char*file,int mode){
	char error[DL_ERROR_MAX];
	void*result;
	__dl_error_clear();
	error[0]=0;
	result=__ldso_dlopen(file,mode,error,sizeof(error));
	if(!result&&error[0])failed(error);
	return result;
}

void*dlsym(void*handle,const char*name){
	char error[DL_ERROR_MAX];
	void*result=NULL;
	__dl_error_clear();
	error[0]=0;
	if(__ldso_dlsym(handle,name,&result,error,sizeof(error))<0)
		failed(error);
	return result;
}

int dlclose(void*handle){
	char error[DL_ERROR_MAX];
	int result;
	__dl_error_clear();
	error[0]=0;
	result=__ldso_dlclose(handle,error,sizeof(error));
	if(result<0)failed(error);
	return result;
}

char*dlerror(void){
	return __dl_error_get();
}

int dladdr(const void*address,Dl_info*info){
	char error[DL_ERROR_MAX];
	int result;
	__dl_error_clear();
	error[0]=0;
	result=__ldso_dladdr(address,info,error,sizeof(error));
	if(!result&&error[0])failed(error);
	return result;
}

int dl_iterate_phdr(
	int(*callback)(struct dl_phdr_info*,size_t,void*),void*data
){
	char error[DL_ERROR_MAX];
	int result;
	__dl_error_clear();
	error[0]=0;
	result=__ldso_dl_iterate_phdr(callback,data,error,sizeof(error));
	if(!result&&error[0])failed(error);
	return result;
}
