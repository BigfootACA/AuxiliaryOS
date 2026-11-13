/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The security suite: privileged operations, credentials and capabilities,
 * POSIX ACLs and IPCBUS object ACLs. Each case checks both what is allowed
 * and what is refused.
 */
extern void test_security_p0_priv(void);
extern void test_security_p0_ptrace(void);
extern void test_security_p0_net(void);
extern void test_creds(void);
extern void test_fsperm(void);
extern void test_ipcbus_permissions(void);

void test_security(void){
	test_security_p0_priv();
	test_security_p0_ptrace();
	test_security_p0_net();
	test_creds();
	test_fsperm();
	test_ipcbus_permissions();
}
