// SPDX-License-Identifier: LGPL-3.0-or-later
#include "raw.h"

#define TRACE_PL011_DR 0x00U
#define TRACE_PL011_FR 0x18U
#define TRACE_PL011_TXFF BIT(5)

bool boot_trace_pl011_putc(uintptr_t base, unsigned char character)
{
	if (!trace_poll(base, TRACE_PL011_FR, TRACE_PL011_TXFF, false))
		return false;
	trace_write(base, TRACE_PL011_DR, character);
	return true;
}
