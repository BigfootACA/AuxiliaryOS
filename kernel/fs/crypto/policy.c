/* SPDX-License-Identifier: GPL-2.0-only */
/* Policy checks follow Linux fs/crypto/policy.c. */
#include<kernel/fs/fscrypt.h>
#include<errno.h>
#include<string.h>

static bool encryption_modes_supported(uint8_t version,uint8_t contents,uint8_t filenames){
	if(contents==FSCRYPT_MODE_AES_256_XTS&&filenames==FSCRYPT_MODE_AES_256_CTS)return true;
	if(contents==FSCRYPT_MODE_AES_128_CBC&&filenames==FSCRYPT_MODE_AES_128_CTS)return true;
	if(contents==FSCRYPT_MODE_ADIANTUM&&filenames==FSCRYPT_MODE_ADIANTUM)return true;
	if(version!=FSCRYPT_POLICY_V2)return false;
	if(contents==FSCRYPT_MODE_SM4_XTS&&filenames==FSCRYPT_MODE_SM4_CTS)return true;
	return contents==FSCRYPT_MODE_AES_256_XTS&&filenames==FSCRYPT_MODE_AES_256_HCTR2;
}

int fscrypt_policy_supported(const fscrypt_policy_info*policy,
	const fscrypt_policy_geometry*geometry){
	uint8_t allowed,direct_iv;
	if(!policy||!geometry)return EINVAL;
	if(geometry->block_bits<FSCRYPT_MIN_DATA_UNIT_BITS||geometry->block_bits>63||
		geometry->page_bits<geometry->block_bits||geometry->page_bits>63||
		geometry->file_dun_bits>64)return EINVAL;
	if(policy->version==FSCRYPT_POLICY_V1){
		if(policy->key_reference_size!=FSCRYPT_KEY_DESCRIPTOR_SIZE)return EINVAL;
		if(geometry->casefolded)return ENOTSUP;
		allowed=FSCRYPT_POLICY_FLAGS_PAD_MASK|FSCRYPT_POLICY_FLAG_DIRECT_KEY;
	}else if(policy->version==FSCRYPT_POLICY_V2){
		if(policy->key_reference_size!=FSCRYPT_KEY_IDENTIFIER_SIZE||
			policy->reserved[0]||policy->reserved[1]||policy->reserved[2])return EINVAL;
		allowed=FSCRYPT_POLICY_FLAGS_PAD_MASK|FSCRYPT_POLICY_FLAG_DIRECT_KEY|
			FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64|FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32;
	}else return ENOTSUP;
	if(!encryption_modes_supported(policy->version,policy->contents_mode,policy->filenames_mode))
		return ENOTSUP;
	if(policy->flags&~allowed)return ENOTSUP;
	direct_iv=policy->flags&(FSCRYPT_POLICY_FLAG_DIRECT_KEY|
		FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64|FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32);
	if(direct_iv&&(direct_iv&(direct_iv-1U)))return EINVAL;
	if((policy->flags&FSCRYPT_POLICY_FLAG_DIRECT_KEY)&&
		policy->contents_mode!=policy->filenames_mode)return EINVAL;
	if(direct_iv&(FSCRYPT_POLICY_FLAG_IV_INO_LBLK_64|FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32)){
		if(policy->contents_mode!=FSCRYPT_MODE_AES_256_XTS)return ENOTSUP;
		if(!geometry->stable_inodes||!geometry->inodes_32bit||
			geometry->file_dun_bits>FSCRYPT_IV_INO_MAX_DUN_BITS)return ENOTSUP;
		if((policy->flags&FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32)&&
			geometry->block_bits!=geometry->page_bits)return ENOTSUP;
	}
	if(policy->version==FSCRYPT_POLICY_V2&&policy->log2_data_unit_size){
		if(!geometry->subblock_data_units)return ENOTSUP;
		if(policy->log2_data_unit_size<FSCRYPT_MIN_DATA_UNIT_BITS||
			policy->log2_data_unit_size>geometry->block_bits)return EINVAL;
		if(policy->log2_data_unit_size!=geometry->block_bits&&
			(policy->flags&FSCRYPT_POLICY_FLAG_IV_INO_LBLK_32))return ENOTSUP;
	}
	return 0;
}

int fscrypt_software_policy_supported(const fscrypt_policy_info*policy,
	const fscrypt_policy_geometry*geometry){
	int r=fscrypt_policy_supported(policy,geometry);
	if(r)return r;
	if(policy->version!=FSCRYPT_POLICY_V2||geometry->casefolded||
		policy->contents_mode!=FSCRYPT_MODE_AES_256_XTS||
		policy->filenames_mode!=FSCRYPT_MODE_AES_256_CTS||
		geometry->block_bits>16)return ENOTSUP;
	return 0;
}

bool fscrypt_policies_equal(const fscrypt_policy_info*a,const fscrypt_policy_info*b){
	return a->version==b->version&&a->contents_mode==b->contents_mode&&
		a->filenames_mode==b->filenames_mode&&a->flags==b->flags&&
		a->log2_data_unit_size==b->log2_data_unit_size&&
		!memcmp(a->key_reference,b->key_reference,FSCRYPT_KEY_IDENTIFIER_SIZE);
}
