/* Linux-compatible virtual-memory syscall wrappers. */
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<errno.h>
#include<syscall.h>
#include<sys/mman.h>

#if defined(__x86_64__)
#define SYS_munmap 11
#define SYS_mremap 25
#define SYS_mprotect 10
#define SYS_mmap 9
#define SYS_memfd_create 319
#else
#define SYS_munmap 215
#define SYS_mremap 216
#define SYS_mprotect 226
#define SYS_mmap 222
#define SYS_memfd_create 279
#endif

int memfd_create(const char*name,unsigned int flags){
	intn_t result=syscall(SYS_memfd_create,(uintn_t)name,(uintn_t)flags);
	if(result<0){errno=(int)-result;return -1;}
	return (int)result;
}

void*mmap(
	void*address,size_t length,int protection,int flags,int fd,off_t offset
){
	intn_t result=syscall(
		SYS_mmap,(uintn_t)address,(uintn_t)length,
		(uintn_t)(intn_t)protection,(uintn_t)(intn_t)flags,
		(uintn_t)(intn_t)fd,(uintn_t)offset
	);
	if(result<0){errno=(int)-result;return MAP_FAILED;}
	return (void*)(uintptr_t)result;
}

int munmap(void*address,size_t length){
	intn_t result=syscall(SYS_munmap,(uintn_t)address,(uintn_t)length);
	if(result<0){errno=(int)-result;return -1;}
	return 0;
}

int mprotect(void*address,size_t length,int protection){
	intn_t result=syscall(
		SYS_mprotect,(uintn_t)address,(uintn_t)length,(uintn_t)(intn_t)protection
	);
	if(result<0){errno=(int)-result;return -1;}
	return 0;
}

void*mremap(void*old_address,size_t old_size,size_t new_size,int flags,...){
	va_list arguments;
	void*new_address=NULL;
	intn_t result;
	if(flags&MREMAP_FIXED){
		va_start(arguments,flags);
		new_address=va_arg(arguments,void*);
		va_end(arguments);
	}
	result=syscall(
		SYS_mremap,(uintn_t)old_address,(uintn_t)old_size,(uintn_t)new_size,
		(uintn_t)(intn_t)flags,(uintn_t)new_address
	);
	if(result<0){errno=(int)-result;return MAP_FAILED;}
	return (void*)(uintptr_t)result;
}
