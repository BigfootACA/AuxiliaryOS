/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device mapper targets: linear (a run of another block device) and zero
 * (reads zeroes, discards writes), with Linux's dm-linear and dm-zero
 * semantics.
 */

#include<errno.h>
#include<defines.h>
#include<string.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>

static int linear_io(
	dm_target*target,bio_op op,sector_t sector,void*data,size_t bytes,
	void*holder,bool raw_write_unprotected
){
	if(sector>UINT64_MAX-target->offset)return EOVERFLOW;
	if(op==BIO_WRITE)return blk_write_owner_unprotected(
		target->device,target->offset+sector,data,bytes,holder,
		raw_write_unprotected);
	if(op==BIO_READ)return blk_read(target->device,target->offset+sector,data,bytes);
	return EINVAL;
}

static int linear_flush(dm_target*target){
	return blk_flush(target->device);
}

static void linear_release(dm_target*target){
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
}

const dm_target_type dm_linear_target={
	.name="linear",
	.io=linear_io,
	.flush=linear_flush,
	.release=linear_release,
};

static int zero_io(
	dm_target*target,bio_op op,sector_t sector,void*data,size_t bytes,
	void*holder,bool raw_write_unprotected
){
	(void)target,(void)sector,(void)holder,(void)raw_write_unprotected;
	if(op==BIO_READ)memset(data,0,bytes);
	return op==BIO_READ||op==BIO_WRITE?0:EINVAL;
}

const dm_target_type dm_zero_target={
	.name="zero",
	.io=zero_io,
};

int dm_target_linear(dm_target*target,sector_t start,sector_t length,gendisk*device,sector_t offset){
	if(!target||!device||!length)return EINVAL;
	if(offset>device->capacity||length>device->capacity-offset)return ERANGE;
	*target=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_linear_target,
		.device=device,
		.offset=offset,
	};
	return 0;
}

void dm_target_zero(dm_target*target,sector_t start,sector_t length){
	if(!target)return;
	*target=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_zero_target,
	};
}
