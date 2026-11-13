/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TESTS_FS_OPTICAL_TEST_H
#define KERNEL_TESTS_FS_OPTICAL_TEST_H

#include"../../../fs/optical/optical.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>

typedef enum optical_fixture_layout{
	OPTICAL_TEST_BLOCK=2048,
	OPTICAL_TEST_BLOCKS=600,
	OPTICAL_TEST_PARTITION=300,
}optical_fixture_layout;

typedef struct optical_fixture{
	gendisk disk;
	request_queue queue;
	uint8_t*data;
	size_t size;
	unsigned reads;
	uint64_t read_bytes;
	unsigned writes;
	bool fail_reads;
	uint64_t fail_after;
	int read_error;
	uint64_t highest_device_read;
	uint64_t highest_logical_read;
	uint64_t mutate_read;
	uint64_t mutate_write;
	uint64_t guard_read;
	uint8_t mutate_value;
	unsigned mutate_after;
	unsigned mutate_seen;
	unsigned guard_reads;
	bool guard_active;
}optical_fixture;

typedef struct optical_test_mount{
	filesystem*fs;
	file*root;
}optical_test_mount;

extern int optical_fixture_init(optical_fixture*fixture,unsigned logical_block);
extern void optical_fixture_destroy(optical_fixture*fixture);
extern int optical_test_mount_open(optical_fixture*fixture,const char*type,optical_test_mount*mount);
extern void optical_test_mount_close(optical_test_mount*mount);
extern void optical_test_le16(void*data,uint16_t value);
extern void optical_test_le32(void*data,uint32_t value);
extern void optical_test_le64(void*data,uint64_t value);
extern uint8_t optical_test_pattern(uint64_t offset);
extern void optical_test_iso(optical_fixture*fixture,bool joliet);
extern void optical_test_udf(optical_fixture*fixture);
extern void optical_test_udf_tag(uint8_t*data,uint16_t kind,uint32_t block,size_t size);
extern void optical_test_erofs(optical_fixture*fixture);
extern int optical_cache_error_tests(void);

#endif
