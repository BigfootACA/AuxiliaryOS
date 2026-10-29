/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The run page a virt CPU shares with its kernel worker over ipcbus.
 *
 * The page is the only path a runner and a worker use for requests and
 * answers; the two event counters only wake them. Every field is a fixed
 * width and little endian, and the kernel keeps its own authoritative
 * copy of what it wrote, so a runner may change the page without ever
 * changing what the kernel does.
 */
#ifndef AUX_IPCBUS_VIRT_H
#define AUX_IPCBUS_VIRT_H

#include<stdint.h>

#define AUX_VIRT_RUN_MAGIC 0x56525431U
#define AUX_VIRT_RUN_VERSION 1U
#define AUX_VIRT_RUN_SIZE 4096U

/* Request operations, and the only request flag. */
#define AUX_VIRT_RUN_RUN 1U
#define AUX_VIRT_RUN_COMPLETE_MMIO 2U
#define AUX_VIRT_RUN_ABORT_MMIO 3U
#define AUX_VIRT_RUN_CONTINUOUS 1U

/* Kernel state, as the runner reads it after each completion. */
#define AUX_VIRT_RUN_STATE_IDLE 0U
#define AUX_VIRT_RUN_STATE_RUNNING 1U
#define AUX_VIRT_RUN_STATE_EXIT 2U
#define AUX_VIRT_RUN_STATE_STOPPED 3U

/* Why an execution ended. */
#define AUX_VIRT_RUN_REASON_NONE 0U
#define AUX_VIRT_RUN_REASON_INTERRUPT 1U
#define AUX_VIRT_RUN_REASON_MMIO 2U
#define AUX_VIRT_RUN_REASON_SHUTDOWN 3U
#define AUX_VIRT_RUN_REASON_FAULT 4U
#define AUX_VIRT_RUN_REASON_CANCELLED 5U
#define AUX_VIRT_RUN_REASON_ERROR 6U
#define AUX_VIRT_RUN_SHUTDOWN_OFF 0U
#define AUX_VIRT_RUN_SHUTDOWN_RESET 1U

#define AUX_VIRT_RUN_MMIO_WIDTHS 8U

typedef struct aux_virt_run_page{
	uint32_t magic;
	uint32_t version;
	uint32_t size;
	uint32_t flags;
	uint64_t request_seq;
	uint64_t complete_seq;
	uint64_t cancel_seq;
	uint64_t cancel_ack;
	uint32_t state;
	uint32_t error;
	uint64_t reserved0;
	uint32_t operation;
	uint32_t request_flags;
	uint32_t budget_us;
	uint32_t reserved1;
	uint64_t completion_data;
	uint64_t expected_epoch;
	uint64_t reserved2[4];
	uint32_t reason;
	uint32_t width;
	uint64_t address;
	uint64_t data;
	uint32_t write;
	uint32_t reply_flags;
	uint64_t syndrome;
	uint64_t fault_address;
	uint64_t fault_ipa;
	uint64_t pc;
	uint64_t epoch;
	uint64_t runs;
	uint64_t execution_ns;
	uint64_t reserved3[5];
	uint8_t reserved4[AUX_VIRT_RUN_SIZE-256];
}aux_virt_run_page;

/*
 * The 32-byte line record an IrqBind shares: the caller publishes a level
 * under a seqlock, odd while it writes and even when stable, so the kernel
 * reads a sequence, the level and the same sequence again.
 */
#define AUX_VIRT_IRQ_STATE_SIZE 32
#define AUX_VIRT_IRQ_STATE_VERSION 1

typedef struct aux_virt_irq_state{
	uint32_t version;
	uint32_t size;
	uint64_t seq;
	uint32_t level;
	uint32_t reserved0;
	uint64_t reserved1;
}aux_virt_irq_state;

_Static_assert(sizeof(aux_virt_irq_state)==AUX_VIRT_IRQ_STATE_SIZE,
	"irq line size");

#endif
