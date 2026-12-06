// SPDX-License-Identifier: GPL-2.0-only
#include<errno.h>
#include<string.h>
#include<kernel/crypt/crypto.h>
#include<kernel/storage/userdata-key.h>

const char*userdata_key_role_name(userdata_key_role role){
	switch(role){
		case USERDATA_KEY_METADATA:return "metadata";
		case USERDATA_KEY_SYSTEM_DE:return "system-de";
		case USERDATA_KEY_USER_DE:return "user-de";
		case USERDATA_KEY_USER_CE:return "user-ce";
		default:return "invalid";
	}
}

static bool role_valid(userdata_key_role role){
	return role>=USERDATA_KEY_METADATA&&role<USERDATA_KEY_ROLE_COUNT;
}

static bool material_valid(const userdata_key_material*material){
	if(!material)return false;
	if(material->form==USERDATA_KEY_RAW)return material->size==USERDATA_KEY_RAW_SIZE;
	if(material->form==USERDATA_KEY_WRAPPED)return material->size==USERDATA_KEY_WRAPPED_SIZE;
	return false;
}

int userdata_key_source_init(userdata_key_source*source,const userdata_key_ops*ops,void*data){
	if(!source||!ops||!ops->acquire||!data)return EINVAL;
	crypto_memzero(source,sizeof(*source));
	source->ops=ops;
	source->data=data;
	return 0;
}

void userdata_key_ice_init(userdata_key_ice*ice){
	if(ice)crypto_memzero(ice,sizeof(*ice));
}

int userdata_key_source_acquire(userdata_key_source*source,userdata_key_role role,
	userdata_key_form form,const userdata_key_material**material){
	userdata_key_material acquired;
	uint8_t bit;
	int r;
	if(material)*material=NULL;
	if(!source||!source->ops||!source->ops->acquire||!material||!role_valid(role))return EINVAL;
	if(form!=USERDATA_KEY_RAW&&form!=USERDATA_KEY_WRAPPED)return EINVAL;
	bit=1U<<role;
	if(source->poisoned)return EROFS;
	if(source->loaded&bit){
		if(source->material[role].form!=form)return EEXIST;
		*material=&source->material[role];
		return 0;
	}
	if(form==USERDATA_KEY_WRAPPED&&source->wrapped_used)return EBUSY;
	crypto_memzero(&acquired,sizeof(acquired));
	r=source->ops->acquire(source->data,role,form,&acquired);
	if(!r&&(!material_valid(&acquired)||acquired.form!=form))r=EPROTO;
	if(r){
		crypto_memzero(&acquired,sizeof(acquired));
		source->poisoned=true;
		return r;
	}
	memcpy(&source->material[role],&acquired,sizeof(acquired));
	source->loaded|=bit;
	if(form==USERDATA_KEY_WRAPPED)source->wrapped_used=true;
	*material=&source->material[role];
	crypto_memzero(&acquired,sizeof(acquired));
	return 0;
}

int userdata_key_software_key(userdata_key_source*source,userdata_key_role role,
	const uint8_t**key,size_t*size){
	if(key)*key=NULL;
	if(size)*size=0;
	if(!source||!key||!size||!role_valid(role))return EINVAL;
	if(source->poisoned)return EROFS;
	if(!(source->loaded&(1U<<role)))return ENOENT;
	if(source->material[role].form!=USERDATA_KEY_RAW)return EACCES;
	*key=source->material[role].bytes;
	*size=source->material[role].size;
	return 0;
}

int userdata_key_ice_attach(userdata_key_source*source,userdata_key_role role,
	blk_crypto_profile*profile,userdata_key_ice*ice){
	const userdata_key_material*material;
	int r;
	if(!source||!profile||!ice||!role_valid(role))return EINVAL;
	if(ice->valid||ice->slot||ice->retained)return EBUSY;
	memset(ice,0,sizeof(*ice));
	if(source->poisoned)return EROFS;
	if(!(source->loaded&(1U<<role)))return ENOENT;
	material=&source->material[role];
	if(material->form!=USERDATA_KEY_WRAPPED)return EACCES;
	r=blk_crypto_init_key(&ice->key,material->bytes,material->size,
		BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,BLK_ENCRYPTION_MODE_AES_256_XTS,
		USERDATA_KEY_DUN_BYTES,USERDATA_KEY_DATA_UNIT_SIZE);
	if(!r&&!blk_crypto_config_supported(profile,&ice->key.crypto_cfg))r=ENOTSUP;
	if(!r)r=blk_crypto_get_fresh_keyslot(profile,&ice->key,&ice->slot);
	if(r){
		crypto_memzero(&ice->key,sizeof(ice->key));
		ice->slot=NULL;
		return r;
	}
	ice->profile=profile;
	ice->valid=true;
	return 0;
}

int userdata_key_ice_detach(userdata_key_source*source,userdata_key_ice*ice){
	int r;
	if(!source||!ice)return EINVAL;
	if(ice->retained)return EBUSY;
	if(!ice->valid)return 0;
	if(ice->slot){
		blk_crypto_put_keyslot(ice->slot);
		ice->slot=NULL;
	}
	r=blk_crypto_evict_key(ice->profile,&ice->key);
	if(r){
		ice->retained=true;
		source->poisoned=true;
		return r;
	}
	crypto_memzero(&ice->key,sizeof(ice->key));
	crypto_memzero(ice,sizeof(*ice));
	return 0;
}

void userdata_key_source_forget(userdata_key_source*source){
	if(!source)return;
	for(unsigned role=0;role<USERDATA_KEY_ROLE_COUNT;role++){
		if(!(source->loaded&(1U<<role)))continue;
		if(source->ops&&source->ops->release)source->ops->release(source->data,role);
		crypto_memzero(&source->material[role],sizeof(source->material[role]));
	}
	source->loaded=0;
}

void userdata_key_source_forget_role(userdata_key_source*source,userdata_key_role role){
	if(!source||!role_valid(role))return;
	if(!(source->loaded&(1U<<role)))return;
	if(source->ops&&source->ops->release)source->ops->release(source->data,role);
	crypto_memzero(&source->material[role],sizeof(source->material[role]));
	source->loaded&=(uint8_t)~(1U<<role);
}

void userdata_key_source_destroy(userdata_key_source*source){
	if(!source)return;
	userdata_key_source_forget(source);
	crypto_memzero(source,sizeof(*source));
}
