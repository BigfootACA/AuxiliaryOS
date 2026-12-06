/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef CONFD_SECRET_CRYPTO_H
#define CONFD_SECRET_CRYPTO_H
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#define SECRET_MAX_STORE (64U*1024U)

extern int confd_secret_crypt(bool encrypt,const unsigned char key[32],
	const unsigned char header[32],const void*input,size_t size,void*output);
extern int confd_secret_key(const char*path,unsigned char key[32],bool create);
extern int confd_secret_read(const char*path,void**data,size_t*size);
extern int confd_private_read(const char*path,size_t maximum,void**data,size_t*size);
extern int confd_private_remove(const char*path);
extern int confd_secret_write(const char*path,const void*data,size_t size,bool create);
#endif
