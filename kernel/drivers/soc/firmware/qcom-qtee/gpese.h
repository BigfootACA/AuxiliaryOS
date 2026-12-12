/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * GP Trusted-App client for the NXP SN220 eSE, reached through QTEE.
 *
 * Reversed from libGPMTEEC_vendor / libGPQeSE:
 *   IClientEnv::open(409) -> CGPAppClient
 *   CGPAppClient.OpenSession(op=0, counts=0x1556, UUID, connMethod=1) -> session
 *   session.InvokeCommand(op=1, counts=0x455, cmdId, GPParams)
 *     OPEN=0x10000001 / TRANSCEIVE=0x10000000 / CLOSE=0x10000002
 * TRANSCEIVE carries one ISO7816 APDU as GP memref params (input+output), which
 * AuxiliaryOS passes as pooled QTEE RAM memory objects.
 *
 * Weaver applet on the eSE: open a logical channel (MANAGE CHANNEL), SELECT the
 * Weaver AID, then Weaver Read to verify a slot and retrieve its payload.
 */
#ifndef KERNEL_QCOM_QTEE_GPESE_H
#define KERNEL_QCOM_QTEE_GPESE_H

#include"qcom-qtee.h"

#define QCOM_WEAVER_KEY_SIZE 16U
/* NXP Weaver (AOSP libese_weaver): 16-byte values, 16 slots. */
#define QCOM_WEAVER_VALUE_SIZE 16U
#define QCOM_WEAVER_SLOTS 16U
/* OpenSession's argument array: ib6 ob5 io5 oo1. */
#define QCOM_GP_OPENSESSION_ARGS 17U

/*
 * Run the full eSE/Weaver sequence read-only and return the Weaver payload for
 * (slot, key).  The session must support QTEE RAM objects.
 * Returns 0 and fills payload/payload_len on success; negative/err on failure.
 */
/*
 * A Weaver Read reply after the status word: [result][value(16)], exactly 17
 * bytes (AOSP weaver-parser-impl). 0 with the value, EACCES for a nonzero
 * result (wrong key or throttled), EPROTO for anything else.
 */
extern int qcom_gpese_weaver_parse(const uint8_t*data,size_t len,uint8_t value[QCOM_WEAVER_VALUE_SIZE]);
/* Fill OpenSession's 17 arguments (see gp_open_session()); for tests. */
extern void qcom_gpese_open_session_args(qcom_qtee_arg args[QCOM_GP_OPENSESSION_ARGS],
	uint8_t*reqhdr,size_t reqhdr_size,uint8_t*rsphdr,size_t rsphdr_size);

extern int qcom_gpese_weaver_read(
	qcom_qtee_session*session,uint32_t slot,const uint8_t key[QCOM_WEAVER_KEY_SIZE],
	uint8_t*payload,size_t cap,size_t*payload_len);

#endif
