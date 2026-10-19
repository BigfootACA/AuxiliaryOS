#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H

#include<stdint.h>
#include<sys/types.h>

#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FAILED ((void*)-1)

#define MREMAP_MAYMOVE 1
#define MREMAP_FIXED   2

#define MFD_CLOEXEC       0x0001U
#define MFD_ALLOW_SEALING 0x0002U
#define MFD_NOEXEC_SEAL   0x0008U
#define MFD_EXEC          0x0010U

#ifdef USER
extern void*mmap(
	void*address,size_t length,int protection,int flags,int fd,off_t offset
);
extern int munmap(void*address,size_t length);
extern int mprotect(void*address,size_t length,int protection);
extern void*mremap(void*old_address,size_t old_size,size_t new_size,int flags,...);
/* An anonymous shared memory file, sized with ftruncate() and shared by descriptor. */
extern int memfd_create(const char*name,unsigned int flags);
#endif

#endif
