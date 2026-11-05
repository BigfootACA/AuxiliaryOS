/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"network-private.h"
#include<netinet/in.h>

static efi_net_nic_pool*pool(efi_net_nic*nic){
	return (void*)mm_phys_to_virt(nic->backing);
}

static void sync_mode(efi_net_nic*nic){
	efi_net_nic_pool*backing=pool(nic);
	backing->mode.state=nic->initialized?efi_simple_network_initialized:
		nic->started?efi_simple_network_started:efi_simple_network_stopped;
	backing->mode.receive_filter_setting=nic->receive_filter;
	backing->mode.mcast_filter_count=nic->mode.mcast_filter_count;
	backing->mode.max_packet_size=nic->mode.max_packet_size;
	memcpy(backing->mode.cur_addr.Addr,nic->mac,ETH_ALEN);
	memcpy(backing->mode.perm_addr.Addr,nic->permanent_mac,ETH_ALEN);
	memcpy(backing->mode.mcast_filter,nic->mode.mcast_filter,sizeof(nic->mode.mcast_filter));
}

static efi_status snp_start(efi_net_nic*nic){
	if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(nic->started)return EFI_ALREADY_STARTED;
	int r=netdev_set_up(nic->dev,true);
	if(r)return efi_net_errno(r);
	nic->started=true;
	sync_mode(nic);
	return EFI_SUCCESS;
}

static efi_status snp_stop(efi_domain*domain,efi_net_nic*nic){
	if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	efi_net_children_abort(domain,nic,nic->state->owner);
	(void)netdev_set_up(nic->dev,false);
	nic->started=false;
	nic->initialized=false;
	sync_mode(nic);
	return EFI_SUCCESS;
}

static efi_status snp_initialize(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	if(nic->initialized)return EFI_ALREADY_STARTED;
	if(args[1]>EFI_NET_IO_MAX||args[2]>EFI_NET_IO_MAX)return EFI_INVALID_PARAMETER;
	uintn_t flags=spinlock_lock_irqsave(&nic->rx_lock);
	nic->rx_head=nic->rx_tail=0;
	__atomic_store_n(&nic->rx_count,0,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&nic->rx_lock,flags);
	nic->initialized=true;
	sync_mode(nic);
	return EFI_SUCCESS;
}

static efi_status snp_reset(efi_net_nic*nic,const uint64_t*args){
	if(!nic->started)return EFI_NOT_STARTED;
	if(args[1]>1)return EFI_INVALID_PARAMETER;
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(args[1]){
		if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
		int r=netdev_set_address(nic->dev,nic->permanent_mac,ETH_ALEN);
		if(r)return efi_net_errno(r);
		memcpy(nic->mac,nic->permanent_mac,ETH_ALEN);
	}
	uintn_t flags=spinlock_lock_irqsave(&nic->rx_lock);
	nic->rx_head=nic->rx_tail=0;
	__atomic_store_n(&nic->rx_count,0,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&nic->rx_lock,flags);
	sync_mode(nic);
	return EFI_SUCCESS;
}

static efi_status snp_receive_filters(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	uint32_t enable=(uint32_t)args[1],disable=(uint32_t)args[2];
	uint32_t mask=pool(nic)->mode.receive_filter_mask;
	if((enable|disable)&~mask)return EFI_INVALID_PARAMETER;
	if(args[3]>1||args[4]>MAX_MCAST_FILTER_CNT)return EFI_INVALID_PARAMETER;
	uint32_t filter=__atomic_load_n(&nic->receive_filter,__ATOMIC_ACQUIRE);
	efi_mac_address filters[MAX_MCAST_FILTER_CNT]={0};
	filter|=enable;
	filter&=~disable;
	if(args[4]){
		size_t bytes=args[4]*sizeof(efi_mac_address);
		if(args[5]>UINTN_MAX||!efi_provider_user_range(
			nic->state->domain->mm,(uintn_t)args[5],bytes,VM_READ))
			return EFI_INVALID_PARAMETER;
		if(mm_copy_from_user(nic->state->domain->mm,filters,(uintn_t)args[5],bytes))
			return EFI_INVALID_PARAMETER;
	}
	uintn_t flags=spinlock_lock_irqsave(&nic->state->nic_lock);
	nic->mode.mcast_filter_count=(uint32_t)args[4];
	memcpy(nic->mode.mcast_filter,filters,sizeof(filters));
	__atomic_store_n(&nic->receive_filter,filter,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&nic->state->nic_lock,flags);
	sync_mode(nic);
	return EFI_SUCCESS;
}

static efi_status snp_station_address(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_ADMIN))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	if(args[1]>1)return EFI_INVALID_PARAMETER;
	const uint8_t*address=nic->permanent_mac;
	uint8_t requested[ETH_ALEN];
	if(!args[1]){
		if(!args[2]||!efi_provider_user_range(
			nic->state->domain->mm,(uintn_t)args[2],ETH_ALEN,VM_READ))return EFI_INVALID_PARAMETER;
		if(mm_copy_from_user(nic->state->domain->mm,requested,(uintn_t)args[2],ETH_ALEN))
			return EFI_INVALID_PARAMETER;
		if(!efi_net_mac_unicast(requested))return EFI_INVALID_PARAMETER;
		address=requested;
	}
	int r=netdev_set_address(nic->dev,address,ETH_ALEN);
	if(r)return efi_net_errno(r);
	memcpy(nic->mac,address,ETH_ALEN);
	sync_mode(nic);
	return EFI_SUCCESS;
}

static efi_status snp_statistics(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	if(args[1]>1)return EFI_INVALID_PARAMETER;
	if(!args[2]||!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[2],sizeof(uintn_t),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	uintn_t size=0;
	if(mm_copy_from_user(nic->state->domain->mm,&size,(uintn_t)args[2],sizeof(size)))return EFI_INVALID_PARAMETER;
	if(!args[3]||size<sizeof(efi_network_statistics)){
		size=sizeof(efi_network_statistics);
		if(mm_copy_to_user(nic->state->domain->mm,(uintn_t)args[2],&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[3],sizeof(efi_network_statistics),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	net_device_info info;
	if(netdev_get_info(nic->dev,&info))return EFI_DEVICE_ERROR;
	efi_network_statistics stats={
		.rx_total_frames=info.stats.rx_packets,
		.rx_good_frames=info.stats.rx_packets,
		.rx_dropped_frames=info.stats.rx_dropped,
		.rx_total_bytes=info.stats.rx_bytes,
		.tx_total_frames=info.stats.tx_packets,
		.tx_good_frames=info.stats.tx_packets,
		.tx_dropped_frames=info.stats.tx_dropped,
		.tx_error_frames=info.stats.tx_errors,
		.tx_total_bytes=info.stats.tx_bytes,
	};
	if(mm_copy_to_user(nic->state->domain->mm,(uintn_t)args[3],&stats,sizeof(stats)))
		return EFI_INVALID_PARAMETER;
	size=sizeof(stats);
	(void)mm_copy_to_user(nic->state->domain->mm,(uintn_t)args[2],&size,sizeof(size));
	return EFI_SUCCESS;
}

static efi_status snp_mcast_ip_to_mac(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	if(args[1]>1)return EFI_INVALID_PARAMETER;
	if(args[1])return EFI_UNSUPPORTED;
	if(!args[2]||!args[3]||!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[2],4,VM_READ))
		return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[3],ETH_ALEN,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	uint8_t ip[4],mac[ETH_ALEN];
	if(mm_copy_from_user(nic->state->domain->mm,ip,(uintn_t)args[2],sizeof(ip)))return EFI_INVALID_PARAMETER;
	if(ip[0]<224||ip[0]>239)return EFI_INVALID_PARAMETER;
	mac[0]=0x01;mac[1]=0x00;mac[2]=0x5e;
	mac[3]=ip[1]&0x7f;mac[4]=ip[2];mac[5]=ip[3];
	if(mm_copy_to_user(nic->state->domain->mm,(uintn_t)args[3],mac,sizeof(mac)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status snp_transmit(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	if(!nic->initialized)return EFI_NOT_STARTED;
	uintn_t header_size=args[1],buffer_size=args[2];
	if(header_size&&header_size!=EFI_NET_ETH_HEADER)return EFI_INVALID_PARAMETER;
	if(buffer_size<EFI_NET_ETH_HEADER||buffer_size>EFI_NET_FRAME_MAX||
		buffer_size>nic->mode.max_packet_size)
		return EFI_INVALID_PARAMETER;
	if(!args[3]||!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[3],buffer_size,VM_READ))
		return EFI_INVALID_PARAMETER;
	uint8_t frame[EFI_NET_FRAME_MAX];
	if(mm_copy_from_user(nic->state->domain->mm,frame,(uintn_t)args[3],buffer_size))
		return EFI_INVALID_PARAMETER;
	if(header_size){
		if(!args[5]||!args[6]||
			!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[5],ETH_ALEN,VM_READ)||
			!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[6],2,VM_READ))
			return EFI_INVALID_PARAMETER;
		uint8_t destination[ETH_ALEN],source[ETH_ALEN];
		uint16_t protocol;
		if(mm_copy_from_user(nic->state->domain->mm,destination,(uintn_t)args[5],ETH_ALEN)||
			mm_copy_from_user(nic->state->domain->mm,&protocol,(uintn_t)args[6],sizeof(protocol)))
			return EFI_INVALID_PARAMETER;
		if(args[4]){
			if(!efi_provider_user_range(nic->state->domain->mm,(uintn_t)args[4],ETH_ALEN,VM_READ)||
				mm_copy_from_user(nic->state->domain->mm,source,(uintn_t)args[4],ETH_ALEN))
				return EFI_INVALID_PARAMETER;
		}else memcpy(source,nic->mac,ETH_ALEN);
		protocol=htons(protocol);
		memcpy(frame,destination,ETH_ALEN);
		memcpy(frame+ETH_ALEN,source,ETH_ALEN);
		memcpy(frame+2*ETH_ALEN,&protocol,sizeof(protocol));
	}
	int r=netdev_xmit(nic->dev,frame,buffer_size);
	if(!r){
		nic->recycled_buffer=(uintn_t)args[3];
		nic->recycled_valid=true;
	}
	return r?efi_net_errno(r):EFI_SUCCESS;
}

static efi_status snp_receive(efi_net_nic*nic,const uint64_t*args){
	if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
	if(!nic->started)return EFI_NOT_STARTED;
	if(!nic->initialized)return EFI_NOT_STARTED;
	if(!args[2]||!args[3])return EFI_INVALID_PARAMETER;
	efi_domain*domain=nic->state->domain;
	if(!efi_provider_user_range(domain->mm,(uintn_t)args[2],sizeof(uintn_t),VM_READ|VM_WRITE))
		return EFI_INVALID_PARAMETER;
	uintn_t capacity=0;
	if(mm_copy_from_user(domain->mm,&capacity,(uintn_t)args[2],sizeof(capacity)))
		return EFI_INVALID_PARAMETER;
	efi_net_rx_slot slot;
	bool available=false;
	uintn_t flags=spinlock_lock_irqsave(&nic->rx_lock);
	if(nic->rx_count){
		efi_net_rx_slot*queued=&nic->rx_slots[nic->rx_tail];
		slot=*queued;
		available=true;
	}
	spinlock_unlock_irqrestore(&nic->rx_lock,flags);
	if(!available)return EFI_NOT_READY;
	if(capacity<slot.length){
		if(mm_copy_to_user(domain->mm,(uintn_t)args[2],&slot.length,sizeof(slot.length)))
			return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(!efi_provider_user_range(domain->mm,(uintn_t)args[3],slot.length,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(args[1]&&!efi_provider_user_range(domain->mm,(uintn_t)args[1],sizeof(uintn_t),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(args[4]&&!efi_provider_user_range(domain->mm,(uintn_t)args[4],ETH_ALEN,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(args[5]&&!efi_provider_user_range(domain->mm,(uintn_t)args[5],ETH_ALEN,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	if(args[6]&&!efi_provider_user_range(domain->mm,(uintn_t)args[6],2,VM_WRITE))
		return EFI_INVALID_PARAMETER;
	uintn_t header=EFI_NET_ETH_HEADER,total=slot.length;
	if(mm_copy_to_user(domain->mm,(uintn_t)args[3],slot.data,slot.length)||
		(args[1]&&mm_copy_to_user(domain->mm,(uintn_t)args[1],&header,sizeof(header)))||
		mm_copy_to_user(domain->mm,(uintn_t)args[2],&total,sizeof(total)))
		return EFI_INVALID_PARAMETER;
	if(args[4])(void)mm_copy_to_user(domain->mm,(uintn_t)args[4],slot.data+ETH_ALEN,ETH_ALEN);
	if(args[5])(void)mm_copy_to_user(domain->mm,(uintn_t)args[5],slot.data,ETH_ALEN);
	if(args[6]){
		uint16_t protocol;
		memcpy(&protocol,slot.data+2*ETH_ALEN,sizeof(protocol));
		protocol=ntohs(protocol);
		(void)mm_copy_to_user(domain->mm,(uintn_t)args[6],&protocol,sizeof(protocol));
	}
	flags=spinlock_lock_irqsave(&nic->rx_lock);
	nic->rx_tail=(nic->rx_tail+1)%EFI_NET_RX_SLOTS;
	__atomic_sub_fetch(&nic->rx_count,1,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&nic->rx_lock,flags);
	return EFI_SUCCESS;
}

efi_status efi_net_snp(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args){
	if(args[0]!=nic->snp_interface)return EFI_INVALID_PARAMETER;
	if(method>EFI_NET_SNP_RECEIVE)return EFI_UNSUPPORTED;
	switch(method){
		case EFI_NET_SNP_START:return snp_start(nic);
		case EFI_NET_SNP_STOP:return snp_stop(domain,nic);
		case EFI_NET_SNP_INITIALIZE:return snp_initialize(nic,args);
		case EFI_NET_SNP_RESET:return snp_reset(nic,args);
		case EFI_NET_SNP_SHUTDOWN:
			if(!nic->started)return EFI_NOT_STARTED;
			if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
			nic->initialized=false;
			sync_mode(nic);
			return EFI_SUCCESS;
		case EFI_NET_SNP_RECEIVE_FILTERS:return snp_receive_filters(nic,args);
		case EFI_NET_SNP_STATION_ADDRESS:return snp_station_address(nic,args);
		case EFI_NET_SNP_STATISTICS:return snp_statistics(nic,args);
		case EFI_NET_SNP_MCAST_IP_TO_MAC:return snp_mcast_ip_to_mac(nic,args);
		case EFI_NET_SNP_NVDATA:
			if(!nic->started)return EFI_NOT_STARTED;
			return args[3]?EFI_UNSUPPORTED:EFI_SUCCESS;
		case EFI_NET_SNP_GET_STATUS:
			if(!nic->started)return EFI_NOT_STARTED;
			if(!efi_net_capable(nic->state,NS_CAP_NET_RAW))return EFI_ACCESS_DENIED;
			if(args[1]){
				uint32_t status=nic->recycled_valid?EFI_SIMPLE_NETWORK_TRANSMIT_INTERRUPT:0;
				if(!efi_provider_user_range(domain->mm,(uintn_t)args[1],sizeof(status),VM_WRITE))
					return EFI_INVALID_PARAMETER;
				(void)mm_copy_to_user(domain->mm,(uintn_t)args[1],&status,sizeof(status));
			}
			if(args[2]){
				uintn_t buffer=nic->recycled_valid?nic->recycled_buffer:0;
				if(!efi_provider_user_range(domain->mm,(uintn_t)args[2],sizeof(buffer),VM_WRITE))
					return EFI_INVALID_PARAMETER;
				(void)mm_copy_to_user(domain->mm,(uintn_t)args[2],&buffer,sizeof(buffer));
			}
			nic->recycled_valid=false;
			nic->recycled_buffer=0;
			return EFI_SUCCESS;
		case EFI_NET_SNP_TRANSMIT:return snp_transmit(nic,args);
		case EFI_NET_SNP_RECEIVE:return snp_receive(nic,args);
	}
	return EFI_UNSUPPORTED;
}
