#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<kernel/mm/memory.h>

void*memalign(size_t align,size_t size){
	return mm_mem_alloc_align(align,size);
}
