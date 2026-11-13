/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * POSIX access control lists in their extended attribute form.
 *
 * The parser is also built for the host fuzz test, so it only uses the C
 * library and the list types, never the running task.
 */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/task/perm-acl.h>

#define ACL_PERMS (ACL_READ|ACL_WRITE|ACL_EXECUTE)

int perm_acl_xattr_type(const char*name){
	if(!name)return -EINVAL;
	if(!name[0])return -ERANGE;
	if(!strcmp(name,XATTR_NAME_POSIX_ACL_ACCESS))return ACL_TYPE_ACCESS;
	if(!strcmp(name,XATTR_NAME_POSIX_ACL_DEFAULT))return ACL_TYPE_DEFAULT;
	return 0;
}

perm_acl*perm_acl_get(perm_acl*acl){
	if(acl)__atomic_add_fetch(&acl->refs,1,__ATOMIC_RELAXED);
	return acl;
}

void perm_acl_put(perm_acl*acl){
	if(acl&&!__atomic_sub_fetch(&acl->refs,1,__ATOMIC_ACQ_REL))free(acl);
}

static perm_acl*acl_new(uint32_t count){
	perm_acl*acl=malloc(sizeof(*acl)+count*sizeof(acl->ent[0]));
	if(!acl)return NULL;
	acl->refs=1;
	acl->count=count;
	return acl;
}

// the order a list is kept in, which is the order POSIX checks it in
static bool before(const struct posix_acl_xattr_entry*a,const struct posix_acl_xattr_entry*b){
	if(a->e_tag!=b->e_tag)return a->e_tag<b->e_tag;
	return a->e_id<b->e_id;
}

static bool tag_has_id(uint16_t tag){
	return tag==ACL_USER||tag==ACL_GROUP;
}

/*
 * Whether a sorted list is one: an owner, owning group and other entry
 * once each, named users and groups once each, and a mask, once, when there
 * are named ones.
 */
static bool acl_valid(const perm_acl*acl){
	uint32_t seen=0;
	for(uint32_t i=0;i<acl->count;i++){
		const struct posix_acl_xattr_entry*e=&acl->ent[i];
		if(e->e_perm&~ACL_PERMS)return false;
		switch(e->e_tag){
			case ACL_USER_OBJ:case ACL_GROUP_OBJ:case ACL_MASK:case ACL_OTHER:
				if(seen&e->e_tag)return false;
			break;
			case ACL_USER:case ACL_GROUP:
				if(e->e_id==ACL_UNDEFINED_ID)return false;
				if(i&&acl->ent[i-1].e_tag==e->e_tag&&acl->ent[i-1].e_id==e->e_id)return false;
			break;
			default:return false;
		}
		seen|=e->e_tag;
	}
	if((seen&(ACL_USER_OBJ|ACL_GROUP_OBJ|ACL_OTHER))!=(ACL_USER_OBJ|ACL_GROUP_OBJ|ACL_OTHER))return false;
	return !(seen&(ACL_USER|ACL_GROUP))||(seen&ACL_MASK);
}

int perm_acl_parse(const void*data,size_t len,perm_acl**out){
	const struct posix_acl_xattr_header*h=data;
	const struct posix_acl_xattr_entry*in;
	perm_acl*acl;
	uint32_t count;
	*out=NULL;
	if(!data||len<sizeof(*h))return EINVAL;
	if((len-sizeof(*h))%sizeof(*in))return EINVAL;
	if(h->a_version!=POSIX_ACL_XATTR_VERSION)return EINVAL;
	count=(uint32_t)((len-sizeof(*h))/sizeof(*in));
	if(!count)return 0;
	if(count>PERM_ACL_MAX)return E2BIG;
	in=(const struct posix_acl_xattr_entry*)(h+1);
	if(!(acl=acl_new(count)))return ENOMEM;
	for(uint32_t i=0;i<count;i++){
		struct posix_acl_xattr_entry e;
		uint32_t j=i;
		// the header leaves the entries 4 byte aligned only
		memcpy(&e,&in[i],sizeof(e));
		if(!tag_has_id(e.e_tag))e.e_id=ACL_UNDEFINED_ID;
		for(;j&&before(&e,&acl->ent[j-1]);j--)acl->ent[j]=acl->ent[j-1];
		acl->ent[j]=e;
	}
	if(!acl_valid(acl)){
		perm_acl_put(acl);
		return EINVAL;
	}
	*out=acl;
	return 0;
}

static const struct posix_acl_xattr_entry*find_tag(const perm_acl*acl,uint16_t tag){
	for(uint32_t i=0;i<acl->count;i++)if(acl->ent[i].e_tag==tag)return &acl->ent[i];
	return NULL;
}

uint32_t perm_acl_mode(const perm_acl*acl){
	const struct posix_acl_xattr_entry*group=find_tag(acl,ACL_MASK)?:find_tag(acl,ACL_GROUP_OBJ);
	const struct posix_acl_xattr_entry*owner=find_tag(acl,ACL_USER_OBJ),*other=find_tag(acl,ACL_OTHER);
	return (owner?owner->e_perm<<6:0)|(group?group->e_perm<<3:0)|(other?other->e_perm:0);
}

bool perm_acl_minimal(const perm_acl*acl){
	return acl->count<=3;
}

size_t perm_acl_size(const perm_acl*acl){
	return posix_acl_xattr_size(acl->count);
}

void perm_acl_write(const perm_acl*acl,const uint32_t*mode,void*buf){
	struct posix_acl_xattr_header h={.a_version=POSIX_ACL_XATTR_VERSION};
	struct posix_acl_xattr_entry*out=(struct posix_acl_xattr_entry*)((uint8_t*)buf+sizeof(h));
	memcpy(buf,&h,sizeof(h));
	for(uint32_t i=0;i<acl->count;i++){
		struct posix_acl_xattr_entry e=acl->ent[i];
		if(mode)switch(e.e_tag){
			case ACL_USER_OBJ:e.e_perm=(uint16_t)((*mode>>6)&ACL_PERMS);break;
			case ACL_MASK:e.e_perm=(uint16_t)((*mode>>3)&ACL_PERMS);break;
			case ACL_OTHER:e.e_perm=(uint16_t)(*mode&ACL_PERMS);break;
			default:break;
		}
		memcpy(&out[i],&e,sizeof(e));
	}
}

int perm_acl_inherit(const perm_acl*dflt,uint32_t*mode,perm_acl**access){
	struct posix_acl_xattr_entry*group=NULL,*mask=NULL;
	uint32_t m=*mode;
	perm_acl*acl;
	*access=NULL;
	if(!dflt)return 0;
	if(!(acl=acl_new(dflt->count)))return ENOMEM;
	memcpy(acl->ent,dflt->ent,dflt->count*sizeof(acl->ent[0]));
	for(uint32_t i=0;i<acl->count;i++){
		struct posix_acl_xattr_entry*e=&acl->ent[i];
		switch(e->e_tag){
			case ACL_USER_OBJ:
				e->e_perm&=(m>>6)&ACL_PERMS;
				m&=((uint32_t)e->e_perm<<6)|~0700U;
			break;
			case ACL_GROUP_OBJ:group=e;break;
			case ACL_MASK:mask=e;break;
			case ACL_OTHER:
				e->e_perm&=m&ACL_PERMS;
				m&=(uint32_t)e->e_perm|~07U;
			break;
			default:break;
		}
	}
	// the mask, or with none the owning group, stands for the group bits
	if(!mask)mask=group;
	if(mask){
		mask->e_perm&=(m>>3)&ACL_PERMS;
		m&=((uint32_t)mask->e_perm<<3)|~070U;
	}
	*mode=m;
	if(perm_acl_minimal(acl))perm_acl_put(acl);
	else *access=acl;
	return 0;
}
