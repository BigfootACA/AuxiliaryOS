/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fat-selftest/fat-selftest-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/time/timer.h>

struct write_fixture{
	fat_test_disk backing;
	const block_device_operations*ops;
	completion write,released;
	bool fail;
	bool once;
	unsigned failures;
	uint64_t failed_at[3];
	sector_t reject;
};

static int submit(gendisk*d,bio*b){
	struct write_fixture*t=container_of((fat_test_disk*)d->private,struct write_fixture,backing);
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
	t->failures=0,t->once=!persistent;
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
			int idle=wait_for_completion_timeout(&t->write,100);
			if(!idle){
				r=EIO;
				log_error("FAIL: writeback retried without a new event");
			}
		}
	}
	mutex_lock(&sb->lock);
	if(!r&&persistent){
		if(t->failures!=1)r=EIO;
		else log_info("persistent writeback left one failure pending without a timer");
		struct mbuf b;
		if(!r&&!(r=sb_bread(sb->disk,sb->media_generation,pos/BLOCK_SECTOR_SIZE,&b))){
			struct address_space*m=b.page->mapping;
			uint64_t index=b.page->index;
			brelse(&b);
			filemap_trim_clean(m,&index,1);
			r=fat_dir_slot_read(sb,sb->root,n->dir_index,raw);
			if(!r&&raw[13]!=stamp)r=EIO;
		}
	}else if(!r&&t->failures!=1)r=EIO;
	mutex_unlock(&sb->lock);
	if(!r)r=blk_read(sb->disk,pos/BLOCK_SECTOR_SIZE,sector,sizeof(sector));
	if(!r){
		uint8_t stored=sector[pos%BLOCK_SECTOR_SIZE+13];
		if(persistent?stored==stamp:stored!=stamp)r=EIO;
	}
	if(!r&&(file_sync(fo)!=EIO||file_sync(fo)!=(persistent?EIO:0)))r=EIO;
	if(r)log_error("FAIL: %s",persistent?"bounded retries retain dirty bytes and report persistent errors":
		"one failed write retries without fsync and preserves the error");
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

static bool discard_logged(uint64_t cursor){
	char line[256];
	size_t len;
	while(!log_read(&cursor,line,sizeof(line)-1,&len)&&len){
		line[len]=0;
		if(strstr(line,"discarded 3 dirty metadata blocks"))return true;
	}
	return false;
}

static int pressure_case(unsigned which){
	struct write_fixture*t=zalloc(sizeof(*t));
	fat_test_mount mount={0};
	struct mbuf b;
	uint8_t stamp=91,block[BLOCK_SECTOR_SIZE];
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_12)))goto out;
	if((r=fat_test_mount_open_options(&t->backing,&mount,"mbuf_dirty_limit=4")))goto out;
	fat_super*sb=mount.fs->userdata;
	gendisk*d=sb->disk;
	completion_init(&t->write,"pressure-io");
	t->ops=d->ops,d->ops=&ops,t->reject=UINT64_MAX;
	mutex_lock(&sb->lock);
	if(which==0){
		struct address_space*m;
		r=sb_bread(d,sb->media_generation,0,&b);
		if(!r){
			m=b.page->mapping;
			brelse(&b);
			unsigned accepted=0,rejected=0,dirty=0;
			uint64_t before=m->nrpages,index=0;
			t->fail=true;
			for(unsigned i=1;i<=96;i++){
				r=fat_meta_write(sb,i*PAGE_SIZE,&stamp,1);
				if(!r)accepted++;
				else if(r==EIO)rejected++;
				else break;
			}
			folio*f;
			while((f=xa_find(&m->i_pages,&index,UINT64_MAX,XA_MARK_0))){
				dirty+=__builtin_popcountll(f->buffer_dirty);
				index++;
			}
			log_info("mbuf flood: accepted %u, rejected %u, dirty %u, added pages %"FMT_U64,
				accepted,rejected,dirty,m->nrpages-before);
			r=accepted==4&&rejected==92&&dirty==4&&m->nrpages-before<=4?0:EIO;
			t->fail=false;
			int flush=fat_flush_media(sb);
			if(flush==EIO)flush=fat_flush_media(sb);
			if(flush||blk_read(d,4*PAGE_SIZE/BLOCK_SECTOR_SIZE,block,sizeof(block))||
			   block[0]!=stamp||blk_read(d,5*PAGE_SIZE/BLOCK_SECTOR_SIZE,block,sizeof(block))||
			   block[0])r=EIO;
		}
		mutex_unlock(&sb->lock);
	}else{
		for(unsigned i=1;i<=3&&!r;i++)r=fat_meta_write(sb,i*PAGE_SIZE,&stamp,1);
		mutex_unlock(&sb->lock);
		file_unref(mount.root),mount.root=NULL;
		if(r)goto out;
		uint64_t cursor=log_stored_bytes();
		if(which==1)t->fail=true;
		else d->no_media=true,d->capacity=0;
		int error=fat_super_umount(mount.fs);
		if(which==1){
			r=error==EIO&&mount.fs->userdata==sb&&d->buffers&&blk_claimed(d)&&t->failures?0:EIO;
			t->fail=false;
			if(!r&&(fat_super_umount(mount.fs)||mount.fs->userdata||
			   blk_read(d,3*PAGE_SIZE/BLOCK_SECTOR_SIZE,block,sizeof(block))||block[0]!=stamp))r=EIO;
		}else{
			r=error==ENOMEDIUM&&!mount.fs->userdata&&!d->buffers&&!blk_claimed(d)&&discard_logged(cursor)?0:EIO;
			d->no_media=false;
		}
	}
out:
	if(r)log_error("FAIL: %s",which==0?"bounded dirty admission":which==1?
		"failed live umount retains dirty metadata for retry":"removed media reports discarded blocks");
	t->fail=false;
	if(mount.fs)fat_test_mount_close(&mount);
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

/* Only the FAT clean marker is dirty when the public umount is issued. */
static int namespace_umount_test(void){
	struct write_fixture*t=zalloc(sizeof(*t));
	file*at=NULL;
	filesystem*fs=NULL;
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_16)))goto out;
	gendisk*d=&t->backing.disk;
	if((r=file_open(NULL,&at,"/run/mbuf-umount",FILE_DIR|FILE_CREATE|FILE_READ)))goto out;
	if((r=filesystem_mount_ex(at,"fat","mbuf-umount",d,0,NULL,&fs)))goto out;
	completion_init(&t->write,"umount-io");
	t->ops=d->ops,d->ops=&ops,t->reject=1,t->fail=true;
	int error=filesystem_umount(at);
	t->fail=false;
	file*visible=NULL;
	r=file_open(NULL,&visible,"/run/mbuf-umount",FILE_DIR|FILE_READ);
	bool retained=!r&&visible->fs==fs;
	file_unref(visible);
	if(retained||error==EIO)r=filesystem_umount(at);
	if(r||error!=EIO||!retained||!t->failures){
		log_error("FAIL: umount returns clean-marker EIO with the mount visible for retry");
		r=EIO;
	}
out:
	file_unref(at);
	if(!r&&blk_claimed(&t->backing.disk))r=EIO;
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

static void source_released(void*source){
	gendisk*d=source;
	struct write_fixture*t=container_of((fat_test_disk*)d->private,struct write_fixture,backing);
	complete(&t->released);
}

/* An anonymous volume has no namespace entry to own a failed final put. */
static int final_put_test(void){
	struct write_fixture*t=zalloc(sizeof(*t));
	fat_test_mount mount={0};
	uint8_t value=87,block[BLOCK_SECTOR_SIZE];
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_12))||
	   (r=fat_test_mount_open(&t->backing,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	gendisk*d=sb->disk;
	completion_init(&t->released,"volume-released");
	completion_init(&t->write,"final-io");
	t->ops=d->ops,d->ops=&ops,t->reject=UINT64_MAX;
	mount.fs->source_release=source_released;
	mutex_lock(&sb->lock);
	r=fat_meta_write(sb,PAGE_SIZE,&value,1);
	t->fail=true;
	mutex_unlock(&sb->lock);
	file_unref(mount.root);
	filesystem_unref(mount.fs);
	if(!blk_claimed(d)||!t->failures)r=EIO;
	__atomic_store_n(&t->fail,false,__ATOMIC_RELEASE);
	if(wait_for_completion_timeout(&t->released,10000)){
		/* The outstanding source still owns the fixture. */
		log_error("FAIL: final put did not release the recovered device");
		return EIO;
	}
	if(blk_claimed(d)||blk_read(d,PAGE_SIZE/BLOCK_SECTOR_SIZE,block,sizeof(block))||block[0]!=value)r=EIO;
out:
	if(r)log_error("FAIL: final put retains source and retries writeback before release");
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

static int fixture_release_test(void){
	struct write_fixture*t=zalloc(sizeof(*t));
	fat_test_mount mount={0};
	uint8_t stamp=87;
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_12))||
	   (r=fat_test_mount_open(&t->backing,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	gendisk*d=sb->disk;
	completion_init(&t->released,"fixture-released");
	mount.fs->source_release=source_released;
	mutex_lock(&sb->lock);
	r=fat_meta_write(sb,PAGE_SIZE,&stamp,1);
	if(!r)r=fat_flush_media(sb);
	sb->read_only=true;
	mutex_unlock(&sb->lock);
	if(fat_test_mount_close(&mount)!=EROFS||!blk_claimed(d)||
		!sb->read_only||!sb->error_seen)r=EIO;
	fat_test_disk_destroy(&t->backing);
	if(blk_claimed(d)||d->buffers){
		log_error("FAIL: a destroyed test disk still owns dirty writeback work");
		r=EIO;
		/* Let an old kernel finish its deferred put before freeing this fixture. */
		spinlock_lock(&d->lifetime_lock);
		d->no_media=true;
		spinlock_unlock(&d->lifetime_lock);
	}
	if(wait_for_completion_timeout(&t->released,10000))return EIO;
	free(t);
	return r;
out:
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

static int pressure_test(void){
	int flood=pressure_case(0),live=pressure_case(1),gone=pressure_case(2);
	int mounted=namespace_umount_test();
	int detached=final_put_test();
	int fixture=fixture_release_test();
	return flood?:live?:gone?:mounted?:detached?:fixture;
}
REGISTER_DRIVER_SELFTEST(mbuf_pressure,"mbuf-pressure","metadata pressure and failed unmount",pressure_test,SELFTEST_DEFAULT);
