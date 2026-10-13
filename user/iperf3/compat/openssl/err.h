/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef IPERF3_COMPAT_OPENSSL_ERR_H
#define IPERF3_COMPAT_OPENSSL_ERR_H

unsigned long ERR_get_error(void);
char *ERR_error_string(unsigned long error, char *buffer);

#endif
