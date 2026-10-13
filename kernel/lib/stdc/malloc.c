#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/mm/memory.h>

weak_func void*malloc(size_t size){
	return mm_mem_alloc(size);
}
