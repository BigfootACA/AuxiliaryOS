/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-block-batch-test"
#include"efi-block-selftest-private.h"

#define BATCH_LENGTH (300U*1024U)
#define BATCH_BOUNDARY (128U*1024U)
#define BATCH_PAGES ((BATCH_LENGTH+PAGE_SIZE)/PAGE_SIZE)

static void arm_failure(efi_block_fixture_backend*backend,sector_t sector,bool write){
	spinlock_lock(&backend->lock);
	backend->failure_sector=sector;
	backend->fail_write=write;
	backend->fail_read=!write;
	spinlock_unlock(&backend->lock);
}

void efi_block_batch_tests(efi_block_fixture*fixture,efi_domain*domain){
	efi_block_fixture_backend*backend=&fixture->backends[EFI_BLOCK_FIXTURE_4096];
	efi_media_test_interfaces interfaces;
	uintn_t scratch=0;
	uint8_t*saved=NULL,*expected=NULL,*payload=NULL,*readback=NULL;
	const size_t offset=8U*4096U,unaligned=offset+17U,length=BATCH_LENGTH+59U;
	if(!efi_block_test_check(
		efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_4096]->registry_id,&interfaces),
		"obtain actual BlockIo and DiskIo interfaces for a multi-chunk4KiB medium"
	))return;
	saved=memdup(backend->data,backend->bytes);
	expected=malloc(backend->bytes);
	payload=malloc(length);
	readback=malloc(length);
	if(!efi_block_test_check(saved&&expected&&payload&&readback,"retain complete backing and independent transfer validation buffers"))goto done;
	if(!efi_block_test_check(
		!efi_domain_allocate_owned(domain,efi_bs_data,BATCH_PAGES,VM_READ|VM_WRITE,&scratch),
		"allocate a real Runtime buffer across multiple transfer boundaries"
	))goto done;
	for(size_t index=0;index<length;index++)payload[index]=(uint8_t)(index*17U+index/4096U+0x35U);
	memcpy(expected,saved,backend->bytes);
	uint64_t args[8]={interfaces.block,interfaces.media.media_id,offset/4096U,BATCH_LENGTH,scratch+128U};
	efi_block_test_check(
		!efi_block_test_invoke(domain,EFI_BLOCK_READ,args)&&
		!mm_copy_from_user(domain->mm,readback,scratch+128U,BATCH_LENGTH)&&!memcmp(readback,saved+offset,BATCH_LENGTH),
		"aligned BlockIo reads exact bytes across multiple bounded transactions"
	);
	if(!efi_block_test_check(!mm_copy_to_user(domain->mm,scratch+128U,payload,BATCH_LENGTH),"populate the aligned BlockIo source"))goto done;
	memcpy(expected+offset,payload,BATCH_LENGTH);
	efi_block_test_check(
		!efi_block_test_invoke(domain,EFI_BLOCK_WRITE,args)&&!memcmp(backend->data,expected,backend->bytes),
		"aligned BlockIo writes all chunks and preserves the rest of the physical medium"
	);
	memcpy(backend->data,saved,backend->bytes);
	memcpy(expected,saved,backend->bytes);
	if(!efi_block_test_check(!mm_copy_to_user(domain->mm,scratch+3U,payload,length),"populate an unaligned DiskIo source"))goto done;
	args[0]=interfaces.disk,args[2]=unaligned,args[3]=length,args[4]=scratch+3U;
	memcpy(expected+unaligned,payload,length);
	efi_block_test_check(
		!efi_block_test_invoke(domain,EFI_DISK_WRITE,args)&&!memcmp(backend->data,expected,backend->bytes),
		"DiskIo batches aligned interiors while preserving both partial-block edges"
	);
	efi_block_test_check(
		!efi_block_test_invoke(domain,EFI_DISK_READ,args)&&!mm_copy_from_user(domain->mm,readback,scratch+3U,length)&&
		!memcmp(readback,payload,length),
		"unaligned DiskIo reads preserve byte ordering across head, full chunks and tail"
	);
	efi_block_fixture_counters counts={0};
	(void)efi_block_fixture_counts(fixture,BLOCK_PARENT_4096,&counts);
	efi_block_test_check(
		counts.largest_read>4096U&&counts.largest_write>4096U&&counts.largest_read<=BATCH_BOUNDARY&&counts.largest_write<=BATCH_BOUNDARY,
		"real driver requests aggregate multiple sectors without exceeding the bounded transfer size"
	);
	memcpy(backend->data,saved,backend->bytes);
	memset(readback,0xCC,length);
	if(!efi_block_test_check(!mm_copy_to_user(domain->mm,scratch,readback,BATCH_LENGTH),"initialize the failed-read output sentinel"))goto done;
	args[0]=interfaces.block,args[2]=offset/4096U,args[3]=BATCH_LENGTH,args[4]=scratch;
	arm_failure(backend,(offset+BATCH_BOUNDARY)/BLOCK_SECTOR_SIZE,false);
	efi_block_test_check(efi_block_test_invoke(domain,EFI_BLOCK_READ,args)==EFI_DEVICE_ERROR,"a later batched driver read propagates its actual error");
	if(!efi_block_test_check(!mm_copy_from_user(domain->mm,readback,scratch,BATCH_LENGTH),"inspect the partial read after its driver error"))goto done;
	bool untouched=true;
	for(size_t index=BATCH_BOUNDARY;index<BATCH_LENGTH;index++)if(readback[index]!=0xCC)untouched=false;
	efi_block_test_check(!memcmp(readback,saved+offset,BATCH_BOUNDARY)&&untouched,"read failure leaves later user bytes untouched");
	if(!efi_block_test_check(!mm_copy_to_user(domain->mm,scratch,payload,BATCH_LENGTH),"prepare a source for a later-chunk write error"))goto done;
	arm_failure(backend,(offset+BATCH_BOUNDARY)/BLOCK_SECTOR_SIZE,true);
	efi_block_test_check(efi_block_test_invoke(domain,EFI_BLOCK_WRITE,args)==EFI_DEVICE_ERROR,"a later batched driver write propagates its actual error");
	memcpy(expected,saved,backend->bytes);
	memcpy(expected+offset,payload,BATCH_BOUNDARY);
	efi_block_test_check(!memcmp(backend->data,expected,backend->bytes),"write failure stops before changing the failed and subsequent chunks");
	args[3]=4096U;
	efi_block_test_check(!efi_block_test_invoke(domain,EFI_BLOCK_WRITE,args),"a failed batched write releases the physical raw-write guard");
done:
	spinlock_lock(&backend->lock);
	backend->fail_read=backend->fail_write=false;
	spinlock_unlock(&backend->lock);
	(void)efi_block_test_idle(domain);
	if(saved)memcpy(backend->data,saved,backend->bytes);
	if(scratch)(void)efi_domain_free_owned(domain,scratch,BATCH_PAGES);
	free(readback);
	free(payload);
	free(expected);
	free(saved);
}
