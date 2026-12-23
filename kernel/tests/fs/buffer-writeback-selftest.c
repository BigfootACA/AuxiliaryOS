/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fat-selftest/fat-selftest-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/time/timer.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/task/task.h>

struct write_fixture{
	fat_test_disk backing;
	const block_device_operations*ops;
	completion write,released,release_paused,release_resume;
	bool fail;
	bool once,pause_release;
	unsigned failures,writes,releases;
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

static int flush(gendisk*d){
	struct write_fixture*t=container_of((fat_test_disk*)d->private,struct write_fixture,backing);
	return t->ops->flush?t->ops->flush(d):ENOTSUP;
}

static const block_device_operations ops={.submit=submit,.flush=flush};

static int set_expiry(int64_t ms){
	uint64_t buf[4];
	ipcbus_writer w;
	const void*data;
	size_t len;
	int32_t status=0;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	ipcbus_write_int(&w,ms);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_write("/kernel/mm","DirtyExpireMillis",data,len,1000,&status);
	if(!r&&status)r=status<0?-status:status;
	return r;
}

static int retry_case(struct write_fixture*t,file*fo,uint64_t pos,bool persistent){
	fat_node*n=fat_file_node(fo);
	fat_super*sb=n->sb;
	uint8_t raw[32],sector[BLOCK_SECTOR_SIZE];
	uint8_t stamp=persistent?76:75;
	int r=set_expiry(1);
	if(r){
		log_error("FAIL: retry expiry update: %d",r);
		return r;
	}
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
	if(r||sync){
		log_error("FAIL: retry cleanup sync=%d read=%d",r,sync);
		return r?:sync;
	}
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
	int64_t expiry=0;
	size_t size;
	bool configured=!ipcbus_kproperty_get("/kernel/mm","DirtyExpireMillis",property,sizeof(property),&size,NULL)&&
		ipcbus_view_int(ipcbus_view_root(property,size,NULL),&expiry)&&expiry==2000;
	if(configured){
		configured=!set_expiry(0)&&dirty_expire_msecs()==0&&
			!set_expiry(1500)&&dirty_expire_msecs()==1500;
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

static int pressure_case(unsigned which){
	struct write_fixture*t=zalloc(sizeof(*t));
	fat_test_mount mount={0};
	fat_super*sb=NULL;
	gendisk*d=NULL;
	struct mbuf b;
	uint8_t stamp=91,block[BLOCK_SECTOR_SIZE];
	int r=ENOMEM,error=0;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_12)))goto out;
	if((r=fat_test_mount_open_options(&t->backing,&mount,"mbuf_dirty_limit=4")))goto out;
	sb=mount.fs->userdata;
	d=sb->disk;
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
		if(which==1)t->fail=true;
		else d->no_media=true,d->capacity=0;
		error=fat_super_umount(mount.fs);
		if(which==1){
			r=error==EIO&&mount.fs->userdata==sb&&d->buffers&&blk_claimed(d)&&t->failures?0:EIO;
			t->fail=false;
			if(!r&&(fat_super_umount(mount.fs)||mount.fs->userdata||
			   blk_read(d,3*PAGE_SIZE/BLOCK_SECTOR_SIZE,block,sizeof(block))||block[0]!=stamp))r=EIO;
		}else{
			r=error==ENOMEDIUM&&!mount.fs->userdata&&!blk_claimed(d)?0:EIO;
			d->no_media=false;
		}
	}
out:
	if(r)log_error(
		"FAIL: pressure case %u r=%d error=%d userdata=%p buffers=%p claimed=%u failures=%u capacity=%llu no_media=%u",
		which,r,error,mount.fs?mount.fs->userdata:NULL,d?d->buffers:NULL,
		(unsigned)(d?blk_claimed(d):false),t->failures,
		(unsigned long long)(d?d->capacity:0),(unsigned)(d?d->no_media:false));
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
	if((r=filesystem_mount_ex(at,"fat","mbuf-umount",d,0,"rw",&fs)))goto out;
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
	/* A volume left mounted still uses the fixture, so it is kept, not freed. */
	if(blk_claimed(&t->backing.disk))return r?:EIO;
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

static bool shared_writable(const char*path){
	file*fo=NULL;
	size_t done=0;
	int r=file_open(NULL,&fo,path,FILE_RW|FILE_CREATE);
	if(!r)r=file_write_at(fo,0,"x",1,&done);
	if(fo)file_unref(fo);
	return !r&&done==1;
}

static int shared_umount_at(const char*path){
	file*fo=NULL;
	int r=file_open(NULL,&fo,path,FILE_DIR|FILE_READ);
	if(!r)r=filesystem_umount(fo);
	if(fo)file_unref(fo);
	return r;
}

/* Only the last namespace copy or bind alias may shut the filesystem down. */
static int shared_mount_test(void){
	struct write_fixture*t=zalloc(sizeof(*t));
	task*current=task_current();
	nsproxy*base=NULL,*other=NULL;
	file*at=NULL,*bound=NULL,*source=NULL;
	bool mounted=false,aliased=false;
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_16)))goto out;
	gendisk*d=&t->backing.disk;
	if((r=file_open(NULL,&at,"/run/mbuf-shared",FILE_DIR|FILE_CREATE|FILE_READ))||
		(r=file_open(NULL,&bound,"/run/mbuf-bound",FILE_DIR|FILE_CREATE|FILE_READ))||
		(r=filesystem_mount_ex(at,"fat","mbuf-shared",d,0,"rw",NULL)))goto out;
	mounted=true;
	if((r=file_open(NULL,&source,"/run/mbuf-shared",FILE_DIR|FILE_READ))||
		(r=filesystem_bind(source,bound,false)))goto out;
	aliased=true;
	file_unref(source),source=NULL;
	r=EIO;
	if(!(base=task_nsproxy_get(current))||
		nsproxy_clone(base,CLONE_NEWNS,&other)||
		task_nsproxy_install(current,other))goto out;
	other=NULL;
	int cloned=shared_umount_at("/run/mbuf-shared");
	int cloned_bind=shared_umount_at("/run/mbuf-bound");
	if(task_nsproxy_install(current,base))goto out;
	base=NULL;
	if(cloned||cloned_bind||!shared_writable("/run/mbuf-shared/namespace"))goto out;
	if(shared_umount_at("/run/mbuf-shared"))goto out;
	mounted=false;
	if(!shared_writable("/run/mbuf-bound/bind")||!blk_claimed(d))goto out;
	if(shared_umount_at("/run/mbuf-bound"))goto out;
	aliased=false;
	/* The mount point handle holds the claim until it is released below. */
	r=0;
out:
	if(base&&task_nsproxy_install(current,base))nsproxy_put(base);
	if(other)nsproxy_put(other);
	if(source)file_unref(source);
	if(aliased&&shared_umount_at("/run/mbuf-bound"))r=EBUSY;
	else if(mounted&&shared_umount_at("/run/mbuf-shared"))r=EBUSY;
	if(at)file_unref(at);
	if(bound)file_unref(bound);
	if(blk_claimed(&t->backing.disk)){
		log_error("FAIL: shared mount test retains its still mounted disk");
		return r?:EBUSY;
	}
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

/* A removed medium with dirty metadata must not pin either mount entry. */
static int shared_removed_test(void){
	struct write_fixture*t=zalloc(sizeof(*t));
	file*at=NULL,*bound=NULL,*source=NULL;
	filesystem*fs=NULL;
	uint8_t stamp=87;
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_16)))goto out;
	gendisk*d=&t->backing.disk;
	sector_t capacity=d->capacity;
	if((r=file_open(NULL,&at,"/run/mbuf-removed",FILE_DIR|FILE_CREATE|FILE_READ))||
		(r=file_open(NULL,&bound,"/run/mbuf-removed-bound",FILE_DIR|FILE_CREATE|FILE_READ))||
		(r=filesystem_mount_ex(at,"fat","mbuf-removed",d,0,"rw",&fs))||
		(r=file_open(NULL,&source,"/run/mbuf-removed",FILE_DIR|FILE_READ))||
		(r=filesystem_bind(source,bound,false)))goto out;
	file_unref(source),source=NULL;
	fat_super*sb=fs->userdata;
	mutex_lock(&sb->lock);
	r=fat_meta_write(sb,PAGE_SIZE,&stamp,1);
	mutex_unlock(&sb->lock);
	if(r)goto out;
	d->no_media=true,d->capacity=0;
	int first=filesystem_umount(at);
	int last=filesystem_umount(bound);
	r=!first&&last==ENOMEDIUM?0:EIO;
	d->no_media=false,d->capacity=capacity;
out:
	if(source)file_unref(source);
	if(at)file_unref(at);
	if(bound)file_unref(bound);
	if(blk_claimed(&t->backing.disk)){
		log_error("FAIL: removed media test retains its still mounted disk");
		return r?:EBUSY;
	}
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

static void source_released(void*source){
	gendisk*d=source;
	struct write_fixture*t=container_of((fat_test_disk*)d->private,struct write_fixture,backing);
	__atomic_add_fetch(&t->releases,1,__ATOMIC_RELAXED);
	if(t->pause_release){
		complete(&t->release_paused);
		(void)wait_for_completion_uninterruptible(&t->release_resume);
	}
	complete(&t->released);
}

typedef struct release_fixture{
	gendisk disk;
	request_queue queue;
	completion released,extra_attempt,release_paused,release_resume;
	unsigned attempts,releases;
	bool fail,trigger,pause_release,completed;
	int error;
}release_fixture;

static int release_fixture_submit(gendisk*d,bio*b){
	(void)d;
	bio_endio(b,0);
	return 0;
}

static const block_device_operations release_fixture_ops={
	.submit=release_fixture_submit,
};

static int release_fixture_init(release_fixture*fx,const char*name,dev_t dev){
	blk_queue_init(&fx->queue);
	fx->disk.queue=&fx->queue;
	fx->disk.ops=&release_fixture_ops;
	fx->disk.capacity=8;
	fx->disk.logical_block_size=BLOCK_SECTOR_SIZE;
	fx->disk.dev=dev;
	fx->disk.no_partition_scan=true;
	fx->disk.registered=false;
	strlcpy(fx->disk.name,name,sizeof(fx->disk.name));
	completion_init(&fx->released,"release-fixture");
	completion_init(&fx->extra_attempt,"release-extra");
	completion_init(&fx->release_paused,"release-paused");
	completion_init(&fx->release_resume,"release-resume");
	return add_disk(&fx->disk);
}

static void release_fixture_source(void*source){
	release_fixture*fx=container_of((gendisk*)source,release_fixture,disk);
	__atomic_add_fetch(&fx->releases,1,__ATOMIC_RELAXED);
	if(fx->pause_release){
		complete(&fx->release_paused);
		(void)wait_for_completion_uninterruptible(&fx->release_resume);
	}
	complete(&fx->released);
}

static int release_fixture_umount(filesystem*fs){
	release_fixture*fx=fs->userdata;
	bool fail=fx->fail;
	fx->attempts++;
	if(fx->attempts>1)complete(&fx->extra_attempt);
	if(fail&&fx->trigger&&fx->attempts==1){
		fx->fail=false;
		blk_disk_notify_change(&fx->disk);
	}
	return fail?(fx->error?:ENODEV):0;
}

static int release_fixture_shutdown(filesystem*fs,bool*finished){
	(void)fs;
	*finished=false;
	return ENODEV;
}

static fs_driver release_fixture_driver={
	.name="release-wait-test",
	.requires_device=true,
	.fs_umount=release_fixture_umount,
	.fs_shutdown=release_fixture_shutdown,
};

static filesystem*release_fixture_fs(release_fixture*fx){
	filesystem*fs=filesystem_new();
	if(!fs)return NULL;
	fs->anonymous=true;
	fs->drv=&release_fixture_driver;
	fs->source=&fx->disk;
	fs->source_release=release_fixture_source;
	fs->userdata=fx;
	strlcpy(fs->name,"release-wait-test",sizeof(fs->name));
	return fs;
}

static int release_fixture_wait(release_fixture*fx,uint64_t ms){
	int r=wait_for_completion_timeout(&fx->released,ms);
	if(!r)fx->completed=true;
	return r;
}

static void release_fixture_cleanup(release_fixture*fx,bool registered,
	bool dropped,int*r){
	if(!fx)return;
	if(!registered){
		free(fx);
		return;
	}
	if(dropped&&!fx->completed){
		fx->fail=false;
		blk_disk_notify_change(&fx->disk);
		int wait=release_fixture_wait(fx,500);
		if(wait){
			if(r&&!*r)*r=wait?:ETIMEDOUT;
			log_error("release fixture release timed out; leaking fixture");
			return;
		}
	}
	if(del_disk(&fx->disk)){
		if(r&&!*r)*r=EIO;
		log_error("FAIL: release fixture disk removal failed; leaking it");
		return;
	}
	free(fx);
}

static int release_gap_test(void){
	release_fixture*fx=zalloc(sizeof(*fx));
	filesystem*fs=NULL;
	bool registered=false,dropped=false;
	int r=ENOMEM,wait;
	if(!fx)return r;
	if((r=release_fixture_init(fx,"release-gap",makedev(239,0))))goto out;
	registered=true;
	fx->fail=true,fx->trigger=true,fx->error=ENODEV;
	if(!(fs=release_fixture_fs(fx)))goto out;
	filesystem_unref(fs),fs=NULL,dropped=true;
	wait=release_fixture_wait(fx,500);
	if(wait){
		log_error("FAIL: permanent release missed the media event during shutdown");
		r=wait;
		fx->fail=false;
		blk_disk_notify_change(&fx->disk);
		int drain=release_fixture_wait(fx,500);
		if(drain){
			log_error("FAIL: permanent release did not drain after a media event");
			if(!r)r=drain;
		}
	}else if(fx->releases!=1||fx->attempts!=2){
		log_error("FAIL: permanent release gap attempts=%u releases=%u",
			fx->attempts,fx->releases);
		r=EIO;
	}else{
		flush_workqueue(system_wq);
		if(fx->releases!=1||fx->attempts!=2){
			log_error("FAIL: permanent release gap scheduled a second retry");
			r=EIO;
		}
	}
out:
	if(fs)filesystem_unref(fs),fs=NULL,dropped=true;
	release_fixture_cleanup(fx,registered,dropped,&r);
	return r;
}

static int release_unrelated_test(void){
	release_fixture*a=zalloc(sizeof(*a)),*b=zalloc(sizeof(*b));
	filesystem*fs=NULL;
	bool registered_a=false,registered_b=false,dropped_a=false;
	int r=ENOMEM,wait;
	if(!a||!b)goto out;
	if((r=release_fixture_init(a,"release-a",makedev(239,1))))goto out;
	registered_a=true;
	if((r=release_fixture_init(b,"release-b",makedev(239,2))))goto out;
	registered_b=true;
	a->fail=true,a->error=ENODEV;
	if(!(fs=release_fixture_fs(a)))goto out;
	filesystem_unref(fs),fs=NULL,dropped_a=true;
	if(a->attempts!=1){
		log_error("FAIL: unrelated release fixture started with %u attempts",a->attempts);
		r=EIO;
		goto out;
	}
	blk_disk_notify_change(&b->disk);
	wait=wait_for_completion_timeout(&a->extra_attempt,50);
	if(wait!=ETIMEDOUT){
		log_error("FAIL: unrelated media event woke a parked release");
		r=EIO;
	}
	a->fail=false;
	blk_disk_notify_change(&a->disk);
	wait=release_fixture_wait(a,500);
	if(wait||a->releases!=1){
		if(!r)r=wait?wait:EIO;
		if(wait)log_error("FAIL: matching media event did not release the mount");
	}
out:
	if(fs)filesystem_unref(fs),fs=NULL,dropped_a=true;
	release_fixture_cleanup(a,registered_a,dropped_a,&r);
	release_fixture_cleanup(b,registered_b,false,&r);
	return r;
}

static int release_delayed_test(void){
	release_fixture*a=NULL,*b=NULL;
	filesystem*fs=NULL;
	bool registered_a=false,registered_b=false,dropped_a=false,dropped_b=false;
	int r=ENOMEM,wait;
	if(!(a=zalloc(sizeof(*a))))return r;
	if((r=release_fixture_init(a,"release-delay",makedev(239,3))))goto out;
	registered_a=true;
	a->fail=true,a->error=EIO;
	if(!(fs=release_fixture_fs(a)))goto out;
	filesystem_unref(fs),fs=NULL,dropped_a=true;
	wait=release_fixture_wait(a,100);
	if(wait!=ETIMEDOUT){
		log_error("FAIL: delayed release finished before its timeout");
		r=EIO;
	}else if(a->attempts!=1){
		log_error("FAIL: delayed release retried too early (attempts=%u)",a->attempts);
		r=EIO;
	}else{
		a->fail=false;
		wait=release_fixture_wait(a,5000);
		if(wait||a->releases!=1||a->attempts!=2){
			log_error("FAIL: delayed retry after timeout attempts=%u releases=%u",
				a->attempts,a->releases);
			r=wait?:EIO;
		}
	}
	if(r)goto out;
	if(!(b=zalloc(sizeof(*b)))){r=ENOMEM;goto out;}
	if((r=release_fixture_init(b,"release-notify",makedev(239,4))))goto out;
	registered_b=true;
	b->fail=true,b->error=ENODEV;
	if(!(fs=release_fixture_fs(b)))goto out;
	filesystem_unref(fs),fs=NULL,dropped_b=true;
	wait=release_fixture_wait(b,100);
	if(wait!=ETIMEDOUT||b->attempts!=1){
		log_error("FAIL: parked release did not wait for a media event");
		if(wait!=ETIMEDOUT)r=wait?:EIO;
		else r=EIO;
	}else{
		b->fail=false;
		blk_disk_notify_change(&b->disk);
		wait=release_fixture_wait(b,500);
		if(wait||b->releases!=1){
			log_error("FAIL: media event after timeout did not release the mount");
			if(!r)r=wait?:EIO;
		}
	}
out:
	if(fs)filesystem_unref(fs),fs=NULL;
	release_fixture_cleanup(a,registered_a,dropped_a,&r);
	release_fixture_cleanup(b,registered_b,dropped_b,&r);
	return r;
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
	/* Drive the deferred release after the injected write failure clears. */
	buffer_release_retry(d);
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
	uint8_t stamp=87,block[BLOCK_SECTOR_SIZE];
	uint64_t clean_offset=0;
	int r=ENOMEM;
	if(!t)return r;
	if((r=fat_test_disk_init(&t->backing,FAT_KIND_16))||
	   (r=fat_test_mount_open(&t->backing,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	gendisk*d=sb->disk;
	clean_offset=(uint64_t)sb->first_fat_sector*sb->bytes_per_sector+2;
	mutex_lock(&sb->lock);
	r=fat_meta_write(sb,PAGE_SIZE,&stamp,1);
	if(!r)r=fat_flush_media(sb);
	sb->read_only=true;
	mutex_unlock(&sb->lock);
	int close_r=fat_test_mount_close(&mount);
	if(close_r||blk_claimed(d)||d->buffers||
		blk_read(d,PAGE_SIZE/BLOCK_SECTOR_SIZE,block,sizeof(block))||block[0]!=stamp||
		blk_read(d,clean_offset/BLOCK_SECTOR_SIZE,block,sizeof(block))||
		(fat_get_le16(block+clean_offset%BLOCK_SECTOR_SIZE)&0x8000U)){
		log_error("read-only fixture close=%d claimed=%u buffers=%u stamp=%u clean=%u",
			close_r,blk_claimed(d),d->buffers!=NULL,block[0],
			fat_get_le16(block+clean_offset%BLOCK_SECTOR_SIZE)&0x8000U);
		r=EIO;
	}
	fat_test_disk_destroy(&t->backing);
	if(blk_claimed(d)||d->buffers){
		log_error("FAIL: a destroyed test disk still owns dirty writeback work");
		r=EIO;
	}
	free(t);
	return r;
out:
	fat_test_disk_destroy(&t->backing);
	free(t);
	return r;
}

static int explicit_readonly_test(void){
	fat_test_disk*disk=zalloc(sizeof(*disk));
	fat_test_mount mount={0};
	file*created=NULL;
	bool initialized=false;
	int r=ENOMEM;
	if(!disk)return r;
	if((r=fat_test_disk_init(disk,FAT_KIND_12)))goto out;
	initialized=true;
	disk->disk.read_only=true;
	if((r=fat_test_mount_open(disk,&mount)))goto out;
	fat_super*sb=mount.fs->userdata;
	if(!sb->intrinsic_read_only||!sb->read_only)r=EIO;
	else if(file_create(mount.root,&created,"denied",FILE_RW,0600)!=EROFS)r=EIO;
	else r=0;
out:
	if(created)file_unref(created);
	if(mount.fs){
		int close_r=fat_test_mount_close(&mount);
		if(!r)r=close_r;
	}
	if(initialized){
		if(blk_claimed(&disk->disk)||disk->disk.buffers)r=EIO;
		fat_test_disk_destroy(disk);
	}
	free(disk);
	return r;
}

static int pressure_test(void){
	int flood=pressure_case(0),live=pressure_case(1),gone=pressure_case(2);
	int mounted=namespace_umount_test();
	int detached=final_put_test();
	int fixture=fixture_release_test();
	int gap=release_gap_test();
	int unrelated=release_unrelated_test();
	int delayed=release_delayed_test();
	int readonly=explicit_readonly_test();
	int shared=shared_mount_test();
	int removed=shared_removed_test();
	if(removed)log_error("FAIL: removed media umount returned %d",removed);
	if(shared)log_error("FAIL: shared mount umount returned %d",shared);
	if(mounted)log_error("FAIL: namespace umount returned %d",mounted);
	if(detached)log_error("FAIL: final put returned %d",detached);
	if(fixture)log_error("FAIL: fixture release returned %d",fixture);
	if(gap)log_error("FAIL: release gap returned %d",gap);
	if(unrelated)log_error("FAIL: unrelated release returned %d",unrelated);
	if(delayed)log_error("FAIL: delayed release returned %d",delayed);
	if(readonly)log_error("FAIL: explicit read-only mount close returned %d",readonly);
	return flood?:live?:gone?:mounted?:detached?:fixture?:gap?:unrelated?:delayed?:
		readonly?:shared?:removed;
}
REGISTER_DRIVER_SELFTEST(mbuf_pressure,"mbuf-pressure","metadata pressure and failed unmount",pressure_test,SELFTEST_DEFAULT);

enum{RUN=65536,RUN_AT=65536,PAGE_AT=2*65536,BAD_BLOCK=10};

struct batch{
	fat_test_disk*td;
	gendisk*d;
	uint64_t generation;
	uint8_t*data,*want;
	unsigned failed;
};

static void expect(struct batch*t,bool ok,const char*what){
	if(ok)return;
	log_error("FAIL: %s (reads=%u submits=%u)",what,t->td->reads,t->td->submits);
	t->failed++;
}

static bool range_reads(struct batch*t,uint64_t pos,size_t len){
	size_t done=0;
	memset(t->data,0xee,len);
	return !mbuf_read(t->d,t->generation,pos,t->data,len,&done)&&done==len&&!memcmp(t->data,t->want,len);
}

/* A partly written range must be read as the cache has it, not as the medium does. */
static void dirty_case(struct batch*t,struct buffer_writeback*wb){
	uint64_t at=RUN_AT+2*PAGE_SIZE+BLOCK_SECTOR_SIZE;
	uint8_t block[BLOCK_SECTOR_SIZE],medium[BLOCK_SECTOR_SIZE];
	memset(block,0x5a,sizeof(block));
	int r=mbuf_write(t->d,t->generation,at,block,sizeof(block),wb,wb,false,NULL);
	expect(t,!r&&!fat_test_image_read(t->td,at,medium,sizeof(medium))&&
		!memcmp(medium,t->want+(at-RUN_AT),sizeof(medium)),"a metadata write stays in the cache");
	memcpy(t->want+(at-RUN_AT),block,sizeof(block));
	expect(t,range_reads(t,RUN_AT,RUN),"a large read returns the dirty block and its clean neighbours");
	expect(t,range_reads(t,RUN_AT,RUN),"a second large read still returns the dirty block");
	expect(t,!sync_mapping_buffers(wb)&&!fat_test_image_read(t->td,at,medium,sizeof(medium))&&
		!memcmp(medium,block,sizeof(medium)),"filling the folio keeps the block dirty until writeback");
}

static void write_case(struct batch*t){
	size_t done=0;
	for(size_t i=0;i<RUN;i++)t->want[i]=(uint8_t)~fat_test_pattern(i);
	t->td->submits=0;
	int r=mbuf_write(t->d,t->generation,3*RUN_AT,t->want,RUN,t,NULL,false,&done);
	expect(t,!r&&done==RUN&&t->td->submits==1,"an uncached range is written in one request");
	expect(t,!fat_test_image_read(t->td,3*RUN_AT,t->data,RUN)&&!memcmp(t->data,t->want,RUN),
		"the medium has the written range");
	/* PAGE_AT holds a cached folio now; the write must not leave its old data behind. */
	r=mbuf_write(t->d,t->generation,PAGE_AT,t->want,RUN,t,NULL,false,&done);
	expect(t,!r&&done==RUN&&range_reads(t,PAGE_AT,RUN),"a write over a cached folio is read back");
	expect(t,!fat_test_image_read(t->td,PAGE_AT,t->data,RUN)&&!memcmp(t->data,t->want,RUN),
		"a write over a cached folio reaches the medium");
}

static void error_case(struct batch*t){
	size_t done=0;
	t->td->fail_read=true,t->td->fail_read_sector=RUN_AT*4/BLOCK_SECTOR_SIZE+BAD_BLOCK;
	int r=mbuf_read(t->d,t->generation,4*RUN_AT,t->data,RUN,&done);
	expect(t,r==EIO&&done==BAD_BLOCK*BLOCK_SECTOR_SIZE,"a large read stops at the bad block");
	struct mbuf b;
	r=sb_bread(t->d,t->generation,t->td->fail_read_sector+1,&b);
	expect(t,!r,"a bad block does not fail its neighbour in the folio");
	if(!r)brelse(&b);
	t->td->fail_read=false;
	t->td->fail_write=true,t->td->fail_write_sector=RUN_AT*5/BLOCK_SECTOR_SIZE+BAD_BLOCK;
	r=mbuf_write(t->d,t->generation,5*RUN_AT,t->want,RUN,t,NULL,false,&done);
	expect(t,r==EIO&&done==BAD_BLOCK*BLOCK_SECTOR_SIZE,"a large write stops at the bad block");
	t->td->fail_write=false;
	memzero(t->want+done,RUN-done);
	expect(t,range_reads(t,5*RUN_AT,RUN),"only the blocks before the bad one were written");
}

static int batch_test(void){
	struct batch t={0};
	struct buffer_writeback wb={0};
	mutex lock=mutex_initiator("mbuf-batch");
	int r=ENOMEM;
	t.td=zalloc(sizeof(*t.td)),t.data=malloc(RUN),t.want=malloc(RUN);
	if(!t.td||!t.data||!t.want)goto out;
	if((r=fat_test_disk_init(t.td,FAT_KIND_12)))goto out;
	t.d=&t.td->disk;
	t.generation=blk_disk_media_generation(t.d);
	if((r=buffer_writeback_init_limit(&wb,t.d,&lock,&wb,t.generation,0)))goto out;
	for(size_t i=0;i<RUN;i++)t.want[i]=fat_test_pattern(i);
	if((r=fat_test_image_write(t.td,RUN_AT,t.want,RUN))||
		(r=fat_test_image_write(t.td,PAGE_AT,t.want,RUN)))goto out;
	t.td->reads=0;
	expect(&t,range_reads(&t,RUN_AT,RUN)&&t.td->reads==1,"an uncached range is read in one request");
	t.td->reads=0;
	size_t done;
	r=mbuf_read(t.d,t.generation,PAGE_AT+3*BLOCK_SECTOR_SIZE,t.data,BLOCK_SECTOR_SIZE,&done);
	expect(&t,!r&&range_reads(&t,PAGE_AT,PAGE_SIZE)&&t.td->reads==1,"one block brings in its whole folio");
	mutex_lock_uninterruptible(&lock);
	dirty_case(&t,&wb);
	mutex_unlock(&lock);
	write_case(&t);
	error_case(&t);
	r=t.failed?EIO:0;
out:
	buffer_writeback_destroy(&wb);
	if(t.td)fat_test_disk_destroy(t.td);
	free(t.td),free(t.data),free(t.want);
	return r;
}
REGISTER_DRIVER_SELFTEST(mbuf_batch,"mbuf-batch","large requests stay coherent with the buffer cache",batch_test,SELFTEST_DEFAULT);
