/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-bluetooth-config-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/bluetooth_config.h>
#include <efi/protocols/bluetooth_le_config.h>
#include <kernel/bluetooth/hci_vhci.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

static int bluetooth_config_selftest(void){
	const efi_guid config_guid=gEfiBluetoothConfigProtocolGuid;
	const efi_guid le_guid=gEfiBluetoothLeConfigProtocolGuid;
	struct hci_dev*controller=hci_vhci_create(NULL,NULL);
	efi_domain*domain=NULL;
	uintn_t config=0,le=0,page=0;
	int result=EIO;
	if(!controller||hci_set_powered(controller,true)){
		log_error("FAIL: Bluetooth Config test cannot prepare controller");
		goto out;
	}
	domain=efi_domain_create(12,EFI_EXECUTION_EL0);
	if(!domain||efi_execution_tables_create(domain)||
		efi_protocol_first(domain,&config_guid,&config)!=EFI_SUCCESS||
		efi_protocol_first(domain,&le_guid,&le)!=EFI_SUCCESS||!config||!le||
		efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&page)!=EFI_SUCCESS){
		log_error("FAIL: Bluetooth Config protocols are unavailable");
		goto out;
	}
	uint64_t config_init[]={config};
	uint64_t le_init[]={le};
	if(efi_provider_invoke(domain,EFI_PROVIDER_BLUETOOTH_CONFIG,0,config_init)!=EFI_SUCCESS||
		efi_provider_invoke(domain,EFI_PROVIDER_BLUETOOTH_CONFIG,20,le_init)!=EFI_SUCCESS){
		log_error("FAIL: Bluetooth Config initialization failed");
		goto out;
	}
	uintn_t size=sizeof(efi_bluetooth_address);
	uint64_t config_address[]={config,efi_bluetooth_data_address,page,page+32};
	uint64_t le_address[]={le,efi_bluetooth_data_address,page,page+48};
	if(mm_copy_to_user(domain->mm,page,&size,sizeof(size))||
		 efi_provider_invoke(domain,EFI_PROVIDER_BLUETOOTH_CONFIG,4,config_address)!=EFI_SUCCESS||
		mm_copy_to_user(domain->mm,page,&size,sizeof(size))||
		efi_provider_invoke(domain,EFI_PROVIDER_BLUETOOTH_CONFIG,24,le_address)!=EFI_SUCCESS||
		mm_copy_from_user(domain->mm,&size,page,sizeof(size))||
		size!=sizeof(efi_bluetooth_address)){
		log_error("FAIL: Bluetooth Config local address query failed");
		goto out;
	}
	log_info("EFI Bluetooth Config self test done: 2 passed, 0 failed");
	result=0;
out:
	if(domain){
		if(page)(void)efi_domain_free_owned(domain,page,1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(controller&&hci_vhci_destroy(controller)&&!result)result=EIO;
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_bluetooth_config,"efi-bluetooth-config",
			 "EFI Bluetooth Config protocols",bluetooth_config_selftest,SELFTEST_EXPLICIT);
