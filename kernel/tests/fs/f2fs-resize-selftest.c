/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/f2fs/resize.h"
#include<kernel/core/log.h>
#include<kernel/fs/f2fs-ns-store.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/storage/block-registry.h>
#include<kernel/tests/selftest.h>

static int f2fs_resize_ipc_inspect(gendisk*disk,uint64_t target,
	f2fs_resize_info*out){
	uint8_t reply[1024];
	ipcbus_writer writer;
	const void*request;
	ipcbus_view view;
	size_t request_size,reply_size=0;
	int64_t value;
	int status;
	int r;
	if(!disk||!out)return EINVAL;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"instance");ipcbus_write_int(&writer,(int64_t)disk->registry_id);
	ipcbus_write_key(&writer,"target_blocks");ipcbus_write_int(&writer,(int64_t)target);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&request,&request_size);
	if(!r)r=ipcbus_kconn_call(NULL,"/kernel/fs/resize","Inspect",request,
		request_size,reply,sizeof(reply),&reply_size,&status,0);
	ipcbus_writer_fini(&writer);
	if(r)return r;
	if(status<0)return (int)-status;
	view=ipcbus_view_root(reply,reply_size,NULL);
	memzero(out,sizeof(*out));
	if(!ipcbus_view_int(ipcbus_view_get(view,"blocks"),&value)||value<0)return EBADMSG;
	out->blocks=(uint64_t)value;
	if(!ipcbus_view_int(ipcbus_view_get(view,"mapped_blocks"),&value)||value<0)return EBADMSG;
	out->mapped_blocks=(uint64_t)value;
	if(!ipcbus_view_int(ipcbus_view_get(view,"generation"),&value)||value<0)return EBADMSG;
	out->checkpoint=(uint64_t)value;
	if(!ipcbus_view_int(ipcbus_view_get(view,"granularity"),&value)||value<0)return EBADMSG;
	out->section_blocks=(uint64_t)value;
	size_t identity_size;
	const void*identity=ipcbus_view_blob(ipcbus_view_get(view,"identity"),&identity_size);
	if(!identity||identity_size!=sizeof(out->uuid))return EBADMSG;
	memcpy(out->uuid,identity,sizeof(out->uuid));
	return 0;
}

static int f2fs_resize_ipc_apply(gendisk*disk,uint64_t target,
	const f2fs_resize_info*info,bool check_only){
	uint8_t reply[128];
	ipcbus_writer writer;
	const void*request;
	size_t request_size,reply_size=0;
	int status,r;
	if(!disk||!info)return EINVAL;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"instance");ipcbus_write_int(&writer,(int64_t)disk->registry_id);
	ipcbus_write_key(&writer,"target_blocks");ipcbus_write_int(&writer,(int64_t)target);
	ipcbus_write_key(&writer,"blocks");ipcbus_write_int(&writer,(int64_t)info->blocks);
	ipcbus_write_key(&writer,"mapped_blocks");ipcbus_write_int(&writer,(int64_t)info->mapped_blocks);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,(int64_t)info->checkpoint);
	ipcbus_write_key(&writer,"granularity");ipcbus_write_int(&writer,(int64_t)info->section_blocks);
	ipcbus_write_key(&writer,"identity");ipcbus_write_blob(&writer,info->uuid,sizeof(info->uuid));
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&request,&request_size);
	if(!r)r=ipcbus_kconn_call(NULL,"/kernel/fs/resize",check_only?"Check":"Resize",
		request,request_size,reply,sizeof(reply),&reply_size,&status,0);
	ipcbus_writer_fini(&writer);
	if(r)return r;
	return status<0?-status:status;
}

static int f2fs_resize_selftest(void){
	uint8_t checkpoint[F2FS_CP_MIN_CHECKSUM]={0};
	/* Eight main segments, two per section, with two overprovisioned. */
	f2fs_volume volume={
		.section_count=4,.segs_per_sec=2,.segment_count_main=8,
		.segment0_blkaddr=512,.ssa_blkaddr=3584,.main_blkaddr=4096,
		.sit_blocks=512,.block_count=8192,.user_block_count=3072,
		.valid_block_count=100,.cp=checkpoint,.cp_flags=F2FS_CP_UMOUNT,
	};
	f2fs_resize_layout plan={0};
	unsigned failed=0;
	#define check(condition,message) do{ \
		if(!(condition)){failed++;log_error("FAIL: %s",message);} \
	}while(0)
	checkpoint[24]=1;
	checkpoint[28]=2;
	check(!f2fs_resize_layout_target(&volume,8192,7168,0,&plan)&&
		plan.sections==3&&plan.segments==13&&plan.main_segments==6&&
		plan.main_end==7168&&plan.user_blocks==2048,
		"shrink removes one section and preserves the reserve");
	check(f2fs_resize_layout_target(&volume,8192,7680,0,&plan)==EINVAL,
		"segment alignment alone is insufficient");
	check(f2fs_resize_layout_target(&volume,8192,9216,0,&plan)==ERANGE,
		"the target cannot extend beyond the mapping");
	check(!f2fs_resize_layout_target(&volume,9216,9216,0,&plan)&&
		plan.sections==5&&plan.main_end==9216&&plan.user_blocks==4096,
		"grow adds an entire section within the existing metadata areas");
	check(f2fs_resize_layout_target(&volume,270336,270336,0,&plan)==ENOTSUP,
		"grow refuses to move the main area when SSA cannot cover the tail");
	volume.valid_block_count=1537;
	check(f2fs_resize_layout_target(&volume,8192,7168,0,&plan)==ENOSPC,
		"allocated blocks and the GC reserve must fit before shrinking");
	volume.valid_block_count=1536;
	check(f2fs_resize_layout_target(&volume,8192,7168,1,&plan)==ENOSPC,
		"the root reserve counts against shrink capacity");
	volume.cp_flags=F2FS_CP_UMOUNT|0x1000;
	check(f2fs_resize_layout_target(&volume,8192,7168,0,&plan)==EUCLEAN,
		"checkpoint disable blocks resize");
	volume.cp_flags=F2FS_CP_UMOUNT|0x4000;
	check(f2fs_resize_layout_target(&volume,8192,7168,0,&plan)==EUCLEAN,
		"an interrupted filesystem resize requires recovery");
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(f2fs_resize,"f2fs-resize","F2FS tail resize geometry",f2fs_resize_selftest,SELFTEST_DEFAULT);

static int f2fs_resize_image(uint64_t target_blocks){
	gendisk*disk=blk_disk_get_by_partlabel("aux-f2fs-resize-fixture");
	f2fs_resize_info before,after;
	if(!disk)return ENODEV;
	int error=f2fs_resize_ipc_inspect(disk,target_blocks,&before);
	if(!error&&before.mapped_blocks!=49152U)error=EINVAL;
	if(!error)error=f2fs_resize_ipc_apply(disk,target_blocks,&before,true);
	if(!error)error=f2fs_resize_ipc_apply(disk,target_blocks,&before,false);
	if(!error)error=f2fs_resize_probe(disk,target_blocks,&after);
	if(!error&&(after.blocks!=target_blocks||after.checkpoint==before.checkpoint||
		memcmp(after.uuid,before.uuid,sizeof(before.uuid))))error=EIO;
	blk_disk_put(disk);
	return error;
}

static int f2fs_resize_image_grow(void){return f2fs_resize_image(49152U);}
static int f2fs_resize_image_shrink(void){return f2fs_resize_image(20480U);}

static int f2fs_resize_image_verify(void){
	gendisk*disk=blk_disk_get_by_partlabel("aux-f2fs-resize-fixture");
	f2fs_resize_info info;
	if(!disk)return ENODEV;
	int error=f2fs_resize_probe(disk,20480U,&info);
	if(!error&&(info.blocks!=20480U||info.mapped_blocks!=20480U))error=EIO;
	blk_disk_put(disk);
	return error;
}

REGISTER_DRIVER_SELFTEST(f2fs_resize_grow,"f2fs-resize-grow","Grow F2FS fixture",f2fs_resize_image_grow,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(f2fs_resize_shrink,"f2fs-resize-shrink","Shrink F2FS fixture",f2fs_resize_image_shrink,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(f2fs_resize_verify,"f2fs-resize-verify","Remount truncated F2FS fixture",f2fs_resize_image_verify,SELFTEST_EXPLICIT);
