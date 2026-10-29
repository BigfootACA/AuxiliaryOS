/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUX_IMAGE_PLUGIN_H
#define AUX_IMAGE_PLUGIN_H

#include<image-decode.h>

#if defined(IMAGE_KERNEL)
#include<kernel/core/initdata.h>
#endif

#define IMAGE_PLUGIN_ABI_MAJOR 1U
#define IMAGE_PLUGIN_ABI_MINOR 1U
#define IMAGE_PLUGIN_ENTRY "aux_image_plugin_entry_v1"

typedef struct image_input{
	const uint8_t*bytes;
	size_t size;
}image_input;

/*
 * The host owns every output buffer. begin() returns the first canvas; frames
 * are consecutive stride*height blocks from there. frame() must pass the exact
 * start of the current block. A failed or incomplete sequence is aborted and
 * never reaches the caller.
 */
typedef struct image_output{
	void*opaque;
	int(*begin)(void*opaque,const inspected_image*info,uint8_t**canvas);
	int(*frame)(void*opaque,const uint8_t*pixels,uint32_t delay_ms);
	int(*commit)(void*opaque);
	void(*abort)(void*opaque);
}image_output;

typedef struct image_backend{
	uint32_t struct_size;
	uint32_t abi_major;
	uint32_t abi_minor;
	const char*name;
	const char*mime;
	const char*extensions;
	int(*probe)(const image_input*,const char*mime,const char*extension);
	int(*info)(const image_input*,const image_limits*,inspected_image*);
	int(*decode)(const image_input*,const image_limits*,bool animate,image_output*);
	/* Appended in ABI 1.1; never read it from an older descriptor. */
	image_encoding encoding;
}image_backend;

static inline image_encoding image_backend_encoding(const image_backend*backend){
	if(!backend||backend->abi_minor<1U||
		backend->struct_size<offsetof(image_backend,encoding)+sizeof(backend->encoding))
		return IMAGE_ENCODING_UNKNOWN;
	return backend->encoding;
}

typedef struct image_host{
	uint32_t abi_major;
	uint32_t abi_minor;
	void*(*alloc)(size_t size);
	void(*free)(void*pointer);
}image_host;

typedef struct image_plugin{
	uint32_t struct_size;
	uint32_t abi_major;
	uint32_t abi_minor;
	uint32_t flags;
	const char*name;
	const char*version;
	const image_backend*const*backends;
	uint32_t backend_count;
	int(*init)(const image_host*,uint32_t host_major,uint32_t host_minor);
	void(*shutdown)(void);
}image_plugin;

#if defined(IMAGE_KERNEL)&&defined(INITDATA)&&defined(HAVE_initdata_type)
#define REGISTER_IMAGE_BACKEND(_backend) \
	INITDATA(image_backend_##_backend,INITDATA_IMAGE_BACKEND,&(_backend))
#else
#define REGISTER_IMAGE_BACKEND(_backend) \
	static void image_backend_register_##_backend(void) __attribute__((constructor));\
	static void image_backend_register_##_backend(void){\
		(void)image_backend_register(&(_backend));\
	}
#endif

/* Built-ins and the future loader register through the same table. */
extern int image_backend_register(const image_backend*backend);
extern int image_plugin_check(const image_plugin*plugin);

#endif
