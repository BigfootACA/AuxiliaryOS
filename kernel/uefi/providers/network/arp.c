/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<net/route.h>
#include<netinet/in.h>
#include<kernel/time/timer.h>

static efi_status arp_read(efi_domain*domain,void*data,uintn_t address,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_READ))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,data,address,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status arp_write(efi_domain*domain,uintn_t address,const void*data,size_t size){
	if(!address||!efi_provider_user_range(domain->mm,address,size,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(domain->mm,address,data,size))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static void arp_pending_clear(efi_domain*domain,efi_net_child*child,bool signal){
	if(child->arp_event){
		if(signal)(void)efi_event_signal_pin(domain,child->arp_event);
		efi_event_release(domain,child->arp_event);
	}
	child->arp_event=NULL;
	child->arp_event_handle=0;
	child->arp_pending_address=0;
	child->arp_hardware_address=0;
	child->arp_pending=false;
	child->arp_attempts=0;
	child->arp_retry_at=0;
}

static uint64_t arp_retry_deadline(efi_net_child*child){
	uint64_t delay=child->arp_config.retry_timeout;
	return timer_read_milliseconds()+(delay?(delay+9999)/10000:500);
}

static bool arp_entry_matches(
	const ipv4_arp_info*entry,efi_net_child*child,bool by_sw,
	bool have_key,uint32_t software,const uint8_t hardware[ETH_ALEN]
){
	if(entry->ifindex!=child->nic->ifindex)return false;
	if(!have_key)return true;
	return by_sw?entry->address==software:!memcmp(entry->hardware,hardware,ETH_ALEN);
}

static ipv4_arp_info*arp_snapshot(size_t*written){
	size_t total=0;
	*written=0;
	if(ipv4_arp_snapshot(NULL,0,written,&total)||!total)return NULL;
	ipv4_arp_info*entries=malloc(total*sizeof(*entries));
	if(!entries)return NULL;
	if(ipv4_arp_snapshot(entries,total,written,&total)){
		free(entries);
		*written=0;
		return NULL;
	}
	return entries;
}

static efi_status arp_configure(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!args[1]){
		arp_pending_clear(domain,child,true);
		child->configured=false;
		memzero(&child->arp_config,sizeof(child->arp_config));
		child->station_address=0;
		return EFI_SUCCESS;
	}
	efi_arp_config_data config;
	efi_status status=arp_read(domain,&config,args[1],sizeof(config));
	if(status!=EFI_SUCCESS)return status;
	if(config.sw_address_type!=ETH_P_IP||config.sw_address_length!=sizeof(uint32_t)||
		!config.station_address)return EFI_INVALID_PARAMETER;
	uint32_t station;
	if((status=arp_read(domain,&station,(uintn_t)config.station_address,sizeof(station)))!=EFI_SUCCESS)
		return status;
	if(child->configured&&child->station_address!=station)return EFI_ACCESS_DENIED;
	child->arp_config=config;
	child->station_address=station;
	child->configured=true;
	return EFI_SUCCESS;
}

static efi_status arp_add(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	if(args[1])return EFI_UNSUPPORTED;
	if(!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	uint32_t software;
	uint8_t hardware[ETH_ALEN];
	efi_status status=arp_read(domain,&software,args[2],sizeof(software));
	if(status!=EFI_SUCCESS)return status;
	if((status=arp_read(domain,hardware,args[3],sizeof(hardware)))!=EFI_SUCCESS)return status;
	uint16_t old_flags=0;
	uint8_t old_hardware[ETH_ALEN];
	if(ipv4_arp_lookup(child->nic->dev,software,old_hardware,&old_flags)==0&&!args[5])
		return EFI_ACCESS_DENIED;
	uint16_t flags=args[4]?ATF_COM:ATF_COM|ATF_PERM;
	int r=ipv4_arp_set(child->nic->dev,software,hardware,flags);
	return r?efi_net_errno(r):EFI_SUCCESS;
}

static efi_status arp_find(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	bool by_sw=args[1]!=0,have_key=args[2]!=0;
	uint32_t software=0;
	uint8_t hardware[ETH_ALEN];
	if(have_key){
		efi_status status=by_sw?
			arp_read(domain,&software,args[2],sizeof(software)):
			arp_read(domain,hardware,args[2],sizeof(hardware));
		if(status!=EFI_SUCCESS)return status;
	}
	size_t written=0,count=0;
	ipv4_arp_info*entries=arp_snapshot(&written);
	if(!entries)return EFI_NOT_FOUND;
	for(size_t i=0;i<written;i++)
		if(arp_entry_matches(&entries[i],child,by_sw,have_key,software,hardware))count++;
	if(!count){
		free(entries);
		return EFI_NOT_FOUND;
	}
	const uint32_t entry_length=(sizeof(efi_arp_find_data)+4+ETH_ALEN+3)&~3U;
	efi_status status=EFI_SUCCESS;
	if(args[3]&&mm_copy_to_user(domain->mm,args[3],&entry_length,sizeof(entry_length))){
		status=EFI_INVALID_PARAMETER;
		goto out;
	}
	uint32_t count32=(uint32_t)count;
	if(args[4]&&mm_copy_to_user(domain->mm,args[4],&count32,sizeof(count32))){
		status=EFI_INVALID_PARAMETER;
		goto out;
	}
	if(!args[5])goto out;
	uintn_t pool=0;
	status=efi_domain_allocate_pool(domain,efi_bs_data,count*entry_length,&pool);
	if(status!=EFI_SUCCESS)goto out;
	uint8_t*data=(void*)mm_phys_to_virt(pool);
	memset(data,0,count*entry_length);
	size_t index=0;
	for(size_t i=0;i<written&&index<count;i++){
		if(!arp_entry_matches(&entries[i],child,by_sw,have_key,software,hardware))continue;
		uint8_t*entry=data+index*entry_length;
		efi_arp_find_data*header=(void*)entry;
		header->size=entry_length;
		header->static_flag=has_bit(entries[i].flags,ATF_PERM);
		header->hw_address_type=entries[i].hardware_type;
		header->sw_address_type=child->arp_config.sw_address_type;
		header->hw_address_length=ETH_ALEN;
		header->sw_address_length=sizeof(uint32_t);
		memcpy(entry+sizeof(*header),&entries[i].address,sizeof(entries[i].address));
		memcpy(entry+sizeof(*header)+sizeof(uint32_t),entries[i].hardware,ETH_ALEN);
		index++;
	}
	if((status=arp_write(domain,args[5],&pool,sizeof(pool)))!=EFI_SUCCESS)
		(void)efi_domain_free_pool(domain,pool);
out:
	free(entries);
	return status;
}

static efi_status arp_delete(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	bool by_sw=args[1]!=0,have_key=args[2]!=0;
	uint32_t software=0;
	uint8_t hardware[ETH_ALEN];
	if(have_key){
		efi_status status=by_sw?
			arp_read(domain,&software,args[2],sizeof(software)):
			arp_read(domain,hardware,args[2],sizeof(hardware));
		if(status!=EFI_SUCCESS)return status;
	}
	size_t written=0,count=0;
	ipv4_arp_info*entries=arp_snapshot(&written);
	if(!entries)return EFI_NOT_FOUND;
	for(size_t i=0;i<written;i++){
		if(!arp_entry_matches(&entries[i],child,by_sw,have_key,software,hardware))continue;
		if(!ipv4_arp_delete(child->nic->dev,entries[i].address))count++;
	}
	free(entries);
	return count?EFI_SUCCESS:EFI_NOT_FOUND;
}

static efi_status arp_flush(efi_net_child*child){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	size_t written=0,count=0;
	ipv4_arp_info*entries=arp_snapshot(&written);
	if(!entries)return EFI_NOT_FOUND;
	for(size_t i=0;i<written;i++){
		if(entries[i].ifindex!=child->nic->ifindex||has_bit(entries[i].flags,ATF_PERM))continue;
		if(!ipv4_arp_delete(child->nic->dev,entries[i].address))count++;
	}
	free(entries);
	return count?EFI_SUCCESS:EFI_NOT_FOUND;
}

static efi_status arp_request(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!efi_net_capable(child->nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!child->configured)return EFI_NOT_STARTED;
	if(!args[1]||!args[3])return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(domain->mm,args[3],ETH_ALEN,VM_WRITE))return EFI_INVALID_PARAMETER;
	uint32_t target;
	efi_status status=arp_read(domain,&target,args[1],sizeof(target));
	if(status!=EFI_SUCCESS)return status;
	uint8_t hardware[ETH_ALEN];
	if(ipv4_arp_lookup(child->nic->dev,target,hardware,NULL)==0){
		return arp_write(domain,args[3],hardware,sizeof(hardware));
	}
	if(child->arp_pending)
		return child->arp_pending_address==target?EFI_NOT_READY:EFI_ACCESS_DENIED;
	if(!args[2]){
		int r=ipv4_arp_resolve(child->nic->dev,child->station_address,target,hardware,true);
		if(r==EAGAIN){
			r=ipv4_arp_request(child->nic->dev,child->station_address,target);
			return r?efi_net_errno(r):EFI_NOT_READY;
		}
		if(r)return efi_net_errno(r);
		return arp_write(domain,args[3],hardware,sizeof(hardware));
	}
	efi_domain_event*event=NULL;
	status=efi_event_pin(domain,args[2],&event);
	if(status!=EFI_SUCCESS)return status;
	int r=ipv4_arp_resolve(child->nic->dev,child->station_address,target,hardware,true);
	if(!r){
		status=arp_write(domain,args[3],hardware,sizeof(hardware));
		if(status==EFI_SUCCESS)status=efi_event_signal_pin(domain,event);
		efi_event_release(domain,event);
		return status;
	}
	if(r!=EAGAIN){
		efi_event_release(domain,event);
		return efi_net_errno(r);
	}
	r=ipv4_arp_request(child->nic->dev,child->station_address,target);
	if(r){
		efi_event_release(domain,event);
		return efi_net_errno(r);
	}
	child->arp_pending=true;
	child->arp_pending_address=target;
	child->arp_hardware_address=args[3];
	child->arp_event=event;
	child->arp_event_handle=args[2];
	child->arp_attempts=1;
	child->arp_retry_at=arp_retry_deadline(child);
	efi_net_wake(child->nic->state);
	return EFI_NOT_READY;
}

static efi_status arp_cancel(efi_domain*domain,efi_net_child*child,const uint64_t*args){
	if(!child->configured)return EFI_NOT_STARTED;
	bool all=!args[1]&&!args[2];
	if(!all&&(!args[1]||!args[2]))return EFI_INVALID_PARAMETER;
	if(!child->arp_pending||!child->arp_event)return EFI_NOT_FOUND;
	if(args[1]){
		uint32_t address=0;
		if(arp_read(domain,&address,args[1],sizeof(address))!=EFI_SUCCESS)
			return EFI_INVALID_PARAMETER;
		if(child->arp_pending_address!=address)return EFI_NOT_FOUND;
	}
	if(args[2]&&child->arp_event_handle!=args[2])return EFI_NOT_FOUND;
	arp_pending_clear(domain,child,true);
	return EFI_SUCCESS;
}

void efi_net_arp_pump(efi_net_child*child){
	if(!child->arp_pending)return;
	efi_domain*domain=child->nic->state->domain;
	spinlock_lock(&domain->event_lock);
	bool valid=efi_event_live(domain)&&child->arp_event&&!child->arp_event->closed;
	spinlock_unlock(&domain->event_lock);
	if(!valid||!efi_provider_user_range(domain->mm,child->arp_hardware_address,ETH_ALEN,VM_WRITE)){
		arp_pending_clear(domain,child,false);
		return;
	}
	uint8_t hardware[ETH_ALEN];
	int error=ipv4_arp_lookup(child->nic->dev,child->arp_pending_address,hardware,NULL);
	if(error){
		uint64_t now=timer_read_milliseconds();
		if(error==ENXIO&&now<child->arp_retry_at)return;
		uint32_t retries=child->arp_config.retry_count?:3;
		if(error==ENXIO&&child->arp_attempts<retries){
			error=ipv4_arp_request(child->nic->dev,child->station_address,child->arp_pending_address);
			if(!error){
				child->arp_attempts++;
				child->arp_retry_at=arp_retry_deadline(child);
				return;
			}
		}
		/* EFI ARP reports asynchronous resolution failure with a zero MAC. */
		memzero(hardware,sizeof(hardware));
	}
	efi_status status=arp_write(domain,child->arp_hardware_address,hardware,sizeof(hardware));
	arp_pending_clear(domain,child,status==EFI_SUCCESS);
}

efi_status efi_net_arp(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args){
	if(child->kind!=EFI_NET_CHILD_ARP||args[0]!=child->backing)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_NET_ARP_CONFIGURE:return arp_configure(domain,child,args);
		case EFI_NET_ARP_ADD:return arp_add(domain,child,args);
		case EFI_NET_ARP_FIND:return arp_find(domain,child,args);
		case EFI_NET_ARP_DELETE:return arp_delete(domain,child,args);
		case EFI_NET_ARP_FLUSH:return arp_flush(child);
		case EFI_NET_ARP_REQUEST:return arp_request(domain,child,args);
		case EFI_NET_ARP_CANCEL:return arp_cancel(domain,child,args);
		default:return EFI_UNSUPPORTED;
	}
}
