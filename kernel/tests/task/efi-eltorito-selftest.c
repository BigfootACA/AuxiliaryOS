/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-eltorito-test"
#include"../fs/optical-selftest/optical-test.h"
#include"../../drivers/storage/block/block-partition-private.h"
#include"../../uefi/providers/provider-private.h"
#include"../../uefi/providers/discovery.h"
#include"../../uefi/execution/execution-private.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int remove_disk(gendisk*disk){
	int r;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when r!=EBUSY",__FILE__,__LINE__);
		do{
			r=del_disk(disk);
			if(r!=EBUSY)return r;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return r;
}

static void catalog_fixture(optical_fixture*fixture){
	memzero(fixture->data,fixture->size);
	uint8_t*record=fixture->data+17*2048;
	memcpy(record+1,"CD001",5);
	record[6]=1;
	memcpy(record+7,"EL TORITO SPECIFICATION",23);
	optical_test_le32(record+71,22);
	record=fixture->data+16*2048;
	record[0]=1;
	memcpy(record+1,"CD001",5);
	record[6]=1;
	record=fixture->data+18*2048;
	record[0]=255;
	memcpy(record+1,"CD001",5);
	record[6]=1;
	uint8_t*catalog=fixture->data+22*2048;
	catalog[0]=1;
	catalog[1]=0xef;
	catalog[30]=0x55;
	catalog[31]=0xaa;
	uint16_t sum=0;
	for(unsigned i=0;i<32;i+=2)sum+=(uint16_t)catalog[i]|((uint16_t)catalog[i+1]<<8);
	optical_test_le16(catalog+28,(uint16_t)-sum);
	catalog[32]=0x88;
	optical_test_le16(catalog+38,32);
	optical_test_le32(catalog+40,40);
	for(unsigned i=0;i<32*512;i++)fixture->data[40*2048+i]=optical_test_pattern(i);
}

static void suite(unsigned logical){
	optical_fixture*fixture=malloc(sizeof(*fixture));
	efi_domain*domain=NULL;
	uint8_t*data=NULL;
	if(!fixture||!check(!optical_fixture_init(fixture,logical),"initialize native optical partition storage")){
		free(fixture);return;
	}
	catalog_fixture(fixture);
	fixture->data[22*2048+4]^=1;
	check(blk_parse_eltorito(&fixture->disk)==EINVAL,"a corrupt boot-catalog checksum publishes no image");
	catalog_fixture(fixture);
	optical_test_le32(fixture->data+22*2048+40,OPTICAL_TEST_BLOCKS);
	check(blk_parse_eltorito(&fixture->disk)==EIO,"a boot image outside the real optical medium is rejected");
	catalog_fixture(fixture);
	fixture->disk.dev=makedev(249,0);
	fixture->disk.registered=false;
	if(!check(!add_disk(&fixture->disk),"publish optical media and its boot catalog"))goto out;
	gendisk*child=fixture->disk.partitions[0];
	if(!check(child!=NULL,"discover a no-emulation El Torito boot image"))goto out;
	check(
		child->partition.scheme==BLK_PARTITION_ELTORITO&&child->partition.boot_entry==0&&
		child->start_sector==160&&child->capacity==32&&child->logical_block_size==logical&&
		child->partition.start_lba==40*2048/logical&&child->partition.size_lba==32*512/logical,
		"catalog512-byte load counts and2048-byte LBAs become native parent-relative geometry"
	);
	data=malloc(2048);
	if(check(data!=NULL,"allocate a bounded boot-image read buffer")){
		check(!blk_read(child,0,data,2048)&&!memcmp(data,fixture->data+40*2048,2048),"a boot-image block read addresses its real parent range");
	}
	domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	if(!check(domain&&!efi_execution_tables_create(domain),"create a Runtime with real optical block inventory"))goto out;
	if(domain)efi_provider_discovery_stop(domain);
	uintn_t handle=0;
	void*path=NULL;
	size_t length=0;
	check(
		!efi_provider_device(domain,EFI_PROVIDER_DEVICE_BLOCK,child->registry_id,&handle,&path,&length),
		"publish the actual boot image as a firmware block handle"
	);
	bool found=false;
	for(size_t offset=0;path&&offset+sizeof(efi_device_path_protocol)<=length;){
		efi_device_path_protocol*node=(void*)((uint8_t*)path+offset);
		if(node->length<sizeof(*node)||node->length>length-offset)break;
		if(node->type==MEDIA_DEVICE_PATH&&node->sub_type==MEDIA_CDROM_DP){
			cdrom_device_path*cd=(void*)node;
			found=node->length==sizeof(*cd)&&cd->boot_entry==0&&cd->part_start==child->partition.start_lba&&
				cd->part_size==child->partition.size_lba;
		}
		offset+=node->length;
	}
	free(path);
	check(found,"firmware DevicePath contains the standard CDROM boot-image node");
out:
	if(domain){
		int destroy;
		efi_provider_discovery_stop(domain);
		efi_providers_clear(domain);
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when EFI Runtime destroy completes",__FILE__,__LINE__);
			do{
				destroy=efi_domain_destroy(domain);
				if(destroy!=EBUSY)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		efi_domain_unref(domain);
	}
	if(fixture->disk.registry_registered)check(!remove_disk(&fixture->disk),"retire boot image and parent after firmware pins drain");
	free(data);
	optical_fixture_destroy(fixture);
	free(fixture);
}

static int run(void){
	efi_domain*background=efi_domain_default_get();
	passed=failed=0;
	if(background)efi_provider_discovery_stop(background);
	suite(512);
	suite(2048);
	if(background){
		(void)efi_provider_discovery_start(background);
		efi_domain_unref(background);
	}
	log_info("EFI El Torito self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_eltorito,"efi-eltorito","EFI optical boot image topology",run,SELFTEST_DEFAULT);
