/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_BINDING_CONCURRENT_H
#define EFI_FIXTURE_BINDING_CONCURRENT_H

#include"binding-contract.h"

#define EFI_BINDING_CONCURRENT_PROTOCOL_GUID {0x234A7416,0x4BB7,0x48F1,{0x97,0x22,0xA9,0x08,0x5F,0x2D,0x01,0x43}}

typedef enum binding_concurrent_mode{
	BINDING_CONCURRENT_HOLDER,
	BINDING_CONCURRENT_PEER,
}binding_concurrent_mode;

typedef struct binding_concurrent_contract{
	uint64_t signature;
	binding_fixture_state shared;
	binding_driver_config driver;
	binding_endpoint root;
	efi_handle controller;
	efi_handle marker;
	efi_event gate;
	efi_event finish;
	volatile unsigned support_calls;
	volatile bool supported_entered;
	volatile efi_status holder_status;
	volatile efi_status peer_status;
	volatile bool peer_finished;
}binding_concurrent_contract;

#endif
