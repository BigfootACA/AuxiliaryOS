/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TEST_HASH_VECTORS_H
#define KERNEL_TEST_HASH_VECTORS_H

#include<stddef.h>
#include<stdint.h>

typedef struct hash_vector{
	size_t size;
	const char*abc;
	const char*empty;
}hash_vector;

/* Standard digest vectors, independent of the implementation under test. */
static const hash_vector hash_vectors[]={
	{16,"900150983cd24fb0d6963f7d28e17f72","d41d8cd98f00b204e9800998ecf8427e"},
	{20,"a9993e364706816aba3e25717850c26c9cd0d89d","da39a3ee5e6b4b0d3255bfef95601890afd80709"},
	{28,"23097d223405d8228642a477bda255b32aadbce4bda0b3f7e36c9da7","d14a028c2a3a2bc9476102bb288234c415a2b01f828ea62ac5b3e42f"},
	{32,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
	{
		48,
		"cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7",
		"38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b"
	},
	{
		64,
		"ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
		"cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"
	},
};

static inline int hash_matches(const void*data,const char*hex,size_t size){
	const unsigned char*bytes=data;
	static const char digits[]="0123456789abcdef";
	for(size_t i=0;i<size;i++)if(hex[i*2]!=digits[bytes[i]>>4]||hex[i*2+1]!=digits[bytes[i]&15])return 0;
	return hex[size*2]==0;
}

#endif
