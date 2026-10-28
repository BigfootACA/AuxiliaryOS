/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Linux-compatible getrandom(2), backed by the kernel CSPRNG. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<context.h>
#include"task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/crypt/hwrng.h>

#define GRND_NONBLOCK 0x0001U
#define GRND_RANDOM   0x0002U
#define GRND_INSECURE 0x0004U
#define GETRANDOM_CHUNK 256U
#define GETRANDOM_MAX (32U*1024U*1024U-1U)
#define GETRANDOM_RANDOM_MAX 512U

static intn_t sys_getrandom(
	uintn_t buffer,uintn_t length,uintn_t flags,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	uint8_t chunk[GETRANDOM_CHUNK];
	mm_struct*mm;
	task*current=task_current();
	const uintn_t supported=(uintn_t)(GRND_NONBLOCK|GRND_RANDOM|GRND_INSECURE);
	size_t requested;
	size_t total=0;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(flags&~supported)return -EINVAL;
	if((flags&(GRND_RANDOM|GRND_INSECURE))==(GRND_RANDOM|GRND_INSECURE))return -EINVAL;
	if(!length)return 0;
	if(!buffer||!current||!(mm=current->mm))return -EFAULT;
	if(length>UINTN_MAX-buffer)return -EFAULT;
	requested=MIN((size_t)length,(size_t)(flags&GRND_RANDOM?
		GETRANDOM_RANDOM_MAX:GETRANDOM_MAX));
	while(total<requested){
		size_t take=MIN(requested-total,sizeof(chunk));
		/*
		 * The CSPRNG is seeded from the platform at boot and mixes in a
		 * hwrng when one is available, so this never waits for a device.
		 */
		r=hwrng_read_random(chunk,take,(flags&(GRND_NONBLOCK|GRND_INSECURE))!=0);
		if(r)return total?(intn_t)total:-r;
		if(mm_copy_to_user(mm,buffer+total,chunk,take)!=0)
			return total?(intn_t)total:-EFAULT;
		total+=take;
	}
	memzero(chunk,sizeof(chunk));
	return (intn_t)total;
}

REGISTER_SYSCALL(getrandom,SYS_getrandom,"getrandom",sys_getrandom);
