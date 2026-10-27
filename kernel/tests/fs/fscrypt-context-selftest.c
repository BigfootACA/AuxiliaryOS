/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/fs/fscrypt.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<string.h>

static bool filled(const void*data,size_t size,uint8_t byte){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i]!=byte)return false;
	return true;
}

static int fscrypt_context_selftest(void){
	/* Public synthetic metadata, not encryption keys. */
	static const uint8_t v1[]={
		1,1,4,3,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
		0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,
		0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
	};
	static const uint8_t v2[]={
		2,1,4,0x0b,12,0,0,0,
		0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
		0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
		0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47,
		0x48,0x49,0x4a,0x4b,0x4c,0x4d,0x4e,0x4f,
	};
	uint8_t bytes[64],before[64],policy_bytes[24];
	fscrypt_context_info context;
	fscrypt_policy_info policy;
	unsigned passed=0,failed=0;
	int r;
	#define check(c,w) do{if(c){passed++;}else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(sizeof(v1)==28&&sizeof(v2)==40,"literal context sizes match the Linux ABI");
	for(unsigned version=1;version<=2;version++){
		const uint8_t*source=version==1?v1:v2;
		size_t size=version==1?sizeof(v1):sizeof(v2),reference=version==1?8:16;
		size_t start=version==1?4:8,psize=version==1?12:24;
		memset(bytes,0xa5,sizeof(bytes));
		memcpy(bytes+1,source,size);
		memcpy(before,bytes,sizeof(bytes));
		r=fscrypt_context_decode(bytes+1,size,&context);
		check(!r&&context.policy.version==(version==1?0:2),"unaligned context maps to the policy version");
		check(!r&&context.policy.contents_mode==1&&context.policy.filenames_mode==4&&
			context.policy.flags==(version==1?3:0x0b),"context modes and padding/IV flags retain their wire values");
		check(!r&&context.policy.key_reference_size==reference&&
			!memcmp(context.policy.key_reference,source+start,reference),"descriptor and identifier are distinct reference sizes");
		check(!r&&!memcmp(context.nonce,source+psize,16),"inode nonce is separate from the key reference");
		check(!memcmp(bytes,before,sizeof(bytes)),"successful parsing leaves the entire input and guards unchanged");
		if(version==1)check(!context.policy.log2_data_unit_size&&filled(context.policy.reserved,3,0)&&
			filled(context.policy.key_reference+8,8,0),"v1 normalizes fields absent from its wire format");
		else check(context.policy.log2_data_unit_size==12&&filled(context.policy.reserved,3,0),"v2 data unit field has its own offset");
		memcpy(policy_bytes,source,psize);
		policy_bytes[0]=version==1?0:2;
		check(!fscrypt_policy_decode(policy_bytes,psize,&policy)&&!memcmp(&policy,&context.policy,sizeof(policy)),
			"policy and context payloads normalize to identical policy metadata");
		memset(&context,0xa5,sizeof(context));
		check(fscrypt_context_decode(policy_bytes,psize,&context)!=0&&filled(&context,sizeof(context),0xa5),
			"policy payload cannot masquerade as an inode context");
		memset(&policy,0xa5,sizeof(policy));
		check(fscrypt_policy_decode(source,size,&policy)!=0&&filled(&policy,sizeof(policy),0xa5),
			"context payload cannot masquerade as a policy");
	}
	/* A format decoder must retain settings for a later support check. */
	memcpy(bytes,v2,sizeof(v2));
	bytes[1]=0xff,bytes[2]=0xfe,bytes[3]=0xff,bytes[4]=0xff;
	bytes[5]=0x51,bytes[6]=0x52,bytes[7]=0x53;
	check(!fscrypt_context_decode(bytes,sizeof(v2),&context)&&context.policy.contents_mode==0xff&&
		context.policy.filenames_mode==0xfe&&context.policy.flags==0xff&&context.policy.log2_data_unit_size==0xff&&
		!memcmp(context.policy.reserved,bytes+5,3),"unknown settings are retained without claiming policy support");
	check(!fscrypt_policy_decode(bytes,24,&policy)&&!memcmp(&policy,&context.policy,sizeof(policy)),
		"policy decoder also retains reserved bytes for the support checker");
	for(unsigned version=0;version<256;version++){
		for(size_t size=0;size<=41;size++){
			bool valid_context=(version==1&&size==28)||(version==2&&size==40);
			bool valid_policy=(version==0&&size==12)||(version==2&&size==24);
			memset(bytes,0x5a,sizeof(bytes));
			bytes[1]=(uint8_t)version;
			memcpy(before,bytes,sizeof(bytes));
			memset(&context,0xa5,sizeof(context));
			r=fscrypt_context_decode(bytes+1,size,&context);
			check(valid_context?r==0:r!=0&&filled(&context,sizeof(context),0xa5),
				"all context version/length pairs enforce exact framing and failure atomicity");
			memset(&policy,0xa5,sizeof(policy));
			r=fscrypt_policy_decode(bytes+1,size,&policy);
			check(valid_policy?r==0:r!=0&&filled(&policy,sizeof(policy),0xa5),
				"all policy version/length pairs enforce exact framing and failure atomicity");
			check(!memcmp(bytes,before,sizeof(bytes)),"all framing cases leave the source immutable");
		}
	}
	memset(&context,0xa5,sizeof(context));
	memset(&policy,0xa5,sizeof(policy));
	check(fscrypt_context_decode(NULL,40,&context)==EINVAL&&filled(&context,sizeof(context),0xa5),"null context input preserves output");
	check(fscrypt_policy_decode(NULL,24,&policy)==EINVAL&&filled(&policy,sizeof(policy),0xa5),"null policy input preserves output");
	check(fscrypt_context_decode(v2,40,NULL)==EINVAL&&fscrypt_policy_decode(v2,24,NULL)==EINVAL,"null outputs are rejected");
	check(fscrypt_context_decode(v2,SIZE_MAX,&context)==EINVAL&&filled(&context,sizeof(context),0xa5),"context input extent cannot wrap");
	check(fscrypt_policy_decode(v2,SIZE_MAX,&policy)==EINVAL&&filled(&policy,sizeof(policy),0xa5),"policy input extent cannot wrap");
	memset(bytes,0xa5,sizeof(bytes));
	memcpy(bytes,v2,sizeof(v2));
	memcpy(before,bytes,sizeof(bytes));
	check(fscrypt_context_decode(bytes,40,(void*)(bytes+1))==EINVAL&&!memcmp(bytes,before,sizeof(bytes)),"context output cannot alias input");
	check(fscrypt_policy_decode(bytes,24,(void*)(bytes+1))==EINVAL&&!memcmp(bytes,before,sizeof(bytes)),"policy output cannot alias input");
	check(fscrypt_context_decode(bytes+1,40,(void*)bytes)==EINVAL&&!memcmp(bytes,before,sizeof(bytes)),"context rejects reverse partial overlap");
	check(fscrypt_policy_decode(bytes+1,24,(void*)bytes)==EINVAL&&!memcmp(bytes,before,sizeof(bytes)),"policy rejects reverse partial overlap");
	check(fscrypt_context_decode(v2,39,&context)==EINVAL&&fscrypt_policy_decode(v2,23,&policy)==EINVAL,"known versions reject truncated frames");
	bytes[0]=3;
	check(fscrypt_context_decode(bytes,40,&context)==ENOTSUP&&fscrypt_policy_decode(bytes,24,&policy)==ENOTSUP,"unknown versions are unsupported rather than guessed");
	log_info("=== fscrypt context self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

static fscrypt_policy_info policy_for(uint8_t version){
	fscrypt_policy_info policy={0};
	policy.version=version;
	policy.contents_mode=FSCRYPT_MODE_AES_256_XTS;
	policy.filenames_mode=FSCRYPT_MODE_AES_256_CTS;
	policy.flags=FSCRYPT_POLICY_FLAGS_PAD_MASK;
	policy.key_reference_size=version==FSCRYPT_POLICY_V1?
		FSCRYPT_KEY_DESCRIPTOR_SIZE:FSCRYPT_KEY_IDENTIFIER_SIZE;
	return policy;
}

static fscrypt_policy_geometry policy_geometry(void){
	fscrypt_policy_geometry geometry={0};
	geometry.block_bits=12;
	geometry.page_bits=12;
	geometry.file_dun_bits=32;
	geometry.stable_inodes=true;
	geometry.inodes_32bit=true;
	geometry.subblock_data_units=true;
	return geometry;
}

static int fscrypt_policy_selftest(void){
	static const struct{
		uint8_t version,contents,filenames;
	}valid_modes[]={
		{FSCRYPT_POLICY_V1,FSCRYPT_MODE_AES_256_XTS,FSCRYPT_MODE_AES_256_CTS},
		{FSCRYPT_POLICY_V1,FSCRYPT_MODE_AES_128_CBC,FSCRYPT_MODE_AES_128_CTS},
		{FSCRYPT_POLICY_V1,FSCRYPT_MODE_ADIANTUM,FSCRYPT_MODE_ADIANTUM},
		{FSCRYPT_POLICY_V2,FSCRYPT_MODE_AES_256_XTS,FSCRYPT_MODE_AES_256_CTS},
		{FSCRYPT_POLICY_V2,FSCRYPT_MODE_AES_128_CBC,FSCRYPT_MODE_AES_128_CTS},
		{FSCRYPT_POLICY_V2,FSCRYPT_MODE_ADIANTUM,FSCRYPT_MODE_ADIANTUM},
		{FSCRYPT_POLICY_V2,FSCRYPT_MODE_SM4_XTS,FSCRYPT_MODE_SM4_CTS},
		{FSCRYPT_POLICY_V2,FSCRYPT_MODE_AES_256_XTS,FSCRYPT_MODE_AES_256_HCTR2},
	};
	fscrypt_policy_info policy=policy_for(FSCRYPT_POLICY_V2);
	fscrypt_policy_geometry geometry=policy_geometry();
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c){passed++;}else{failed++;log_error("FAIL: %s",w);}}while(0)
	for(size_t i=0;i<sizeof(valid_modes)/sizeof(valid_modes[0]);i++){
		policy=policy_for(valid_modes[i].version);
		policy.contents_mode=valid_modes[i].contents;
		policy.filenames_mode=valid_modes[i].filenames;
		check(fscrypt_policy_supported(&policy,&geometry)==0,"known mode pair is accepted");
	}
	policy=policy_for(FSCRYPT_POLICY_V1);
	policy.contents_mode=FSCRYPT_MODE_SM4_XTS;
	policy.filenames_mode=FSCRYPT_MODE_SM4_CTS;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"v1 rejects modes introduced by v2");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.filenames_mode=FSCRYPT_MODE_AES_256_XTS;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"unknown mode pair is rejected");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.flags|=FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64;
	check(fscrypt_policy_supported(&policy,&geometry)==0,"v2 accepts IV inode policy with compatible geometry");
	check(fscrypt_policy_supported(NULL,&geometry)==EINVAL&&fscrypt_policy_supported(&policy,NULL)==EINVAL,"null policy and geometry are rejected");
	policy.flags|=0x20;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"unknown policy flag is rejected");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.flags|=FSCRYPT_POLICY_FLAG_DIRECT_KEY|FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"direct and IV inode flags are mutually exclusive");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.flags|=FSCRYPT_POLICY_FLAG_DIRECT_KEY;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"direct key requires identical contents and filenames modes");
	policy.contents_mode=FSCRYPT_MODE_ADIANTUM;
	policy.filenames_mode=FSCRYPT_MODE_ADIANTUM;
	check(fscrypt_policy_supported(&policy,&geometry)==0,"direct key accepts a matching mode");
	policy=policy_for(FSCRYPT_POLICY_V1);
	policy.flags|=FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"v1 rejects IV inode flags");
	policy=policy_for(FSCRYPT_POLICY_V1);
	policy.log2_data_unit_size=8;
	policy.reserved[0]=1;
	policy.reserved[1]=1;
	policy.reserved[2]=1;
	check(fscrypt_policy_supported(&policy,&geometry)==0,"v1 ignores fields absent from its wire format");
	for(size_t i=0;i<sizeof(policy.reserved);i++){
		policy=policy_for(FSCRYPT_POLICY_V2);
		policy.reserved[i]=1;
		check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"v2 rejects nonzero reserved fields");
	}
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.reserved[0]=1;
	policy.flags|=0x20;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"malformed reserved fields take precedence over unsupported flags");
	policy=policy_for(FSCRYPT_POLICY_V1);
	geometry.casefolded=true;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"v1 rejects casefolded directories");
	geometry=policy_geometry();
	check(fscrypt_policy_supported(&policy,&geometry)==0,"v1 accepts ordinary directories");
	policy=policy_for(FSCRYPT_POLICY_V2);
	geometry.casefolded=true;
	check(fscrypt_policy_supported(&policy,&geometry)==0,"casefolded state does not alter v2 support");
	geometry=policy_geometry();
	policy.key_reference_size=FSCRYPT_KEY_DESCRIPTOR_SIZE;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"v2 requires an identifier-sized key reference");
	policy=policy_for(FSCRYPT_POLICY_V1);
	policy.key_reference_size=FSCRYPT_KEY_IDENTIFIER_SIZE;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"v1 requires a descriptor-sized key reference");
	policy.version=1;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"unknown policy version is rejected");
	policy=policy_for(FSCRYPT_POLICY_V2);
	geometry.block_bits=FSCRYPT_MIN_DATA_UNIT_BITS-1;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"geometry rejects an undersized block");
	geometry=policy_geometry();
	geometry.page_bits=geometry.block_bits-1;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"geometry rejects a page smaller than a block");
	geometry=policy_geometry();
	geometry.file_dun_bits=65;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"geometry rejects an invalid DUN width");
	geometry=policy_geometry();
	policy.log2_data_unit_size=9;
	check(fscrypt_policy_supported(&policy,&geometry)==0,"sub-block data units are accepted when supported");
	geometry.subblock_data_units=false;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"sub-block data units require filesystem support");
	geometry=policy_geometry();
	policy.log2_data_unit_size=FSCRYPT_MIN_DATA_UNIT_BITS-1;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"data units below the minimum size are rejected");
	policy.log2_data_unit_size=geometry.block_bits+1;
	check(fscrypt_policy_supported(&policy,&geometry)==EINVAL,"data units above the block size are rejected");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.flags|=FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32;
	geometry=policy_geometry();
	check(fscrypt_policy_supported(&policy,&geometry)==0,"IV inode 32-bit accepts default data units");
	policy.log2_data_unit_size=9;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"IV inode 32-bit rejects sub-block data units");
	policy.log2_data_unit_size=geometry.block_bits;
	check(fscrypt_policy_supported(&policy,&geometry)==0,"IV inode 32-bit accepts block-sized data units");
	geometry.page_bits=geometry.block_bits+4;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"IV inode 32-bit requires page-sized blocks");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.flags|=FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64;
	policy.contents_mode=FSCRYPT_MODE_AES_256_CTS;
	geometry=policy_geometry();
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"IV inode policy requires XTS contents");
	policy=policy_for(FSCRYPT_POLICY_V2);
	policy.flags|=FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64;
	geometry.stable_inodes=false;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"IV inode policy requires stable inode numbers");
	geometry=policy_geometry();
	geometry.inodes_32bit=false;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"IV inode policy requires 32-bit inode numbers");
	geometry=policy_geometry();
	geometry.file_dun_bits=FSCRYPT_IV_INO_MAX_DUN_BITS+1;
	check(fscrypt_policy_supported(&policy,&geometry)==ENOTSUP,"IV inode policy requires a bounded DUN");
	policy=policy_for(FSCRYPT_POLICY_V1);
	policy.flags|=FSCRYPT_POLICY_FLAG_DIRECT_KEY;
	policy.contents_mode=FSCRYPT_MODE_ADIANTUM;
	policy.filenames_mode=FSCRYPT_MODE_ADIANTUM;
	geometry=policy_geometry();
	check(fscrypt_policy_supported(&policy,&geometry)==0,"v1 direct key accepts a matching mode");
	log_info("=== fscrypt policy self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fscrypt_policy,"fscrypt-policy","fscrypt policy support checks",fscrypt_policy_selftest,SELFTEST_DEFAULT);

REGISTER_DRIVER_SELFTEST(fscrypt_context,"fscrypt-context","fscrypt metadata format decoding",fscrypt_context_selftest,SELFTEST_DEFAULT);
