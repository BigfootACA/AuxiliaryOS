/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-wifi-test"
#include"../../uefi/execution/execution-private.h"
#include"../network/wireless-peer.h"
#include<kernel/tests/selftest.h>
#include<efi/protocols/wifi2.h>
#include<efi/protocols/supplicant.h>
#include<efi/protocols/adapter_information.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static int wifi_selftest(void){
	static const uint8_t station[]={2,0,0,0,0,2};
	struct ieee80211_hw*hw=NULL;
	struct wireless_peer*peer=NULL;
	efi_domain*domain=NULL;
	passed=failed=0;
	if(!check((peer=wireless_peer_create())!=NULL,"create an hwsim access point fixture"))goto out;
	if(!check((hw=mac80211_hwsim_create(station))!=NULL,"create an hwsim wireless station"))goto out;
	if(!check((domain=efi_domain_create(10,EFI_EXECUTION_EL0))!=NULL,"create an EFI Runtime for wireless protocols"))goto out;
	if(!check(!efi_execution_tables_create(domain),"publish the EFI wireless protocols"))goto out;
	uintn_t wifi=0;
	check(
		!efi_protocol_first(domain,&gEfiWiFi2ProtocolGuid,&wifi)&&wifi,
		"the hwsim station exposes EFI WiFi2 on a controller handle"
	);
	check(
		!efi_protocol_first(domain,&gEfiSupplicantProtocolGuid,&wifi)&&wifi,
		"the same controller exposes the credential-only EFI Supplicant"
	);
	check(
		!efi_protocol_first(domain,&gEfiAdapterInformationProtocolGuid,&wifi)&&wifi,
		"the station exposes AdapterInformation for wireless link state"
	);
out:
	if(domain){
		check(!efi_domain_destroy(domain),"destroy the WiFi Runtime with every station released");
		efi_domain_unref(domain);
	}
	if(hw)mac80211_hwsim_destroy(hw);
	if(peer)wireless_peer_destroy(peer);
	log_info("EFI WiFi self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_wifi,"efi-wifi","standard WiFi2, Supplicant and wireless AdapterInformation",wifi_selftest,0);
