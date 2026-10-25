/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CRYPT_H
#define _CRYPT_H
struct crypt_data{char output[128];};
/* SHA512-crypt, with 1000..100000 rounds and passwords up to 256 bytes. */
extern char*crypt_r(const char*password,const char*setting,struct crypt_data*data);
#endif
