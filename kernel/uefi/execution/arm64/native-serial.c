/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The console port of a native Runtime.
 *
 * The SPCR always names the real port, and nothing intercepts firmware's
 * accesses to it: as under UEFI, the firmware context maps the registers
 * identity as Device memory, and a loader such as Windows EMS drives the
 * hardware itself. As under UEFI, the two never drive the engine at once:
 * the host holds its output while firmware runs and sends it whenever
 * firmware has exited to the host, waiting for firmware's command rather
 * than cancelling it, and leaves receive to firmware. After
 * ExitBootServices the next owner keeps the port; a Runtime that ends
 * earlier returns it, and the host reprograms it.
 */

#define TAG "efi-native"
#include"el1-private.h"
#include<kernel/tty/tty-stream.h>

struct efi_native_serial{
	tty_endpoint*endpoint;
};

efi_native_serial*efi_native_serial_create(efi_domain*domain){
	uint64_t address=0;
	tty_mmio_window port={0};
	int error=efi_configuration_console(domain,&address);
	if(error)EPRET(error);
	efi_native_serial*serial=zalloc(sizeof(*serial));
	if(!serial)EPRET(ENOMEM);
	if(!(serial->endpoint=tty_endpoint_get_by_mmio(address,&port))){
		free(serial);
		EPRET(ENOENT);
	}
	if((error=efi_arm64_cpu_map_device_locked(domain,port.physical,port.length))){
		tty_endpoint_put(serial->endpoint);
		free(serial);
		EPRET(error);
	}
	if((error=tty_endpoint_lend(serial->endpoint,true))){
		tty_endpoint_put(serial->endpoint);
		free(serial);
		if(error!=ENOTSUP)EPRET(error);
		/* Firmware and host then share the port as they are. */
		log_warn("Runtime %llu: console %#llx cannot be lent, firmware shares it with the host",
			(unsigned long long)domain->id,(unsigned long long)address);
		EPRET(ENOENT);
	}
	log_info("Runtime %llu: console %#llx lent to firmware",(unsigned long long)domain->id,(unsigned long long)address);
	return serial;
}

/* While firmware runs the host holds its console output; in between, as
 * UEFI's own console writes between a loader's calls, it goes out. */
void efi_native_serial_running(efi_native_serial*serial,bool running){
	if(serial)(void)tty_endpoint_lent_active(serial->endpoint,running);
}

void efi_native_serial_destroy(efi_native_serial*serial){
	if(!serial)return;
	int error=tty_endpoint_lend(serial->endpoint,false);
	if(error)log_warn("console not returned from firmware: %s",strerror(error));
	tty_endpoint_put(serial->endpoint);
	free(serial);
}
