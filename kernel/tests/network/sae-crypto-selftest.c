/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "sae-crypto-test"
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/sae.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<string.h>

static unsigned checks,failures;
static bool check(bool ok,const char*name){
	checks++;
	if(!ok){failures++;log_error("FAIL: %s",name);}
	return ok;
}

static void exchange(bool wrong,unsigned group,bool h2e){
	static const uint8_t own[6]={2,0,0,0,0,1},peer[6]={2,0,0,0,0,2};
	crypto_sae*a=crypto_sae_create_group(own,peer,"password",8,group,h2e,"ssid",4);
	crypto_sae*b=crypto_sae_create_group(peer,own,wrong?"badpass!":"password",8,group,h2e,"ssid",4);
	uint8_t ac[770],bc[770],af[50],bf[50],az[32],bz[32],id1[16],id2[16];
	size_t acl,bcl,afl,bfl;
	if(!check(a&&b,"allocate SAE peers"))goto out;
	if(!check(!crypto_sae_commit(a,ac,sizeof(ac),&acl)&&!crypto_sae_commit(b,bc,sizeof(bc),&bcl),"serialize commits"))goto out;
	if(!check(!crypto_sae_process(a,bc,bcl,af,sizeof(af),&afl)&&
		!crypto_sae_process(b,ac,acl,bf,sizeof(bf),&bfl),"process SAE scalar and element"))goto out;
	if(wrong){
		check(crypto_sae_confirm(a,bf,bfl,az)==EKEYREJECTED&&
			crypto_sae_confirm(b,af,afl,bz)==EKEYREJECTED,"wrong password rejects both confirms");
	}else{
		check(af[0]==1&&!af[1]&&bf[0]==1&&!bf[1],"first transmitted Confirm carries counter one");
		check(crypto_sae_confirm(a,bf,bfl-1,az)==EINVAL,"truncated confirm rejected");
		bf[0]=0;
		check(crypto_sae_confirm(a,bf,bfl,az)==EKEYREJECTED,"received counter is authenticated by the MIC");
		bf[0]=1;
		bf[5]^=1;
		check(crypto_sae_confirm(a,bf,bfl,az)==EKEYREJECTED,"corrupt confirm rejected");
		bf[5]^=1;
		check(!crypto_sae_confirm(a,bf,bfl,az)&&!crypto_sae_confirm(b,af,afl,bz),"verify both confirms");
		check(!memcmp(az,bz,32),"peers derive identical PMK");
		check(!crypto_sae_pmkid(a,id1)&&!crypto_sae_pmkid(b,id2)&&!memcmp(id1,id2,16),"peers derive identical PMKID");
		check(crypto_sae_confirm(a,bf,bfl,az)==EALREADY,"confirm replay cannot export PMK again");
	}
out:
	crypto_sae_free(a);crypto_sae_free(b);
	crypto_memzero(az,sizeof(az));crypto_memzero(bz,sizeof(bz));
}

static int sae_crypto_selftest(void){
	checks=failures=0;
	check(!crypto_sae_known_answer(),"IEEE 802.11 J.10 keys and independent Confirm counters zero, one and 65535");
	exchange(false,19,false);exchange(true,19,false);
	exchange(false,19,true);exchange(true,19,true);
	exchange(false,20,false);exchange(false,20,true);exchange(true,20,true);
	exchange(false,15,false);exchange(true,15,false);
	static const uint8_t own[6]={2,0,0,0,0,1},peer[6]={2,0,0,0,0,2};
	crypto_sae*s=crypto_sae_create(own,peer,"password",8);
	uint8_t commit[98],confirm[34];
	size_t length,out_len;
	if(check(s!=NULL,"allocate validation context")){
		if(check(!crypto_sae_commit(s,commit,sizeof(commit),&length),"serialize validation commit")){
			check(crypto_sae_process(s,commit,length,confirm,sizeof(confirm),&out_len)==EKEYREJECTED,"reflection rejected");
			memset(commit+34,0,64);
			check(crypto_sae_process(s,commit,length,confirm,sizeof(confirm),&out_len)==EKEYREJECTED,"point outside curve rejected");
		}
	}
	crypto_sae_free(s);
	log_info("SAE kernel: %u checks, %u failures",checks,failures);
	return failures?EIO:0;
}
REGISTER_DRIVER_SELFTEST(sae_crypto,"sae-crypto","SAE kernel agreement and rejection vectors",sae_crypto_selftest,SELFTEST_DEFAULT);
