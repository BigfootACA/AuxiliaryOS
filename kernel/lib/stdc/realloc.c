#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<kernel/mm/memory.h>

weak_func void*realloc(void*buffer,size_t size){
	return mm_mem_realloc(buffer,size);
}
