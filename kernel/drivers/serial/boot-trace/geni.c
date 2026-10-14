// SPDX-License-Identifier: LGPL-3.0-or-later
#include "raw.h"
#include <kernel/soc/qcom/geni-se.h>

#define TRACE_UART_TX_TRANS_LEN 0x270U
#define TRACE_UART_START_TX 1U

/* Use the firmware's packing and baud rate without taking over RX. */
bool boot_trace_geni_putc(uintptr_t base, unsigned char character)
{
	if (!trace_poll(base, SE_GENI_STATUS, M_GENI_CMD_ACTIVE, false))
		return false;
	trace_write(base, SE_GENI_M_IRQ_CLEAR, M_CMD_DONE_EN);
	trace_write(base, TRACE_UART_TX_TRANS_LEN, 1);
	trace_write(base, SE_GENI_M_CMD0, TRACE_UART_START_TX << M_OPCODE_SHFT);
	trace_write(base, SE_GENI_TX_FIFOn, character);
	if (!trace_poll(base, SE_GENI_M_IRQ_STATUS, M_CMD_DONE_EN, true))
		return false;
	trace_write(base, SE_GENI_M_IRQ_CLEAR, M_CMD_DONE_EN);
	return true;
}
