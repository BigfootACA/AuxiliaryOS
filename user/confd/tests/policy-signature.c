/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../policy.h"

static void unhex(unsigned char *out,const char *hex)
{
	while(*hex){unsigned value;if(sscanf(hex,"%2x",&value)!=1)exit(2);*out++=value;hex+=2;}
}

int main(void)
{
	/* RFC 8032 vector, also in Monocypher's ed_25519_check corpus. */
	unsigned char key[32],signature[64],message=0x72;
	unhex(key,"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
	unhex(signature,"92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da0"
		"85ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
	unsigned failed=0;
	failed+=confd_policy_signature(&message,1,signature,key)!=0;
	message^=1;
	failed+=confd_policy_signature(&message,1,signature,key)!=EBADMSG;
	message^=1;signature[0]^=1;
	failed+=confd_policy_signature(&message,1,signature,key)!=EBADMSG;
	signature[0]^=1;key[0]^=1;
	failed+=confd_policy_signature(&message,1,signature,key)!=EBADMSG;
	failed+=confd_policy_signature(NULL,16U*1024*1024+1,signature,key)!=E2BIG;
	printf("confd policy signature: 5 checks, %u failures\n",failed);
	return failed?1:0;
}
