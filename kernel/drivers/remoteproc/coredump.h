#ifndef KERNEL_REMOTEPROC_COREDUMP_H
#define KERNEL_REMOTEPROC_COREDUMP_H

#include<kernel/remoteproc/remoteproc.h>
#include<kernel/core/kref.h>

typedef struct remoteproc_dump_allocator{
	void*(*allocate)(size_t size,void*private);
	void(*release)(void*data,void*private);
	void*private;
}remoteproc_dump_allocator;

struct remoteproc_dump_segment{
	remoteproc_dump_segment*next;
	uint64_t address;
	size_t size;
	char name[32];
	remoteproc_dump_reader read;
	void*private;
};

struct remoteproc_dump_snapshot{
	struct kref refs;
	void*data;
	size_t size;
	unsigned crash_count;
	remoteproc_dump_allocator allocator;
};

extern int remoteproc_coredump_capture_with_allocator(
	remoteproc*rproc,const remoteproc_dump_allocator*allocator
);

#endif
