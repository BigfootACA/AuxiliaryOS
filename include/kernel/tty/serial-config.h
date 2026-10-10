/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TTY_SERIAL_CONFIG_H
#define KERNEL_TTY_SERIAL_CONFIG_H

#include<defines.h>
#include<stdint.h>

typedef enum serial_parity{
	SERIAL_PARITY_DEFAULT,
	SERIAL_PARITY_NONE,
	SERIAL_PARITY_EVEN,
	SERIAL_PARITY_ODD,
	SERIAL_PARITY_MARK,
	SERIAL_PARITY_SPACE,
}serial_parity;

typedef enum serial_stop_bits{
	SERIAL_STOP_DEFAULT,
	SERIAL_STOP_ONE,
	SERIAL_STOP_ONE_HALF,
	SERIAL_STOP_TWO,
}serial_stop_bits;

typedef enum serial_control{
	SERIAL_CONTROL_DTR=BIT(0),
	SERIAL_CONTROL_RTS=BIT(1),
	SERIAL_CONTROL_CTS=BIT(4),
	SERIAL_CONTROL_DSR=BIT(5),
	SERIAL_CONTROL_RI=BIT(6),
	SERIAL_CONTROL_DCD=BIT(7),
	SERIAL_CONTROL_INPUT_EMPTY=BIT(8),
	SERIAL_CONTROL_OUTPUT_EMPTY=BIT(9),
	SERIAL_CONTROL_HARDWARE_LOOPBACK=BIT(12),
	SERIAL_CONTROL_HARDWARE_FLOW=BIT(14),
}serial_control;

typedef struct serial_configuration{
	uint64_t baud_rate;
	uint32_t receive_fifo_depth;
	uint32_t data_bits;
	serial_parity parity;
	serial_stop_bits stop_bits;
	uint32_t control_mask;
}serial_configuration;

#endif
