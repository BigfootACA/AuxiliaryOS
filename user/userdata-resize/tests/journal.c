/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include "../journal.h"

int main(int argc,char **argv){
	assert(argc==2);
	int dir=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	assert(dir>=0);
	struct userdata_resize_intent intent={
		.record={.old_size=100,.new_size=200,.old_checkpoint=UINT64_MAX},
		.start_sector=2048,.iv_offset=8,.dun_start=4,
		.disk_sector_size=512,.dm_sector_size=4096,
		.old_gpt_crc={1,2,3},.new_gpt_crc={4,5,6},
		.disk_guid={1},.part_guid={2},.fs_uuid={3},
	},readback;
	assert(userdata_resize_intent_load(dir,&readback)==ENOENT);
	assert(!userdata_resize_intent_save(dir,&intent));
	assert(!userdata_resize_intent_load(dir,&readback));
	assert(readback.record.stage==USERDATA_OLD&&readback.record.new_size==200&&
		readback.record.old_checkpoint==UINT64_MAX&&readback.start_sector==2048&&
		readback.iv_offset==8&&readback.dun_start==4&&readback.new_gpt_crc[2]==6&&
		readback.disk_guid[0]==1&&readback.part_guid[0]==2&&readback.fs_uuid[0]==3);
	/* Simulate an interruption before the staging file could be renamed. */
	int fd=openat(dir,"userdata-resize.intent.new",O_WRONLY|O_CREAT|O_EXCL,0600);
	assert(fd>=0&&write(fd,"partial",7)==7&&!close(fd));
	assert(!userdata_resize_intent_load(dir,&readback)&&readback.record.stage==USERDATA_OLD);
	intent.record.stage=USERDATA_GPT_GROWN;
	assert(!userdata_resize_intent_save(dir,&intent));
	assert(!userdata_resize_intent_load(dir,&readback)&&readback.record.stage==USERDATA_GPT_GROWN);
	fd=openat(dir,"userdata-resize.intent",O_WRONLY|O_NOFOLLOW);
	assert(fd>=0&&pwrite(fd,"bad",3,24)==3&&!close(fd));
	assert(userdata_resize_intent_load(dir,&readback)==EUCLEAN);
	assert(!unlinkat(dir,"userdata-resize.intent",0)&&!close(dir));
	puts("userdata resize journal: round trip, interrupted update and corruption passed");
	return 0;
}
