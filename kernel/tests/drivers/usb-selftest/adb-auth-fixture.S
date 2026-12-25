/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "adb-auth-fixture.h"

	.section .rodata.adb_auth_fixture,"a",%progbits

	.macro fixture symbol,file,size
	.balign 16
	.global \symbol
	.type \symbol,%object
\symbol:
	.incbin "kernel/tests/drivers/usb-selftest/\file"
	.size \symbol,.-\symbol
	.if .-\symbol != \size
	.error "\file does not have the size adb-auth-fixture.h declares"
	.endif
	.endm

	fixture adb_test_key_bin,adb-auth-key.bin,ADB_TEST_KEY_SIZE
	fixture adb_test_signature_bin,adb-auth-signature.bin,ADB_TEST_SIGNATURE_SIZE
