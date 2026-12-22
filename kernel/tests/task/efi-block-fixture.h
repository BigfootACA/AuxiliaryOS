/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_EFI_BLOCK_FIXTURE_H
#define KERNEL_TESTS_EFI_BLOCK_FIXTURE_H

#include<kernel/storage/block.h>
#include<kernel/firmware/efi-domain.h>
#include"../../../utils/efi-fixtures/block-contract.h"

#define EFI_FIXTURE_DISK_BLOCKS 256U

typedef enum efi_block_fixture_backend_slot{
	EFI_BLOCK_FIXTURE_512,
	EFI_BLOCK_FIXTURE_4096,
	EFI_BLOCK_FIXTURE_READONLY,
	EFI_BLOCK_FIXTURE_CLAIMED,
	EFI_BLOCK_FIXTURE_BACKEND_COUNT,
}efi_block_fixture_backend_slot;

typedef struct efi_block_fixture_counters{
	unsigned reads;
	unsigned writes;
	unsigned flushes;
	unsigned resets;
	unsigned extended_resets;
	size_t largest_read;
	size_t largest_write;
}efi_block_fixture_counters;

typedef struct efi_block_fixture_backend{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	size_t bytes;
	spinlock lock;
	wait_queue gate_wait;
	efi_block_fixture_counters counters;
	unsigned sector_reads[EFI_FIXTURE_DISK_BLOCKS];
	bio_op delay_op;
	sector_t gate_sector;
	void*gate_owner;
	bool gate_armed;
	bool gate_entered;
	bool gate_waiting;
	bool gate_released;
	bool gate_sector_valid;
	bool notify_on_reset;
	sector_t failure_sector;
	bool fail_read;
	bool fail_write;
	bool initialized;
}efi_block_fixture_backend;

typedef struct efi_block_fixture{
	efi_block_fixture_backend backends[EFI_BLOCK_FIXTURE_BACKEND_COUNT];
	gendisk*disks[BLOCK_FIXTURE_COUNT];
	uintn_t handles[BLOCK_FIXTURE_COUNT];
	bool installed[BLOCK_FIXTURE_COUNT];
	efi_domain*marker_domain;
	uintn_t marker_page;
	bool claimed;
}efi_block_fixture;

extern int efi_block_fixture_create(efi_block_fixture*fixture);
extern efi_status efi_block_fixture_markers_install(efi_block_fixture*fixture,efi_domain*domain);
extern efi_status efi_block_fixture_markers_remove(efi_block_fixture*fixture,efi_domain*domain);
/* Remove markers and drain provider requests before destroying the backing disks. */
extern int efi_block_fixture_destroy(efi_block_fixture*fixture);
extern int efi_block_fixture_gate_arm(efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation);
extern int efi_block_fixture_gate_arm_sector(
	efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation,sector_t sector
);
extern int efi_block_fixture_gate_arm_owner(
	efi_block_fixture*fixture,block_fixture_slot slot,bio_op operation,void*owner
);
extern bool efi_block_fixture_gate_entered(efi_block_fixture*fixture,block_fixture_slot slot);
extern void efi_block_fixture_gate_release(efi_block_fixture*fixture,block_fixture_slot slot);
extern int efi_block_fixture_counts(efi_block_fixture*fixture,block_fixture_slot slot,efi_block_fixture_counters*counts);
extern int efi_block_fixture_sector_reads(
	efi_block_fixture*fixture,block_fixture_slot slot,sector_t sector,unsigned*reads
);

#endif
