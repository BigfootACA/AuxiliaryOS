/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/fs/f2fs-namespace.h>
#include "../../fs/f2fs/f2fs.h"
#include "../../fs/f2fs/write.h"
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include <kernel/crypt/crypto.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct f2fs_ns_symlink_fixture{
	fscrypt_keyring*ring;
	fscrypt_context_info parent_context,child_context;
	fscrypt_policy_geometry geometry;
	fscrypt_inode_info*parent_crypto,*child_crypto;
	uint8_t uuid[16],directory[128],payload[F2FS_NS_BLOCK_SIZE];
	uint8_t target[257];
	size_t payload_size;
	f2fs_ns_inode parent,child;
	f2fs_ns_name name;
	bool transaction,context_staged,inline_data_disabled,encoded_written;
	bool committed;
}f2fs_ns_symlink_fixture;

static int f2fs_ns_symlink_test_begin(void*ctx){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(fixture->transaction)return EBUSY;
	fixture->transaction=true;
	return 0;
}

static void f2fs_ns_symlink_test_abort(void*ctx){
	f2fs_ns_symlink_fixture*fixture=ctx;
	fixture->transaction=false;
}

static int f2fs_ns_symlink_test_commit(void*ctx,uint32_t flags){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(!fixture->transaction||flags!=F2FS_NS_COMMIT_CHECKPOINT||
		!fixture->context_staged||!fixture->encoded_written)return EIO;
	fixture->transaction=false;
	fixture->committed=true;
	return 0;
}

static int f2fs_ns_symlink_test_inode_get(void*ctx,uint32_t ino,
	f2fs_ns_inode*inode){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(!inode)return EINVAL;
	if(ino==fixture->parent.ino)*inode=fixture->parent;
	else if(ino==fixture->child.ino&&fixture->child.ino)*inode=fixture->child;
	else return ENOENT;
	return 0;
}

static int f2fs_ns_symlink_test_inode_create(void*ctx,uint32_t parent,
	mode_t mode,f2fs_ns_inode*inode){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(parent!=fixture->parent.ino||fixture->child.ino||!inode)return EINVAL;
	fixture->child=(f2fs_ns_inode){
		.ino=2,.mode=mode,.links=1,
		.inline_flags=F2FS_INLINE_DATA|F2FS_DATA_EXIST,
	};
	*inode=fixture->child;
	return 0;
}

static int f2fs_ns_symlink_test_inode_write(void*ctx,
	const f2fs_ns_inode*inode){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(!inode)return EINVAL;
	if(inode->ino==fixture->parent.ino)fixture->parent=*inode;
	else if(inode->ino==fixture->child.ino){
		fixture->child=*inode;
		if(inode->encrypted)
			fixture->inline_data_disabled=!(inode->inline_flags&
				(F2FS_INLINE_DATA|F2FS_DATA_EXIST));
	}else return EINVAL;
	return 0;
}

static int f2fs_ns_symlink_test_inode_drop(void*ctx,uint32_t ino){
	(void)ctx;(void)ino;
	return 0;
}

static int f2fs_ns_symlink_test_inode_orphan(void*ctx,uint32_t ino){
	(void)ctx;(void)ino;
	return 0;
}

static int f2fs_ns_symlink_test_dir_info(void*ctx,uint32_t ino,
	f2fs_ns_dir_info*info){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(ino!=fixture->parent.ino||!info)return EINVAL;
	*info=(f2fs_ns_dir_info){.inline_dir=true,.inline_bytes=sizeof(fixture->directory)};
	return 0;
}

static int f2fs_ns_symlink_test_dir_read(void*ctx,uint32_t ino,
	uint32_t block,void*data,size_t bytes){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(ino!=fixture->parent.ino||block||!data||bytes!=sizeof(fixture->directory))
		return EINVAL;
	memcpy(data,fixture->directory,bytes);
	return 0;
}

static int f2fs_ns_symlink_test_dir_write(void*ctx,uint32_t ino,
	uint32_t block,const void*data,size_t bytes){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(ino!=fixture->parent.ino||block||!data||bytes!=sizeof(fixture->directory))
		return EINVAL;
	memcpy(fixture->directory,data,bytes);
	return 0;
}

static int f2fs_ns_symlink_test_xattr_set(void*ctx,uint32_t ino,
	uint8_t index,const uint8_t*name,size_t name_length,const void*value,
	size_t value_length,unsigned flags){
	f2fs_ns_symlink_fixture*fixture=ctx;
	fscrypt_context_info context={0};
	int r;
	(void)flags;
	if(ino!=fixture->child.ino||index!=F2FS_NS_XATTR_INDEX_ENCRYPTION||
		!name||name_length!=1U||name[0]!='c'||!value||
		value_length!=FSCRYPT_CONTEXT_V2_SIZE)return EINVAL;
	if((r=fscrypt_context_decode(value,value_length,&context)))return r;
	if(context.policy.version!=fixture->child_context.policy.version||
		memcmp(context.policy.key_reference,
			fixture->child_context.policy.key_reference,
			FSCRYPT_KEY_IDENTIFIER_SIZE)||
		memcmp(context.nonce,fixture->child_context.nonce,
			FSCRYPT_FILE_NONCE_SIZE))return EIO;
	fixture->context_staged=true;
	return 0;
}

static int f2fs_ns_symlink_test_xattr_remove(void*ctx,uint32_t ino,
	uint8_t index,const uint8_t*name,size_t name_length){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(!fixture||ino!=fixture->child.ino||index!=F2FS_NS_XATTR_INDEX_ENCRYPTION||
		!name||name_length!=1U||name[0]!='c')return EINVAL;
	return 0;
}

static int f2fs_ns_symlink_test_prepare_name(void*ctx,uint32_t dir,
	const uint8_t*name,size_t length,f2fs_ns_name*prepared){
	f2fs_ns_symlink_fixture*fixture=ctx;
	uint8_t ciphertext[F2FS_NS_NAME_MAX];
	size_t ciphertext_length=0;
	uint32_t hash;
	int r;
	if(dir!=fixture->parent.ino||!prepared)return EINVAL;
	if((r=f2fs_ns_prepare_name(name,length,prepared)))return r;
	if((r=fscrypt_fname_encrypt(fixture->parent_crypto,name,length,ciphertext,
		sizeof(ciphertext),&ciphertext_length)))return r;
	if((r=f2fs_ns_hash_name(ciphertext,ciphertext_length,&hash)))return r;
	memcpy(prepared->bytes,ciphertext,ciphertext_length);
	prepared->length=ciphertext_length;
	prepared->hash=hash;
	prepared->encrypted=true;
	fixture->name=*prepared;
	memset(ciphertext,0,sizeof(ciphertext));
	return 0;
}

static int f2fs_ns_symlink_test_prepare_context(void*ctx,uint32_t parent,
	uint32_t ino,fscrypt_context_info*context){
	f2fs_ns_symlink_fixture*fixture=ctx;
	if(parent!=fixture->parent.ino||ino!=fixture->child.ino||!context||
		fixture->context_staged)return EINVAL;
	fixture->child_context=fixture->parent_context;
	fixture->child_context.nonce[0]^=0x80U;
	*context=fixture->child_context;
	return 0;
}

static int f2fs_ns_symlink_test_prepare(void*ctx,uint32_t ino,
	const uint8_t*target,size_t length,uint8_t*out,size_t capacity,size_t*used){
	f2fs_ns_symlink_fixture*fixture=ctx;
	size_t ciphertext_length=0;
	int r;
	if(ino!=fixture->child.ino||!fixture->context_staged||
		!fixture->inline_data_disabled||!S_ISLNK(fixture->child.mode)||
		(!target&&length)||!out||!used||capacity<19U)return EINVAL;
	if((r=fscrypt_inode_setup(fixture->ring,&fixture->child_context,
		fixture->child.ino,fixture->uuid,&fixture->geometry,false,
		&fixture->child_crypto)))return r;
	if((r=fscrypt_fname_encrypt(fixture->child_crypto,target,length,out+2U,
		capacity-3U,&ciphertext_length)))return r;
	if(ciphertext_length>UINT16_MAX)return EOVERFLOW;
	out[0]=(uint8_t)ciphertext_length;
	out[1]=(uint8_t)(ciphertext_length>>8);
	*used=2U+ciphertext_length;
	return 0;
}

static int f2fs_ns_symlink_test_write(void*ctx,uint32_t ino,
	const void*payload,size_t size){
	f2fs_ns_symlink_fixture*fixture=ctx;
	uint8_t plain[sizeof(fixture->target)+16U];
	size_t plain_length=0;
	if(ino!=fixture->child.ino||!fixture->context_staged||
		!fixture->inline_data_disabled||!fixture->child_crypto||!payload||
		size<18U||size>=F2FS_NS_BLOCK_SIZE||
		((size_t)((const uint8_t*)payload)[0]|
		((size_t)((const uint8_t*)payload)[1]<<8))!=size-2U||
		size>sizeof(fixture->payload))return EINVAL;
	int r=fscrypt_fname_decrypt(fixture->child_crypto,
		(const uint8_t*)payload+2U,size-2U,plain,sizeof(plain),&plain_length);
	if(r)return r;
	if(plain_length!=sizeof(fixture->target)||
		memcmp(plain,fixture->target,plain_length))return EIO;
	memcpy(fixture->payload,payload,size);
	fixture->payload_size=size;
	fixture->encoded_written=true;
	memset(plain,0,sizeof(plain));
	return 0;
}

static __attribute__((noinline)) void f2fs_ns_encrypted_symlink_selftest(fscrypt_keyring*ring,
	const fscrypt_context_info*parent_context,const uint8_t uuid[16],
	unsigned*passed,unsigned*failed){
	f2fs_ns_symlink_fixture*fixture=calloc(1,sizeof(*fixture));
	f2fs_ns_store_ops ops;
	f2fs_ns_dir_view view;
	f2fs_ns_name dot,dotdot,committed_name;
	f2fs_ns_entry entry;
	f2fs_ns_inode created;
	uint8_t context_wire[FSCRYPT_CONTEXT_V2_SIZE];
	int r=ENOMEM;
	#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!fixture){check(false,"allocate the encrypted symlink namespace fixture");goto out;}
	fixture->ring=ring;
	fixture->parent_context=*parent_context;
	fixture->geometry=(fscrypt_policy_geometry){
		.block_bits=12U,.page_bits=PAGE_SIZE_BITS,.file_dun_bits=32U,
		.stable_inodes=true,.inodes_32bit=true,
	};
	memcpy(fixture->uuid,uuid,sizeof(fixture->uuid));
	memset(fixture->target,'a',sizeof(fixture->target));
	fixture->target[sizeof(fixture->target)-1U]='z';
	fixture->parent=(f2fs_ns_inode){
		.ino=1U,.mode=S_IFDIR|0700U,.links=2U,.encrypted=true,
	};
	if((r=fscrypt_inode_setup(ring,parent_context,fixture->parent.ino,
		fixture->uuid,&fixture->geometry,false,&fixture->parent_crypto)))
		goto setup_failed;
	if((r=f2fs_ns_dir_view_init(&view,fixture->directory,
		sizeof(fixture->directory),true))||
		(r=f2fs_ns_prepare_name((const uint8_t*)".",1U,&dot))||
		(r=f2fs_ns_prepare_name((const uint8_t*)"..",2U,&dotdot))||
		(r=f2fs_ns_dir_insert(&view,fixture->parent.ino,2U,&dot,NULL))||
		(r=f2fs_ns_dir_insert(&view,fixture->parent.ino,2U,&dotdot,NULL)))
		goto setup_failed;
	ops=(f2fs_ns_store_ops){
		.ctx=fixture,
		.begin=f2fs_ns_symlink_test_begin,
		.abort=f2fs_ns_symlink_test_abort,
		.commit=f2fs_ns_symlink_test_commit,
		.inode_get=f2fs_ns_symlink_test_inode_get,
		.inode_create=f2fs_ns_symlink_test_inode_create,
		.inode_write=f2fs_ns_symlink_test_inode_write,
		.inode_drop=f2fs_ns_symlink_test_inode_drop,
		.inode_orphan=f2fs_ns_symlink_test_inode_orphan,
		.dir_info=f2fs_ns_symlink_test_dir_info,
		.dir_read=f2fs_ns_symlink_test_dir_read,
		.dir_write=f2fs_ns_symlink_test_dir_write,
		.xattr_set=f2fs_ns_symlink_test_xattr_set,
		.xattr_remove=f2fs_ns_symlink_test_xattr_remove,
		.prepare_name=f2fs_ns_symlink_test_prepare_name,
		.prepare_context=f2fs_ns_symlink_test_prepare_context,
		.prepare_symlink=f2fs_ns_symlink_test_prepare,
		.write_encoded_symlink=f2fs_ns_symlink_test_write,
	};
	r=f2fs_ns_symlink(&ops,fixture->parent.ino,
		(const uint8_t*)"encrypted-link",14U,fixture->target,
		sizeof(fixture->target),&created);
	check(!r&&fixture->context_staged&&fixture->inline_data_disabled&&
		fixture->encoded_written&&fixture->committed&&
		created.ino==fixture->child.ino&&created.size==fixture->payload_size,
		"encrypted symlink stages child context before encoded target I/O");
	committed_name=fixture->name;
	r=f2fs_ns_unlink_expected(&ops,fixture->parent.ino,
		(const uint8_t*)"encrypted-link",14U,fixture->child.ino+1U,false);
	check(r==ESTALE,"stale unlink refuses a replacement inode");
	r=f2fs_ns_rename_expected(&ops,fixture->parent.ino,
		(const uint8_t*)"encrypted-link",14U,fixture->child.ino+1U,
		fixture->parent.ino,(const uint8_t*)"moved",5U);
	check(r==ESTALE,"stale rename refuses a replacement inode");
	r=f2fs_ns_dir_view_init(&view,fixture->directory,
		sizeof(fixture->directory),true);
	if(!r)r=f2fs_ns_dir_lookup_prepared(&view,&committed_name,NULL,NULL,false,&entry);
	check(!r&&entry.ino==fixture->child.ino&&
		fixture->payload_size>sizeof(fixture->target),
		"long encrypted symlink payload and encrypted dentry are committed");
	r=fscrypt_context_encode(&fixture->child_context,context_wire,
		sizeof(context_wire));
	check(!r,"encode an existing fscrypt context for generic xattr rejection");
	if(!r)r=f2fs_ns_set_xattr(&ops,fixture->child.ino,
		F2FS_NS_XATTR_INDEX_ENCRYPTION,(const uint8_t*)"c",1,context_wire,
		sizeof(context_wire),F2FS_NS_XATTR_REPLACE);
	check(r==EPERM,"generic xattr set cannot replace an fscrypt context");
	r=f2fs_ns_remove_xattr(&ops,fixture->child.ino,
		F2FS_NS_XATTR_INDEX_ENCRYPTION,(const uint8_t*)"c",1);
	check(r==EPERM,"generic xattr remove cannot remove an fscrypt context");
	r=f2fs_ns_set_xattr(&ops,fixture->child.ino,
		F2FS_NS_XATTR_INDEX_ENCRYPTION,(const uint8_t*)"policy",6,
		context_wire,sizeof(context_wire),F2FS_NS_XATTR_CREATE);
	check(r==EPERM,"generic xattr set cannot use the encryption namespace");
	r=f2fs_ns_remove_xattr(&ops,fixture->child.ino,
		F2FS_NS_XATTR_INDEX_ENCRYPTION,(const uint8_t*)"policy",6);
	check(r==EPERM,"generic xattr remove cannot use the encryption namespace");
	goto out;
setup_failed:
	check(false,"prepare an encrypted F2FS symlink parent");
out:
	if(fixture){
		if(fixture->parent_crypto)fscrypt_inode_destroy(fixture->parent_crypto);
		if(fixture->child_crypto)fscrypt_inode_destroy(fixture->child_crypto);
		memset(fixture,0,sizeof(*fixture));
		free(fixture);
	}
	#undef check
}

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
	char short_target[5];
	size_t folded_length=0,other_length=0,ciphertext_length=0;
	size_t query_length=0,token_length=0,symlink_length=0,symlink_plain_length=0;
	size_t short_used=0;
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
	f2fs_ns_encrypted_symlink_selftest(&ring,&context,uuid,passed,failed);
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
	check(!r&&entry.ino==29&&entry.hash==hash,
		"encrypted non-casefold directory hashes ciphertext with TEA");
	r=fscrypt_fname_encrypt(crypto,symlink_target,sizeof(symlink_target)-1U,
		symlink_payload+2U,F2FS_NS_NAME_MAX-1U,&symlink_length);
	if(!r){
		symlink_payload[0]=(uint8_t)symlink_length;
		symlink_payload[1]=(uint8_t)(symlink_length>>8);
		if(symlink_length<16U||symlink_length>UINT16_MAX)r=EIO;
	}
	if(!r&&((size_t)symlink_payload[0]|((size_t)symlink_payload[1]<<8))!=symlink_length)r=EIO;
	if(!r)r=f2fs_ns_decrypt_symlink_target(crypto,symlink_payload,
		symlink_length+2U,(char*)symlink_plain,F2FS_NS_NAME_MAX,
		&symlink_plain_length);
	check(!r&&symlink_plain_length==sizeof(symlink_target)-1U&&
		!memcmp(symlink_plain,symlink_target,symlink_plain_length),
		"encrypted symlink target uses length-framed CTS round-trip");
	if(!r)r=f2fs_ns_decrypt_symlink_target(crypto,symlink_payload,
		symlink_length+2U,short_target,sizeof(short_target),&short_used);
	check(!r&&short_used==sizeof(short_target)&&
		!memcmp(short_target,symlink_target,sizeof(short_target)),
		"encrypted symlink readlink truncates to a small caller buffer");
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

static int f2fs_ns_bind_stale_prepare_name(void*ctx,uint32_t dir,
	const uint8_t*name,size_t length,f2fs_ns_name*prepared){
	(void)ctx;(void)dir;(void)name;(void)length;(void)prepared;
	__builtin_trap();
	return EIO;
}

static int f2fs_ns_bind_stale_prepare_context(void*ctx,uint32_t parent,
	uint32_t ino,fscrypt_context_info*context){
	(void)ctx;(void)parent;(void)ino;(void)context;
	return EIO;
}

static int f2fs_ns_bind_stale_prepare_symlink(void*ctx,uint32_t ino,
	const uint8_t*target,size_t length,uint8_t*out,size_t capacity,size_t*used){
	(void)ctx;(void)ino;(void)target;(void)length;(void)out;(void)capacity;
	(void)used;
	return EIO;
}

static void f2fs_ns_store_bind_selftest(unsigned*passed,unsigned*failed){
	f2fs_volume volume={0};
	optical_super super={.private=&volume};
	f2fs_ns_store store={0};
	f2fs_ns_store_ops ops={
		.prepare_name=f2fs_ns_bind_stale_prepare_name,
		.prepare_context=f2fs_ns_bind_stale_prepare_context,
		.prepare_symlink=f2fs_ns_bind_stale_prepare_symlink,
	};
	int r=f2fs_ns_store_bind(&store,&super,&ops);
	int callback_result=ops.prepare_name(&store,1,(const uint8_t*)"x",1,
		&(f2fs_ns_name){0});
	#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	check(!r&&store.super==&super&&ops.ctx==&store&&ops.begin&&ops.commit&&
		ops.inode_get&&ops.dir_read&&ops.xattr_set&&ops.prepare_name&&
		ops.prepare_context&&ops.prepare_symlink&&
		ops.prepare_name!=f2fs_ns_bind_stale_prepare_name&&
		ops.prepare_context!=f2fs_ns_bind_stale_prepare_context&&
		ops.prepare_symlink!=f2fs_ns_bind_stale_prepare_symlink&&
		callback_result==EROFS,
		"namespace bind clears stale callbacks before installing defaults");
	#undef check
}

typedef struct xattr_areas{
	uint8_t in[48],node[96];
	size_t node_used;
}xattr_areas;

static int xattr_areas_set(xattr_areas*a,uint8_t index,const char*name,const void*value,size_t length){
	xattr_areas next={0};
	int r=f2fs_ns_xattr_joined_update(a->in,sizeof(a->in),a->node,sizeof(a->node),next.in,next.node,
		index,(const uint8_t*)name,strlen(name),value,length,0,!value,&next.node_used);
	if(!r)*a=next;
	return r;
}

static bool xattr_areas_has(const xattr_areas*a,uint8_t index,const char*name,const void*value,size_t length){
	uint8_t out[96];
	size_t used=0;
	return !f2fs_ns_xattr_joined_get(a->in,sizeof(a->in),a->node,sizeof(a->node),
		index,(const uint8_t*)name,strlen(name),out,sizeof(out),&used)&&used==length&&!memcmp(out,value,length);
}

/* The layout Linux writes: one list, cut wherever the inline area ends. */
static void f2fs_ns_xattr_straddle_selftest(unsigned*passed,unsigned*failed){
	static const uint8_t header[]={0x11,0x20,0xf5,0xf2,1},none[96]={0};
	uint8_t context[40],large[60],out[60];
	xattr_areas a={0},full;
	size_t used;
	#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	for(size_t i=0;i<sizeof(context);i++)context[i]=(uint8_t)(i+1U);
	for(size_t i=0;i<sizeof(large);i++)large[i]=(uint8_t)(0xf0U-i);
	/* "a" at 24, then a 48-byte encryption context at 32: 16 bytes inline, 32 in the node. */
	memcpy(a.in,header,sizeof(header));
	memcpy(a.in+24,(const uint8_t[]){F2FS_NS_XATTR_INDEX_USER,1,3,0,'a','x','y','z'},8);
	memcpy(a.in+32,(const uint8_t[]){F2FS_NS_XATTR_INDEX_ENCRYPTION,1,40,0,'c'},5);
	memcpy(a.in+37,context,11);
	memcpy(a.node,context+11,29);
	check(xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_ENCRYPTION,"c",context,sizeof(context))&&
		xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_USER,"a","xyz",3),
		"an encryption context that lies across both areas is read whole");
	check(f2fs_ns_xattr_joined_get(a.in,sizeof(a.in),NULL,0,F2FS_NS_XATTR_INDEX_ENCRYPTION,
		(const uint8_t*)"c",1,out,sizeof(out),&used)==EIO,"without its node the cut entry is an error");

	check(!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_USER,"a","0123456789",10)&&
		a.in[24]==F2FS_NS_XATTR_INDEX_ENCRYPTION&&!memcmp(a.in+29,context,19)&&
		!memcmp(a.node,context+19,21)&&a.node[24]==F2FS_NS_XATTR_INDEX_USER&&a.node_used==40&&
		xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_USER,"a","0123456789",10),
		"another entry that grows keeps one list across both areas");
	check(!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_ENCRYPTION,"c",large,sizeof(large))&&
		a.in[24]==F2FS_NS_XATTR_INDEX_USER&&a.in[40]==F2FS_NS_XATTR_INDEX_ENCRYPTION&&
		!memcmp(a.in+45,large,3)&&!memcmp(a.node,large+3,57)&&a.node_used==60&&
		xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_ENCRYPTION,"c",large,sizeof(large))&&
		xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_USER,"a","0123456789",10),
		"an entry that lies across both areas can grow");
	check(!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_USER,"b",large,28)&&a.node_used==96&&
		xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_USER,"b",large,28),"a list may fill both areas to the last byte");
	full=a;
	check(xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_USER,"d","",0)==ENOSPC&&!memcmp(&a,&full,sizeof(a)),
		"one more entry is refused");
	check(!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_USER,"b",NULL,0)&&
		!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_ENCRYPTION,"c",NULL,0)&&!a.node_used&&
		!memcmp(a.node,none,sizeof(a.node))&&xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_USER,"a","0123456789",10),
		"removing the entry that lies across both areas empties the node");
	check(!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_USER,"e","123",3)&&!a.node_used&&a.in[40]&&
		xattr_areas_has(&a,F2FS_NS_XATTR_INDEX_USER,"e","123",3),"a list may end exactly where the inline area does");
	check(!f2fs_ns_xattr_joined_get(a.in,sizeof(a.in),NULL,0,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"e",1,out,sizeof(out),&used)&&used==3,"and needs no node then");
	check(!xattr_areas_set(&a,F2FS_NS_XATTR_INDEX_USER,"e",NULL,0),"make room for a terminator inline");
	memcpy(a.node,(const uint8_t[]){F2FS_NS_XATTR_INDEX_USER,1,3,0,'z','1','2','3'},8);
	check(f2fs_ns_xattr_joined_get(a.in,sizeof(a.in),a.node,sizeof(a.node),F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"z",1,out,sizeof(out),&used)==ENODATA,"a terminator inline ends the whole list");
	#undef check
}

/* What an inode with these areas says about its encryption context. */
static int f2fs_ns_context_of(const uint8_t*raw,uint32_t words,const uint8_t*node){
	uint8_t*list;
	size_t size;
	int r=f2fs_xattr_join(raw,words,node,&list,&size);
	if(!r)r=f2fs_xattr_context(list,size);
	free(list);
	return r;
}

static void f2fs_ns_inode_context_selftest(unsigned*passed,unsigned*failed){
	static const uint8_t header[]={0x11,0x20,0xf5,0xf2,1},entry[]={F2FS_NS_XATTR_INDEX_ENCRYPTION,1,40,0,'c'};
	enum{WORDS=50,AREA=WORDS*4};
	uint8_t*raw=calloc(1,F2FS_BLOCK_SIZE),*node=calloc(1,F2FS_BLOCK_SIZE),*area=raw?raw+F2FS_INODE_NID_OFFSET-AREA:NULL;
	uint8_t out[4];
	size_t used;
	#define check(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	check(raw&&node,"allocate an inode and its xattr node");
	if(!raw||!node)goto out;
	/* What follows the node's list is the footer; let it look like a context. */
	memcpy(node+F2FS_NODE_FOOTER_OFFSET,entry,sizeof(entry));
	check(f2fs_ns_context_of(raw,0,NULL)==ENODATA&&f2fs_ns_context_of(raw,WORDS,NULL)==ENODATA&&
		f2fs_ns_context_of(raw,WORDS,node)==ENODATA,"no list and an empty list have no context");
	memcpy(area,header,sizeof(header));
	memcpy(area+24,entry,sizeof(entry));
	check(!f2fs_ns_context_of(raw,WORDS,NULL),"a context in the inode");
	/* 8 more bytes than the inode has room for */
	memzero(area+24,AREA-24);
	memcpy(area+24,(const uint8_t[]){F2FS_NS_XATTR_INDEX_USER,1,131,0,'a'},5);
	memcpy(area+AREA-40,entry,sizeof(entry));
	check(!f2fs_ns_context_of(raw,WORDS,node),"a context that starts in the inode and ends in the node");
	memcpy(area+24,(const uint8_t[]){F2FS_NS_XATTR_INDEX_USER,1,171,0,'a'},5);
	memcpy(node,entry,sizeof(entry));
	check(!f2fs_ns_context_of(raw,WORDS,node),"a context in the node that goes on from a full inode");
	/* 4067 = 4072-4-1: the entry ends where the footer starts */
	memcpy(node,(const uint8_t[]){F2FS_NS_XATTR_INDEX_USER,1,0xe3,0x0f,'b'},5);
	check(f2fs_ns_context_of(raw,WORDS,node)==ENODATA,"a full list does not go on in the footer");
	memcpy(node,header,sizeof(header));
	memcpy(node+24,(const uint8_t[]){F2FS_NS_XATTR_INDEX_USER,1,0xcb,0x0f,'b'},5);
	check(f2fs_ns_context_of(raw,0,node)==ENODATA,"nor does one that is in the node alone");
	check(f2fs_ns_xattr_joined_get(raw,SIZE_MAX-7U,node,16,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"a",1,out,sizeof(out),&used)==EOVERFLOW,"areas that add up to too much are refused");
out:
	free(raw);
	free(node);
	#undef check
}

static int f2fs_ns_namespace_selftest(void){
	uint8_t*block=NULL,*converted=NULL,*inline_data=NULL,*xattrs=NULL;
	uint8_t split_inline[48]={0},split_external[96]={0};
	uint8_t split_next_inline[48],split_next_external[96];
	/* Each inline area is full, so the list goes on in the xattr node. */
	uint8_t real_inline[24]={0};
	uint8_t real_inline_full[40]={0},real_external_multi[96]={0};
	uint8_t real_multi_inline[40],real_multi_external[96];
	uint8_t duplicate_inline[36]={0},duplicate_external[96]={0};
	/* Captured from mkfs.f2fs 1.17.0 external xattr nid 6: entries-only. */
	uint8_t real_external[96]={
		1,5,34,0,'a','t','t','r','1','v','a','l','u','e','-','1','-',
		'a','b','c','d','e','f','g','h','i','j','k','l','m','n','o','p',
		'q','r','s','t','u','v','w','x','y','z',
	};
	real_inline[0]=0x11;real_inline[1]=0x20;real_inline[2]=0xf5;
	real_inline[3]=0xf2;real_inline[4]=1;
	uint8_t value[]={0,1,2,3,0xfe,0xff},output[sizeof(value)],real_output[34];
	uint8_t split_value[]={7,6,5,4},split_large[12],split_output[16];
	uint8_t multi_value[]={1,2,3,4},duplicate_a[]={9,8,7,6},
		duplicate_b[]={5,4,3,2};
	uint8_t*long_name=NULL;
	uint8_t replacement[]={9,8,7,6};
	memcpy(real_external_multi,real_external,sizeof(real_external));
	real_external_multi[44]=F2FS_NS_XATTR_INDEX_POSIX_ACL_ACCESS;
	real_external_multi[45]=3;real_external_multi[46]=4;real_external_multi[47]=0;
	memcpy(real_external_multi+48,"acl",3);
	memcpy(real_external_multi+51,multi_value,sizeof(multi_value));
	duplicate_external[0]=F2FS_NS_XATTR_INDEX_ENCRYPTION;
	duplicate_external[1]=1;duplicate_external[2]=4;
	memcpy(duplicate_external+4,"c",1);
	memcpy(duplicate_external+5,duplicate_b,sizeof(duplicate_b));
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
	check(!f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,replacement,sizeof(replacement),
		F2FS_NS_XATTR_REPLACE,&used)&&
		!f2fs_ns_xattr_get(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,output,sizeof(output),&value_size)&&
		value_size==sizeof(replacement)&&!memcmp(output,replacement,value_size),
		"xattr replace removes the old entry before writing the new value");
	check(!f2fs_ns_xattr_remove(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,&used)&&
		f2fs_ns_xattr_get(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,output,sizeof(output),&value_size)==ENODATA,
		"xattr removal clears the requested entry");
	check(!f2fs_ns_xattr_joined_get(real_inline,sizeof(real_inline),
		real_external,sizeof(real_external),
		F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"attr1",5,real_output,
		sizeof(real_output),&value_size)&&value_size==34U&&
		real_output[0]=='v'&&real_output[33]=='z',
		"entries-only external xattr fixture is parsed without a second header");
	check(!f2fs_ns_xattr_set(real_inline_full,sizeof(real_inline_full),
		F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"inline",6,multi_value,
		sizeof(multi_value),F2FS_NS_XATTR_CREATE,&used)&&
		!f2fs_ns_xattr_set(duplicate_inline,sizeof(duplicate_inline),
		F2FS_NS_XATTR_INDEX_ENCRYPTION,(const uint8_t*)"c",1,duplicate_a,
		sizeof(duplicate_a),F2FS_NS_XATTR_CREATE,&used),
		"prepare full inline and duplicate context fixtures");
	check(!f2fs_ns_xattr_joined_update(real_inline_full,sizeof(real_inline_full),
		real_external_multi,sizeof(real_external_multi),real_multi_inline,
		real_multi_external,F2FS_NS_XATTR_INDEX_SECURITY,
		(const uint8_t*)"sec",3,multi_value,sizeof(multi_value),
		F2FS_NS_XATTR_CREATE,false,NULL)&&
		!f2fs_ns_xattr_joined_get(real_multi_inline,sizeof(real_multi_inline),
			real_multi_external,sizeof(real_multi_external),
			F2FS_NS_XATTR_INDEX_POSIX_ACL_ACCESS,(const uint8_t*)"acl",3,
			output,sizeof(output),&value_size)&&value_size==sizeof(multi_value)&&
		!f2fs_ns_xattr_joined_get(real_multi_inline,sizeof(real_multi_inline),
			real_multi_external,sizeof(real_multi_external),
			F2FS_NS_XATTR_INDEX_SECURITY,(const uint8_t*)"sec",3,
			output,sizeof(output),&value_size)&&value_size==sizeof(multi_value),
		"entries-only external xattr fixture appends a second entry");
	check(f2fs_ns_xattr_joined_get(duplicate_inline,sizeof(duplicate_inline),
		duplicate_external,sizeof(duplicate_external),F2FS_NS_XATTR_INDEX_ENCRYPTION,
		(const uint8_t*)"c",1,output,sizeof(output),&value_size)==EUCLEAN,
		"duplicate encryption contexts fail closed");
	memset(split_large,0x5a,sizeof(split_large));
	memset(split_next_inline,0,sizeof(split_next_inline));
	memset(split_next_external,0,sizeof(split_next_external));
	check(!f2fs_ns_xattr_joined_update(split_inline,sizeof(split_inline),
		split_external,sizeof(split_external),split_next_inline,
		split_next_external,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"first",5,split_value,sizeof(split_value),
		F2FS_NS_XATTR_CREATE,false,NULL),
		"split xattrs create the first inline entry");
	memcpy(split_inline,split_next_inline,sizeof(split_inline));
	memcpy(split_external,split_next_external,sizeof(split_external));
	memset(split_next_inline,0,sizeof(split_next_inline));
	memset(split_next_external,0,sizeof(split_next_external));
	check(!f2fs_ns_xattr_joined_update(split_inline,sizeof(split_inline),
		split_external,sizeof(split_external),split_next_inline,
		split_next_external,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"second",6,split_large,sizeof(split_large),
		F2FS_NS_XATTR_CREATE,false,NULL)&&
		!f2fs_ns_xattr_joined_get(split_next_inline,sizeof(split_next_inline),
			split_next_external,sizeof(split_next_external),
			F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"first",5,output,
			sizeof(output),&value_size)&&value_size==sizeof(split_value)&&
		!memcmp(output,split_value,value_size)&&
		!f2fs_ns_xattr_joined_get(split_next_inline,sizeof(split_next_inline),
			split_next_external,sizeof(split_next_external),
			F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"second",6,split_output,
			sizeof(split_output),&value_size)&&value_size==sizeof(split_large)&&
			!memcmp(split_output,split_large,value_size),
		"xattrs are found on both sides of the inline area's end");
	memcpy(split_inline,split_next_inline,sizeof(split_inline));
	memcpy(split_external,split_next_external,sizeof(split_external));
	memset(split_next_inline,0,sizeof(split_next_inline));
	memset(split_next_external,0,sizeof(split_next_external));
	check(!f2fs_ns_xattr_joined_update(split_inline,sizeof(split_inline),
		split_external,sizeof(split_external),split_next_inline,
		split_next_external,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"first",5,value,sizeof(value),
		F2FS_NS_XATTR_REPLACE,false,NULL)&&
		!f2fs_ns_xattr_joined_get(split_next_inline,sizeof(split_next_inline),
			split_next_external,sizeof(split_next_external),
			F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"second",6,split_output,
			sizeof(split_output),&value_size)&&value_size==sizeof(split_large)&&
			!memcmp(split_output,split_large,value_size),
		"a replaced xattr leaves the other one alone");
	memcpy(split_inline,split_next_inline,sizeof(split_inline));
	memcpy(split_external,split_next_external,sizeof(split_external));
	memset(split_next_inline,0,sizeof(split_next_inline));
	memset(split_next_external,0,sizeof(split_next_external));
	check(!f2fs_ns_xattr_joined_update(split_inline,sizeof(split_inline),
		split_external,sizeof(split_external),split_next_inline,
		split_next_external,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"first",5,NULL,0,0,true,NULL)&&
		f2fs_ns_xattr_joined_get(split_next_inline,sizeof(split_next_inline),
			split_next_external,sizeof(split_next_external),
			F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"first",5,output,
			sizeof(output),&value_size)==ENODATA&&
		!f2fs_ns_xattr_joined_get(split_next_inline,sizeof(split_next_inline),
			split_next_external,sizeof(split_next_external),
			F2FS_NS_XATTR_INDEX_USER,(const uint8_t*)"second",6,split_output,
			sizeof(split_output),&value_size),
		"a removed xattr leaves the other one alone");
	f2fs_ns_xattr_straddle_selftest(&passed,&failed);
	f2fs_ns_inode_context_selftest(&passed,&failed);
	check(f2fs_ns_bucket_count(0,1)==2U&&f2fs_ns_bucket_blocks(0)==2U&&
		!f2fs_ns_dir_block_index(0,1,1,&index)&&index==2U&&
		!f2fs_ns_dir_block_index(1,1,0,&index)&&index==4U,
		"hashed directory bucket geometry matches F2FS levels");
	check(f2fs_ns_dir_block_index(0,1,2,&index)==EINVAL,
		"hashed directory geometry rejects an out-of-range bucket");
	check(f2fs_ns_validate_context(value,sizeof(value),&(fscrypt_context_info){0})!=0,
		"invalid fscrypt context framing is rejected");
	f2fs_ns_store_bind_selftest(&passed,&failed);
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
