/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-selftest"
#include<defines.h>
#include<errno.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<string.h>
#include"../../drivers/storage/block/block-inventory-private.h"
#include"../../drivers/storage/dm/dm-internal.h"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/storage/device-mapper.h>

static int dm_test_call(const char*method,ipcbus_writer*writer,uint64_t*reply,size_t capacity,size_t*length){
	const void*request;
	size_t size;
	int status,r=ipcbus_writer_finish(writer,&request,&size);
	if(!r)r=ipcbus_kconn_call(NULL,"/kernel/storage/default-key",method,request,size,
		reply,capacity,length,&status,0);
	return r?:status<0?-status:status;
}

static int dm_test_rebind(uint64_t handle,uint64_t dun){
	uint64_t request[64],reply[64];
	size_t length;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,handle);
	ipcbus_write_key(&writer,"backing");ipcbus_write_string(&writer,"dm-default-key-test");
	ipcbus_write_key(&writer,"start");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"length");ipcbus_write_int(&writer,32);
	ipcbus_write_key(&writer,"offset");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"iv_offset");ipcbus_write_int(&writer,16);
	ipcbus_write_key(&writer,"dun_start");ipcbus_write_int(&writer,dun);
	ipcbus_write_map_end(&writer);
	return dm_test_call("Rebind",&writer,reply,sizeof(reply),&length);
}

static __attribute__((noinline)) void dm_block_rebind_test(gendisk**mapped,dm_default_key_params*params,
	blk_crypto_key*key,unsigned*passed,unsigned*failed){
	uint64_t request[64],*reply,value[64];
	size_t length,count;
	int status,r;
	int64_t instance;
	ipcbus_writer writer;
	dm_default_key_binding binding;
	gendisk*reference;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!(reply=malloc(8192))){verify(false,"allocate block object test reply");return;}
	block_objects_flush();
	for(unsigned index=0;index<8;index++){
		uint64_t old_id=(*mapped)->registry_id;
		block_objects_test_pause(true);
		binding=(dm_default_key_binding){0};
		r=dm_default_key_detach(*mapped,&binding);
		if(!r){
			*mapped=NULL;
			reference=blk_disk_get_by_name("dm-default-key-test");
			if(!reference)r=ENODEV;
			else{
				r=dm_default_key_rebind(&binding,reference,0,32,0,params,key,mapped);
				if(r)blk_disk_put(reference);
			}
		}
		block_objects_test_pause(false);
		block_objects_flush();
		verify(!r&&*mapped&&(*mapped)->registry_id!=old_id,"rapid rebind creates a new disk instance");
		if(r||!*mapped)break;
		r=ipcbus_kproperty_get("/kernel/block/dm-0","Instance",value,sizeof(value),&length,NULL);
		verify(!r&&ipcbus_view_int(ipcbus_view_root(value,length,NULL),&instance)&&
			(uint64_t)instance==(*mapped)->registry_id,"rapid rebind publishes the new block instance");
		ipcbus_writer_init(&writer,request,sizeof(request));
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"prefix");ipcbus_write_string(&writer,"/kernel/block/dm-0");
		ipcbus_write_map_end(&writer);
		const void*data;
		r=ipcbus_writer_finish(&writer,&data,&length);
		if(!r)r=ipcbus_kconn_call(NULL,"/bus","List",data,length,reply,8192,&length,&status,0);
		if(!r&&status<0)r=-status;
		count=0;
		if(!r){
			ipcbus_view rows=ipcbus_view_root(reply,length,NULL);
			for(size_t row=0;row<ipcbus_view_count(rows);row++){
				ipcbus_view entry=ipcbus_view_at(rows,row);
				const char*path=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL);
				const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
				if(path&&name&&!strcmp(path,"/kernel/block/dm-0")&&!strcmp(name,"Instance"))count++;
			}
		}
		ipcbus_writer_fini(&writer);
		verify(!r&&count==1,"rapid rebind leaves one dm-0 object on ipcbus");
	}
	free(reply);
	#undef verify
}

static void dm_ipcbus_test(gendisk**mapped,unsigned*passed,unsigned*failed){
	static const char*const methods[]={"Inspect","Detach","Rebind","Resize"};
	uint64_t request[64],*reply;
	dm_default_key_state*states;
	ipcbus_method*method=NULL;
	ipcbus_property*property=NULL;
	ipcbus_kconn*connection=NULL;
	ipcbus_ksub*subscription=NULL;
	perm_cred stranger={.uid=1000,.gid=1000};
	size_t length,count;
	int64_t handle;
	ipcbus_writer writer;
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!(reply=malloc(8192))){verify(false,"allocate ipcbus reply");return;}
	for(size_t index=0;index<ARRAY_SIZE(methods);index++){
		r=ipcbus_call_lookup("/kernel/storage/default-key",methods[index],&stranger,&method);
		verify(r==EACCES&&!method,"deny non-root default-key method");
		if(method)ipcbus_method_put(method),method=NULL;
	}
	r=ipcbus_property_lookup("/kernel/storage/default-key","State",&stranger,PERM_READ,&property,NULL);
	verify(r==EACCES&&!property,"deny non-root default-key state");
	if(property)ipcbus_property_put(property);
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	r=dm_test_call("Inspect",&writer,reply,8192,&length);
	verify(!r&&ipcbus_view_type(ipcbus_view_root(reply,length,NULL))==IPCBUS_TYPE_ARRAY,
		"inspect mappings over ipcbus");
	r=ipcbus_kconn_create(0,&connection);
	if(!r)r=ipcbus_kconn_subscribe(connection,"/kernel/storage/default-key","Changed",0,&subscription);
	verify(!r,"subscribe to default-key changes");
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,(*mapped)->name);
	ipcbus_write_map_end(&writer);
	r=dm_test_call("Detach",&writer,reply,8192,&length);
	if(r||!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,length,NULL),"handle"),&handle)||handle<=0){
		verify(false,"detach over ipcbus and obtain lease");goto out;
	}
	verify(true,"detach over ipcbus and obtain lease");
	*mapped=NULL;
	if(subscription){
		struct ipcbus_recv_ent event;
		bool received=false;
		for(unsigned index=0;index<8&&!received;index++){
			size_t got=0;
			if(ipcbus_kconn_recv(connection,NULL,0,&event,1,3000,&got)||!got)break;
			if(event.type==IPCBUS_MSG_EVENT){
				const char*name=ipcbus_view_string(ipcbus_kconn_value(connection,&event),NULL);
				received=name&&!strcmp(name,"State");
			}
			if(event.off!=IPCBUS_OFF_NONE)
				(void)ipcbus_kconn_recv(connection,&event.handle,1,NULL,0,0,&got);
		}
		verify(received,"receive default-key state change");
	}
	verify(dm_test_rebind((uint64_t)handle+1,7)==ESTALE,"reject incorrect ipcbus lease");
	verify(dm_test_rebind((uint64_t)handle,8)==EINVAL,"reject changed ipcbus DUN");
	r=dm_test_rebind((uint64_t)handle,7);
	verify(!r,"rebind with original ipcbus lease");
	if(r)goto out;
	states=calloc(DM_DEVICES_MAX,sizeof(*states));
	if(!states){verify(false,"allocate ipcbus state fixture");goto out;}
	count=dm_default_key_states(states,DM_DEVICES_MAX);
	for(size_t index=0;index<count&&index<DM_DEVICES_MAX;index++){
		if(strcmp(states[index].backing,"dm-default-key-test"))continue;
		*mapped=blk_disk_get_by_name(states[index].name);
		if(*mapped){blk_disk_put(*mapped);break;}
	}
	verify(*mapped!=NULL,"inspect rebound mapping");
	free(states);
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(connection)ipcbus_kconn_destroy(connection);
	free(reply);
	#undef verify
}

static void dm_default_key_test(unsigned*passed,unsigned*failed){
	static const uint8_t expected[]={
		0x61,0xfa,0xc5,0x13,0xde,0xcb,0x07,0xc7,0x9e,0xb7,0x49,0xac,0x73,0xcc,0x23,0x41,
		0x3c,0x27,0x8c,0xd6,0x8c,0x50,0x5a,0xe6,0x79,0x99,0x71,0x44,0xe1,0x50,0x86,0x49,
	};
	static const uint8_t file_expected[]={
		0x2c,0x8d,0x5e,0x99,0xba,0x4e,0xe8,0x4a,0x21,0x7e,0x98,0x2d,0xa7,0xe8,0xeb,0x5e,
		0xcb,0x3d,0x2d,0x7e,0x79,0x4b,0x10,0x36,0x4b,0xc8,0x6e,0x5b,0x62,0x78,0x0c,0x85,
	};
	dm_default_key_params params={.sector_size=4096,.iv_offset=16,.dun_start=7,.skip=true};
	dm_default_key_binding binding={0};
	blk_crypto_key key,file_key;
	uint8_t key_bytes[64],*data,*raw,*output;
	uint64_t file_dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={123};
	gendisk*source=NULL,*reference=NULL,*mapped=NULL,*moved=NULL,*outer=NULL,*nestedref=NULL;
	dm_target target,nested;
	bio_vec vec;
	bio request,clone={0};
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	data=malloc(4096);raw=malloc(4096);output=malloc(4096);
	if(!data||!raw||!output){verify(false,"allocate default-key fixture");goto out;}
	for(size_t index=0;index<sizeof(key_bytes);index++)key_bytes[index]=(uint8_t)index;
	verify(!blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),"initialize default key");
	for(size_t index=0;index<sizeof(key_bytes);index++)key_bytes[index]=(uint8_t)(index+1);
	verify(!blk_crypto_init_key(&file_key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),"initialize file key");
	for(size_t index=0;index<4096;index++)data[index]=(uint8_t)(index*13U+7U);
	if((r=ramdisk_create("dm-default-key-test",makedev(243,232),32768,&source))!=0){
		verify(false,"create default-key source");goto out;
	}
	reference=blk_disk_get_by_name("dm-default-key-test");
	if(!reference){verify(false,"reference default-key source");goto out;}
	verify(dm_target_default_key(&target,0,72,reference,0,&params,&key)==ERANGE,"reject mapping beyond source");
	params.sector_size=512;
	verify(dm_target_default_key(&target,0,32,reference,0,&params,&key)==EINVAL,"reject mismatched data unit");
	params.sector_size=4096;
	moved=zalloc(sizeof(*moved));
	if(moved){
		moved->queue=reference->queue;moved->capacity=reference->capacity;moved->logical_block_size=8192;
		verify(dm_target_default_key(&target,0,32,moved,0,&params,&key)==ENOTSUP,
			"reject data units smaller than backing blocks");
		moved->logical_block_size=1536;
		verify(dm_target_default_key(&target,0,32,moved,0,&params,&key)==ENOTSUP,
			"reject incompatible backing block geometry");
		free(moved);moved=NULL;
	}else verify(false,"allocate incompatible backing fixture");
	params.dun_start=UINT64_MAX;
	verify(dm_target_default_key(&target,0,32,reference,0,&params,&key)==ERANGE,"reject DUN overflow");
	params.dun_start=7;
	if((r=dm_target_default_key(&target,0,32,reference,0,&params,&key))!=0){
		verify(false,"construct default-key target");goto out;
	}
	if((r=dm_create(NULL,&target,1,false,&mapped))!=0){
		verify(false,"create default-key mapping");dm_target_destroy(&target);reference=NULL;goto out;
	}
	reference=NULL;
	verify(!blk_write(mapped,0,data,4096),"write encrypted metadata");
	verify(!blk_read(source,0,raw,4096)&&!memcmp(raw,expected,sizeof(expected)),"match host AES-XTS vector");
	verify(!blk_read(mapped,0,output,4096)&&!memcmp(data,output,4096),"read metadata plaintext");
	key.bytes[0]^=1;
	verify(!blk_read(mapped,0,output,4096)&&memcmp(data,output,4096),"wrong metadata key produces different plaintext");
	key.bytes[0]^=1;
	nestedref=blk_disk_get_by_name("dm-default-key-test");
	params.dun_start++;
	if(nestedref&&!dm_target_default_key(&nested,0,32,nestedref,0,&params,&key)){
		if(!dm_create(NULL,&nested,1,false,&outer)){
			nestedref=NULL;
			verify(!blk_read(outer,0,output,4096)&&memcmp(data,output,4096),
				"wrong metadata DUN produces different plaintext");
			verify(!dm_remove(outer),"remove wrong-DUN mapping");outer=NULL;
		}else{
			verify(false,"create wrong-DUN mapping");dm_target_destroy(&nested);nestedref=NULL;
		}
	}else verify(false,"construct wrong-DUN mapping");
	if(nestedref){blk_disk_put(nestedref);nestedref=NULL;}
	params.dun_start--;
	verify(blk_read(mapped,32,output,4096)==EIO,"reject mapping overrun");
	verify(!dm_default_key_resize(mapped,48)&&mapped->capacity==48,"grow only mapping tail");
	verify(dm_default_key_resize(mapped,72)==ERANGE&&mapped->capacity==48,"reject resize beyond source");
	verify(dm_default_key_resize(mapped,17)==EINVAL&&mapped->capacity==48,"reject unaligned resize");
	verify(!dm_default_key_resize(mapped,32)&&mapped->capacity==32,"shrink only mapping tail");
	vec=(bio_vec){.data=data,.len=4096};
	request=(bio){.disk=mapped,.sector=8,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
		.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY};
	verify(submit_bio(&request)==EINVAL,"reject skip without file context");
	verify(!bio_crypt_set_ctx(&request,&file_key,file_dun),"attach file crypt context");
	verify(!bio_crypt_clone_ctx(&clone,&request)&&clone.crypt_flags==request.crypt_flags&&
		clone.crypt_ctx&&clone.crypt_ctx!=request.crypt_ctx&&
		!memcmp(clone.crypt_ctx,request.crypt_ctx,sizeof(*clone.crypt_ctx)),"clone file context and skip flag");
	bio_crypt_free_ctx(&clone);
	request.crypt_flags=0;
	verify(submit_bio(&request)==EEXIST,"reject file context without skip flag");
	request.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY;
	verify(!submit_bio(&request),"write file data with metadata encryption skipped");
	verify(!blk_read(source,8,raw,4096)&&!memcmp(raw,file_expected,sizeof(file_expected)),"match host file-key AES-XTS vector");
	request.op=BIO_READ;vec.data=output;
	verify(!submit_bio(&request)&&!memcmp(data,output,4096),"read file data with file key and DUN");
	request.crypt_ctx->bc_dun[0]++;
	verify(!submit_bio(&request)&&memcmp(data,output,4096),"wrong file DUN produces different plaintext");
	bio_crypt_free_ctx(&request);
	nestedref=blk_disk_get_by_name(mapped->name);
	if(nestedref&&!dm_target_default_key(&nested,0,32,nestedref,0,&params,&key)){
		if(!dm_create(NULL,&nested,1,false,&outer)){
			nestedref=NULL;
			verify(blk_read(outer,0,output,4096)==EEXIST,"reject nested default-key mapping");
			verify(!dm_remove(outer),"remove nested mapping");outer=NULL;
		}else{
			verify(false,"create nested mapping");dm_target_destroy(&nested);nestedref=NULL;
		}
	}else verify(false,"construct nested mapping");
	if((r=dm_default_key_detach(mapped,&binding))!=0){verify(false,"detach mapping");goto out;}
	verify(binding.key==&key,"detach preserves caller key");
	verify(blk_read(mapped,0,output,4096)==ENODEV,"reject I/O while detached");
	mapped=NULL;
	reference=blk_disk_get_by_name("dm-default-key-test");
	if(!reference){verify(false,"reference source for rebind");goto out;}
	verify(dm_default_key_rebind(&binding,reference,8,32,0,&params,&key,&mapped)==EINVAL,
		"reject changed target start");
	verify(dm_default_key_rebind(&binding,reference,0,32,8,&params,&key,&mapped)==EINVAL,
		"reject changed backing offset");
	moved=zalloc(sizeof(*moved));
	if(moved){
		moved->start_sector=reference->start_sector+8;
		moved->diskseq=reference->diskseq;
		verify(dm_default_key_rebind(&binding,moved,0,32,0,&params,&key,&mapped)==EINVAL,
			"reject changed backing partition start");
		free(moved);moved=NULL;
	}else verify(false,"allocate changed backing fixture");
	params.dun_start++;
	verify(dm_default_key_rebind(&binding,reference,0,32,0,&params,&key,&mapped)==EINVAL,
		"reject changed DUN base");
	params.dun_start--;
	params.iv_offset+=8;
	verify(dm_default_key_rebind(&binding,reference,0,32,0,&params,&key,&mapped)==EINVAL,
		"reject changed IV offset");
	params.iv_offset-=8;
	if((r=dm_default_key_rebind(&binding,reference,0,32,0,&params,&key,&mapped))!=0){
		verify(false,"rebind mapping");goto out;
	}
	reference=NULL;
	verify(!binding.valid&&!blk_read(mapped,0,output,4096)&&!memcmp(data,output,4096),
		"rebound mapping retains metadata plaintext");
	dm_block_rebind_test(&mapped,&params,&key,passed,failed);
	if(!mapped)goto out;
	dm_ipcbus_test(&mapped,passed,failed);
	if(!mapped)goto out;
	verify(!dm_remove(mapped),"remove default-key mapping");mapped=NULL;
out:
	if(outer)dm_remove(outer);
	if(nestedref)blk_disk_put(nestedref);
	if(reference)blk_disk_put(reference);
	if(mapped)dm_remove(mapped);
	if(source)del_disk(source);
	explicit_bzero(&key,sizeof(key));explicit_bzero(&file_key,sizeof(file_key));
	explicit_bzero(key_bytes,sizeof(key_bytes));
	free(data);free(raw);free(output);
	#undef verify
}

static int dm_selftest(void){
	sector_t sectors=(sector_t)1U<<55;
	size_t chunk=dm_target_chunk_bytes(sectors,BLOCK_SECTOR_SIZE);
	unsigned passed=0,failed=0;
	static const char valid[]="cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1";
	static const char*const invalid[]={
		"cipher=aes-128-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=2",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=1234,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,skip=1,wrappedkey=1",
		"cipher=aes-256-xts,iv_offset=18446744073709551616,sector_size=4096,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,extra=0",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,secret",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,",
		"cipher=aes-256-xts,iv_offset=+1,sector_size=4096,dun_start=7,wrappedkey=1,skip=1"
	};
	dm_default_key_params params={0},before;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	if(chunk!=BLOCK_SECTOR_SIZE)return EIO;
	check(!dm_default_key_parse_params(valid,sizeof(valid),&params),"valid default-key parameters parse");
	check(params.iv_offset==0x1000&&params.sector_size==4096&&params.dun_start==7&&
		params.wrapped_key&&params.skip,"default-key parameters retain DUN and flags");
	for(size_t index=0;index<sizeof(invalid)/sizeof(invalid[0]);index++){
		before=params;
		check(dm_default_key_parse_params(invalid[index],strlen(invalid[index])+1,&params)!=0&&
			!memcmp(&params,&before,sizeof(params)),"malformed default-key parameters are rejected atomically");
	}
	check(dm_default_key_parse_params(NULL,1,&params)==EINVAL,"null default-key text is rejected");
	check(dm_default_key_parse_params(valid,sizeof(valid)-1,&params)==EINVAL,"unterminated default-key text is rejected");
	dm_default_key_test(&passed,&failed);
	log_info("=== dm self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dm,"dm","Device mapper split length",dm_selftest,SELFTEST_DEFAULT);
