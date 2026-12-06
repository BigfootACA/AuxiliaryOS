/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/fs/fscrypt.h>
#include<kernel/crypt/crypto.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static bool digest_matches(const void*bytes,size_t len,const char*hex){
	static const char digits[]="0123456789abcdef";
	uint8_t digest[32];
	crypto_request req={.algorithm=CRYPTO_ALGORITHM_SHA256,.src=bytes,.length=len,
		.digest=digest,.digest_length=sizeof(digest)};
	if(crypto_submit_provider("software-hmac",&req))return false;
	for(unsigned i=0;i<sizeof(digest);i++)
		if(hex[2*i]!=digits[digest[i]>>4]||hex[2*i+1]!=digits[digest[i]&15])return false;
	return true;
}

static int fscrypt_software_selftest(void){
	/* Linux AF_ALG cts(cbc(aes))/xts(aes), Python HMAC and OpenSSL SipHash. */
	static const struct{
		uint8_t flags;
		const char*xts,*cts32,*cts255;
	}vectors[]={
		{0,"ef370b57b922b675e4dd3fb8f79247a5acb330bcd8b9a971bc5d9415e6369b07",
			"ff7699495e80fa467570c4b4c715f5cb512449dfcebbd5c774cb8ed700d10fc9",
			"bae4f408bb4bf1657681297f8be1cbc8e06e04054dcaa4cfd2fe1f5c841ead1e"},
		{8,"9a229bdbfd035f601b6f341da6c45520d5dabce16d56bf327f21aa1e7d1ac777",
			"d619e555823e1e29e6b2d23f0c2e725f004a20c4607704c63ec950826041c3fd",
			"ec404bb3769ac3d94562fc676b54684482682a5d7790798515a2de1e4d2d1686"},
		{16,"8064836758dc7e8609b4e56df6eca6bc63f613c926b389b1757b70e314ec0190",
			"bdac4ed95bf90881a9da3e844b9a2e7927c1d54775ae2aa3a919e7e55e3e37e3",
			"9604059d81ac1754de09b1f2323cc8f859e64931d833f4aad91dd8d682552452"},
	};
	static const uint8_t identifier[]={0x37,0xd7,0xd7,0x6a,0x59,0x40,0x00,0x83,
		0x28,0x9c,0x18,0x55,0x26,0x73,0x0d,0x34};
	fscrypt_context_info ctx={.policy={.version=2,.contents_mode=1,.filenames_mode=4,
		.key_reference_size=16}};
	fscrypt_policy_geometry geo={.block_bits=12,.page_bits=12,.file_dun_bits=32,
		.stable_inodes=true,.inodes_32bit=true};
	fscrypt_keyring ring={0},other={0};
	fscrypt_inode_info*info=NULL;
	uint8_t raw[32],uuid[16],id[16],*data=malloc(4096);
	char name[256];
	fscrypt_nokey_name nokey;
	size_t used;
	unsigned passed=0,failed=0;
	if(!data)return ENOMEM;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	for(unsigned i=0;i<sizeof(raw);i++)raw[i]=i;
	for(unsigned i=0;i<16;i++)uuid[i]=32+i,ctx.nonce[i]=16+i;
	memcpy(ctx.policy.key_reference,identifier,16);
	raw[0]^=1;
	check(fscrypt_keyring_add(&ring,raw,sizeof(raw),identifier,id)==EKEYREJECTED,
		"wrong raw key cannot claim the requested identifier");
	raw[0]^=1;
	check(!fscrypt_keyring_add(&ring,raw,sizeof(raw),identifier,id)&&!memcmp(id,identifier,16),
		"Linux v2 master-key identifier");
	check(fscrypt_inode_setup(&other,&ctx,0x12345678,uuid,&geo,true,&info)==ENOKEY,
		"another filesystem cannot use a loaded key");
	ctx.policy.flags=0x18;
	check(fscrypt_inode_setup(&ring,&ctx,0x12345678,uuid,&geo,true,&info)==EINVAL,
		"mutually exclusive IV policies are rejected");
	for(unsigned i=0;i<ARRAY_SIZE(vectors);i++){
		ctx.policy.flags=vectors[i].flags;
		for(unsigned j=0;j<4096;j++)data[j]=(uint8_t)j;
		int r=fscrypt_inode_setup(&ring,&ctx,0x12345678,uuid,&geo,true,&info);
		check(!r&&!fscrypt_crypt_data_unit(info,0x1020304,data,4096,true)&&
			digest_matches(data,4096,vectors[i].xts),"Linux XTS ciphertext");
		r=fscrypt_crypt_data_unit(info,0x1020304,data,4096,false);
		for(unsigned j=0;!r&&j<4096;j++)if(data[j]!=(uint8_t)j)r=EIO;
		check(!r,"XTS recovers the known plaintext");
		fscrypt_inode_destroy(info);
		r=fscrypt_inode_setup(&ring,&ctx,0x12345678,uuid,&geo,false,&info);
		check(!r,"prepare filename key");
		for(unsigned n=32;n<=255;n+=223){
			memset(data,'a',n);
			check(!fscrypt_fname_encrypt(info,data,n,data,255,&used)&&used==n&&
				digest_matches(data,n,n==32?vectors[i].cts32:vectors[i].cts255),
				"Linux CTS aligned and NAME_MAX ciphertext");
			check(!fscrypt_fname_to_nokey(data,n,0,0,name,sizeof(name))&&
				strlen(name)==(n==255?252:54),"nokey name fits the Linux framing");
			check(!fscrypt_fname_decrypt(info,data,n,data,4096,&used)&&
				used==n,"CTS recovers the plaintext length");
			bool same=true;
			for(unsigned j=0;j<n;j++)if(data[j]!='a')same=false;
			check(same,"CTS recovers the known plaintext");
		}
		check(fscrypt_fname_encrypt(info,data,256,data,255,&used)==ENAMETOOLONG,
			"overlong filename is rejected");
		fscrypt_inode_destroy(info);
	}
	ctx.policy.flags=0;
	geo.casefolded=true;
	int r=fscrypt_inode_setup(&ring,&ctx,0x12345678,uuid,&geo,false,&info);
	uint64_t hash;
	check(!r&&!fscrypt_fname_siphash(info,"strasse",7,&hash)&&hash==UINT64_C(0xe5956657cffdc6de),
		"derive the Linux v2 dirhash key and hash Unicode-folded name bytes");
	check(!fscrypt_fname_siphash(info,"long normalized filename",24,&hash)&&
		hash==UINT64_C(0x93ee38f112a69686),"hash a folded name spanning three SipHash words");
	check(!fscrypt_fname_siphash(info,"\xff""A",2,&hash)&&hash==UINT64_C(0x0ace1faab8d23115),
		"hash opaque plaintext for the non-strict invalid Unicode fallback");
	fscrypt_inode_destroy(info);
	info=NULL;
	check(fscrypt_fname_siphash(info,"strasse",7,&hash)==ENOKEY,"a missing key cannot hash plaintext");

	for(unsigned j=0;j<255;j++)data[j]=(uint8_t)j;
	bool matched;
	check(!fscrypt_fname_to_nokey(data,16,0x89abcdef,0x12345678,name,sizeof(name))&&
		!strcmp(name,"782riXhWNBIAAQIDBAUGBwgJCgsMDQ4P"),"encode the Linux short nokey name vector");
	check(!fscrypt_fname_from_nokey(name,strlen(name),&nokey)&&!nokey.abbreviated&&
		nokey.hash==0x89abcdef&&nokey.minor_hash==0x12345678&&
		!fscrypt_fname_match_nokey(&nokey,data,16,&matched)&&matched,
		"recover both hashes and compare the complete short ciphertext");
	static const char long_token[]=
		"782riXhWNBIAAQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyAhIiMkJSYn"
		"KCkqKywtLi8wMTIzNDU2Nzg5Ojs8PT4_QEFCQ0RFRkdISUpLTE1OT1BRUlNUVVZX"
		"WFlaW1xdXl9gYWJjZGVmZ2hpamtsbW5vcHFyc3R1dnd4eXp7fH1-f4CBgoOEhYaH"
		"iImKi4yNjo-QkZKTlImiuSwUMtoEfkeCyftHDMZ2aEw7Y8IN_0wXTdI58HNa";
	check(!fscrypt_fname_to_nokey(data,255,0x89abcdef,0x12345678,name,sizeof(name))&&
		!strcmp(name,long_token),"encode the Linux abbreviated nokey name vector");
	check(!fscrypt_fname_from_nokey(long_token,sizeof(long_token)-1,&nokey)&&nokey.abbreviated&&
		nokey.hash==0x89abcdef&&nokey.minor_hash==0x12345678&&
		!fscrypt_fname_match_nokey(&nokey,data,255,&matched)&&matched,
		"recover hashes and match the prefix and digest of a long ciphertext");
	data[254]^=1;
	check(!fscrypt_fname_match_nokey(&nokey,data,255,&matched)&&!matched,
		"the saved hash and prefix cannot hide changed ciphertext");
	check(fscrypt_fname_from_nokey("782riXhWNBIAAQIDBAUGBwgJCgsMDQ4PAZ",34,&nokey)==ENOENT,
		"reject a noncanonical base64url name with nonzero unused bits");
	check(!fscrypt_keyring_remove(&ring,identifier)&&
		fscrypt_inode_setup(&ring,&ctx,0x12345678,uuid,&geo,true,&info)==ENOKEY,
		"key removal prevents further inode preparation");
	fscrypt_keyring_destroy(&ring);
	free(data);
	log_info("=== fscrypt software self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(fscrypt_software,"fscrypt-software",
	"Linux fscrypt v2 software encryption vectors",fscrypt_software_selftest,SELFTEST_DEFAULT);
