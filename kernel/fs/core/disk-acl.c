#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/fs/disk-acl.h>
#include<kernel/task/perm.h>

static uint16_t read_le16(const uint8_t*data){
	return (uint16_t)data[0]|((uint16_t)data[1]<<8);
}

static uint32_t read_le32(const uint8_t*data){
	return (uint32_t)read_le16(data)|((uint32_t)read_le16(data+2)<<16);
}

int fs_disk_acl_parse(const void*data,size_t size,struct perm_acl**out){
	const uint8_t*raw=data;
	struct posix_acl_xattr_header header={.a_version=POSIX_ACL_XATTR_VERSION};
	struct posix_acl_xattr_entry entries[PERM_ACL_MAX];
	uint8_t*encoded;
	size_t offset=4,count=0,length;
	int result;
	if(!out)return EINVAL;
	*out=NULL;
	if(!raw||size<4||read_le32(raw)!=1)return EINVAL;
	while(offset<size){
		struct posix_acl_xattr_entry*entry;
		if(size-offset<4||count==PERM_ACL_MAX)return EINVAL;
		entry=&entries[count++];
		entry->e_tag=read_le16(raw+offset);
		entry->e_perm=read_le16(raw+offset+2);
		offset+=4;
		switch(entry->e_tag){
			case ACL_USER:case ACL_GROUP:
				if(size-offset<4)return EINVAL;
				entry->e_id=read_le32(raw+offset);
				offset+=4;
			break;
			case ACL_USER_OBJ:case ACL_GROUP_OBJ:case ACL_MASK:case ACL_OTHER:
				entry->e_id=ACL_UNDEFINED_ID;
			break;
			default:return EINVAL;
		}
	}
	length=posix_acl_xattr_size(count);
	if(!(encoded=malloc(length)))return ENOMEM;
	memcpy(encoded,&header,sizeof(header));
	memcpy(encoded+sizeof(header),entries,count*sizeof(entries[0]));
	result=perm_acl_parse(encoded,length,out);
	free(encoded);
	return result;
}
