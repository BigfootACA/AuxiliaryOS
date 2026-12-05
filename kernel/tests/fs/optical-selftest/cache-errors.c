/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "optical-cache-test"
#include"optical-test.h"

struct cache_fixture{
	optical_fixture disk;
	optical_test_mount mount;
	file*fo;
	unsigned passed,failed;
	uint8_t buf[2*PAGE_SIZE];
};

static bool expect(struct cache_fixture*t,bool ok,const char*what){
	if(ok)t->passed++;
	else t->failed++,log_error("FAIL: %s",what);
	return ok;
}

static bool all_bytes(const uint8_t*data,size_t size,uint8_t byte){
	for(size_t i=0;i<size;i++)if(data[i]!=byte)return false;
	return true;
}

static void both32(uint8_t*p,uint32_t value){
	optical_test_le32(p,value);
	for(unsigned i=0;i<4;i++)p[4+i]=value>>(24-8*i);
}

static void make_iso(optical_fixture*f){
	optical_test_iso(f,false);
	uint8_t*dir=f->data+20*OPTICAL_TEST_BLOCK;
	uint8_t*first=dir+dir[0]+dir[dir[0]],*second=first+first[0];
	both32(first+10,2*PAGE_SIZE);
	both32(second+2,40);
	both32(second+10,2*PAGE_SIZE);
	memset(f->data+23*OPTICAL_TEST_BLOCK,'A',2*PAGE_SIZE);
	memset(f->data+40*OPTICAL_TEST_BLOCK,'B',2*PAGE_SIZE);
}

static void close_view(struct cache_fixture*t){
	file_unref(t->fo);
	t->fo=NULL;
	optical_test_mount_close(&t->mount);
}

static bool open_view(struct cache_fixture*t,const char*fs,const char*name){
	return expect(t,!optical_test_mount_open(&t->disk,fs,&t->mount)&&
		!file_lookup(t->mount.root,&t->fo,name,FILE_READ),"mount and open counted test file");
}

static void batch_error(struct cache_fixture*t,int err){
	if(!open_view(t,"iso9660","normal.bin"))goto out;
	optical_node*node=t->fo->userdata;
	t->disk.fail_after=40*OPTICAL_TEST_BLOCK;
	t->disk.read_error=err;
	unsigned before=t->disk.reads;
	size_t n;
	int r=file_read(t->fo,t->buf,1,&n);
	expect(t,!r&&n==1&&t->buf[0]=='A'&&t->fo->f_ra.size==4,"offset zero submits a four-page batch");
	folio*f=NULL;
	r=filemap_get_folio(&node->mapping,1,&f);
	expect(t,!r&&f&&folio_test_uptodate(f)&&t->disk.reads==before+2,
		"successful extent pages survive a later speculative I/O error without demand reread");
	if(f)folio_put(f);
	expect(t,!xa_load(&node->mapping.i_pages,2)&&!xa_load(&node->mapping.i_pages,3)&&node->mapping.nrpages==2,
		"unhandled suffix of failed batch is absent from cache");
	t->fo->pos=PAGE_SIZE;
	memset(t->buf,0xcc,sizeof(t->buf));
	r=file_read(t->fo,t->buf,sizeof(t->buf),&n);
	expect(t,r==err&&!n&&t->fo->pos==PAGE_SIZE&&
		all_bytes(t->buf,sizeof(t->buf),0xcc),
		"a deferred optical prefix does not hide its fill error");
	t->disk.fail_after=0;
	r=file_read(t->fo,t->buf,1,&n);
	expect(t,!r&&n==1&&t->buf[0]=='A'&&t->fo->pos==PAGE_SIZE+1,
		"a cached prefix remains retryable after a propagated error");
	t->fo->pos=2*PAGE_SIZE;
	r=file_read(t->fo,t->buf,1,&n);
	expect(t,!r&&n==1&&t->buf[0]=='B'&&t->fo->pos==2*PAGE_SIZE+1,"retry starts at first undelivered byte");
out:
	t->disk.fail_after=0;
	close_view(t);
}

static void batch_oom(struct cache_fixture*t){
	if(!open_view(t,"iso9660","normal.bin"))goto out;
	optical_node*node=t->fo->userdata;
	node->test_fail_batch=true;
	size_t n;
	int r=file_read(t->fo,t->buf,1,&n);
	expect(t,!r&&n==1&&t->buf[0]=='A'&&t->fo->f_ra.size==4,"demand can fill after batch allocation fails");
	expect(t,node->mapping.nrpages==1&&!xa_load(&node->mapping.i_pages,1),
		"ENOMEM discards all unsubmitted speculative pages");
out:
	close_view(t);
}

static void change_medium(optical_node*node){
	gendisk*d=node->super->disk;
	spinlock_lock(&d->lifetime_lock);
	d->media_generation++;
	spinlock_unlock(&d->lifetime_lock);
}

static void media_read(struct cache_fixture*t,bool during){
	if(!open_view(t,"iso9660","normal.bin"))goto out;
	optical_node*node=t->fo->userdata;
	size_t n;
	if(!expect(t,!file_read(t->fo,t->buf,1,&n)&&n==1,"warm the old medium"))goto out;
	t->fo->pos=17;
	unsigned before=t->disk.reads;
	memset(t->buf,0xcc,sizeof(t->buf));
	if(during)node->test_before_accept=change_medium;
	else change_medium(node);
	int r=file_read(t->fo,t->buf,sizeof(t->buf)-17,&n);
	node->test_before_accept=NULL;
	expect(t,r==ESTALE&&!n&&t->fo->pos==17&&all_bytes(t->buf,sizeof(t->buf),0xcc)&&t->disk.reads==before,
		during?"generation change at warm read acceptance publishes nothing":"preexisting generation change publishes nothing");
	expect(t,!node->mapping.nrpages&&!node->mapping.i_pages.root,"stale generation invalidates cached folios");
	close_view(t);
	memset(t->disk.data+23*OPTICAL_TEST_BLOCK,'N',2*PAGE_SIZE);
	if(!open_view(t,"iso9660","normal.bin"))goto out;
	r=file_read(t->fo,t->buf,PAGE_SIZE,&n);
	expect(t,!r&&n==PAGE_SIZE&&all_bytes(t->buf,n,'N'),"remount sees only replacement data");
out:
	close_view(t);
	make_iso(&t->disk);
}

static void encoded_reads(struct cache_fixture*t,const char*fs,const char*name,bool zip){
	if(!open_view(t,fs,name))goto out;
	optical_node*node=t->fo->userdata;
	size_t len=zip?2*PAGE_SIZE:5,n;
	unsigned cold=t->disk.reads;
	for(unsigned pass=0;pass<2;pass++){
		unsigned before=t->disk.reads;
		memset(t->buf,0xcc,len);
		int r=file_read_at(t->fo,0,t->buf,len,&n);
		bool data=zip?(all_bytes(t->buf,PAGE_SIZE,'A')&&all_bytes(t->buf+PAGE_SIZE,PAGE_SIZE,'B')):
			!memcmp(t->buf,"hello",5);
		expect(t,!r&&n==len&&data&&node->mapping.nrpages==(zip?2U:1U)&&(!pass||before==t->disk.reads),
			zip?"both LZ4 pclusters decode and the second pass issues no I/O":"inline bytes repeat from an indexed folio without I/O");
	}
	if(zip)expect(t,t->disk.reads>cold,"cold LZ4 read reached the block device");
	node->test_before_accept=change_medium;
	memset(t->buf,0xcc,len);
	int r=file_read(t->fo,t->buf,len,&n);
	node->test_before_accept=NULL;
	expect(t,r==ESTALE&&!n&&!t->fo->pos&&all_bytes(t->buf,len,0xcc)&&!node->mapping.nrpages,
		zip?"warm LZ4 data is not published across a medium change":"warm inline data is not published across a medium change");
out:
	close_view(t);
}

int optical_cache_error_tests(void){
	struct cache_fixture*t=zalloc(sizeof(*t));
	if(!t)return ENOMEM;
	int r=optical_fixture_init(&t->disk,OPTICAL_TEST_BLOCK);
	if(!r){
		t->disk.disk.media_generation=1;
		make_iso(&t->disk);
		batch_error(t,EIO);
		batch_error(t,ENOMEM);
		batch_oom(t);
		media_read(t,false);
		media_read(t,true);
		optical_test_erofs(&t->disk);
		encoded_reads(t,"erofs","lz4",true);
		encoded_reads(t,"erofs","tail",false);
		optical_test_udf(&t->disk);
		encoded_reads(t,"udf","Inline.txt",false);
		log_info("cache error self test done: %u passed, %u failed",t->passed,t->failed);
		if(t->failed)r=EIO;
	}
	optical_fixture_destroy(&t->disk);
	free(t);
	return r;
}
