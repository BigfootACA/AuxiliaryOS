/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gpt.h>
#include "../partition.h"
#include "manager.h"

/* The host fixture uses a regular file and has no kernel partition objects.
 * Keep the actual libgpt load, checked commit and readback in the test. */
struct partmgr_manager {int fd;gpt *table;};

int partmgr_manager_load_gpt(struct partmgr_manager *manager,unsigned flags,unsigned *status){
	(void)flags;
	(void)status;
	gpt_free(manager->table);
	manager->table=NULL;
	return gpt_load(manager->fd,0,&manager->table)<0?errno:0;
}

gpt *partmgr_manager_gpt(struct partmgr_manager *manager){return manager->table;}
int partmgr_manager_commit(struct partmgr_manager *manager){return gpt_commit(manager->table)<0?errno:0;}

int main(int argc,char **argv){
	assert(argc==2);
	int fd=open(argv[1],O_RDWR|O_CREAT|O_EXCL,0600);
	assert(fd>=0&&!ftruncate(fd,64U*1024U*1024U));
	struct partmgr_manager manager={.fd=fd};
	const uint8_t disk_guid[16]={1};
	gpt_entry entry={.type={1},.guid={2},.first_lba=2048,.last_lba=18431,.name="userdata"};
	gpt_entry neighbor={.type={1},.guid={3},.first_lba=65536,.last_lba=73727,.name="neighbor"};
	assert(!gpt_create(fd,512,disk_guid,&manager.table));
	assert(!gpt_set_entry(manager.table,0,&entry)&&!gpt_set_entry(manager.table,1,&neighbor));
	assert(!gpt_commit(manager.table));
	assert(resize_partition_read(&manager,fd,0,65536,&(struct resize_partition){0})!=0);
	uint64_t sizes[]={32768,8192};
	for(unsigned step=0;step<2;step++){
		struct resize_partition plan,readback;
		assert(!resize_partition_read(&manager,fd,0,sizes[step],&plan));
		assert(!resize_partition_commit(&manager));
		assert(!resize_partition_read(&manager,fd,0,0,&readback));
		assert(readback.sectors==sizes[step]&&readback.start_sector==plan.start_sector);
		assert(!memcmp(plan.target_crc,readback.crc,sizeof(plan.target_crc)));
		assert(!memcmp(plan.disk_guid,readback.disk_guid,16)&&!memcmp(plan.guid,readback.guid,16));
	}
	gpt_free(manager.table);
	assert(!close(fd));
	puts("userdata resize GPT: fixed start, overlap rejection and both copy CRCs passed");
	return 0;
}
