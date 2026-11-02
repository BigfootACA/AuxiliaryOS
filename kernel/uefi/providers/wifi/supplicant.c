/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wifi-private.h"

static efi_status copy_to_user(efi_domain*domain,uintn_t address,const void*data,size_t size){
	if(address>UINTN_MAX)return EFI_INVALID_PARAMETER;
	return mm_copy_to_user(domain->mm,address,data,size)?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status get_suites(
	efi_domain*domain,uint64_t data_address,uint64_t size_address,const efi_80211_suite_selector*suites,size_t count
){
	uintn_t size=0;
	if(!size_address||mm_copy_from_user(domain->mm,&size,(uintn_t)size_address,sizeof(size)))
		return EFI_INVALID_PARAMETER;
	size_t needed=count*sizeof(*suites);
	if(!data_address||size<needed){
		size=needed;
		if(copy_to_user(domain,(uintn_t)size_address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
		return EFI_BUFFER_TOO_SMALL;
	}
	if(copy_to_user(domain,(uintn_t)data_address,suites,needed))return EFI_INVALID_PARAMETER;
	size=needed;
	if(copy_to_user(domain,(uintn_t)size_address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status supplicant_set(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_supplicant_data_type type,
	uint64_t data,uint64_t size
){
	if(type>efi_supplicant_80211_pmk)return EFI_INVALID_PARAMETER;
	size_t expected=0;
	switch(type){
	case efi_supplicant_80211_akm_suite:
	case efi_supplicant_80211_group_data_cipher_suite:
	case efi_supplicant_80211_pairwise_cipher_suite:
		expected=sizeof(efi_80211_suite_selector);
		break;
	case efi_supplicant_80211_station_mac:
	case efi_supplicant_80211_target_ssid_mac:
		expected=sizeof(efi_80211_mac_address);
		break;
	case efi_supplicant_80211_target_ssid_name:
		if(!size||size>32)return EFI_INVALID_PARAMETER;
		break;
	case efi_supplicant_80211_psk_password:
		if(!size||size>EFI_WIFI_PASSPHRASE_LIMIT)return EFI_INVALID_PARAMETER;
		break;
	default:
		break;
	}
	if((expected&&size!=expected)||!size||size>EFI_WIFI_PASSPHRASE_LIMIT)return EFI_INVALID_PARAMETER;
	if(data>UINTN_MAX||!efi_provider_user_range(domain->mm,(uintn_t)data,size,VM_READ))return EFI_INVALID_PARAMETER;
	uint8_t passphrase[EFI_WIFI_PASSPHRASE_LIMIT];
	memzero(passphrase,sizeof(passphrase));
	if(type==efi_supplicant_80211_psk_password&&
		mm_copy_from_user(domain->mm,passphrase,(uintn_t)data,size)){
		crypto_memzero(passphrase,sizeof(passphrase));
		return EFI_INVALID_PARAMETER;
	}
	mutex_lock_uninterruptible(&state->lock);
	efi_status status=EFI_SUCCESS;
	switch(type){
	case efi_supplicant_80211_target_ssid_name:
		if(size>32)status=EFI_INVALID_PARAMETER;
		else{
			memzero(station->credential.ssid,sizeof(station->credential.ssid));
			if(mm_copy_from_user(domain->mm,station->credential.ssid,(uintn_t)data,size))status=EFI_INVALID_PARAMETER;
			else station->credential.ssid_len=size;
		}
		break;
	case efi_supplicant_80211_psk_password:
		crypto_memzero(station->credential.passphrase,sizeof(station->credential.passphrase));
		memcpy(station->credential.passphrase,passphrase,size);
		station->credential.passphrase_len=size;
		break;
	case efi_supplicant_80211_target_ssid_mac:
		if(size!=sizeof(station->credential.bssid)||
			mm_copy_from_user(domain->mm,station->credential.bssid,(uintn_t)data,size))
			status=EFI_INVALID_PARAMETER;
		break;
	case efi_supplicant_80211_station_mac:
	case efi_supplicant_80211_akm_suite:
	case efi_supplicant_80211_group_data_cipher_suite:
	case efi_supplicant_80211_pairwise_cipher_suite:
		status=EFI_UNSUPPORTED;
		break;
	default:
		status=EFI_UNSUPPORTED;
		break;
	}
	mutex_unlock(&state->lock);
	crypto_memzero(passphrase,sizeof(passphrase));
	return status;
}

static efi_status supplicant_get(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_supplicant_data_type type,
	uint64_t buffer,uint64_t size_address
){
	static const efi_80211_suite_selector akm[]={
		{{0x00,0x0f,0xac},2},{{0x00,0x0f,0xac},6},
		{{0x00,0x0f,0xac},8},{{0x00,0x0f,0xac},9},
	};
	static const efi_80211_suite_selector cipher[]={{{0x00,0x0f,0xac},4}};
	if(type==efi_supplicant_80211_supported_akm_suites)
		return get_suites(domain,buffer,size_address,akm,ARRAY_SIZE(akm));
	if(type==efi_supplicant_80211_supported_software_cipher_suites||
		type==efi_supplicant_80211_supported_hardware_cipher_suites)
		return get_suites(domain,buffer,size_address,cipher,ARRAY_SIZE(cipher));
	if(type==efi_supplicant_state)return EFI_UNSUPPORTED;
	if(type!=efi_supplicant_80211_link_state)return EFI_UNSUPPORTED;
	efi_80211_link_state link;
	efi_status status=efi_wifi_link_state(domain,station,&link);
	if(status!=EFI_SUCCESS)return status;
	uintn_t size=0;
	if(!size_address||mm_copy_from_user(domain->mm,&size,(uintn_t)size_address,sizeof(size))||
		size<sizeof(uint8_t))
		return EFI_INVALID_PARAMETER;
	uint8_t value=(uint8_t)link;
	if(!buffer||copy_to_user(domain,(uintn_t)buffer,&value,sizeof(value)))return EFI_INVALID_PARAMETER;
	size=sizeof(value);
	if(copy_to_user(domain,(uintn_t)size_address,&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	(void)state;
	return EFI_SUCCESS;
}

efi_status efi_wifi_supplicant_call(
	efi_domain*domain,efi_wifi_state*state,efi_wifi_station*station,efi_wifi_method method,const uint64_t*args
){
	switch(method){
	case EFI_WIFI_SUPPLICANT_BUILD:
	case EFI_WIFI_SUPPLICANT_PROCESS:
		return EFI_UNSUPPORTED;
	case EFI_WIFI_SUPPLICANT_SET:
		if(args[1]>=efi_supplicant_data_type_maximum)return EFI_INVALID_PARAMETER;
		return supplicant_set(
			domain,state,station,(efi_supplicant_data_type)args[1],args[2],args[3]
		);
	case EFI_WIFI_SUPPLICANT_GET:
		if(args[1]>=efi_supplicant_data_type_maximum)return EFI_INVALID_PARAMETER;
		return supplicant_get(
			domain,state,station,(efi_supplicant_data_type)args[1],args[2],args[3]
		);
	default:
		return EFI_UNSUPPORTED;
	}
}
