#include<stdlib.h>


weak_func void*malloc(size_t size){
	(void)size;
	abort();
}

void*memalign(size_t align,size_t size){
	(void)align;
	(void)size;
	abort();
}

weak_func void*realloc(void*buffer,size_t size){
	(void)buffer;
	(void)size;
	abort();
}

weak_func void free(void*buffer){
	(void)buffer;
	abort();
}
