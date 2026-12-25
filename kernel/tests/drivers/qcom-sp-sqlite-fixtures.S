/* SPDX-License-Identifier: GPL-2.0-only */
#include "qcom-sp-sqlite-fixtures.h"

	.section .rodata.qcom_sp_sqlite_fixtures,"a",%progbits

	.macro fixture symbol,file,size
	.balign 16
	.global \symbol
	.type \symbol,%object
\symbol:
	.incbin "kernel/tests/drivers/\file"
	.size \symbol,.-\symbol
	.if .-\symbol != \size
	.error "\file does not have the size qcom-sp-sqlite-fixtures.h declares"
	.endif
	.endm

	fixture qcom_sp_sqlite_fixture_bin,qcom-sp-sqlite-fixture.bin,QCOM_SP_SQLITE_FIXTURE_SIZE
	fixture qcom_sp_sqlite_keystore_bin,qcom-sp-sqlite-keystore.bin,QCOM_SP_SQLITE_KEYSTORE_SIZE
