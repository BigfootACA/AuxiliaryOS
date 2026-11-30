/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The gamepad microcontroller's UART protocol (docs/design/uart-gamepad-mcu.md
 * sections 5.2, 5.4 and 6), kept free of the device so its selftest drives it
 * with byte chunks and a clock of its own.
 *
 * Frame, both ways: A5 D3 5A 3D, sequence, command, little-endian 16-bit
 * length, data, then the XOR of every byte from the sequence to the data.
 */
#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_MCU_GAMEPAD_PROTO_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_MCU_GAMEPAD_PROTO_H
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define MCU_HEADER_LENGTH 4U
#define MCU_FRAME_OVERHEAD 9U
#define MCU_CMD_CONTROL 0x01U
#define MCU_CMD_REPORT 0x02U
#define MCU_CONTROL_HELLO 0x01U
#define MCU_CONTROL_ACK 0x05U
#define MCU_REPORT_USED 14U
/* The longest frame accepted: a 26-byte report. */
#define MCU_FRAME_MAX (MCU_FRAME_OVERHEAD+26U)
/* A frame not complete this long after its first header byte is abandoned. */
#define MCU_IDLE_TIMEOUT_MS 20U
/* Hellos are answered at most this often. */
#define MCU_HELLO_INTERVAL_MS 250U
#define MCU_REPORT_CONFIG_LENGTH 10U
#define MCU_REPORT_CONFIG_FRAME (MCU_FRAME_OVERHEAD+MCU_REPORT_CONFIG_LENGTH)
#define MCU_ADC_MAX 4095U

extern const uint8_t mcu_header[MCU_HEADER_LENGTH];
extern const uint8_t mcu_report_config_data[MCU_REPORT_CONFIG_LENGTH];

typedef struct mcu_frame{
	uint8_t command,sequence;
	uint16_t length;
	/* The control byte, or the first 14 bytes of a report. */
	uint8_t data[MCU_REPORT_USED];
}mcu_frame;

typedef struct mcu_parser{
	uint8_t buffer[MCU_FRAME_MAX];
	size_t filled;
	/* When the frame now at the buffer's start began. */
	uint64_t started_ms;
	/* Frames that had a whole header and were dropped. */
	uint64_t bad;
}mcu_parser;

/* What the protocol asks of the device; called from mcu_proto_feed(). */
typedef struct mcu_proto_ops{
	/* Answer a hello: the device writes mcu_build_report_config() from its work item. */
	void(*answer)(void*ctx);
	/* The MCU is configured: it acknowledged, or it reports. */
	void(*configured)(void*ctx);
	/* A report's first 14 bytes. */
	void(*report)(void*ctx,const uint8_t data[MCU_REPORT_USED]);
}mcu_proto_ops;

typedef struct mcu_proto{
	mcu_parser parser;
	/* The next frame's sequence number: 1 to 255, then 1 again; never 0. */
	uint8_t sequence;
	bool answered,configured;
	uint64_t answered_ms;
}mcu_proto;

/* Every probe and resume starts from here: the next frame uses sequence 1. */
extern void mcu_proto_reset(mcu_proto*proto);
/*
 * Feeds received bytes at now_ms. Accepted frames reach ops; a hello is
 * answered at most once per 250 ms, a hello after configuration means the
 * MCU reset. Returns how many frames this call dropped as bad.
 */
extern unsigned mcu_proto_feed(
	mcu_proto*proto,const uint8_t*data,size_t count,uint64_t now_ms,
	const mcu_proto_ops*ops,void*ctx
);
/* The one frame ever sent: the report configuration, around the next sequence number. */
extern size_t mcu_build_report_config(mcu_proto*proto,uint8_t frame[MCU_REPORT_CONFIG_FRAME]);

/* A report: buttons from the most significant bit, then L2, R2, left X/Y, right X/Y. */
typedef struct mcu_report{
	uint16_t buttons;
	uint16_t adc[6];
}mcu_report;
extern void mcu_report_decode(const uint8_t data[MCU_REPORT_USED],mcu_report*report);
#endif
