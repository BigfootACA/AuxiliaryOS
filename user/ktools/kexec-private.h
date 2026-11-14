/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USER_KTOOLS_KEXEC_PRIVATE_H
#define USER_KTOOLS_KEXEC_PRIVATE_H

#include"ktools.h"
#include<sys/kexec.h>
#include<limits.h>

typedef enum kexec_api{
	KEXEC_API_AUTO,
	KEXEC_API_FILE,
	KEXEC_API_SEGMENTS,
}kexec_api;

typedef struct kexec_options{
	const char*kernel;
	const char*initrd;
	const char*dtb;
	const void*dtb_bytes;
	size_t dtb_length;
	const char*commandline;
	uint64_t minimum;
	uint64_t maximum;
	bool bounds;
	bool crash;
	bool debug;
	kexec_api api;
}kexec_options;

extern int ktool_kexec_read(const char*path,void**bytes,size_t*length);
extern int ktool_kexec_raw_load(const kexec_options*options);

#endif
