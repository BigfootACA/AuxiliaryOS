/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/fs/f2fs-namespace.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include <kernel/crypt/crypto.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct f2fs_ns_encrypted_buffers{
	uint8_t folded[F2FS_NS_NAME_MAX];
	uint8_t other_folded[F2FS_NS_NAME_MAX];
	uint8_t ciphertext[F2FS_NS_NAME_MAX];
	uint8_t symlink_payload[F2FS_NS_NAME_MAX+2U];
	uint8_t symlink_plain[F2FS_NS_NAME_MAX];
	uint8_t query_cipher[F2FS_NS_NAME_MAX];
	uint8_t block[F2FS_NS_BLOCK_SIZE];
	uint8_t bad_cipher[F2FS_NS_NAME_MAX];
	uint8_t long_plain[F2FS_NS_NAME_MAX];
	char token[FSCRYPT_NOKEY_NAME_MAX+1U];
}f2fs_ns_encrypted_buffers;

static __attribute__((noinline)) void f2fs_ns_encrypted_selftest(unsigned*passed,unsigned*failed){
	static const uint8_t key_id[FSCRYPT_KEY_IDENTIFIER_SIZE]={
		0x37,0xd7,0xd7,0x6a,0x59,0x40,0x00,0x83,
		0x28,0x9c,0x18,0x55,0x26,0x73,0x0d,0x34,
	};
	const uint8_t sharp_s[]="Stra\xc3\x9f""e";
	static const uint8_t symlink_target[]="Documents/report.txt";
	const uint8_t upper[]="STRASSE";
	const uint8_t composed[]={0xc3,0x89};
	const uint8_t decomposed[]={'E',0xcc,0x81};
	const uint8_t invalid[]={0xff,'A'};
	fs_unicode_map unicode={0};
	fscrypt_context_info context={.policy={
		.version=FSCRYPT_POLICY_V2,
		.contents_mode=FSCRYPT_MODE_AES_256_XTS,
		.filenames_mode=FSCRYPT_MODE_AES_256_CTS,
		.key_reference_size=FSCRYPT_KEY_IDENTIFIER_SIZE,
	}};
	fscrypt_policy_geometry geometry={
		.block_bits=12,.page_bits=12,.file_dun_bits=32,
		.stable_inodes=true,.inodes_32bit=true,.casefolded=true,
	};
	fscrypt_keyring ring={0};
	fscrypt_inode_info*crypto=NULL;
	uint8_t raw_key[32],uuid[16],identifier[16];
	f2fs_ns_encrypted_buffers*buffers=NULL;
	uint8_t *folded,*other_folded,*ciphertext,*symlink_payload,*symlink_plain;
	uint8_t *query_cipher,*block,*bad_cipher,*long_plain;
	char *token;
	size_t folded_length=0,other_length=0,ciphertext_length=0;
	size_t query_length=0,token_length=0,symlink_length=0,symlink_plain_length=0;
	uint32_t hash,plain_hash;
	uint64_t siphash;
	fscrypt_nokey_name nokey;
	f2fs_ns_name stored,query;
	f2fs_ns_dir_view view;
	f2fs_ns_entry entry;
	int r;
	#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!(buffers=calloc(1,sizeof(*buffers)))){r=ENOMEM;goto out;}
	folded=buffers->folded;
	other_folded=buffers->other_folded;
	ciphertext=buffers->ciphertext;
	symlink_payload=buffers->symlink_payload;
	symlink_plain=buffers->symlink_plain;
	query_cipher=buffers->query_cipher;
	block=buffers->block;
	bad_cipher=buffers->bad_cipher;
	long_plain=buffers->long_plain;
	token=buffers->token;
	memcpy(context.policy.key_reference,key_id,sizeof(key_id));
	for(unsigned i=0;i<sizeof(raw_key);i++)raw_key[i]=(uint8_t)i;
	for(unsigned i=0;i<sizeof(uuid);i++)uuid[i]=(uint8_t)(32U+i),context.nonce[i]=(uint8_t)(16U+i);
	r=fs_unicode_map_init(&unicode,FS_UNICODE_VERSION_12_1);
	check(!r,"load the F2FS Unicode 12.1 normalization table");
	if(r)goto out;
	check(!f2fs_ns_casefold_name(&unicode,sharp_s,sizeof(sharp_s)-1U,false,
		folded,&folded_length)&&folded_length==7U&&
		!memcmp(folded,"strasse",7U),"full Unicode casefold expands sharp s");
	check(!f2fs_ns_casefold_name(&unicode,composed,sizeof(composed),false,
		folded,&folded_length)&&
		!f2fs_ns_casefold_name(&unicode,decomposed,sizeof(decomposed),false,
		other_folded,&other_length)&&folded_length==other_length&&
		!memcmp(folded,other_folded,folded_length),
		"Unicode casefold normalizes canonically equivalent names");
	check(!f2fs_ns_casefold_name(&unicode,invalid,sizeof(invalid),false,
		folded,&folded_length)&&folded_length==sizeof(invalid)&&
		!memcmp(folded,invalid,sizeof(invalid))&&
		f2fs_ns_casefold_name(&unicode,invalid,sizeof(invalid),true,
		folded,&folded_length)==EILSEQ,
		"invalid UTF-8 uses only the non-strict opaque-byte fallback");
	r=fscrypt_keyring_add(&ring,raw_key,sizeof(raw_key),key_id,identifier);
	check(!r&&!memcmp(identifier,key_id,sizeof(key_id)),"load synthetic fscrypt key");
	if(r)goto out;
	r=fscrypt_inode_setup(&ring,&context,0x12345678U,uuid,&geometry,false,&crypto);
	check(!r,"prepare the encrypted casefolded directory key");
	if(r)goto out;
	r=fscrypt_fname_encrypt(crypto,"Documents",9U,ciphertext,
		F2FS_NS_NAME_MAX,&ciphertext_length);
	if(!r)r=f2fs_ns_hash_name(ciphertext,ciphertext_length,&hash);
	memset(&stored,0,sizeof(stored));
	if(!r){
		memcpy(stored.bytes,ciphertext,ciphertext_length);
		stored.length=ciphertext_length;
		stored.hash=hash;
		stored.encrypted=true;
	}
	query=stored;
	memset(block,0,F2FS_NS_BLOCK_SIZE);
	if(!r)r=f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false);
	if(!r)r=f2fs_ns_dir_insert_prepared(&view,29,1,&stored,NULL,NULL,false,NULL);
	if(!r)r=f2fs_ns_dir_lookup_prepared(&view,&query,NULL,NULL,false,&entry);
	check(!r&&entry.ino==29&&!(hash&0x80000000U),
		"encrypted non-casefold directory hashes ciphertext with TEA");
	r=fscrypt_fname_encrypt(crypto,symlink_target,sizeof(symlink_target)-1U,
		symlink_payload+2U,F2FS_NS_NAME_MAX-1U,&symlink_length);
	if(!r){
		symlink_payload[0]=(uint8_t)symlink_length;
		symlink_payload[1]=(uint8_t)(symlink_length>>8);
		if(symlink_length<16U||symlink_length>UINT16_MAX)r=EIO;
	}
	if(!r&&((size_t)symlink_payload[0]|((size_t)symlink_payload[1]<<8))!=symlink_length)r=EIO;
	if(!r)r=fscrypt_fname_decrypt(crypto,symlink_payload+2U,symlink_length,
		symlink_plain,F2FS_NS_NAME_MAX,&symlink_plain_length);
	check(!r&&symlink_plain_length==sizeof(symlink_target)-1U&&
		!memcmp(symlink_plain,symlink_target,symlink_plain_length),
		"encrypted symlink target uses length-framed CTS round-trip");
	check(!f2fs_ns_casefold_name(&unicode,(const uint8_t*)"strasse",7U,false,
		folded,&folded_length)&&
		!f2fs_ns_casefold_hash(crypto,folded,folded_length,&hash)&&
		hash==0xcffdc6deU,"F2FS stores the low 32 bits of SipHash");
	check(!fscrypt_fname_siphash(crypto,"strasse",7U,&siphash)&&
		(uint32_t)siphash==hash,"F2FS casefold hash uses the P1 directory key");
	r=fscrypt_fname_encrypt(crypto,sharp_s,sizeof(sharp_s)-1U,ciphertext,
		F2FS_NS_NAME_MAX,&ciphertext_length);
	check(!r,"encrypt the original casefolded directory name");
	if(r)goto out;
	memset(&stored,0,sizeof(stored));
	memcpy(stored.bytes,ciphertext,ciphertext_length);
	memcpy(stored.folded,folded,folded_length);
	stored.length=ciphertext_length;
	stored.folded_length=folded_length;
	stored.hash=hash;
	stored.encrypted=true;
	stored.casefolded=true;
	r=f2fs_ns_casefold_name(&unicode,upper,sizeof(upper)-1U,false,
		other_folded,&other_length);
	if(!r)r=f2fs_ns_casefold_hash(crypto,other_folded,other_length,&plain_hash);
	if(!r)r=fscrypt_fname_encrypt(crypto,upper,sizeof(upper)-1U,query_cipher,
		F2FS_NS_NAME_MAX,&query_length);
	memset(&query,0,sizeof(query));
	if(!r){
		memcpy(query.bytes,query_cipher,query_length);
		memcpy(query.folded,other_folded,other_length);
		query.length=query_length;
		query.folded_length=other_length;
		query.hash=plain_hash;
		query.encrypted=true;
		query.casefolded=true;
	}
	memset(block,0,F2FS_NS_BLOCK_SIZE);
	r=r?r:f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false);
	if(!r)r=f2fs_ns_dir_insert_prepared(&view,30,1,&stored,crypto,&unicode,
		false,NULL);
	if(!r)r=f2fs_ns_dir_lookup_prepared(&view,&query,crypto,&unicode,false,&entry);
	check(!r&&entry.ino==30,
		"encrypted casefold lookup decrypts and matches the folded plaintext");
	memset(long_plain,'A',F2FS_NS_NAME_MAX);
	r=f2fs_ns_casefold_name(&unicode,long_plain,F2FS_NS_NAME_MAX,false,
		folded,&folded_length);
	if(!r)r=fscrypt_fname_encrypt(crypto,long_plain,F2FS_NS_NAME_MAX,ciphertext,
		F2FS_NS_NAME_MAX,&ciphertext_length);
	if(!r)r=f2fs_ns_casefold_hash(crypto,folded,folded_length,&hash);
	memset(&stored,0,sizeof(stored));
	if(!r){
		memcpy(stored.bytes,ciphertext,ciphertext_length);
		memcpy(stored.folded,folded,folded_length);
		stored.length=ciphertext_length;
		stored.folded_length=folded_length;
		stored.hash=hash;
		stored.encrypted=true;
		stored.casefolded=true;
	}
	memset(long_plain,'a',F2FS_NS_NAME_MAX);
	if(!r)r=f2fs_ns_casefold_name(&unicode,long_plain,F2FS_NS_NAME_MAX,false,
		other_folded,&other_length);
	if(!r)r=f2fs_ns_casefold_hash(crypto,other_folded,other_length,&plain_hash);
	if(!r)r=fscrypt_fname_encrypt(crypto,long_plain,F2FS_NS_NAME_MAX,query_cipher,
		F2FS_NS_NAME_MAX,&query_length);
	memset(&query,0,sizeof(query));
	if(!r){
		memcpy(query.bytes,query_cipher,query_length);
		memcpy(query.folded,other_folded,other_length);
		query.length=query_length;
		query.folded_length=other_length;
		query.hash=plain_hash;
		query.encrypted=true;
		query.casefolded=true;
	}
	memset(block,0,F2FS_NS_BLOCK_SIZE);
	if(!r)r=f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false);
	if(!r)r=f2fs_ns_dir_insert_prepared(&view,31,1,&stored,crypto,&unicode,
		false,NULL);
	if(!r)r=f2fs_ns_dir_lookup_prepared(&view,&query,crypto,&unicode,false,&entry);
	check(!r&&entry.ino==31&&ciphertext_length==F2FS_NS_NAME_MAX&&
		folded_length==F2FS_NS_NAME_MAX,
		"encrypted casefold lookup handles a maximum-length filename");
	if(!r)r=fscrypt_fname_to_nokey(ciphertext,ciphertext_length,hash,0,token,
		FSCRYPT_NOKEY_NAME_MAX+1U);
	if(!r)r=fscrypt_fname_from_nokey(token,strlen(token),&nokey);
	memset(&query,0,sizeof(query));
	if(!r){
		token_length=strlen(token);
		memcpy(query.bytes,token,token_length);
		query.length=token_length;
		query.hash=nokey.hash;
		query.nokey=nokey;
		query.encrypted=true;
		query.no_key=true;
	}
	if(!r)r=f2fs_ns_dir_lookup_prepared(&view,&query,NULL,NULL,false,&entry);
	check(!r&&entry.ino==31&&token_length==FSCRYPT_NOKEY_NAME_MAX,
		"long no-key name looks up the matching encrypted casefold entry");
	memcpy(bad_cipher,ciphertext,ciphertext_length);
	bad_cipher[ciphertext_length-1U]^=1U;
	memset(&stored,0,sizeof(stored));
	memcpy(stored.bytes,bad_cipher,ciphertext_length);
	stored.length=ciphertext_length;
	stored.hash=hash;
	stored.encrypted=true;
	stored.casefolded=true;
	memset(block,0,F2FS_NS_BLOCK_SIZE);
	r=f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false);
	if(!r)r=f2fs_ns_dir_insert_prepared(&view,32,1,&stored,crypto,&unicode,
		false,NULL);
	if(!r)r=f2fs_ns_dir_lookup_prepared(&view,&query,NULL,NULL,false,&entry);
	check(r==ENOENT,"long no-key lookup rejects changed ciphertext under a saved hash");
	memset(bad_cipher,0,F2FS_NS_NAME_MAX);
	memcpy(bad_cipher,"ordinary encrypted filename",27U);
	r=fscrypt_fname_encrypt(crypto,bad_cipher,27U,ciphertext,
		F2FS_NS_NAME_MAX,&ciphertext_length);
	if(!r)r=f2fs_ns_hash_name(ciphertext,ciphertext_length,&hash);
	if(!r)r=f2fs_ns_hash_name(bad_cipher,27U,&plain_hash);
	check(!r&&hash!=plain_hash,
		"ordinary encrypted directories TEA-hash ciphertext, not plaintext");
out:
	if(crypto)fscrypt_inode_destroy(crypto);
	fscrypt_keyring_destroy(&ring);
	memset(raw_key,0,sizeof(raw_key));
	memset(uuid,0,sizeof(uuid));
	memset(identifier,0,sizeof(identifier));
	if(buffers)free(buffers);
	#undef check
}

static int f2fs_ns_namespace_selftest(void){
	uint8_t*block=NULL,*converted=NULL,*inline_data=NULL,*xattrs=NULL;
	uint8_t value[]={0,1,2,3,0xfe,0xff},output[sizeof(value)];
	uint8_t*long_name=NULL;
	f2fs_ns_dir_view view,inline_view,converted_view;
	f2fs_ns_name *name=NULL,*dot=NULL,*dotdot=NULL,*long_prepared=NULL,*multi_slot=NULL;
	f2fs_ns_entry*entry=NULL;
	uint32_t hash,index;
	size_t used,value_size;
	unsigned passed=0,failed=0;
	if(!(block=calloc(1,F2FS_NS_BLOCK_SIZE))||
		!(converted=calloc(1,F2FS_NS_BLOCK_SIZE))||
		!(inline_data=calloc(1,128U))||!(xattrs=calloc(1,256U))||
		!(long_name=calloc(1,F2FS_NS_NAME_MAX))||
		!(name=calloc(1,sizeof(*name)))||!(dot=calloc(1,sizeof(*dot)))||
		!(dotdot=calloc(1,sizeof(*dotdot)))||
		!(long_prepared=calloc(1,sizeof(*long_prepared)))||
		!(multi_slot=calloc(1,sizeof(*multi_slot)))||
		!(entry=calloc(1,sizeof(*entry)))){
		free(block);free(converted);free(inline_data);free(xattrs);
		free(long_name);free(name);free(dot);free(dotdot);
		free(long_prepared);free(multi_slot);free(entry);
		return ENOMEM;
	}
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!f2fs_ns_hash_name((const uint8_t*)"a",1,&hash)&&hash==0x6d0ea4c1U,
		"TEA hash matches the one-byte F2FS vector");
	check(!f2fs_ns_hash_name((const uint8_t*)"test",4,&hash)&&hash==0xe4b47cc9U,
		"TEA hash matches the short F2FS vector");
	check(!f2fs_ns_hash_name((const uint8_t*)"0123456789abcdefg",17,&hash)&&
		hash==0xfb1a23ecU,"TEA hash continues across a 16-byte chunk");
	check(!f2fs_ns_hash_name((const uint8_t*)".",1,&hash)&&!hash&&
		!f2fs_ns_hash_name((const uint8_t*)"..",2,&hash)&&!hash,
		"dot entries use the reserved zero hash");
	check(f2fs_ns_hash_name((const uint8_t*)"x",F2FS_NS_NAME_MAX+1U,&hash)==ENAMETOOLONG,
		"hash rejects names beyond the F2FS limit");
	check(!f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false),
		"regular dentry block geometry is accepted");
	check(f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE-1U,false)==EINVAL,
		"truncated regular dentry block is rejected");
	check(!f2fs_ns_prepare_name((const uint8_t*)"alpha",5,name),
		"plain filename preparation succeeds");
	check(!f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false)&&
		!f2fs_ns_dir_insert(&view,17,1,name,NULL)&&
		f2fs_ns_dir_insert(&view,18,1,name,NULL)==EEXIST&&
		!f2fs_ns_dir_lookup(&view,name,entry)&&entry->ino==17,
		"regular entries insert, reject duplicates and preserve inode");
	check(!f2fs_ns_dir_remove(&view,name,entry)&&entry->ino==17&&
		f2fs_ns_dir_lookup(&view,name,NULL)==ENOENT&&f2fs_ns_dir_empty(&view),
		"regular entry removal clears all occupied slots");
	memset(long_name,'x',F2FS_NS_NAME_MAX);
	check(!f2fs_ns_prepare_name(long_name,F2FS_NS_NAME_MAX,long_prepared)&&
		!f2fs_ns_dir_insert(&view,19,1,long_prepared,NULL)&&
		!f2fs_ns_dir_lookup(&view,long_prepared,entry)&&entry->ino==19,
		"maximum-length filename spans and validates all dentry slots");
	memset(block,0,F2FS_NS_BLOCK_SIZE);
	check(!f2fs_ns_prepare_name((const uint8_t*)"123456789",9,multi_slot)&&
		!f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false)&&
		!f2fs_ns_dir_insert(&view,21,1,multi_slot,NULL),
		"multi-slot name prepares and inserts");
	block[0]&=(uint8_t)~2U;
	{
		uint16_t cursor=0;
		check(f2fs_ns_dir_next(&view,&cursor,entry)==EIO,
			"malformed continuation bitmap is rejected");
	}
	check(!f2fs_ns_dir_view_init(&inline_view,inline_data,128U,true)&&
		!f2fs_ns_prepare_name((const uint8_t*)".",1,dot)&&
		!f2fs_ns_prepare_name((const uint8_t*)"..",2,dotdot)&&
		!f2fs_ns_dir_insert(&inline_view,3,2,dot,NULL)&&
		!f2fs_ns_dir_insert(&inline_view,2,2,dotdot,NULL)&&
		!f2fs_ns_dir_insert(&inline_view,20,1,name,NULL)&&
		!f2fs_ns_dir_convert(inline_data,128U,converted,F2FS_NS_BLOCK_SIZE)&&
		!f2fs_ns_dir_view_init(&converted_view,converted,F2FS_NS_BLOCK_SIZE,false)&&
		!f2fs_ns_dir_lookup(&converted_view,name,entry)&&entry->ino==20,
		"inline dentry conversion preserves directory entries");
	check(!f2fs_ns_dir_empty(&inline_view),
		"dot entries do not hide a populated directory");
	check(!f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,value,sizeof(value),F2FS_NS_XATTR_CREATE,&used)&&
		used>F2FS_NS_XATTR_HEADER_SIZE&&
		!f2fs_ns_xattr_get(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,output,sizeof(output),&value_size)&&
		value_size==sizeof(value)&&!memcmp(output,value,sizeof(value)),
		"xattr codec round-trips binary values");
	check(f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,value,sizeof(value),F2FS_NS_XATTR_CREATE,&used)==EEXIST&&
		f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"missing",7,value,sizeof(value),F2FS_NS_XATTR_REPLACE,&used)==ENODATA,
		"xattr create and replace flags reject conflicting state");
	check(!f2fs_ns_xattr_remove(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,&used)&&
		f2fs_ns_xattr_get(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,output,sizeof(output),&value_size)==ENODATA,
		"xattr removal clears the requested entry");
	check(f2fs_ns_bucket_count(0,1)==2U&&f2fs_ns_bucket_blocks(0)==2U&&
		!f2fs_ns_dir_block_index(0,1,1,&index)&&index==2U&&
		!f2fs_ns_dir_block_index(1,1,0,&index)&&index==4U,
		"hashed directory bucket geometry matches F2FS levels");
	check(f2fs_ns_dir_block_index(0,1,2,&index)==EINVAL,
		"hashed directory geometry rejects an out-of-range bucket");
	check(f2fs_ns_validate_context(value,sizeof(value),&(fscrypt_context_info){0})!=0,
		"invalid fscrypt context framing is rejected");
	f2fs_ns_encrypted_selftest(&passed,&failed);
	free(block);free(converted);free(inline_data);free(xattrs);
	free(long_name);free(name);free(dot);free(dotdot);
	free(long_prepared);free(multi_slot);free(entry);
	log_info("=== F2FS namespace self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(f2fs_namespace,"f2fs-namespace",
	"F2FS encrypted, casefolded directory and xattr codecs",
	f2fs_ns_namespace_selftest,SELFTEST_DEFAULT);
