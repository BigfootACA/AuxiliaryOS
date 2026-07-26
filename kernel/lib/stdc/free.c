#include<defines.h>
#include<stdlib.h>
#include<kernel/memory.h>

weak_func void free(void*buffer){
	mm_mem_free(buffer);
}
