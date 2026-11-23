/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-bluetooth-attribute-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/bluetooth_attribute.h>
#include <kernel/bluetooth/hci_vhci.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

static int bluetooth_attribute_selftest(void){
	const efi_guid guid=gEfiBluetoothAttributeProtocolGuid;
	const efi_guid binding_guid=gEfiBluetoothAttributeServiceBindingProtocolGuid;
	struct hci_dev*controller=hci_vhci_create(NULL,NULL);
	efi_domain*domain=NULL;
	uintn_t interface=0,binding=0;
	int result=EIO;
	if(!controller||hci_set_powered(controller,true)){
		log_error("FAIL: Bluetooth Attribute test cannot prepare controller");
		goto out;
	}
	domain=efi_domain_create(12,EFI_EXECUTION_EL0);
	if(!domain||efi_execution_tables_create(domain)||
		efi_protocol_first(domain,&guid,&interface)!=EFI_SUCCESS||
		efi_protocol_first(domain,&binding_guid,&binding)!=EFI_SUCCESS||
		!interface||!binding){
		log_error("FAIL: Bluetooth Attribute protocols are unavailable");
		goto out;
	}
	uint64_t args[]={interface,0,0,0,0};
	if(efi_provider_invoke(domain,EFI_PROVIDER_BLUETOOTH_ATTRIBUTE,0,args)!=EFI_UNSUPPORTED){
		log_error("FAIL: Bluetooth Attribute exposes an unbacked GATT request");
		goto out;
	}
	log_info("EFI Bluetooth Attribute self test done: 2 passed, 0 failed");
	result=0;
out:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(controller&&hci_vhci_destroy(controller)&&!result)result=EIO;
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_bluetooth_attribute,"efi-bluetooth-attribute",
				"EFI Bluetooth Attribute protocols",bluetooth_attribute_selftest,SELFTEST_EXPLICIT);
