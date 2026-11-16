#ifndef KERNEL_NS_FILE_CAP_H
#define KERNEL_NS_FILE_CAP_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define FILE_CAP_XATTR "security.capability"

typedef struct file_capabilities {
	uint64_t permitted;
	uint64_t inheritable;
	uint32_t rootid;
	bool effective;
} file_capabilities;

extern int file_cap_decode(const void *value, size_t size, file_capabilities *caps);
#endif
