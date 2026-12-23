#define TAG "storage-mgmt-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/fs/buffer.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/virtio-block-test.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/block/block-partition-private.h"

typedef struct fake_disk{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	bool zero;
	bool secure;
	sector_t last_sector;
	size_t last_bytes;
	bool split_discard;
	int discard_error;
	unsigned discard_count;
	sector_t discard_sector[4];
	size_t discard_bytes[4];
}fake_disk;

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static void fake_copy(fake_disk*f,bio*b,bool write){
	size_t offset=(size_t)b->sector*BLOCK_SECTOR_SIZE;
	size_t copied=0;
	if(!f->data)return;
	for(size_t i=0;i<b->vec_count&&copied<b->bytes;i++){
		size_t part=MIN(b->vecs[i].len,b->bytes-copied);
		if(write)memcpy(f->data+offset+copied,b->vecs[i].data,part);
		else memcpy(b->vecs[i].data,f->data+offset+copied,part);
		copied+=part;
	}
}

static int fake_record_discard(void*context,sector_t sector,size_t bytes){
	fake_disk*f=context;
	if(!f||f->discard_count>=4U)return E2BIG;
	f->discard_sector[f->discard_count]=sector;
	f->discard_bytes[f->discard_count++]=bytes;
	return 0;
}

static int fake_submit(gendisk*d,bio*b){
	fake_disk*f=d?d->private:NULL;
	int r;
	if(!f||!b)return EINVAL;
	if(b->op==BIO_READ||b->op==BIO_WRITE)fake_copy(f,b,b->op==BIO_WRITE);
	else if(b->op==BIO_DISCARD||b->op==BIO_SECURE_ERASE){
		f->last_sector=b->sector,f->last_bytes=b->bytes;
		f->secure=b->op==BIO_SECURE_ERASE;
		if(f->discard_error){
			bio_endio(b,f->discard_error);
			return 0;
		}
		if(f->split_discard){
			r=virtio_blk_test_discard_segments(
				b->sector,b->bytes,d->max_discard_sectors,
				d->discard_granularity,fake_record_discard,f
			);
			bio_endio(b,r);
			return 0;
		}
		if(f->zero&&f->data)
			memset(f->data+(size_t)b->sector*BLOCK_SECTOR_SIZE,0,b->bytes);
	}else{
		bio_endio(b,ENOTSUP);
		return 0;
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations fake_ops={.submit=fake_submit};

static fake_disk*fake_create(const char*name,dev_t dev,sector_t sectors){
	fake_disk*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	if(sectors<=1U<<20){
		if(!(f->data=calloc(1,(size_t)sectors*BLOCK_SECTOR_SIZE))){
			free(f);
			return NULL;
		}
	}
	f->zero=true;
	blk_queue_init(&f->queue);
	strlcpy(f->disk.name,name,sizeof(f->disk.name));
	f->disk.dev=dev;
	f->disk.capacity=sectors;
	f->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	f->disk.queue=&f->queue;
	f->disk.ops=&fake_ops;
	f->disk.private=f;
	f->disk.no_partition_scan=true;
	if(add_disk(&f->disk)){free(f->data);free(f);return NULL;}
	return f;
}

static void fake_destroy(fake_disk*f){
	if(!f)return;
	(void)del_disk(&f->disk);
	free(f->data);
	free(f);
}

static int fake_cache_block(fake_disk*f,uint64_t generation,sector_t sector,
	uint8_t value,bool dirty){
	struct mbuf b;
	uint32_t bit;
	int r=sb_getblk(&f->disk,generation,sector,&b);
	if(r)return r;
	bit=1U<<(b.offset/BLOCK_SECTOR_SIZE);
	memset((uint8_t*)page_to_virt(b.page)+b.offset,value,b.size);
	b.page->buffer_valid|=bit;
	if(dirty)b.page->buffer_dirty|=bit;
	brelse(&b);
	return 0;
}

static int fake_clear_block(fake_disk*f,uint64_t generation,sector_t sector){
	struct mbuf b;
	uint32_t bit;
	int r=sb_getblk(&f->disk,generation,sector,&b);
	if(r)return r;
	bit=1U<<(b.offset/BLOCK_SECTOR_SIZE);
	b.page->buffer_valid&=~bit;
	b.page->buffer_dirty&=~bit;
	brelse(&b);
	return 0;
}

static int fake_block_dirty(fake_disk*f,uint64_t generation,sector_t sector,
	bool*dirty){
	struct mbuf b;
	uint32_t bit;
	int r;
	if(!dirty)return EINVAL;
	if((r=sb_getblk(&f->disk,generation,sector,&b))!=0)return r;
	bit=1U<<(b.offset/BLOCK_SECTOR_SIZE);
	*dirty=(b.page->buffer_dirty&bit)!=0;
	brelse(&b);
	return 0;
}

static void storage_core_test(void){
	static uint8_t pattern[4096],buffer[4096],zeros[4096];
	fake_disk*f,*plain,*wide;
	gendisk*part=NULL;
	unsigned char token;
	int r;
	size_t wide_bytes=(size_t)UINT32_MAX+1U+BLOCK_SECTOR_SIZE;
	passed=failed=0;
	check(
		virtio_blk_test_discard_segment_limit(UINT64_MAX)*BLOCK_SECTOR_SIZE<=UINT32_MAX-1U,
		"split range requests at the 32-bit byte limit"
	);
	if(!(wide=fake_create("storage-wide",makedev(243,2),
		(sector_t)(wide_bytes/BLOCK_SECTOR_SIZE+1U)))){
		check(false,"create the wide discard fixture");
	}else{
		wide->disk.max_discard_sectors=UINT64_MAX;
		wide->disk.discard_granularity=BLOCK_SECTOR_SIZE;
		wide->split_discard=true;
		r=blk_discard(&wide->disk,0,wide_bytes,false);
		check(!r,"submit a discard larger than 4 GiB to the fixture");
		check(wide->discard_count==2U&&
			wide->discard_bytes[0]<=UINT32_MAX-1U&&
			wide->discard_bytes[1]<=UINT32_MAX-1U&&
			wide->discard_bytes[0]+wide->discard_bytes[1]==wide_bytes&&
			wide->discard_sector[1]==wide->discard_bytes[0]/BLOCK_SECTOR_SIZE,
			"split a wide discard into 32-bit byte-sized requests");
		fake_destroy(wide);
	}
	if(!(f=fake_create("storage-core",makedev(243,0),16384U))){
		check(false,"create the discard-capable block fixture");
		goto out;
	}
	f->disk.max_discard_sectors=256;
	f->disk.discard_granularity=4096;
	f->disk.max_secure_erase_sectors=128;
	f->disk.secure_erase_granularity=4096;
	memset(pattern,0x5a,sizeof(pattern));
	check(!blk_write(&f->disk,8,pattern,sizeof(pattern)),
		"write a pattern before discard");
	uint64_t generation=blk_disk_media_generation(&f->disk);
	size_t done=0;
	check(!mbuf_read(&f->disk,generation,8*BLOCK_SECTOR_SIZE,buffer,sizeof(buffer),&done),
		"cache the range before discard");
	check(!blk_discard(&f->disk,8,sizeof(pattern),false),
		"discard an aligned range through the block core");
	check(f->last_sector==8U&&f->last_bytes==sizeof(pattern)&&!f->secure,
		"forward the exact discard range to the driver");
	check(!blk_read(&f->disk,8,buffer,sizeof(buffer))&&!memcmp(buffer,zeros,sizeof(buffer)),
		"read the declared discard-zero range back as zeroes");
	memset(buffer,0x5a,sizeof(buffer));
	check(!mbuf_read(&f->disk,generation,8*BLOCK_SECTOR_SIZE,buffer,sizeof(buffer),&done)&&
		done==sizeof(buffer)&&!memcmp(buffer,zeros,sizeof(buffer)),
		"drop the cached copy of a discarded range");
	/* A two-sector discard crossing a folio boundary must preserve dirty blocks
	 * outside the range while invalidating both overlapped folios. */
	f->disk.discard_granularity=BLOCK_SECTOR_SIZE;
	memset(f->data+6*BLOCK_SECTOR_SIZE,0x06,512);
	memset(f->data+7*BLOCK_SECTOR_SIZE,0x07,512);
	memset(f->data+8*BLOCK_SECTOR_SIZE,0x08,512);
	memset(f->data+15*BLOCK_SECTOR_SIZE,0x0f,512);
	check(!fake_cache_block(f,generation,6,0x66,true)&&
		!fake_cache_block(f,generation,7,0x77,true)&&
		!fake_cache_block(f,generation,8,0x88,false)&&
		!fake_cache_block(f,generation,15,0xff,true),
		"cache dirty blocks around a cross-folio discard");
	check(!blk_discard(&f->disk,7,2*BLOCK_SECTOR_SIZE,false),
		"discard a partially covered range across folios");
	memset(buffer,0,sizeof(buffer));
	check(!mbuf_read(&f->disk,generation,7*BLOCK_SECTOR_SIZE,buffer,512,&done)&&
		done==512&&!memcmp(buffer,zeros,512),
		"invalidate the first overlapped sector");
	check(!mbuf_read(&f->disk,generation,8*BLOCK_SECTOR_SIZE,buffer,512,&done)&&
		done==512&&!memcmp(buffer,zeros,512),
		"invalidate the second overlapped sector in the next folio");
	check(!mbuf_read(&f->disk,generation,6*BLOCK_SECTOR_SIZE,buffer,512,&done)&&
		done==512&&buffer[0]==0x66&&
		!mbuf_read(&f->disk,generation,15*BLOCK_SECTOR_SIZE,buffer,512,&done)&&
		done==512&&buffer[0]==0xff,
		"preserve dirty blocks outside a partial discard");
	{
		bool dirty7=false,dirty8=false,dirty6=false,dirty15=false;
		check(!fake_block_dirty(f,generation,7,&dirty7)&&
			!fake_block_dirty(f,generation,8,&dirty8)&&
			!fake_block_dirty(f,generation,6,&dirty6)&&
			!fake_block_dirty(f,generation,15,&dirty15)&&
			!dirty7&&!dirty8&&dirty6&&dirty15,
			"clear only dirty bits covered by a successful discard");
	}
	/* A failed discard invalidates clean cache lines but keeps dirty data. */
	memset(f->data+9*BLOCK_SECTOR_SIZE,0,512);
	memset(f->data+10*BLOCK_SECTOR_SIZE,0,512);
	check(!fake_cache_block(f,generation,9,0xa9,false)&&
		!fake_cache_block(f,generation,10,0xaa,true),
		"cache clean and dirty blocks before a failed discard");
	f->discard_error=EIO;
	check(blk_discard(&f->disk,9,2*BLOCK_SECTOR_SIZE,false)==EIO,
		"report a failed discard to the cache invalidator");
	f->discard_error=0;
	check(!mbuf_read(&f->disk,generation,9*BLOCK_SECTOR_SIZE,buffer,512,&done)&&
		done==512&&!memcmp(buffer,zeros,512)&&
		!mbuf_read(&f->disk,generation,10*BLOCK_SECTOR_SIZE,buffer,512,&done)&&
		done==512&&buffer[0]==0xaa,
		"failed discard drops clean data but preserves dirty data");
	(void)fake_clear_block(f,generation,6);
	(void)fake_clear_block(f,generation,10);
	(void)fake_clear_block(f,generation,15);
	f->disk.discard_granularity=4096;
	r=blk_discard(&f->disk,9,4096,false);
	check(r==EINVAL,"reject a discard offset outside the device granularity");
	r=blk_discard(&f->disk,8,512,false);
	check(r==EINVAL,"reject a discard length outside the device granularity");
	r=blk_discard(&f->disk,f->disk.capacity-1,4096,false);
	check(r==EIO,"reject a discard that crosses the device boundary");
	check(!blk_claim(&f->disk,&token),"claim the whole device for a mount");
	r=blk_discard(&f->disk,8,4096,false);
	check(r==EBUSY,"refuse discard while another owner has the device claimed");
	blk_release(&f->disk,&token);
	check(!blk_discard(&f->disk,0,4096,true),"issue a secure erase request");
	check(f->secure,"mark the secure erase request separately");
	check(!blk_partition_add(&f->disk,0,8192,128,"storage-part",NULL),
		"publish a partition over the fixture");
	part=f->disk.partitions[0];
	if(part){
		f->last_sector=0,f->last_bytes=0;
		check(!blk_discard(part,0,4096,false),
			"discard through a partition");
		check(f->last_sector==8192U&&f->last_bytes==4096U,
			"add the partition start to a discard request");
		(void)del_disk(part);
		f->disk.partitions[0]=NULL;
	}
	f->disk.read_only=true;
	r=blk_discard(&f->disk,0,4096,false);
	check(r==EROFS,"refuse discard on a read-only disk");
	fake_destroy(f);
	f=NULL;
	if(!(plain=fake_create("storage-unsupported",makedev(243,1),1024U))){
		check(false,"create the non-discard block fixture");
		goto out;
	}
	r=blk_discard(&plain->disk,0,4096,false);
	check(r==ENOTSUP,"report a device without discard support");
	fake_destroy(plain);
out:
	log_info("=== storage management core self test done: %u passed, %u failed ===",
		passed,failed);
}

static gendisk*storage_find(const char*key){
	char name[64];
	if(!cmdline_get_value(name,sizeof(name),key)||!name[0])return NULL;
	return blk_disk_get_by_name(name);
}

static bool storage_range_zero(gendisk*d,sector_t sector,size_t bytes){
	static uint8_t buffer[4096];
	size_t done=0;
	while(done<bytes){
		size_t chunk=MIN(bytes-done,sizeof(buffer));
		if(blk_read(d,sector+done/BLOCK_SECTOR_SIZE,buffer,chunk))return false;
		for(size_t i=0;i<chunk;i++)if(buffer[i])return false;
		done+=chunk;
	}
	return true;
}

static void storage_discard_device(gendisk*d,const char*what){
	static uint8_t pattern[4096];
	unsigned block=d&&d->logical_block_size?d->logical_block_size:512U;
	size_t bytes=block*2U;
	int r;
	if(!d){check(false,what);return;}
	memset(pattern,0xa5,sizeof(pattern));
	check(d->max_discard_sectors!=0,"advertise discard support");
	check(!blk_write(d,0,pattern,bytes),"write the discard test range");
	r=blk_discard(d,0,bytes,false);
	check(!r,"discard the advertised range");
	if(d->discard_zeroes)check(storage_range_zero(d,0,bytes),
		"honor the device's discard-zeroes declaration");
	else log_info("%s: discard completed without a zero guarantee",d->name);
	r=blk_discard(d,0,block+1U,false);
	check(r==EINVAL,"reject an unaligned discard range");
	r=blk_discard(d,d->capacity,block,false);
	check(r==EIO,"reject a discard beyond the device");
	if(d->max_secure_erase_sectors)
		check(!blk_discard(d,0,block,true),"issue a supported secure erase");
	else check(blk_discard(d,0,block,true)==ENOTSUP,
		"report secure erase when the device does not advertise it");
}

static int storage_discard_test(void){
	char name[64];
	gendisk*virtio,*ufs,*ro;
	if(!cmdline_get_value(name,sizeof(name),"storage_discard_test"))return ENODEV;
	passed=failed=0;
	virtio=storage_find("storage_virtio");
	ufs=storage_find("storage_ufs");
	ro=storage_find("storage_ro");
	storage_discard_device(virtio,"find the virtio-blk discard disk");
	storage_discard_device(ufs,"find the UFS discard disk");
	check(ro&&blk_disk_read_only(ro),"find the read-only discard disk");
	if(ro)check(blk_discard(ro,0,4096,false)==EROFS,
		"refuse discard on the read-only disk");
	if(virtio)blk_disk_put(virtio);
	if(ufs)blk_disk_put(ufs);
	if(ro)blk_disk_put(ro);
	log_info("=== storage discard self test done: %u passed, %u failed ===",
		passed,failed);
	return failed?EIO:0;
}

static int storage_mgmt_test(void){
	storage_core_test();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(storage_mgmt,"storage-mgmt","block discard and secure erase",
	storage_mgmt_test,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(storage_discard,"storage-discard","virtio and UFS discard devices",
	storage_discard_test,SELFTEST_ALLOW_ENODEV);
