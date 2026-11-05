/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<stdio.h>

static int vlan_index(efi_net_nic*nic,uint16_t vlan_id){
	for(size_t i=0;i<nic->vlan_count;i++)if(nic->vlan_id[i]==vlan_id)return (int)i;
	return -1;
}

static void vlan_name(efi_net_nic*nic,uint16_t vlan_id,char name[NETDEV_NAME_LEN]){
	snprintf(name,NETDEV_NAME_LEN,"v%x.%x",nic->ifindex,vlan_id);
}

static efi_status vlan_set(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	uint16_t vlan_id=(uint16_t)args[1];
	uint8_t priority=(uint8_t)args[2];
	if(vlan_id>4094||priority>7)return EFI_INVALID_PARAMETER;
	int index=vlan_index(nic,vlan_id);
	if(index>=0){
		nic->vlan_priority[index]=vlan_id?priority:0;
		if(vlan_id){
			int r=netdev_vlan_set_priority_for(nic->dev,vlan_id,priority);
			if(r&&r!=ENOENT)return efi_net_errno(r);
		}
		return EFI_SUCCESS;
	}
	if(nic->vlan_count>=ARRAY_SIZE(nic->vlan_id))return EFI_OUT_OF_RESOURCES;
	bool owned=false;
	char name[NETDEV_NAME_LEN]={0};
	if(vlan_id&&!netdev_vlan_configured(nic->dev,vlan_id)){
		vlan_name(nic,vlan_id,name);
		int r=netdev_vlan_create(nic->dev,name,vlan_id,priority);
		if(r)return efi_net_errno(r);
		owned=true;
	}else if(vlan_id){
		int r=netdev_vlan_set_priority_for(nic->dev,vlan_id,priority);
		if(r&&r!=ENOENT)return efi_net_errno(r);
	}
	size_t at=nic->vlan_count++;
	nic->vlan_id[at]=vlan_id;
	nic->vlan_priority[at]=vlan_id?priority:0;
	nic->vlan_owned[at]=owned;
	strlcpy(nic->vlan_name[at],name,sizeof(nic->vlan_name[at]));
	return EFI_SUCCESS;
}

static efi_status vlan_find(efi_domain*domain,efi_net_nic*nic,const uint64_t*args){
	if(!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	uint16_t requested=0;
	bool by_id=args[1]!=0;
	if(by_id){
		if(!efi_provider_user_range(domain->mm,args[1],sizeof(requested),VM_READ))
			return EFI_INVALID_PARAMETER;
		if(mm_copy_from_user(domain->mm,&requested,args[1],sizeof(requested)))
			return EFI_INVALID_PARAMETER;
		if(requested>4094)return EFI_INVALID_PARAMETER;
	}
	size_t count=0;
	for(size_t i=0;i<nic->vlan_count;i++){
		if(by_id&&nic->vlan_id[i]!=requested)continue;
		if(nic->vlan_id[i]&&!netdev_vlan_configured(nic->dev,nic->vlan_id[i]))continue;
		count++;
	}
	if(!count)return EFI_NOT_FOUND;
	uintn_t pool=0;
	efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,
		count*sizeof(efi_vlan_find_data),&pool);
	if(status!=EFI_SUCCESS)return status;
	efi_vlan_find_data*entries=(void*)mm_phys_to_virt(pool);
	size_t index=0;
	for(size_t i=0;i<nic->vlan_count;i++){
		if(by_id&&nic->vlan_id[i]!=requested)continue;
		if(nic->vlan_id[i]&&!netdev_vlan_configured(nic->dev,nic->vlan_id[i]))continue;
		entries[index++]=(efi_vlan_find_data){
			.vlan_id=nic->vlan_id[i],
			.priority=nic->vlan_priority[i],
		};
	}
	uint16_t number=(uint16_t)count;
	if(mm_copy_to_user(domain->mm,args[2],&number,sizeof(number))||
		mm_copy_to_user(domain->mm,args[3],&pool,sizeof(pool))){
		(void)efi_domain_free_pool(domain,pool);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

static void vlan_entry_remove(efi_net_nic*nic,size_t index){
	for(size_t i=index;i+1<nic->vlan_count;i++){
		nic->vlan_id[i]=nic->vlan_id[i+1];
		nic->vlan_priority[i]=nic->vlan_priority[i+1];
		nic->vlan_owned[i]=nic->vlan_owned[i+1];
		memcpy(nic->vlan_name[i],nic->vlan_name[i+1],sizeof(nic->vlan_name[i]));
	}
	nic->vlan_count--;
}

static efi_status vlan_remove(efi_net_nic*nic,uint16_t vlan_id){
	if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(vlan_id>4094)return EFI_INVALID_PARAMETER;
	int index=vlan_index(nic,vlan_id);
	if(index<0)return EFI_NOT_FOUND;
	if(vlan_id&&nic->vlan_owned[index]){
		int r=netdev_vlan_remove(nic->vlan_name[index]);
		if(r&&r!=ENOENT)return efi_net_errno(r);
	}
	vlan_entry_remove(nic,(size_t)index);
	return EFI_SUCCESS;
}

efi_status efi_net_vlan(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args){
	if(args[0]!=nic->vlan_interface)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_VLAN_SET:return vlan_set(nic,args);
		case EFI_NET_VLAN_FIND:return vlan_find(domain,nic,args);
		case EFI_NET_VLAN_REMOVE:return vlan_remove(nic,(uint16_t)args[1]);
		default:return EFI_UNSUPPORTED;
	}
}

void efi_net_vlan_cleanup(efi_net_nic*nic){
	for(size_t i=0;i<nic->vlan_count;i++)
		if(nic->vlan_id[i]&&nic->vlan_owned[i])
			(void)netdev_vlan_remove(nic->vlan_name[i]);
	nic->vlan_count=0;
}

bool efi_net_vlan_owned(efi_net_nic*nic,uint16_t vlan_id){
	int index=vlan_index(nic,vlan_id);
	return index>=0&&nic->vlan_owned[index];
}
