/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fat-selftest/fat-selftest-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/time/timer.h>

struct write_fixture{
	fat_test_disk backing;
	const block_device_operations*ops;
	completion write;
	bool fail;
	bool once;
	unsigned failures,writes;
	uint64_t failed_at[3];
	sector_t reject;
};

static int submit(gendisk*d,bio*b){
	struct write_fixture*t=container_of((fat_test_disk*)d->private,struct write_fixture,backing);
	if(b->op==BIO_WRITE)__atomic_add_fetch(&t->writes,1,__ATOMIC_RELAXED);
	if(b->op==BIO_WRITE&&__atomic_load_n(&t->fail,__ATOMIC_ACQUIRE)&&
	   (t->reject==UINT64_MAX||b->sector==t->reject)){
		if(t->failures<ARRAYLEN(t->failed_at))
			t->failed_at[t->failures++]=timer_read_milliseconds();
		if(t->once)__atomic_store_n(&t->fail,false,__ATOMIC_RELEASE);
		complete(&t->write);
		return EIO;
	}
	int r=t->ops->submit(d,b);
	if(!r&&b->op==BIO_WRITE)complete(&t->write);
	return r;
}

static const block_device_operations ops={.submit=submit};

static int set_expiry(int64_t ms){
	uint64_t buf[4];
	ipcbus_writer w;
	const void*data;
	size_t len;
	int32_t status;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_int(&w,ms);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write("/kernel/mm","DirtyExpireMillis",data,len,1000,&status);
	return r;
}

static int retry_case(struct write_fixture*t,file*fo,uint64_t pos,bool persistent){
	fat_node*n=fat_file_node(fo);
	fat_super*sb=n->sb;
	uint8_t raw[32],sector[BLOCK_SECTOR_SIZE];
	uint8_t stamp=persistent?76:75;
	int r=set_expiry(1);
	if(r)return r;
	mutex_lock(&sb->lock);
	completion_reinit(&t->write);
	t->failures=0,t->writes=0,t->once=!persistent;
	__atomic_store_n(&t->fail,true,__ATOMIC_RELEASE);
	r=fat_dir_slot_read(sb,sb->root,n->dir_index,raw);
	raw[13]=stamp;
	if(!r)r=fat_dir_slot_write(sb,sb->root,n->dir_index,raw);
	mutex_unlock(&sb->lock);
	if(!r)r=wait_for_completion_timeout(&t->write,10000);
	if(r)log_error("FAIL: retry first writeback wait: %d",r);
	if(!r){
		if(persistent&&((r=set_expiry(600000))!=0))
			log_error("FAIL: retry long expiry update: %d",r);
		if(!r){
			task_msleep(100);
			unsigned writes=__atomic_load_n(&t->writes,__ATOMIC_ACQUIRE);
			task_msleep(2600);
			unsigned after=__atomic_load_n(&t->writes,__ATOMIC_ACQUIRE);
			if(after!=writes){
				r=EIO;
				log_error("FAIL: writeback retried without a new event (writes=%u to %u)",
					writes,after);
			}
		}
	}
	mutex_lock(&sb->lock);
	if(!r&&persistent){
		if(!t->failures)r=EIO;
		else log_info("persistent writeback left %u failure(s) pending without a timer",t->failures);
		struct mbuf b;
		if(!r&&!(r=sb_bread(sb->disk,sb->media_generation,pos/BLOCK_SECTOR_SIZE,&b))){
			struct address_space*m=b.page->mapping;
			uint64_t index=b.page->index;
			brelse(&b);
			filemap_trim_clean(m,&index,1);
			r=fat_dir_slot_read(sb,sb->root,n->dir_index,raw);
			if(!r&&raw[13]!=stamp)r=EIO;
		}
	}else if(!r&&!t->failures)r=EIO;
	mutex_unlock(&sb->lock);
	if(!r)r=blk_read(sb->disk,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector));
	if(!r){
		uint8_t stored=sector[pos%BLOCK_SECTOR_SIZE+13];
		if(stored==stamp){
			r=EIO;
			log_error("FAIL: dirty metadata reached media without an explicit retry event");
		}
	}
	if(!r){
		int first_sync=file_sync(fo),second_sync=file_sync(fo);
		if(first_sync!=EIO||second_sync!=(persistent?EIO:0)){
			r=EIO;
			log_error("FAIL: retry sync results first=%d second=%d persistent=%u read_only=%u failures=%u writes=%u",
				first_sync,second_sync,(unsigned)persistent,(unsigned)sb->read_only,
				t->failures,__atomic_load_n(&t->writes,__ATOMIC_ACQUIRE));
		}
	}
	if(r)log_error("FAIL: retry case stopped before explicit sync check persistent=%u result=%d failures=%u writes=%u",
		(unsigned)persistent,r,t->failures,__atomic_load_n(&t->writes,__ATOMIC_ACQUIRE));
	if(r)log_error("FAIL: %s",persistent?"bounded retries retain dirty bytes and report persistent errors":
		"one failed write retries on explicit sync and preserves the error");
	mutex_lock(&sb->lock);
	__atomic_store_n(&t->fail,false,__ATOMIC_RELEASE);
	t->once=false;
	mutex_unlock(&sb->lock);
	if(set_expiry(2000))r=EIO;
	/* Also drain a failed test before running the next case. */
	int sync=file_sync(fo);
	if(sync==EIO)sync=file_sync(fo);
	if(!sync)sync=blk_read(sb->disk,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector));
	if(r||sync)return r?:sync;
	return sector[pos%BLOCK_SECTOR_SIZE+13]==stamp?0:EIO;
}

static int writeback_test(void){
	struct write_fixture*t=zalloc(sizeof(*t));
	fat_test_mount mount={0};
	file*fo=NULL;
	uint8_t raw[32],sector[BLOCK_SECTOR_SIZE];
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_12)))goto out;
	if((r=fat_test_mount_open(&t->backing,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	gendisk*d=sb->disk;
	size_t failures=fat_test_failed;
	r=fat_test_fat12_entries(&mount);
	bool mirrors=!r&&fat_test_failed==failures;
	uint64_t property[4];
	int64_t expiry;
	size_t size;
	bool configured=!ipcbus_kproperty_get("/kernel/mm","DirtyExpireMillis",property,sizeof(property),&size,NULL)&&
		ipcbus_view_int(ipcbus_view_root(property,size,NULL),&expiry)&&expiry==2000;
	if(configured){
		configured=set_expiry(0)==EINVAL&&!set_expiry(1500)&&
			!ipcbus_kproperty_get("/kernel/mm","DirtyExpireMillis",property,sizeof(property),&size,NULL)&&
			ipcbus_view_int(ipcbus_view_root(property,size,NULL),&expiry)&&expiry==1500;
		if(set_expiry(2000))configured=false;
	}
	if(!configured)log_error("FAIL: ipcbus exposes the 2000 ms dirty expiry");
	if((r=fat_test_create(mount.root,"STAMP",&fo))||(r=file_sync(fo)))goto out;
	fat_node*n=fat_file_node(fo);
	if((r=fat_dir_slot_read(sb,sb->root,n->dir_index,raw)))goto out;
	uint64_t pos=(uint64_t)sb->first_root_sector*sb->bytes_per_sector+n->dir_index*32;
	completion_init(&t->write,"buffer-expiry");
	t->ops=d->ops,d->ops=&ops;
	t->reject=UINT64_MAX;
	mutex_lock(&sb->lock);
	t->fail=true;
	raw[13]=53;
	r=fat_dir_slot_write(sb,sb->root,n->dir_index,raw);
	mutex_unlock(&sb->lock);
	if(r||file_sync(fo)!=EIO){
		log_error("FAIL: metadata is accepted before a synchronous writeback error");
		r=EIO;
		goto out;
	}
	mutex_lock(&sb->lock);
	sb->read_only=true;
	mutex_unlock(&sb->lock);
	int readonly_error=file_sync(fo);
	mutex_lock(&sb->lock);
	sb->read_only=false;
	mutex_unlock(&sb->lock);
	if(readonly_error!=EROFS)log_error("FAIL: a read-only mount reports its outstanding dirty buffers");
	__atomic_store_n(&t->fail,false,__ATOMIC_RELEASE);
	if((r=file_sync(fo)))goto out;
	if((r=blk_read(d,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector))))goto out;
	if(sector[pos%BLOCK_SECTOR_SIZE+13]!=53){r=EIO;goto out;}
	completion_reinit(&t->write);
	mutex_lock(&sb->lock);
	uint64_t writes=d->write_ops;
	raw[13]=74;
	r=fat_dir_slot_write(sb,sb->root,n->dir_index,raw);
	bool deferred=d->write_ops==writes;
	mutex_unlock(&sb->lock);
	if(r||!deferred||wait_for_completion_timeout(&t->write,6000)||
	   blk_read(d,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector))||sector[pos%BLOCK_SECTOR_SIZE+13]!=74){
		log_error("FAIL: dirty metadata expires and reaches storage without fsync");
		r=EIO;
	}
	if(!configured||!mirrors)r=EIO;
	if(!r){
		int once=retry_case(t,fo,pos,false);
		int persistent=retry_case(t,fo,pos,true);
		r=once?:persistent;
	}
	if(!r){
		/* A failed second FAT must stop the directory-size write. */
		t->reject=sb->first_fat_sector+sb->sectors_per_fat;
		__atomic_store_n(&t->fail,true,__ATOMIC_RELEASE);
		size_t written=0;
		if(file_write(fo,"M",1,&written)||written!=1||file_sync(fo)!=EIO||
		   blk_read(d,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector))||
		   fat_get_le32(sector+pos%BLOCK_SECTOR_SIZE+28)){
			log_error("FAIL: directory size reached disk before the second FAT");
			r=EIO;
		}
		__atomic_store_n(&t->fail,false,__ATOMIC_RELEASE);
		if(!r&&(file_sync(fo)||blk_read(d,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector))||
		   fat_get_le32(sector+pos%BLOCK_SECTOR_SIZE+28)!=1))r=EIO;
	}
	if(readonly_error!=EROFS)r=EIO;
out:
	__atomic_store_n(&t->fail,false,__ATOMIC_RELEASE);
	if(fo)file_unref(fo);
	if(mount.fs){
		int close_error=fat_test_mount_close(&mount);
		if(!r)r=close_error;
	}
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}
REGISTER_DRIVER_SELFTEST(mbuf_writeback,"mbuf-writeback","buffer expiry and failed writeback retry",writeback_test,SELFTEST_DEFAULT);
