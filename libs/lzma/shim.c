/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"upstream/C/7zTypes.h"

BoolInt CPU_IsSupported_SHA2(void){
	return False;
}

void Z7_FASTCALL Sha256_UpdateBlocks(UInt32 state[8],const Byte*data,
	size_t numBlocks);

void Z7_FASTCALL Sha256_UpdateBlocks_HW(UInt32 state[8],const Byte*data,
	size_t numBlocks){
	Sha256_UpdateBlocks(state,data,numBlocks);
}
