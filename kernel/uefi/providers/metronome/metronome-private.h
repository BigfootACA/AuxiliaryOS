/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_METRONOME_PRIVATE_H
#define KERNEL_UEFI_METRONOME_PRIVATE_H

#include"../provider-private.h"
#include<efi/protocols/metronome_arch.h>

typedef enum metronome_method{
	METRONOME_WAIT_FOR_TICK,
	METRONOME_METHOD_COUNT,
}metronome_method;

#endif
