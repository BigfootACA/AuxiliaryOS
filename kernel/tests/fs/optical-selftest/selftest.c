/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "optical-test"
#include"optical-test.h"
#include"../../../fs/iso9660/iso9660.h"
#include"../../../fs/exfat/exfat.h"
#include"../../../fs/erofs/erofs.h"
#include"../../../fs/ntfs/ntfs.h"
#include"../../../fs/udf/udf.h"
#include<kernel/tests/fixture-alloc.h>
#include<kernel/fs/dcache.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool payload(const uint8_t*data,uint64_t offset,size_t length,bool sparse){
	for(size_t i=0;i<length;i++){
		uint64_t position=offset+i;
		uint8_t expected=sparse&&position>=2048&&position<4096?0:optical_test_pattern(position);
		if(data[i]!=expected)return false;
	}
	return true;
}

static void iso_test_both32(uint8_t*data,uint32_t value){
	optical_test_le32(data,value);
	for(unsigned i=0;i<4;i++)data[4+i]=(uint8_t)(value>>(24-i*8));
}

static void iso_test_both16(uint8_t*data,uint16_t value){
	optical_test_le16(data,value);
	data[2]=(uint8_t)(value>>8);
	data[3]=(uint8_t)value;
}

static size_t iso_test_record(uint8_t*data,uint32_t block,uint32_t size,uint8_t flags,const uint8_t*name,size_t length){
	size_t bytes=ISO_RECORD_HEADER+length+!(length&1U);
	memzero(data,bytes);
	data[0]=(uint8_t)bytes;
	iso_test_both32(data+2,block);
	iso_test_both32(data+10,size);
	data[18]=124;
	data[19]=2;
	data[20]=29;
	data[21]=12;
	data[25]=flags;
	iso_test_both16(data+28,1);
	data[32]=(uint8_t)length;
	memcpy(data+33,name,length);
	return bytes;
}

/* Keep logical node reads separate from the block fixture's sector reads. */
static int iso_test_directory_read(optical_node*node,uint64_t offset,void*data,size_t length){
	optical_fixture*fixture=node->private;
	uint64_t end=offset+length;
	if(end>fixture->highest_logical_read)fixture->highest_logical_read=end;
	uint64_t start=0,physical=0;
	bool mapped=false;
	for(size_t i=0;i<node->extent_count;i++){
		optical_extent*extent=&node->extents[i];
		if(offset>=start&&offset-start<extent->length){
			uint64_t inside=offset-start;
			if(!extent->hole&&extent->offset<=UINT64_MAX-inside)
				physical=extent->offset+inside,mapped=true;
			break;
		}
		start+=extent->length;
	}
	if(mapped&&fixture->guard_active&&physical==fixture->guard_read)fixture->guard_reads++;
	size_t done=0;
	while(done<length){
		uint64_t start=0;
		bool found=false;
		for(size_t i=0;i<node->extent_count;i++){
			optical_extent*extent=&node->extents[i];
			if(offset<start||offset-start>=extent->length){
				start+=extent->length;
				continue;
			}
			uint64_t inside=offset-start;
			size_t part=(size_t)MIN((uint64_t)(length-done),extent->length-inside);
			if(extent->hole)memzero((uint8_t*)data+done,part);
			else memcpy((uint8_t*)data+done,fixture->data+extent->offset+inside,part);
			offset+=part;
			done+=part;
			found=true;
			break;
		}
		if(!found)return EIO;
	}
	if(mapped&&fixture->mutate_seen<fixture->mutate_after&&
		physical==fixture->mutate_read&&++fixture->mutate_seen==fixture->mutate_after){
		fixture->data[fixture->mutate_write]=fixture->mutate_value;
		fixture->guard_active=true;
	}
	return 0;
}

static int iso_test_load_parent(optical_node*parent,uint64_t location,optical_node**output){
	const optical_format*format=parent->super->format;
	if(format&&format->load_entry)return format->load_entry(parent,location,output);
	return iso_load(parent->super,location,output);
}

static size_t iso_test_nm(uint8_t*data,const char*name){
	size_t length=strlen(name);
	data[0]='N',data[1]='M',data[2]=(uint8_t)(5U+length),data[3]=1,data[4]=0;
	memcpy(data+5,name,length);
	return 5U+length;
}

static void iso_test_ce(uint8_t*data,uint32_t block,uint32_t offset,uint32_t count){
	data[0]='C',data[1]='E',data[2]=28,data[3]=1;
	optical_test_le32(data+4,block);
	optical_test_le32(data+12,offset);
	optical_test_le32(data+20,count);
}

static void iso_test_record_ce(uint8_t*record,uint32_t block,uint32_t offset,uint32_t count){
	iso_test_record(record,310,0,0,(const uint8_t*)"X",1);
	size_t susp=ISO_RECORD_HEADER+record[32]+!(record[32]&1U);
	iso_test_ce(record+susp,block,offset,count);
	record[0]=(uint8_t)(record[0]+28U);
}

static void iso_test_px(uint8_t*record,uint32_t mode){
	size_t offset=ISO_RECORD_HEADER+record[32]+!(record[32]&1U);
	uint8_t*entry=record+offset;
	entry[0]='P',entry[1]='X',entry[2]=36,entry[3]=1;
	optical_test_le32(entry+4,mode);
	optical_test_le32(entry+12,1);
	optical_test_le32(entry+20,1001);
	optical_test_le32(entry+28,1002);
	record[0]=(uint8_t)(offset+36U);
}

static size_t iso_test_sl(uint8_t*data,const char*target){
	size_t length=strlen(target),bytes=7U+length;
	data[0]='S',data[1]='L',data[2]=(uint8_t)bytes,data[3]=1;
	data[4]=0,data[5]=0,data[6]=(uint8_t)length;
	memcpy(data+7,target,length);
	return bytes;
}

static void iso_test_sl_component(uint8_t*data,uint8_t character){
	data[0]='S',data[1]='L',data[2]=8,data[3]=1;
	data[4]=0,data[5]=0,data[6]=1,data[7]=character;
}

static size_t iso_test_pn(uint8_t*data,uint32_t high,uint32_t low){
	data[0]='P',data[1]='N',data[2]=20,data[3]=1;
	optical_test_le32(data+4,high);
	optical_test_le32(data+12,low);
	return 20;
}

static size_t udf_test_identifier(uint8_t*data,const uint8_t*name,size_t length){
	size_t size=(UDF_FID_HEADER+length+3U)&~(size_t)3;
	memzero(data,size);
	optical_test_le16(data+16,UDF_FILE_IDENTIFIER);
	data[19]=(uint8_t)length;
	optical_test_le32(data+20,OPTICAL_TEST_BLOCK);
	optical_test_le32(data+24,3);
	optical_test_le16(data+28,0);
	memcpy(data+UDF_FID_HEADER,name,length);
	optical_test_udf_tag(data,UDF_FILE_IDENTIFIER,0,size);
	return size;
}

static uint16_t exfat_test_checksum(const uint8_t*data,size_t length){
	uint16_t sum=0;
	for(size_t i=0;i<length;i++){
		if(i==2||i==3)continue;
		sum=(uint16_t)((sum<<15)|(sum>>1));
		sum=(uint16_t)(sum+data[i]);
	}
	return sum;
}

static void exfat_test_entry(uint8_t*data,const char*name,uint32_t cluster,uint64_t size){
	size_t length=strlen(name);
	memzero(data,EXFAT_ENTRY_SIZE*3U);
	data[0]=0x85,data[1]=2;
	data[EXFAT_ENTRY_SIZE]=0xc0,data[EXFAT_ENTRY_SIZE+3]=(uint8_t)length;
	optical_test_le64(data+EXFAT_ENTRY_SIZE+8,size);
	optical_test_le32(data+EXFAT_ENTRY_SIZE+20,cluster);
	optical_test_le64(data+EXFAT_ENTRY_SIZE+24,size);
	data[EXFAT_ENTRY_SIZE*2U]=0xc1;
	for(size_t i=0;i<length;i++)optical_test_le16(data+EXFAT_ENTRY_SIZE*2U+2U+i*2U,name[i]);
	optical_test_le16(data+2,exfat_test_checksum(data,EXFAT_ENTRY_SIZE*3U));
}

static void iso_extent_bound_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_node*node=NULL;
	iso_volume volume={.rock_ridge=true};
	optical_super super={0};
	if(!check(fixture&&!optical_fixture_init(fixture,2048),"initialize an ISO relocation-bound fixture"))goto out;
	uint8_t*record=fixture->data+300U*OPTICAL_TEST_BLOCK;
	uint8_t*child=fixture->data+301U*OPTICAL_TEST_BLOCK;
	size_t length=iso_test_record(record,310,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY,(const uint8_t*)"X",1);
	record[0]=(uint8_t)(length+12U);
	uint8_t*cl=record+length;
	cl[0]='C',cl[1]='L',cl[2]=12,cl[3]=1;
	optical_test_le32(cl+4,301);
	iso_test_record(child,399,4096,ISO_RECORD_DIRECTORY,(const uint8_t*)"Y",1);
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	super.blocks=400;
	super.block_size=2048;
	super.private=&volume;
	check(iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)==EIO,
		"reject a Rock Ridge relocation outside the volume block range");
out:
	optical_node_put(node);
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_joliet_name_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={.joliet=true};
	optical_super super={0};
	optical_extent extent={0};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(fixture&&!optical_fixture_init(fixture,2048),"initialize a Joliet name fixture"))goto out;
	uint8_t*data=fixture->data+300U*OPTICAL_TEST_BLOCK;
	static const uint8_t invalid[]={0xd8,0x3d};
	static const uint8_t emoji[]={0xd8,0x3d,0xde,0x00,0,0x3b,0,0x31};
	static const uint8_t invalid_tail[]={0xdc,0x00};
	static const uint8_t ok[]={0,0x4f,0,0x4b,0,0x3b,0,0x31};
	size_t offset=iso_test_record(data,310,0,0,invalid,sizeof(invalid));
	offset+=iso_test_record(data+offset,310,0,0,emoji,sizeof(emoji));
	offset+=iso_test_record(data+offset,310,0,0,invalid_tail,sizeof(invalid_tail));
	iso_test_record(data+offset,310,0,0,ok,sizeof(ok));
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	super.blocks=OPTICAL_TEST_BLOCKS;
	super.block_size=OPTICAL_TEST_BLOCK;
	super.private=&volume;
	optical_node directory={.super=&super,.type=FILE_FOLDER,.size=OPTICAL_TEST_BLOCK,.extents=&extent,.extent_count=1};
	extent.offset=300U*OPTICAL_TEST_BLOCK;
	extent.length=OPTICAL_TEST_BLOCK;
	check(!iso_next(&directory,&cursor,&entry)&&!strcmp(entry.name,"\xf0\x9f\x98\x80"),
		"decode a surrogate-pair Joliet name and skip an invalid predecessor");
	check(!iso_next(&directory,&cursor,&entry)&&!strcmp(entry.name,"OK"),
		"continue a Joliet directory after a malformed name");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_rock_name_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={.rock_ridge=true};
	optical_super super={0};
	optical_extent extent={0};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(fixture&&!optical_fixture_init(fixture,2048),"initialize a Rock Ridge name fixture"))goto out;
	uint8_t*data=fixture->data+300U*OPTICAL_TEST_BLOCK;
	size_t length=iso_test_record(data,310,0,0,(const uint8_t*)"X",1);
	size_t nm=iso_test_nm(data+length,".");
	data[0]=(uint8_t)(length+nm);
	iso_test_record(data+length+nm,310,0,0,(const uint8_t*)"OK;1",4);
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	super.blocks=OPTICAL_TEST_BLOCKS;
	super.block_size=OPTICAL_TEST_BLOCK;
	super.private=&volume;
	optical_node directory={.super=&super,.type=FILE_FOLDER,.size=OPTICAL_TEST_BLOCK,.extents=&extent,.extent_count=1};
	extent.offset=300U*OPTICAL_TEST_BLOCK;
	extent.length=OPTICAL_TEST_BLOCK;
	check(!iso_next(&directory,&cursor,&entry)&&!strcmp(entry.name,"ok"),
		"skip a Rock Ridge name that aliases dot");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_rock_type_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={.rock_ridge=true};
	optical_super super={0};
	optical_extent extent={0};
	optical_entry*entry=NULL;
	optical_format format={.next=iso_next,.load=iso_load};
	static fs_driver driver={.name="iso-rock-type-test",.fs_close=optical_close};
	filesystem*fs=NULL;
	file*parent=NULL,*opened=NULL;
	uint64_t cursor=0;
	static const mode_t modes[]={S_IFREG,S_IFDIR,S_IFLNK,S_IFCHR,S_IFBLK,S_IFIFO,S_IFSOCK};
	static const unsigned types[]={FILE_DT_REG,FILE_DT_DIR,FILE_DT_LNK,FILE_DT_CHR,FILE_DT_BLK,FILE_DT_FIFO,FILE_DT_SOCK};
	uint64_t locations[ARRAYLEN(modes)];
	if(!check(fixture&&!optical_fixture_init(fixture,2048),"initialize a Rock Ridge type fixture"))goto out;
	entry=calloc(1,sizeof(*entry));
	if(!check(entry!=NULL,"allocate Rock Ridge directory entry")){
		if(fixture)optical_fixture_destroy(fixture);
		free(fixture);
		return;
	}
	uint8_t*data=fixture->data+300U*OPTICAL_TEST_BLOCK;
	size_t offset=0;
	for(size_t index=0;index<ARRAYLEN(modes);index++){
		locations[index]=300U*OPTICAL_TEST_BLOCK+offset;
		const uint8_t*name=(const uint8_t*)(index==3?"D":index==4?"B":"X");
		size_t length=iso_test_record(data+offset,310,0,0,name,1);
		uint8_t*px=data+offset+length;
		memzero(px,36);
		px[0]='P',px[1]='X',px[2]=36,px[3]=1;
		iso_test_both32(px+4,modes[index]|0444);
		uint8_t*pn=px+36;
		memzero(pn,20);
		pn[0]='P',pn[1]='N',pn[2]=20,pn[3]=1;
		iso_test_both32(pn+4,index==4?0:1),iso_test_both32(pn+12,index==4?0x103:3);
		size_t extra=index==2?iso_test_sl(pn+20,"target"):0;
		data[offset]=(uint8_t)(length+56+extra);
		offset+=length+56+extra;
	}
	super.disk=&fixture->disk,super.bytes=fixture->size,super.blocks=OPTICAL_TEST_BLOCKS;
	super.block_size=OPTICAL_TEST_BLOCK,super.private=&volume,super.format=&format;
	optical_node directory={.super=&super,.type=FILE_FOLDER,.size=OPTICAL_TEST_BLOCK,.extents=&extent,.extent_count=1};
	extent.offset=300U*OPTICAL_TEST_BLOCK,extent.length=OPTICAL_TEST_BLOCK;
	for(size_t index=0;index<ARRAYLEN(modes);index++)
		check(!iso_next(&directory,&cursor,entry)&&entry->type==types[index],"Rock Ridge mode supplies directory entry type");
	for(size_t index=0;index<ARRAYLEN(modes);index++){
		optical_node*node=NULL;
		uint64_t location=locations[index];
		int error=iso_load(&super,location,&node);
		check(!error&&file_type_to_dtype(node->type)==types[index],"Rock Ridge mode supplies the opened inode type");
		optical_node_put(node);
	}
	fs=filesystem_new(),parent=file_new();
	if(check(fs&&parent,"allocate Rock Ridge device fixture")){
		fs->drv=&driver,fs->anonymous=true;
		parent->fs=filesystem_ref(fs),parent->type=FILE_FOLDER,parent->userdata=&directory;
		int error=optical_open(parent,&opened,"d",FILE_READ);
		check(!error&&opened->type==FILE_CHAR&&opened->rdev==makedev(1,3),
			"Rock Ridge device entry preserves its device number");
		if(opened)file_unref(opened),opened=NULL;
		error=optical_open(parent,&opened,"b",FILE_READ);
		check(!error&&opened->type==FILE_BLOCK&&opened->rdev==makedev(1,3),
			"Rock Ridge decodes legacy packed device numbers");
	}
	if(opened)file_unref(opened);
	if(parent)parent->userdata=NULL,file_unref(parent);
	if(fs)filesystem_unref(fs);
	uint8_t*record=data+3U*(ISO_RECORD_HEADER+1U+56U);
	record[0]=ISO_RECORD_HEADER+1U+36U;
	optical_node*malformed=NULL;
	check(iso_load(&super,300U*OPTICAL_TEST_BLOCK+3U*(ISO_RECORD_HEADER+1U+56U),&malformed)==EIO,
		"reject a Rock Ridge device without a device record");
	optical_node_put(malformed),malformed=NULL;
	record[0]=ISO_RECORD_HEADER+1U+56U;
	uint8_t*bad=record+ISO_RECORD_HEADER+1U+36U;
	bad[2]=19;
	check(iso_load(&super,300U*OPTICAL_TEST_BLOCK+3U*(ISO_RECORD_HEADER+1U+56U),&malformed)==EIO,
		"reject a truncated Rock Ridge device record");
	optical_node_put(malformed);
out:
	free(entry);
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_continuation_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={0};
	optical_super super={0};
	optical_extent extent={0};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(fixture&&!optical_fixture_init(fixture,2048),"initialize an ISO multi-extent boundary fixture"))goto out;
	uint8_t*record=fixture->data+300U*OPTICAL_TEST_BLOCK;
	iso_test_record(record,310,0,ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"M",1);
	record[0]=60;
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	super.blocks=OPTICAL_TEST_BLOCKS;
	super.block_size=OPTICAL_TEST_BLOCK;
	super.private=&volume;
	optical_node directory={.super=&super,.type=FILE_FOLDER,.size=96,.extents=&extent,.extent_count=1};
	extent.offset=300U*OPTICAL_TEST_BLOCK;
	extent.length=96;
	check(iso_next(&directory,&cursor,&entry)==EIO,
		"reject a multi-extent continuation outside its directory extent");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_multiextent_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={0};
	optical_super super={0};
	optical_node*node=NULL;
	if(!check(fixture&& !optical_fixture_init(fixture,2048),"initialize an ISO multi-extent bound fixture"))goto out;
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	super.blocks=OPTICAL_TEST_BLOCKS;
	super.block_size=OPTICAL_TEST_BLOCK;
	super.private=&volume;
	/*
	 * The record fills the block, so its continuation record would sit
	 * in the next block.
	 */
	uint64_t next=301U*OPTICAL_TEST_BLOCK;
	size_t length=iso_test_record(fixture->data+next,310,OPTICAL_TEST_BLOCK,ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"MM",2);
	memmove(fixture->data+next-length,fixture->data+next,length);
	iso_test_record(fixture->data+next,311,OPTICAL_TEST_BLOCK,0,(const uint8_t*)"MM",2);
	uint64_t boundary=next-length;
	check(iso_load(&super,boundary,&node)==EIO&&!node,
		"reject a multi-extent continuation that leaves the record block");
	optical_node_put(node);
	node=NULL;
	/*
	 * An empty slot skips the continuation to the next block.
	 */
	uint64_t empty=302U*OPTICAL_TEST_BLOCK+100U;
	length=iso_test_record(fixture->data+empty,310,OPTICAL_TEST_BLOCK,ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"MM",2);
	fixture->data[empty+length]=0;
	iso_test_record(fixture->data+303U*OPTICAL_TEST_BLOCK,311,OPTICAL_TEST_BLOCK,0,(const uint8_t*)"MM",2);
	check(iso_load(&super,empty,&node)==EIO&&!node,
		"reject an empty multi-extent continuation that skips past the record block");
	optical_node_put(node);
	node=NULL;
	/*
	 * A continuation inside the record block still loads.
	 */
	uint64_t inside=304U*OPTICAL_TEST_BLOCK+100U;
	length=iso_test_record(fixture->data+inside,310,OPTICAL_TEST_BLOCK,ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"MM",2);
	iso_test_record(fixture->data+inside+length,311,OPTICAL_TEST_BLOCK,0,(const uint8_t*)"MM",2);
	check(!iso_load(&super,inside,&node)&&node&&node->extent_count==2,
		"load a multi-extent record whose continuation stays inside the record block");
	optical_node_put(node);
	node=NULL;
	out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_multiextent_limit_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={0};
	optical_super super={0};
	optical_extent parent_extent={0};
	optical_node parent={0},*node=NULL;
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(fixture&&!optical_fixture_init(fixture,2048),"initialize an ISO multi-extent limit fixture"))goto out;
	super.disk=&fixture->disk,super.bytes=fixture->size;
	super.blocks=OPTICAL_TEST_BLOCKS,super.block_size=OPTICAL_TEST_BLOCK;
	super.private=&volume;
	parent.super=&super,parent.type=FILE_FOLDER;
	parent.size=2U*OPTICAL_TEST_BLOCK,parent.extents=&parent_extent,parent.extent_count=1;
	parent_extent.offset=300U*OPTICAL_TEST_BLOCK,parent_extent.length=parent.size;
	size_t offset=0;
	for(unsigned i=0;i<101U;i++){
		uint8_t flags=ISO_RECORD_DIRECTORY|(i<100U?ISO_RECORD_MULTI_EXTENT:0);
		if(offset%OPTICAL_TEST_BLOCK+ISO_RECORD_MINIMUM>OPTICAL_TEST_BLOCK)
			offset+=OPTICAL_TEST_BLOCK-offset%OPTICAL_TEST_BLOCK;
		offset+=iso_test_record(fixture->data+parent_extent.offset+offset,400,1,flags,
			(const uint8_t*)"D",1);
	}
	check(iso_next(&parent,&cursor,&entry)==ELOOP,
		"bound directory multi-extent continuation sections to the Linux limit");
	check(iso_load_entry(&parent,parent_extent.offset,&node)==ELOOP&&!node,
		"reject a multi-extent directory with too many repeated physical sections");
	memzero(fixture->data+(size_t)parent_extent.offset,2U*OPTICAL_TEST_BLOCK);
	offset=iso_test_record(fixture->data+parent_extent.offset,400,1,
		ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"M",1);
	iso_test_record(fixture->data+parent_extent.offset+offset,401,1,
		ISO_RECORD_DIRECTORY,(const uint8_t*)"M",1);
	cursor=0;
	check(iso_next(&parent,&cursor,&entry)==EIO,
		"reject file and directory flags mixed across continuation records");
	check(iso_load_entry(&parent,parent_extent.offset,&node)==EIO&&!node,
		"reject a loaded file whose continuation changes its directory flag");
	out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_record_bound_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	iso_volume volume={0};
	optical_super super={0};
	optical_entry entry={0};
	optical_extent extents[2]={0};
	if(!check(fixture&&!optical_fixture_init(fixture,512),"initialize an ISO logical record bound fixture"))goto out;
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	super.blocks=OPTICAL_TEST_BLOCKS;
	super.block_size=OPTICAL_TEST_BLOCK;
	super.private=&volume;
	optical_node directory={
		.super=&super,.type=FILE_FOLDER,.size=80,.extents=extents,.extent_count=2,
		.read=iso_test_directory_read,.private=fixture,
	};
	extents[0]=(optical_extent){100U*OPTICAL_TEST_BLOCK,40,false};
	extents[1]=(optical_extent){110U*OPTICAL_TEST_BLOCK,40,false};
	iso_test_record(fixture->data+extents[0].offset,120,0,0,(const uint8_t*)"X",1);
	fixture->data[extents[0].offset]=60;
	uint64_t cursor=0;
	check(iso_next(&directory,&cursor,&entry)==EIO&&fixture->highest_logical_read==1,
		"reject a record length past its directory extent before reading its body");
	extents[0]=(optical_extent){100U*OPTICAL_TEST_BLOCK,OPTICAL_TEST_BLOCK,false};
	extents[1]=(optical_extent){110U*OPTICAL_TEST_BLOCK,40,false};
	directory.size=OPTICAL_TEST_BLOCK+40,directory.extent_count=2;
	fixture->highest_logical_read=0;
	iso_test_record(fixture->data+extents[0].offset,120,0,ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"X",1);
	iso_test_record(fixture->data+extents[1].offset,121,0,ISO_RECORD_MULTI_EXTENT,(const uint8_t*)"X",1);
	fixture->data[extents[1].offset]=60;
	cursor=0;
	check(iso_next(&directory,&cursor,&entry)==EIO&&
		fixture->highest_logical_read==OPTICAL_TEST_BLOCK+1,
		"reject a continuation length past its extent before reading its body");
	extents[0]=(optical_extent){120U*OPTICAL_TEST_BLOCK+OPTICAL_TEST_BLOCK-16,128,false};
	directory.size=128,directory.extent_count=1;
	fixture->highest_logical_read=0;
	iso_test_record(fixture->data+extents[0].offset,121,0,0,(const uint8_t*)"Y",1);
	fixture->data[extents[0].offset]=40;
	cursor=0;
	check(iso_next(&directory,&cursor,&entry)==EIO&&fixture->highest_logical_read==1,
		"reject a record length past its sector before reading its body");
	out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

static void iso_loader_initial_bound_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_test_mount*mount=zalloc(sizeof(*mount));
	file*entry=NULL;
	if(!check(fixture&&mount,"allocate an ISO parent loader bound fixture"))goto out;
	if(!check(!optical_fixture_init(fixture,512),"initialize an ISO parent loader bound fixture"))goto out;
	optical_test_iso(fixture,false);
	uint8_t*root=fixture->data+20U*OPTICAL_TEST_BLOCK;
	uint8_t*root_record=fixture->data+16U*OPTICAL_TEST_BLOCK+ISO_VOLUME_ROOT;
	iso_test_both32(root_record+10,128);
	memzero(root,OPTICAL_TEST_BLOCK);
	uint8_t special=0;
	size_t offset=iso_test_record(root,20,128,ISO_RECORD_DIRECTORY,&special,1);
	special=1;
	offset+=iso_test_record(root+offset,20,128,ISO_RECORD_DIRECTORY,&special,1);
	static const uint8_t name[]="X;1";
	uint64_t record=20U*OPTICAL_TEST_BLOCK+offset;
	iso_test_record(fixture->data+record,50,1,0,name,sizeof(name)-1);
	if(!check(!optical_test_mount_open(fixture,"iso9660",mount),"mount a short ISO root extent"))goto out;
	optical_node*rootnode=mount->root->userdata;
	rootnode->read=iso_test_directory_read;
	rootnode->private=fixture;
	fixture->mutate_read=record;
	fixture->mutate_write=record;
	fixture->mutate_value=80;
	fixture->mutate_after=2;
	fixture->mutate_seen=0;
	fixture->guard_read=record;
	fixture->guard_reads=0;
	fixture->guard_active=false;
	int error=file_lookup(mount->root,&entry,"X",FILE_READ);
	check(error==EIO&&!entry,"reject a changed initial record length during lookup");
	check(fixture->mutate_seen==2,"change the initial record length after directory enumeration");
	check(fixture->guard_reads==1,"the loader reads only the initial record length byte");
out:
	file_unref(entry);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(mount);
	free(fixture);
}

static void iso_parent_loader_bounds_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_test_mount*mount=zalloc(sizeof(*mount));
	optical_node*node=NULL;
	optical_extent extent={0};
	static const uint8_t name[]="X;1";
	if(!check(fixture&&mount,"allocate a direct ISO parent loader fixture"))goto out;
	if(!check(!optical_fixture_init(fixture,512),"initialize a direct ISO parent loader fixture"))goto out;
	optical_test_iso(fixture,false);
	if(!check(!optical_test_mount_open(fixture,"iso9660",mount),"mount direct ISO parent loader media"))goto out;
	optical_node*root=mount->root->userdata;
	optical_super*super=root->super;
	check(super->format->load_entry!=NULL,"ISO publishes the parent-aware loader hook");
	extent=(optical_extent){100U*OPTICAL_TEST_BLOCK,2U*OPTICAL_TEST_BLOCK,false};
	optical_node parent={
		.super=super,.type=FILE_FOLDER,.size=extent.length,.extents=&extent,.extent_count=1,
		.read=iso_test_directory_read,.private=fixture,
	};
	parent.size=extent.length;
	iso_test_record(fixture->data+110U*OPTICAL_TEST_BLOCK,50,1,0,name,sizeof(name)-1);
	fixture->highest_logical_read=0;
	int error=iso_test_load_parent(&parent,110U*OPTICAL_TEST_BLOCK,&node);
	check(error==EIO&&!node&&
		fixture->highest_logical_read==0,
		"direct parent loader rejects an initial location outside all parent extents without reading");
	optical_node_put(node);
	node=NULL;
	extent=(optical_extent){120U*OPTICAL_TEST_BLOCK,2U*OPTICAL_TEST_BLOCK,false};
	parent.size=extent.length;
	uint64_t cursor=OPTICAL_TEST_BLOCK-55;
	uint64_t location=extent.offset+cursor;
	size_t length=iso_test_record(fixture->data+location,50,0,ISO_RECORD_MULTI_EXTENT,
		name,sizeof(name)-1);
	uint64_t continuation=location+length;
	iso_test_record(fixture->data+continuation,51,0,0,name,sizeof(name)-1);
	fixture->guard_read=continuation;
	fixture->guard_reads=0;
	fixture->guard_active=true;
	fixture->highest_logical_read=0;
	error=iso_test_load_parent(&parent,location,&node);
	check(error==EIO&&!node&&fixture->guard_reads==1&&
		fixture->highest_logical_read==cursor+length+1,
		"direct parent loader reads only the continuation length before rejecting its sector crossing");
	node=NULL;
	extent=(optical_extent){130U*OPTICAL_TEST_BLOCK,0,false};
	cursor=96;
	location=extent.offset+cursor;
	length=iso_test_record(fixture->data+location,50,1,ISO_RECORD_MULTI_EXTENT,
		name,sizeof(name)-1);
	extent.length=cursor+length;
	parent.size=extent.length;
	iso_test_record(fixture->data+location+length,51,1,0,name,sizeof(name)-1);
	error=iso_test_load_parent(&parent,location,&node);
	check(error==EIO&&!node,
		"reject a continuation record outside the parent directory extent");
out:
	optical_node_put(node);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(mount);
	free(fixture);
}

static void iso_parent_multiextent_fixture(optical_fixture*fixture){
	optical_test_iso(fixture,false);
	uint8_t*root=fixture->data+20U*OPTICAL_TEST_BLOCK;
	uint8_t*directory=fixture->data+30U*OPTICAL_TEST_BLOCK;
	uint8_t special=0;
	size_t offset=iso_test_record(root,20,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY,&special,1);
	special=1;
	offset+=iso_test_record(root+offset,20,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY,&special,1);
	static const uint8_t dirname[]="DIR";
	offset+=iso_test_record(root+offset,30,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT,dirname,sizeof(dirname)-1);
	offset+=iso_test_record(root+offset,40,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT,dirname,sizeof(dirname)-1);
	offset+=iso_test_record(root+offset,42,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT,dirname,sizeof(dirname)-1);
	offset+=iso_test_record(root+offset,43,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT,dirname,sizeof(dirname)-1);
	offset+=iso_test_record(root+offset,31,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY,dirname,sizeof(dirname)-1);
	offset+=iso_test_record(root+offset,60,104,ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT,
		(const uint8_t*)"BOUND",5);
	iso_test_record(root+offset,61,36,ISO_RECORD_DIRECTORY,(const uint8_t*)"BOUND",5);
	offset=iso_test_record(directory,30,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY,&special,1);
	special=1;
	offset+=iso_test_record(directory+offset,30,OPTICAL_TEST_BLOCK,ISO_RECORD_DIRECTORY,&special,1);
	static const uint8_t filename[]="X;1";
	offset=68;
	offset+=iso_test_record(directory+offset,50,OPTICAL_TEST_BLOCK,ISO_RECORD_MULTI_EXTENT,filename,sizeof(filename)-1);
	iso_test_record(fixture->data+40U*OPTICAL_TEST_BLOCK,51,17,ISO_RECORD_MULTI_EXTENT,filename,sizeof(filename)-1);
	iso_test_record(fixture->data+43U*OPTICAL_TEST_BLOCK,52,11,0,filename,sizeof(filename)-1);
	iso_test_record(fixture->data+31U*OPTICAL_TEST_BLOCK,53,9,0,filename,sizeof(filename)-1);
	for(size_t i=0;i<OPTICAL_TEST_BLOCK;i++)fixture->data[50U*OPTICAL_TEST_BLOCK+i]=optical_test_pattern(i);
	for(size_t i=0;i<17;i++)fixture->data[51U*OPTICAL_TEST_BLOCK+i]=optical_test_pattern(OPTICAL_TEST_BLOCK+i);
	for(size_t i=0;i<11;i++)fixture->data[52U*OPTICAL_TEST_BLOCK+i]=optical_test_pattern(OPTICAL_TEST_BLOCK+17+i);
	memset(fixture->data+53U*OPTICAL_TEST_BLOCK,0xa5,9);
	special=0;
	uint8_t*bounded=fixture->data+60U*OPTICAL_TEST_BLOCK;
	offset=iso_test_record(bounded,60,0,ISO_RECORD_DIRECTORY,&special,1);
	special=1;
	offset+=iso_test_record(bounded+offset,60,0,ISO_RECORD_DIRECTORY,&special,1);
	offset+=iso_test_record(bounded+offset,54,1,ISO_RECORD_MULTI_EXTENT,
		filename,sizeof(filename)-1);
	iso_test_record(fixture->data+61U*OPTICAL_TEST_BLOCK,55,1,0,
		filename,sizeof(filename)-1);
}

static void iso_parent_multiextent_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_test_mount*mount=zalloc(sizeof(*mount));
	file*directory=NULL,*bounded=NULL,*entry=NULL;
	const size_t expected_size=OPTICAL_TEST_BLOCK+28;
	uint8_t*data=NULL;
	if(!check(fixture&&mount,"allocate a non-contiguous ISO parent extent fixture"))goto out;
	if(!check(!optical_fixture_init(fixture,512),"initialize a non-contiguous ISO parent extent fixture"))goto out;
	data=malloc(expected_size);
	if(!check(data!=NULL,"allocate a multi-extent file read buffer"))goto out;
	iso_parent_multiextent_fixture(fixture);
	if(!check(!optical_test_mount_open(fixture,"iso9660",mount),"mount a non-contiguous ISO directory fixture"))goto out;
	if(!check(!file_lookup(mount->root,&directory,"DIR",FILE_READ),"lookup a multi-extent ISO directory"))goto out;
	if(check(!file_lookup(directory,&entry,"X",FILE_READ),"load a file continuation through the parent logical cursor")){
		size_t size=0;
		check(!file_get_size(entry,&size)&&size==expected_size,"combine all file continuation lengths across zero slots");
		check(!file_pread(entry,0,data,expected_size)&&payload(data,0,expected_size,false),
			"read file data from the logical continuation extents in order");
		file_unref(entry);
		entry=NULL;
	}
	optical_node*directory_node=directory->userdata;
	directory_node->read=iso_test_directory_read;
	directory_node->private=fixture;
	dcache_invalidate(mount->fs);
	fixture->mutate_read=40U*OPTICAL_TEST_BLOCK;
	fixture->mutate_write=fixture->mutate_read+33U;
	fixture->mutate_value='Y';
	fixture->mutate_after=2;
	fixture->mutate_seen=0;
	check(file_lookup(directory,&entry,"X",FILE_READ)==EIO&&!entry,
		"reject a changed continuation in the next logical extent instead of an out-of-order physical extent");
	if(check(!file_lookup(mount->root,&bounded,"BOUND",FILE_READ),
		"lookup a parent directory with a short continuation extent")){
		optical_node*bounded_node=bounded->userdata;
		bounded_node->read=iso_test_directory_read;
		bounded_node->private=fixture;
		fixture->mutate_read=61U*OPTICAL_TEST_BLOCK;
		fixture->mutate_write=fixture->mutate_read;
		fixture->mutate_value=60;
		fixture->mutate_after=2;
		fixture->mutate_seen=0;
		fixture->guard_read=fixture->mutate_read;
		fixture->guard_reads=0;
		fixture->guard_active=false;
		int error=file_lookup(bounded,&entry,"X",FILE_READ);
		check(error==EIO&&!entry,"reject a changed continuation length during lookup");
		check(fixture->mutate_seen==2,"change the continuation length after directory enumeration");
		check(fixture->guard_reads==1,"the loader reads only the continuation length byte");
	}
out:
	file_unref(entry);
	file_unref(bounded);
	file_unref(directory);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(mount);
	free(fixture);
	free(data);
}

static void exfat_malformed_suite(void){
	uint8_t*data=zalloc(EXFAT_ENTRY_SIZE*8U);
	exfat_volume volume={.sector_size=512};
	optical_super super={.private=&volume};
	optical_node directory={.super=&super,.type=FILE_FOLDER,.inline_data=data,.inline_size=EXFAT_ENTRY_SIZE*8U};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(data,"allocate malformed exFAT directory entries"))return;
	data[0]=0x85,data[1]=4;
	data[EXFAT_ENTRY_SIZE]=0xc0;
	exfat_test_entry(data+EXFAT_ENTRY_SIZE*5U,"ok",0,0);
	check(!exfat_next(&directory,&cursor,&entry)&&!strcmp(entry.name,"ok"),
		"skip a multi-extension corrupt exFAT entry set and continue the directory");
	free(data);
}

static void exfat_dot_suite(void){
	uint8_t*data=zalloc(EXFAT_ENTRY_SIZE*6U);
	exfat_volume volume={.sector_size=512};
	optical_super super={.private=&volume};
	optical_node directory={.super=&super,.type=FILE_FOLDER,.inline_data=data,.inline_size=EXFAT_ENTRY_SIZE*6U};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(data,"allocate exFAT dot-name directory entries"))return;
	exfat_test_entry(data,".",0,0);
	exfat_test_entry(data+EXFAT_ENTRY_SIZE*3U,"ok",0,0);
	check(!exfat_next(&directory,&cursor,&entry)&&!strcmp(entry.name,"ok"),
		"reject a stored exFAT dot name without stopping the directory");
	free(data);
}

static void exfat_identity_suite(void){
	uint8_t*data=zalloc(EXFAT_ENTRY_SIZE*6U);
	exfat_volume volume={.sector_size=512};
	optical_super super={.private=&volume};
	optical_node directory={.super=&super,.type=FILE_FOLDER,.location=2,.ino=EXFAT_ROOT_INO,.inline_data=data,.inline_size=EXFAT_ENTRY_SIZE*6U};
	optical_node other={.super=&super,.type=FILE_FOLDER,.location=3,.ino=EXFAT_ROOT_INO+0x100000000ULL,.inline_data=data,.inline_size=EXFAT_ENTRY_SIZE*6U};
	optical_node*first=NULL,*second=NULL,*again=NULL,*foreign=NULL;
	if(!check(data,"allocate exFAT empty-file identity entries"))goto out;
	exfat_test_entry(data,"a",0,0);
	exfat_test_entry(data+EXFAT_ENTRY_SIZE*3U,"b",0,0);
	check(!exfat_load_entry(&directory,0,&first)&&first,"load the first empty exFAT file");
	check(!exfat_load_entry(&directory,EXFAT_ENTRY_SIZE*3U,&second)&&second,"load the second empty exFAT file");
	check(first&&second&&first->ino!=second->ino,
		"derive distinct exFAT inode numbers from directory entry positions");
	check(!exfat_load_entry(&directory,0,&again)&&again&&first&&again->ino==first->ino,
		"keep an exFAT inode number stable across repeated lookups");
	check(!exfat_load_entry(&other,0,&foreign)&&foreign&&first&&foreign->ino!=first->ino,
		"keep exFAT inode numbers distinct across directories");
	uint64_t low=exfat_ino_for_entry(&directory,0);
	uint64_t high=exfat_ino_for_entry(&directory,UINT64_C(0x100000000));
	uint64_t high_next=exfat_ino_for_entry(&directory,UINT64_C(0x100000020));
	check(low!=high&&high!=high_next,
		"retain the full exFAT directory entry index above the 32-bit offset boundary");
	check(low==exfat_ino_for_entry(&directory,0),
		"keep the exFAT inode composite stable");
out:
	optical_node_put(foreign);
	optical_node_put(again);
	optical_node_put(second);
	optical_node_put(first);
	free(data);
}

static void udf_malformed_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	uint8_t*data=zalloc(256);
	optical_super super={.block_size=OPTICAL_TEST_BLOCK};
	optical_node directory={.super=&super,.type=FILE_FOLDER,.inline_data=data,.inline_size=0};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(data&&fixture,"allocate malformed UDF directory entries"))goto out;
	if(!check(!optical_fixture_init(fixture,2048),"initialize a malformed UDF media fixture"))goto out;
	super.disk=&fixture->disk;
	super.bytes=fixture->size;
	static const uint8_t invalid[]={7,'x'};
	static const uint8_t dot[]={8,'.'};
	static const uint8_t ok[]={8,'o','k'};
	size_t offset=udf_test_identifier(data,invalid,sizeof(invalid));
	offset+=udf_test_identifier(data+offset,dot,sizeof(dot));
	offset+=udf_test_identifier(data+offset,ok,sizeof(ok));
	directory.inline_size=offset;
	directory.size=offset;
	check(!udf_next(&directory,&cursor,&entry)&&!strcmp(entry.name,"ok"),
		"skip malformed and reserved UDF names and continue the directory");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
	free(data);
}

static void mounted_suite(optical_fixture*fixture,optical_test_mount*mount,const char*name,size_t size,bool sparse,bool owned){
	file*first=NULL,*second=NULL,*created=NULL;
	uint8_t*data=malloc(4096);
	if(!check(data!=NULL,"allocate a bounded optical read buffer"))return;
	if(!check(!file_lookup(mount->root,&first,name,FILE_READ),"lookup a regular file in an optical volume"))goto out;
	if(!check(!file_lookup(mount->root,&second,name,FILE_READ),"open a second independent file description"))goto out;
	check(first!=second&&first->ino==second->ino,"independent handles retain the same backing inode identity");
	check(second->f_mapping==first->f_mapping&&
		!file_pread(second,0,data,19)&&payload(data,0,19,sparse),
		"cached optical open restores the shared file mapping");
	size_t actual=0,done=0;
	check(!file_get_size(first,&actual)&&actual==size,"report multi-extent file information length");
	check(!file_read(first,data,19,&done)&&done==19&&payload(data,0,done,sparse),"read an unaligned file prefix");
	check(second->pos==0,"a second open position is unaffected by the first read");
	check(!file_pread(first,2031,data,128)&&payload(data,2031,128,sparse)&&first->pos==19,"pread crosses an extent boundary without changing position");
	check(!file_set_pos(first,(off_t)size-13),"seek near the optical file end");
	check(!file_read(first,data,100,&done)&&done==13&&payload(data,size-13,done,sparse),"clip the final read at EOF");
	check(!file_read(first,data,100,&done)&&done==0,"EOF returns a zero-byte successful read");
	file_metadata metadata;
	file_perm perm={0};
	check((mount->fs->mount_flags&(MS_NOSUID|MS_NODEV))==(MS_NOSUID|MS_NODEV),
		"optical mounts enforce nosuid and nodev policies");
	check(!file_get_perm(first,&perm)&&
		perm.uid==(owned?1001U:0U)&&perm.gid==(owned?1002U:0U)&&
		!!(perm.mode&S_ISUID)==owned,
		"optical inode ownership and set-id mode are preserved");
	file_perm_fini(&perm);
	check(
		!file_get_metadata(first,&metadata)&&metadata.allocated_size>0&&metadata.settable==0&&
		(metadata.attributes&FILE_ATTRIBUTE_READ_ONLY)&&metadata.times.modify==1709208000,
		"optical metadata includes allocation, readonly policy and recording time"
	);
	file_metadata change={.fields=FILE_METADATA_MODE,.mode=0600};
	check(file_set_metadata(first,&change)==EROFS,"metadata mutation is denied on readonly media");
	check(file_lookup(mount->root,&created,name,FILE_RW)==EROFS&&!created,"a writable file open fails with EROFS");
	check(file_create(mount->root,&created,"new",FILE_RW,0600)==EROFS,"new file creation is denied");
	check(file_remove(first)==EROFS,"unlink does not modify optical directory data");
	struct statfs stats;
	check(!file_statfs(first,&stats)&&stats.f_bsize==2048&&stats.f_bfree==0&&(stats.f_flags&ST_RDONLY),"statfs reports immutable logical block geometry");
	char label[FILE_NAME_MAX];
	check(!filesystem_get_label(mount->fs,label,sizeof(label))&&!strcmp(label,"OPTICAL"),"decode the optical volume label");
	check(filesystem_set_label(mount->fs,"changed")==EROFS,"changing a volume label is rejected");
	check(!filemap_invalidate(second->f_mapping),
		"discard cached sectors before testing backend read failures");
	fixture->fail_reads=true;
	check(file_pread(second,0,data,32)==EIO,"backend read failures propagate to the caller");
	fixture->fail_reads=false;
	check(!fixture->writes,"no readonly operation reached a block write");
out:
	file_unref(created);
	file_unref(second);
	file_unref(first);
	free(data);
}

static __attribute__((noinline)) int iso_suite(unsigned logical_block,bool joliet,unsigned fail_after){
	optical_fixture*fixture=fixture_alloc(sizeof(*fixture),&fail_after);
	optical_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	optical_test_mount*other=fixture_alloc(sizeof(*other),&fail_after);
	int r=ENOMEM;
	if(!fixture||!mount||!other)goto out;
	r=0;
	if(!check(!optical_fixture_init(fixture,logical_block),"initialize an ISO9660 block fixture"))goto out;
	optical_test_iso(fixture,joliet);
	bool matched=false;
	fixture->disk.read_only=false;
	fs_driver*driver=fs_driver_lookup("iso9660");
	check(driver&&driver->fs_probe&&!driver->fs_probe(&fixture->disk,&matched)&&matched,"identify ISO media before opening a filesystem");
	check(!blk_raw_write_protected(&fixture->disk),"ISO identification does not acquire a temporary readonly claim");
	fixture->disk.read_only=true;
	if(!check(!optical_test_mount_open(fixture,"iso9660",mount),"mount externally laid-out ISO9660 descriptors"))goto out;
	const char*name=joliet?"\xe6\xb5\x8b\xe8\xaf\x95.bin":"normal.bin";
	mounted_suite(fixture,mount,name,2048+173,false,!joliet);
	char entry[FILE_NAME_MAX];
	size_t pos=0;
	check(!file_readdir(mount->root,&pos,entry,sizeof(entry))&&!strcmp(entry,name),"readdir hides dot entries and coalesces ISO multi extents");
	file_dirent_info info;
	file*listed=NULL;
	int listed_error=file_readdir_info(mount->root,0,entry,sizeof(entry),&info);
	int open_error=file_open(mount->root,&listed,name,FILE_READ);
	check(!listed_error&&!open_error&&info.ino==listed->ino&&info.type==FILE_DT_REG,
		"optical readdir returns the child inode and type");
	if(listed)file_unref(listed);
	check(file_readdir(mount->root,&pos,entry,sizeof(entry))==ENOENT,"multi-extent continuation is not a duplicate name");
	check(!optical_test_mount_open(fixture,"iso9660",other),"concurrent readonly mounts share the medium claim");
	optical_test_mount_close(other);
	check(blk_claimed(&fixture->disk),"releasing one mount preserves the other claim");
	optical_test_mount_close(mount);
	check(!blk_claimed(&fixture->disk),"the last ISO mount releases the shared claim");
	fixture->data[16*2048+156]=1;
	check(optical_test_mount_open(fixture,"iso9660",mount)==EIO,"reject an undersized root directory record");
	optical_test_mount_close(mount);
	check(!blk_claimed(&fixture->disk),"a rejected ISO descriptor does not leak its media claim");
out:
	if(other)optical_test_mount_close(other);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(other);
	free(mount);
	free(fixture);
	return r;
}

static void iso_descriptor_bounds_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_test_mount*mount=zalloc(sizeof(*mount));
	if(!check(fixture&&mount,"allocate ISO volume descriptor boundary fixtures"))goto out;
	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize ISO volume descriptor boundary fixtures"))goto out;
	optical_test_iso(fixture,true);
	uint8_t*pvd=fixture->data+16U*OPTICAL_TEST_BLOCK;
	uint8_t*svd=fixture->data+17U*OPTICAL_TEST_BLOCK;
	iso_test_both32(pvd+ISO_VOLUME_BLOCKS,400);
	iso_test_both32(svd+ISO_VOLUME_BLOCKS,400);
	iso_test_both32(pvd+ISO_VOLUME_ROOT+2,410);
	check(optical_test_mount_open(fixture,"iso9660",mount)==EIO&&
		fixture->highest_device_read<=400U*OPTICAL_TEST_BLOCK,
		"reject an out-of-volume PVD root before probing its extent");
	optical_test_mount_close(mount);
	optical_fixture_destroy(fixture);

	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize fixed-size PVD root record fixture"))goto out;
	optical_test_iso(fixture,false);
	pvd=fixture->data+16U*OPTICAL_TEST_BLOCK;
	pvd[ISO_VOLUME_ROOT]=ISO_RECORD_MINIMUM+1;
	check(optical_test_mount_open(fixture,"iso9660",mount)==EIO,
		"reject a PVD root record that exceeds its fixed 34-byte slot");
	optical_test_mount_close(mount);
	optical_fixture_destroy(fixture);

	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize multi-extent PVD root record fixture"))goto out;
	optical_test_iso(fixture,true);
	pvd=fixture->data+16U*OPTICAL_TEST_BLOCK;
	pvd[ISO_VOLUME_ROOT+25]=ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT;
	check(optical_test_mount_open(fixture,"iso9660",mount)==EIO,
		"reject a multi-extent PVD root record even with a valid Joliet root");
	optical_test_mount_close(mount);
	optical_fixture_destroy(fixture);

	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize fixed-size SVD root record fixture"))goto out;
	optical_test_iso(fixture,true);
	svd=fixture->data+17U*OPTICAL_TEST_BLOCK;
	svd[ISO_VOLUME_ROOT]=ISO_RECORD_MINIMUM+1;
	check(optical_test_mount_open(fixture,"iso9660",mount)==EIO,
		"reject an SVD root record that exceeds its fixed 34-byte slot");
	optical_test_mount_close(mount);
	optical_fixture_destroy(fixture);

	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize multi-extent SVD root record fixture"))goto out;
	optical_test_iso(fixture,true);
	svd=fixture->data+17U*OPTICAL_TEST_BLOCK;
	svd[ISO_VOLUME_ROOT+25]=ISO_RECORD_DIRECTORY|ISO_RECORD_MULTI_EXTENT;
	check(optical_test_mount_open(fixture,"iso9660",mount)==EIO,
		"reject a multi-extent SVD root record");
	out:
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(mount);
	free(fixture);
}

static void iso_block_offset_overflow_suite(void)
{
	optical_fixture *fixture = zalloc(sizeof(*fixture));
	optical_test_mount *mount = zalloc(sizeof(*mount));
	optical_node *node = NULL;
	optical_node *root;
	optical_super *super;
	optical_extent extent;
	optical_node parent;
	uint8_t *pvd;
	uint64_t bytes, blocks, block, location;
	uint32_t block_size;
	int error;

	if (!check(fixture&&mount,"allocate ISO block offset overflow fixtures"))
		goto out;
	if (!check(!optical_fixture_init(fixture, OPTICAL_TEST_BLOCK),
		   "initialize ISO block offset overflow fixtures"))
		goto out;
	optical_test_iso(fixture, false);
	pvd = fixture->data + 16U * OPTICAL_TEST_BLOCK;
	iso_test_both32(pvd + ISO_VOLUME_BLOCKS, UINT32_MAX);
	check(optical_test_mount_open(fixture, "iso9660", mount) == EINVAL,
	      "reject a PVD with an unrepresentable block count");
	optical_test_mount_close(mount);
	optical_fixture_destroy(fixture);

	if (!check(!optical_fixture_init(fixture, 512),
		   "initialize an overflowing ISO record fixture"))
		goto out;
	optical_test_iso(fixture, false);
	if (!check(!optical_test_mount_open(fixture, "iso9660", mount),
		   "mount an ISO record overflow fixture"))
		goto out;
	root = mount->root->userdata;
	super = root->super;
	extent = (optical_extent){
		100U * OPTICAL_TEST_BLOCK, 2U * OPTICAL_TEST_BLOCK, false,
	};
	parent = (optical_node){
		.super = super,
		.type = FILE_FOLDER,
		.size = extent.length,
		.extents = &extent,
		.extent_count = 1,
		.read = iso_test_directory_read,
		.private = fixture,
	};
	bytes = super->bytes;
	blocks = super->blocks;
	block_size = super->block_size;
	super->bytes = UINT64_MAX;
	super->block_size = UINT32_MAX;
	block = (uint64_t)UINT32_MAX + UINT8_MAX;
	super->blocks = block + 1;
	location = extent.offset + 96;
	iso_test_record(fixture->data + location, UINT32_MAX, 1, 0,
			(const uint8_t *)"X", 1);
	fixture->data[location + 1] = UINT8_MAX;
	error = iso_test_load_parent(&parent, location, &node);
	check(error == EIO && !node,
	      "reject a record whose block offset multiplication overflows");
	super->bytes = bytes;
	super->blocks = blocks;
	super->block_size = block_size;
out:
	optical_node_put(node);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(mount);
	free(fixture);
}

static void iso_test_ce4(uint8_t*data,uint32_t first,uint32_t second,
	uint32_t third,uint32_t fourth
){
	const uint32_t blocks[4]={first,second,third,fourth};
	for(unsigned i=0;i<4U;i++){
		uint8_t*ce=data+i*28U;
		ce[0]='C',ce[1]='E',ce[2]=28,ce[3]=1;
		optical_test_le32(ce+4,blocks[i]);
		optical_test_le32(ce+12,0);
		optical_test_le32(ce+20,112);
	}
}

static void iso_malformed_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_super super={0};
	iso_volume volume={.rock_ridge=true};
	optical_node directory={0};
	uint8_t*records=zalloc(2048);
	iso_record*first=(iso_record*)records;
	optical_node*node=NULL;
	iso_rock_ridge*result=zalloc(sizeof(*result));
	if(!check(fixture&&records&&result&&
		!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize malformed ISO fixture"))goto out;
	super.disk=&fixture->disk,super.bytes=fixture->size;
	super.block_size=OPTICAL_TEST_BLOCK,super.blocks=fixture->size/OPTICAL_TEST_BLOCK;
	super.private=&volume;
	directory.super=&super,directory.size=sizeof(records),directory.inline_data=records;
	first->length=63,first->name_length=1,first->name[0]='x';
	optical_test_le32(first->extent,0xffffffffU);
	optical_test_le32(first->size,1);
	check(iso_load(&super,0,&node)==EIO&&!node,
		"reject an ISO extent beyond the volume before publishing a node");
	first->flags=ISO_RECORD_MULTI_EXTENT;
	check(iso_next(&directory,&(uint64_t){0},&(optical_entry){0})==EIO,
		"reject an ISO multi-extent record that runs past the directory");
	uint8_t continuation[28]={0};
	continuation[0]='C',continuation[1]='E',continuation[2]=28,continuation[3]=1;
	optical_test_le32(continuation+4,super.blocks);
	optical_test_le32(continuation+12,0);
	optical_test_le32(continuation+20,1);
	memcpy(records+35,continuation,sizeof(continuation));
	check(iso_rock_parse(&super,first,result)!=0,
		"reject an out-of-range Rock Ridge continuation block");
	first->length=146;
	iso_test_ce4(records+34U,300U,301U,302U,303U);
	for(unsigned i=0;i<4U;i++)
		iso_test_ce4(fixture->data+(300U+i)*OPTICAL_TEST_BLOCK,
			304U+4U*i,305U+4U*i,306U+4U*i,307U+4U*i);
	for(unsigned i=0;i<16U;i++)
		iso_test_ce4(fixture->data+(304U+i)*OPTICAL_TEST_BLOCK,
			320U+4U*i,321U+4U*i,322U+4U*i,323U+4U*i);
	for(unsigned i=0;i<64U;i++){
		uint32_t block=384U+i%4U;
		iso_test_ce4(fixture->data+(320U+i)*OPTICAL_TEST_BLOCK,
			block,block,block,block);
	}
	memzero(result,sizeof(*result));
	check(iso_rock_parse(&super,first,result)==ELOOP,
		"bound total Rock Ridge continuation fanout");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
	free(result);
	free(records);
}

static void iso_rock_continuation_bounds_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_super super={0};
	iso_volume volume={.rock_ridge=true};
	uint8_t*record=zalloc(ISO_RECORD_MAXIMUM);
	iso_rock_ridge*result=zalloc(sizeof(*result));
	if(!check(fixture&&record&&result&&!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize Rock Ridge continuation boundary fixtures"))goto out;
	super.disk=&fixture->disk,super.bytes=fixture->size;
	super.block_size=OPTICAL_TEST_BLOCK,super.blocks=OPTICAL_TEST_BLOCKS;
	super.private=&volume;
	iso_test_record_ce(record,300,OPTICAL_TEST_BLOCK-4,8);
	uint8_t*continuation=fixture->data+301U*OPTICAL_TEST_BLOCK;
	continuation[0]='N',continuation[1]='M',continuation[2]=8,continuation[3]=1;
	continuation[4]=0,continuation[5]='l',continuation[6]='e',continuation[7]='a';
	check(iso_rock_parse(&super,(const iso_record*)record,result)==EIO&&
		fixture->highest_device_read==0&&!result->named,
		"reject a Rock Ridge CE crossing a logical block without reading it");
	super.blocks=590;
	iso_test_record_ce(record,589,OPTICAL_TEST_BLOCK-4,8);
	continuation=fixture->data+590U*OPTICAL_TEST_BLOCK;
	continuation[0]='N',continuation[1]='M',continuation[2]=8,continuation[3]=1;
	continuation[4]=0,continuation[5]='v',continuation[6]='o',continuation[7]='l';
	memzero(result,sizeof(*result));
	check(iso_rock_parse(&super,(const iso_record*)record,result)==EIO&&
		fixture->highest_device_read==0&&!result->named,
		"reject a Rock Ridge CE crossing the declared volume end without reading it");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
	free(result);
	free(record);
}

static void iso_rock_metadata_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_super super={0};
	iso_volume volume={.rock_ridge=true};
	optical_node*node=NULL;
	uint8_t*record=zalloc(ISO_RECORD_MAXIMUM);
	iso_rock_ridge*rock=zalloc(sizeof(*rock));
	if(!check(fixture&&record&&rock,"allocate Rock Ridge inode metadata fixtures"))goto out;
	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize Rock Ridge inode metadata fixtures"))goto out;
	super.disk=&fixture->disk,super.bytes=fixture->size;
	super.block_size=OPTICAL_TEST_BLOCK,super.blocks=OPTICAL_TEST_BLOCKS;
	super.private=&volume;
	iso_test_record(record,310,0,0,(const uint8_t*)"R",1);
	uint8_t*cl=record+record[0];
	cl[0]='C',cl[1]='L',cl[2]=12,cl[3]=1;
	optical_test_le32(cl+4,301);
	record[0]=(uint8_t)(record[0]+12U);
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	iso_test_record(fixture->data+301U*OPTICAL_TEST_BLOCK,399,OPTICAL_TEST_BLOCK,
		ISO_RECORD_DIRECTORY,(const uint8_t*)".",1);
	check(!iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)&&node&&
		node->type==FILE_FOLDER&&S_ISDIR(node->mode),
		"load an RRIP CL placeholder without the ISO directory flag as a directory");
	optical_node_put(node),node=NULL;
	optical_test_le32(cl+4,0);
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)==EIO&&!node,
		"reject an RRIP CL relocation to block zero");
	static const uint32_t invalid_modes[]={0,0170000,0xffffffffU};
	for(size_t i=0;i<ARRAY_SIZE(invalid_modes);i++){
		iso_test_record(record,310,1,0,(const uint8_t*)"P",1);
		iso_test_px(record,invalid_modes[i]);
		memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
		check(iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)==EIO&&!node,
			"reject an unsupported Rock Ridge PX file type");
	}
	iso_test_record(record,310,1,0,(const uint8_t*)"P",1);
	record[0]=(uint8_t)(record[0]+iso_test_pn(record+record[0],0,0x1234));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(!iso_rock_parse(&super,(const iso_record*)(fixture->data+300U*OPTICAL_TEST_BLOCK),rock)&&
		rock->device_valid&&rock->rdev==makedev(0x12,0x34),
		"decode the Rock Ridge PN device number");
	static const struct{
		uint32_t high;
		uint32_t low;
		const char*message;
	} invalid_devices[]={
		{0x1000,0x1234,"reject a Rock Ridge PN major beyond the device range"},
		{1,0x100000,"reject a Rock Ridge PN minor beyond the device range"},
	};
	for(size_t i=0;i<ARRAY_SIZE(invalid_devices);i++){
		iso_test_record(record,310,1,0,(const uint8_t*)"N",1);
		record[0]=(uint8_t)(record[0]+iso_test_pn(record+record[0],
			invalid_devices[i].high,invalid_devices[i].low));
		memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
		check(iso_rock_parse(&super,(const iso_record*)(fixture->data+300U*OPTICAL_TEST_BLOCK),rock)==EIO,
			invalid_devices[i].message);
	}
	iso_test_record(record,310,1,0,(const uint8_t*)"R",1);
	iso_test_px(record,S_IFREG|0444);
	record[0]=(uint8_t)(record[0]+iso_test_pn(record+record[0],0,0x1234));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(!iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)&&node&&
		node->type==FILE_NORMAL&&S_ISREG(node->mode)&&node->rdev==0,
		"ignore a Rock Ridge PN device number on a regular file");
	optical_node_put(node),node=NULL;
	iso_test_record(record,310,1,0,(const uint8_t*)"F",1);
	iso_test_px(record,S_IFIFO|0600);
	record[0]=(uint8_t)(record[0]+iso_test_pn(record+record[0],0,0x1234));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(!iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)&&node&&
		node->type==FILE_PIPE&&S_ISFIFO(node->mode)&&node->rdev==0,
		"ignore a Rock Ridge PN device number on a FIFO");
	optical_node_put(node),node=NULL;
	iso_test_record(record,310,1,0,(const uint8_t*)"C",1);
	iso_test_px(record,S_IFCHR|0600);
	record[0]=(uint8_t)(record[0]+iso_test_pn(record+record[0],0,0x1234));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(!iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)&&node&&
		node->type==FILE_CHAR&&S_ISCHR(node->mode),
		"load a Rock Ridge character device mode");
	check(node&&node->rdev==makedev(0x12,0x34),
		"preserve the PN device number in the optical VFS node");
	optical_node_put(node),node=NULL;
	iso_test_record(record,310,1,ISO_RECORD_DIRECTORY,(const uint8_t*)"D",1);
	record[0]=(uint8_t)(record[0]+iso_test_sl(record+record[0],"target"));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)==EIO&&!node,
		"reject an SL symlink entry that still has directory type");
	iso_test_record(record,310,1,0,(const uint8_t*)"L",1);
	iso_test_px(record,S_IFREG|0444);
	record[0]=(uint8_t)(record[0]+iso_test_sl(record+record[0],"target"));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)==EIO&&!node,
		"reject PX regular mode combined with Rock Ridge SL data");
	iso_test_record(record,310,1,0,(const uint8_t*)"L",1);
	iso_test_px(record,S_IFLNK|0777);
	record[0]=(uint8_t)(record[0]+iso_test_sl(record+record[0],"target"));
	memcpy(fixture->data+300U*OPTICAL_TEST_BLOCK,record,record[0]);
	check(!iso_load(&super,300U*OPTICAL_TEST_BLOCK,&node)&&node&&
		node->type==FILE_SYMLINK&&S_ISLNK(node->mode)&&!strcmp(node->link,"target"),
		"load a Rock Ridge symlink with matching PX mode and SL data");
	optical_node_put(node),node=NULL;
out:
	optical_node_put(node);
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
	free(rock);
	free(record);
}

static void iso_rock_name_limits_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_super super={0};
	iso_volume volume={.rock_ridge=true};
	uint8_t*record=zalloc(ISO_RECORD_MAXIMUM);
	iso_rock_ridge*result=zalloc(sizeof(*result));
	if(!check(fixture&&record&&result,"allocate Rock Ridge name limit fixtures"))goto out;
	if(!check(!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize Rock Ridge name limit fixtures"))goto out;
	super.disk=&fixture->disk,super.bytes=fixture->size;
	super.block_size=OPTICAL_TEST_BLOCK,super.blocks=OPTICAL_TEST_BLOCKS;
	super.private=&volume;
	iso_test_record_ce(record,300,0,325);
	uint8_t*continuation=fixture->data+300U*OPTICAL_TEST_BLOCK;
	size_t offset=0;
	for(unsigned i=0;i<5U;i++){
		uint8_t*entry=continuation+offset;
		entry[0]='N',entry[1]='M',entry[2]=65,entry[3]=1,entry[4]=0;
		memset(entry+5,'n',60);
		offset+=65;
	}
	check(iso_rock_parse(&super,(const iso_record*)record,result)==ENAMETOOLONG,
		"reject an NM continuation that exceeds the public name capacity");
	iso_test_record(record,310,0,0,(const uint8_t*)"X",1);
	uint8_t*entry=record+record[0];
	entry[0]='N',entry[1]='M',entry[2]=6,entry[3]=1,entry[4]=0,entry[5]='/';
	record[0]=(uint8_t)(record[0]+6U);
	memzero(result,sizeof(*result));
	check(iso_rock_parse(&super,(const iso_record*)record,result)==EIO,
		"reject a slash in a Rock Ridge NM name");
	iso_test_record(record,310,0,0,(const uint8_t*)"X",1);
	entry=record+record[0];
	entry[0]='N',entry[1]='M',entry[2]=6,entry[3]=1,entry[4]=0,entry[5]=0;
	record[0]=(uint8_t)(record[0]+6U);
	memzero(result,sizeof(*result));
	check(iso_rock_parse(&super,(const iso_record*)record,result)==EIO,
		"reject an embedded NUL in a Rock Ridge NM name");
	iso_test_record_ce(record,300,0,1260);
	offset=0;
	for(unsigned i=0;i<5U;i++){
		uint8_t*entry=continuation+offset;
		entry[0]='S',entry[1]='L',entry[2]=252,entry[3]=1;
		entry[4]=0,entry[5]=0,entry[6]=245;
		memset(entry+7,'l',245);
		offset+=252;
	}
	check(iso_rock_parse(&super,(const iso_record*)record,result)==ENAMETOOLONG,
		"reject an SL continuation that exceeds the public path capacity");
	iso_test_record(record,310,0,0,(const uint8_t*)"X",1);
	iso_test_sl_component(record+record[0],'/');
	record[0]=(uint8_t)(record[0]+8U);
	memzero(result,sizeof(*result));
	check(iso_rock_parse(&super,(const iso_record*)record,result)==EIO,
		"reject a slash inside a Rock Ridge SL component");
	iso_test_record(record,310,0,0,(const uint8_t*)"X",1);
	iso_test_sl_component(record+record[0],0);
	record[0]=(uint8_t)(record[0]+8U);
	memzero(result,sizeof(*result));
	check(iso_rock_parse(&super,(const iso_record*)record,result)==EIO,
		"reject an embedded NUL in a Rock Ridge SL component");
	iso_test_record(record,310,0,0,(const uint8_t*)"S",1);
	record[0]=(uint8_t)(record[0]+7U);
	uint8_t*sp=record+ISO_RECORD_HEADER+record[32]+!(record[32]&1U);
	sp[0]='S',sp[1]='P',sp[2]=7,sp[3]=1,sp[4]=0xbe,sp[5]=0xef,sp[6]=10;
	volume.susp_skip=10;
	memzero(result,sizeof(*result));
	check(!iso_rock_parse(&super,(const iso_record*)record,result)&&!result->named&&
		!result->linked&&!result->mode_valid,
		"ignore SUSP entries after an SP skip exceeds the directory record");
out:
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
	free(result);
	free(record);
}

static void parser_malformed_suite(void){
	uint8_t*record=zalloc(1024);
	if(!check(record,"allocate malformed NTFS record"))goto out;
	memcpy(record,"FILE",4);
	optical_test_le16(record+4,42),optical_test_le16(record+6,2);
	optical_test_le16(record+42,1),optical_test_le16(record+44,2);
	optical_test_le16(record+510,1);
	check(ntfs_fixup(record,512)==0,
		"repair a valid NTFS fixup array");
	check(!memcmp(record+510,"\x02\x00",2),
		"restored NTFS sector bytes match the fixup table");
	optical_test_le16(record+510,3);
	check(ntfs_fixup(record,512)!=0,
		"reject malformed NTFS fixup ordering");
out:
	free(record);
}

static void parser_4k_record_suite(void){
	uint8_t*record=zalloc(4096);
	if(!check(record,"allocate 4K NTFS record"))return;
	memcpy(record,"FILE",4);
	optical_test_le16(record+4,48),optical_test_le16(record+6,9);
	optical_test_le16(record+48,7);
	for(unsigned i=1;i<9;i++){
		optical_test_le16(record+48+2*i,0x100+i);
		optical_test_le16(record+i*512-2,7);
	}
	check(ntfs_fixup(record,4096)==0,
		"repair a 4K record whose fixups cover every 512 bytes, as on 4K-sector media");
	check(record[1022]==2&&record[1023]==1&&record[4094]==8&&record[4095]==1,
		"every 512-byte stride of a 4K record gets its saved bytes back");
	free(record);
}

static void ntfs_overflow_suite(void){
	ntfs_volume volume={.cluster_size=4096};
	optical_super super={.private=&volume};
	uint8_t byte=0;
	size_t done=0;
	ntfs_run run={.vcn=0,.clusters=UINT64_MAX,.sparse=true};
	check(ntfs_runs_read(&super,&run,1,0,&byte,1,&done)==EOVERFLOW,
		"reject an NTFS run whose cluster byte length overflows");
	run=(ntfs_run){.vcn=0,.clusters=1,.lcn=UINT64_MAX};
	check(ntfs_runs_read(&super,&run,1,0,&byte,1,&done)==EOVERFLOW,
		"reject an NTFS run whose LCN byte offset overflows");
	run=(ntfs_run){.vcn=UINT64_MAX/4096U,.clusters=1,.sparse=true};
	check(ntfs_runs_read(&super,&run,1,UINT64_MAX,&byte,2,&done)==EOVERFLOW,
		"reject an NTFS read offset that wraps between run chunks");
	/* The part at VCN 0 has the size, without which nothing is read. */
	ntfs_attr attrs[]={
		{.size=1,.resident=&byte,.resident_size=1},
		{.vcn=UINT64_MAX,.size=1},
	};
	uint8_t*data=NULL;
	size_t size=0;
	check(ntfs_attrs_data(&super,attrs,ARRAYLEN(attrs),&data,&size)==EOVERFLOW&&!data,
		"reject an NTFS attribute VCN multiplication overflow");
	ntfs_compression compression={.unit_size=4096,.valid=4096};
	/* A hole ends the data of a unit, so the first extent is none. */
	optical_extent extents[]={
		{.length=1},
		{.length=UINT64_MAX,.hole=true},
	};
	optical_node node={.super=&super,.size=4096,.extents=extents,
		.extent_count=ARRAYLEN(extents),.private=&compression};
	check(ntfs_compressed_read(&node,0,&byte,1)==EOVERFLOW,
		"reject compressed NTFS extent end overflow");
}

static void exfat_checksum_suite(void){
	uint8_t*data=zalloc(EXFAT_ENTRY_SIZE*3U);
	exfat_volume volume={.sector_size=512};
	optical_super super={.private=&volume};
	optical_node directory={.super=&super,.inline_data=data,.inline_size=EXFAT_ENTRY_SIZE*3U};
	exfat_entry entry={0};
	if(!check(data,"allocate malformed exFAT entry set"))goto out;
	data[0]=0x85,data[1]=2;
	data[EXFAT_ENTRY_SIZE]=0xc0,data[EXFAT_ENTRY_SIZE+3]=1;
	check(exfat_entry_set(&directory,0,&entry)==EIO,
		"reject an exFAT entry set without its checksum");
out:
	free(data);
}

static void udf_name_encoding_suite(void){
	uint8_t*record=zalloc(128);
	optical_super super={.block_size=OPTICAL_TEST_BLOCK};
	optical_node directory={.super=&super,.type=FILE_FOLDER,.inline_data=record,.inline_size=128};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(!check(record,"allocate malformed UDF directory record"))goto out;
	optical_test_le16(record+16,UDF_FILE_IDENTIFIER);
	optical_test_le16(record+18,2);
	record[38]=2;
	record[39]=0xd8;
	record[40]=0;
	optical_test_le32(record+20,0);
	optical_test_le16(record+24,0);
	optical_test_udf_tag(record,UDF_FILE_IDENTIFIER,0,48);
	check(udf_next(&directory,&cursor,&entry)!=0,
		"reject a UDF FID with a malformed name encoding");
out:
	free(record);
}

static void erofs_malformed_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_super super={0};
	erofs_volume volume={.block_bits=11,.block_size=OPTICAL_TEST_BLOCK};
	optical_node node={0};
	if(!check(fixture&&!optical_fixture_init(fixture,OPTICAL_TEST_BLOCK),
		"initialize malformed EROFS fixture"))goto out;
	super.disk=&fixture->disk,super.bytes=fixture->size;
	super.block_size=OPTICAL_TEST_BLOCK,super.blocks=fixture->size/OPTICAL_TEST_BLOCK;
	super.private=&volume,node.super=&super,node.size=64;
	fixture->data[7]=0x80;
	check(erofs_compressed_init(&node,0,EROFS_COMPRESSED_FULL)==ENOTSUP&&
		!node.private,"reject an unsupported EROFS fragment inode");
	out:
	optical_node_put(&node);
	if(fixture)optical_fixture_destroy(fixture);
	free(fixture);
}

typedef struct optical_cycle_fixture{
	uint64_t target;
}optical_cycle_fixture;

static int optical_cycle_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	(void)directory;
	if(*cursor)return ENOENT;
	*cursor=1;
	strlcpy(entry->name,"loop",sizeof(entry->name));
	entry->location=((optical_cycle_fixture*)directory->super->private)->target;
	return 0;
}

static int optical_cycle_load(optical_super*super,uint64_t location,optical_node**node){
	optical_node*loaded=optical_node_new(super,location);
	if(!loaded)return ENOMEM;
	loaded->type=FILE_FOLDER;
	loaded->mode=S_IFDIR|0555;
	*node=loaded;
	return 0;
}

static const optical_format optical_cycle_format={
	.next=optical_cycle_next,
	.load=optical_cycle_load,
};

static void optical_cycle_suite(void){
	filesystem*fs=filesystem_new();
	file*ancestor=file_new(),*parent=NULL,*child=NULL;
	optical_cycle_fixture data={.target=42};
	optical_super super={.private=&data,.format=&optical_cycle_format};
	optical_node*a=optical_node_new(&super,42),*b=optical_node_new(&super,43);
	if(!check(fs&&ancestor&&a&&b,"initialize an optical directory-cycle fixture"))goto out;
	a->type=b->type=FILE_FOLDER,a->mode=b->mode=S_IFDIR|0555;
	ancestor->fs=filesystem_ref(fs);
	ancestor->type=FILE_FOLDER,ancestor->userdata=a;
	parent=file_new_child(ancestor,"b",FILE_FOLDER);
	if(!check(parent,"create an optical parent chain"))goto out;
	parent->userdata=b;
	check(optical_open(parent,&child,"loop",FILE_READ)==ELOOP&&!child,
		"reject an optical directory entry that names an ancestor");
out:
	file_unref(child);
	file_unref(parent);
	file_unref(ancestor);
	filesystem_unref(fs);
	optical_node_put(a);
	optical_node_put(b);
}

typedef struct optical_budget_fixture{
	uint64_t location;
	size_t directory_size;
	size_t directory_extents;
}optical_budget_fixture;

static int optical_budget_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	(void)directory;
	if(*cursor)return ENOENT;
	*cursor=1;
	strlcpy(entry->name,"next",sizeof(entry->name));
	entry->location=((optical_budget_fixture*)directory->super->private)->location++;
	return 0;
}

static int optical_budget_load(optical_super*super,uint64_t location,optical_node**node){
	optical_node*loaded=optical_node_new(super,location);
	if(!loaded)return ENOMEM;
	loaded->type=FILE_FOLDER;
	loaded->mode=S_IFDIR|0555;
	loaded->inline_size=((optical_budget_fixture*)super->private)->directory_size;
	loaded->extent_capacity=((optical_budget_fixture*)super->private)->directory_extents;
	*node=loaded;
	return 0;
}

static const optical_format optical_budget_format={
	.next=optical_budget_next,
	.load=optical_budget_load,
};

static void optical_budget_suite(void){
	filesystem*fs=filesystem_new();
	file*root=file_new(),*parent=NULL,*child=NULL;
	optical_budget_fixture data={.location=1,.directory_size=16U*1024U*1024U};
	optical_super super={.private=&data,.format=&optical_budget_format};
	optical_node*root_node=optical_node_new(&super,0);
	unsigned opened=0;
	int error=0;
	if(!check(fs&&root&&root_node,"initialize an optical lookup-budget fixture"))goto out;
	root_node->type=FILE_FOLDER,root_node->mode=S_IFDIR|0555;
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER,root->userdata=root_node;
	parent=file_ref(root);
	for(;opened<66U;opened++){
		error=optical_open(parent,&child,"next",FILE_READ);
		if(error)break;
		file_unref(parent);
		parent=file_ref(child);
		file_unref(child),child=NULL;
	}
	check(error==EFBIG,
		"a long chain of large directories is rejected before allocating again");
	check(opened<64U,
		"directory materializations stay below the lookup depth cap");
out:
	file_unref(child);
	file_unref(parent);
	file_unref(root);
	filesystem_unref(fs);
	optical_node_put(root_node);
}

static void optical_budget_extent_suite(void){
	filesystem*fs=filesystem_new();
	file*root=file_new(),*child=NULL,*grandchild=NULL;
	size_t capacity=(256U*1024U*1024U/sizeof(optical_extent))/2U+1U;
	optical_budget_fixture data={.location=1,.directory_extents=capacity};
	optical_super super={.private=&data,.format=&optical_budget_format};
	optical_node*root_node=optical_node_new(&super,0);
	if(!check(fs&&root&&root_node,"initialize an optical extent-array budget fixture"))goto out;
	root_node->type=FILE_FOLDER,root_node->mode=S_IFDIR|0555;
	root_node->extent_capacity=capacity;
	root->fs=filesystem_ref(fs);
	root->type=FILE_FOLDER,root->userdata=root_node;
	check(!optical_open(root,&child,"next",FILE_READ),
		"allow a directory chain while its extent arrays fit the lookup budget");
	if(child)check(optical_open(child,&grandchild,"next",FILE_READ)==EFBIG&&!grandchild,
		"count ancestor extent arrays against the optical lookup budget");
out:
	file_unref(grandchild);
	file_unref(child);
	file_unref(root);
	filesystem_unref(fs);
	optical_node_put(root_node);
}

static __attribute__((noinline)) int udf_suite(unsigned logical_block,unsigned fail_after){
	optical_fixture*fixture=fixture_alloc(sizeof(*fixture),&fail_after);
	optical_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	file*handle=NULL;
	int r=ENOMEM;
	if(!fixture||!mount)goto out;
	r=0;
	if(!check(!optical_fixture_init(fixture,logical_block),"initialize a UDF block fixture"))goto out;
	optical_test_udf(fixture);
	bool matched=false;
	fixture->disk.read_only=false;
	fs_driver*driver=fs_driver_lookup("udf");
	check(driver&&driver->fs_probe&&!driver->fs_probe(&fixture->disk,&matched)&&matched,"identify UDF media without mounting it");
	check(!blk_raw_write_protected(&fixture->disk),"UDF identification leaves raw-write policy unchanged");
	fixture->disk.read_only=true;
	if(!check(!optical_test_mount_open(fixture,"udf",mount),"mount CRC-protected UDF descriptors and a physical partition map"))goto out;
	mounted_suite(fixture,mount,"\xe6\xb5\x8b\xe8\xaf\x95.bin",5000,true,true);
	char text[32];
	size_t done=0;
	if(check(!file_lookup(mount->root,&handle,"Inline.txt",FILE_READ),"lookup an embedded UDF file")){
		check(!file_read(handle,text,sizeof(text),&done)&&done==5&&!memcmp(text,"hello",5),"read inline allocation data without an extent");
		file_unref(handle),handle=NULL;
	}
	if(check(!file_lookup(mount->root,&handle,"link",FILE_READ|FILE_NOFOLLOW),"lookup a UDF symlink without following it")){
		check(!file_readlink(handle,text,sizeof(text),&done)&&done==10&&!memcmp(text,"Inline.txt",10),"decode ECMA path components in a UDF symlink");
		file_unref(handle),handle=NULL;
	}
	check(!file_open(mount->root,&handle,"link",FILE_READ)&&handle->type==FILE_NORMAL,"VFS follows an optical symlink to its target");
	file_unref(handle),handle=NULL;
	uint8_t*continuation=fixture->data+(300+6)*2048;
	optical_test_le32(continuation+24,0xc0000000U|2048);
	optical_test_le32(continuation+28,6);
	optical_test_udf_tag(continuation,258,6,32);
	/* Reload the deliberately corrupted descriptor instead of its cached inode. */
	shrink_dcache_sb(mount->fs,SIZE_MAX);
	check(file_lookup(mount->root,&handle,"\xe6\xb5\x8b\xe8\xaf\x95.bin",FILE_READ)==ELOOP,"cyclic UDF allocation continuation is rejected");
	file_unref(handle),handle=NULL;
	optical_test_mount_close(mount);
	optical_test_udf(fixture);
	fixture->data[301*2048+56]^=1;
	check(optical_test_mount_open(fixture,"udf",mount)==EIO,"a corrupt file-entry CRC cannot publish a root");
	optical_test_mount_close(mount);
	check(!blk_claimed(&fixture->disk),"UDF mount failure releases the shared claim");
	optical_test_udf(fixture);
	uint8_t*logical=fixture->data+258*2048;
	logical[440]=2;
	optical_test_udf_tag(logical,6,258,446);
	check(optical_test_mount_open(fixture,"udf",mount)==ENOTSUP,"unsupported UDF partition maps fail explicitly");
out:
	file_unref(handle);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(mount);
	free(fixture);
	return r;
}

static void partition_claim_suite(void){
	optical_fixture*fixture=zalloc(sizeof(*fixture));
	optical_test_mount mount={0};
	gendisk*parent=zalloc(sizeof(*parent));
	unsigned char holder=0;
	if(!check(fixture&&parent,"allocate a partition claim fixture"))goto out;
	if(!check(!optical_fixture_init(fixture,2048),
		"initialize a partition claim fixture"))goto out;
	optical_test_iso(fixture,false);
	spinlock_init(&parent->claim_lock);
	spinlock_init(&parent->lifetime_lock);
	parent->capacity=fixture->disk.capacity+256U;
	parent->registered=true;
	fixture->disk.parent=parent;
	fixture->disk.start_sector=0;
	check(!blk_claim_range(parent,&holder,fixture->disk.capacity+64U,64U),
		"claim another partition exclusively");
	check(!optical_test_mount_open(fixture,"iso9660",&mount),
		"mount a read-only optical partition beside an exclusive partition");
	optical_test_mount_close(&mount);
	blk_release_range(parent,&holder,fixture->disk.capacity+64U,64U);
	check(!blk_claim_range(parent,&holder,0,64U),
		"claim the optical partition range exclusively");
	check(optical_test_mount_open(fixture,"iso9660",&mount)==EBUSY,
		"reject a read-only optical mount overlapping an exclusive range");
	optical_test_mount_close(&mount);
	blk_release_range(parent,&holder,0,64U);
	check(!blk_claimed(parent),"release optical partition test claims");
out:
	optical_test_mount_close(&mount);
	if(fixture){
		optical_fixture_destroy(fixture);
		free(fixture);
	}
	free(parent);
}

static __attribute__((noinline)) int cache_suite(unsigned fail_after){
	optical_fixture*fixture=fixture_alloc(sizeof(*fixture),&fail_after);
	optical_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	file*handle=NULL;
	uint8_t*data=fixture_alloc(2048,&fail_after);
	int r=ENOMEM;
	if(!fixture||!mount||!data)goto out;
	r=0;
	if(!check(!optical_fixture_init(fixture,2048),"initialize a native-sector cache fixture"))goto out;
	optical_test_iso(fixture,false);
	const unsigned size=64U*1024U+4096;
	uint8_t*directory=fixture->data+20*2048;
	size_t first=directory[0]+directory[directory[0]];
	size_t second=first+directory[first];
	optical_test_le32(directory+second+10,size-2048);
	for(unsigned i=0;i<size-2048;i++)fixture->data[25*2048+i]=optical_test_pattern(2048+i);
	if(!check(!optical_test_mount_open(fixture,"iso9660",mount),"mount the multi-extent streaming cache fixture"))goto out;
	if(!check(!file_lookup(mount->root,&handle,"normal.bin",FILE_READ),"open a streaming file through the VFS"))goto out;
	unsigned before=fixture->reads;
	bool valid=true;
	uint64_t first_window=0,largest=0;
	for(unsigned offset=0;offset<size;offset+=2048){
		size_t done=0;
		uint64_t bytes=fixture->read_bytes;
		if(file_read(handle,data,2048,&done)||done!=2048||!payload(data,offset,done,false))valid=false;
		bytes=fixture->read_bytes-bytes;
		if(!offset)first_window=bytes;
		largest=MAX(largest,bytes);
	}
	check(valid,"small sequential reads preserve bytes across cache and physical extent boundaries");
	check(first_window>2048&&largest>first_window,"sequential readahead grows beyond its first window");
	check(fixture->reads-before<=4,"small streaming reads are combined into bounded block transfers");
	unsigned cold=fixture->reads-before;
	before=fixture->reads;
	valid=true;
	for(unsigned offset=0;offset<size;offset+=2048)
		if(file_pread(handle,offset,data,2048)||!payload(data,offset,2048,false))valid=false;
	check(valid&&fixture->reads==before,"a second pass reads the complete file without disk I/O");
	log_debug("stream I/O: cold=%u warm=%u first=%llu largest=%llu bytes",
		cold,fixture->reads-before,(unsigned long long)first_window,(unsigned long long)largest);
	check(!filemap_invalidate(handle->f_mapping),
		"discard cached sectors before testing speculative read failures");
	file_unref(handle),handle=NULL;
	if(!check(!file_lookup(mount->root,&handle,"normal.bin",FILE_READ),"open an uncached description for speculative read failures"))goto out;
	fixture->fail_after=31*2048;
	check(!file_pread(handle,4096,data,2048)&&payload(data,4096,2048,false),"failed read-ahead does not hide a readable requested prefix");
	check(file_pread(handle,20*2048,data,2048)==EIO,"a requested unreadable sector still returns the real backend error");
out:
	file_unref(handle);
	if(mount)optical_test_mount_close(mount);
	if(fixture)optical_fixture_destroy(fixture);
	free(data);
	free(mount);
	free(fixture);
	return r;
}

static int erofs_name_result(const uint8_t*name,size_t length,bool embedded_nul){
	erofs_volume volume={.directory_block_size=64};
	optical_super super={.private=&volume};
	uint8_t data[64]={0};
	optical_node directory={
		.super=&super,.type=FILE_FOLDER,.inline_data=data,.inline_size=sizeof(data),
	};
	optical_entry entry={0};
	uint64_t cursor=0;
	if(embedded_nul){
		optical_test_le16(data+8,24);
		optical_test_le16(data+12+8,28);
		data[24]='a',data[26]='b',data[27]='c',data[28]='x';
	}else{
		optical_test_le16(data+8,12);
		if(length)memcpy(data+12,name,length);
	}
	return erofs_next(&directory,&cursor,&entry);
}

static void erofs_dirent_suite(void){
	static const uint8_t valid[]="valid";
	static const uint8_t slash[]="bad/name";
	check(erofs_name_result(valid,sizeof(valid),false)==0,
		"EROFS accepts an ordinary directory name");
	check(erofs_name_result(slash,sizeof(slash),false)==EIO,
		"EROFS rejects a slash in a directory name");
	check(erofs_name_result(NULL,0,false)==EIO,
		"EROFS rejects an empty directory name");
	check(erofs_name_result(NULL,0,true)==EIO,
		"EROFS rejects an embedded NUL in a directory name");
}

static int run(void){
	passed=failed=0;
	for(unsigned fail_after=1;fail_after<=3;fail_after++){
		check(iso_suite(512,false,fail_after)==ENOMEM,"ISO partial allocation cleans up with ENOMEM");
		check(cache_suite(fail_after)==ENOMEM,"optical cache partial allocation cleans up with ENOMEM");
		if(fail_after<=2)check(udf_suite(512,fail_after)==ENOMEM,"UDF partial allocation cleans up with ENOMEM");
	}
	check(!iso_suite(512,false,0),"allocate ISO fixtures");
	check(!iso_suite(2048,true,0),"allocate Joliet fixtures");
	iso_extent_bound_suite();
	iso_joliet_name_suite();
	iso_rock_name_suite();
	iso_rock_type_suite();
	iso_continuation_suite();
	iso_multiextent_suite();
	iso_record_bound_suite();
	iso_loader_initial_bound_suite();
	iso_parent_loader_bounds_suite();
	iso_parent_multiextent_suite();
	iso_multiextent_limit_suite();
	exfat_malformed_suite();
	exfat_dot_suite();
	exfat_identity_suite();
	udf_malformed_suite();
	iso_descriptor_bounds_suite();
	iso_block_offset_overflow_suite();
	iso_malformed_suite();
	iso_rock_continuation_bounds_suite();
	iso_rock_metadata_suite();
	iso_rock_name_limits_suite();
	parser_malformed_suite();
	parser_4k_record_suite();
	ntfs_overflow_suite();
	exfat_checksum_suite();
	udf_name_encoding_suite();
	erofs_malformed_suite();
	optical_cycle_suite();
	optical_budget_suite();
	optical_budget_extent_suite();
	check(!udf_suite(512,0),"allocate UDF fixtures");
	check(!udf_suite(2048,0),"allocate native-sector UDF fixtures");
	partition_claim_suite();
	check(!cache_suite(0),"allocate optical cache fixtures");
	check(!optical_cache_error_tests(),"optical cache completion and media contracts");
	erofs_dirent_suite();
	char name[16];
	const uint8_t invalid[]={16,0xd8,0x00};
	check(udf_decode(invalid,sizeof(invalid),name,sizeof(name))==EILSEQ,"an unpaired Unicode surrogate is rejected");
	check(optical_time(2023,2,29,0,0,0,0)==0,"invalid leap-day metadata is rejected");
	log_info("Optical filesystem self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(optical,"optical","ISO9660 and UDF readonly filesystems",run,SELFTEST_DEFAULT);
