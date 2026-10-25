/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<string.h>
#include<kernel/crypt/ecdh.h>
#include<kernel/crypt/hwrng.h>
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include<mbedtls/ecdh.h>
#include<mbedtls/ecp.h>

static int ecdh_group(crypto_ecdh_curve curve,mbedtls_ecp_group_id*id,size_t*bytes){
	if(!id||!bytes)return EINVAL;
	if(curve==CRYPTO_ECDH_P256){*id=MBEDTLS_ECP_DP_SECP256R1;*bytes=32;return 0;}
	if(curve==CRYPTO_ECDH_P384){*id=MBEDTLS_ECP_DP_SECP384R1;*bytes=48;return 0;}
	return EOPNOTSUPP;
}

static int ecdh_private(mbedtls_mpi*d,const uint8_t*key,size_t length,size_t bytes){
	if(!d||!key||length!=bytes)return EINVAL;
	return mbedtls_mpi_read_binary(d,key,length)?EKEYREJECTED:0;
}

static int ecdh_rng(void*context,unsigned char*output,size_t length){
	(void)context;
	return hwrng_read_random(output,length,false)?-1:0;
}

int crypto_ecdh_public(crypto_ecdh_curve curve,const uint8_t*private_key,
	size_t private_length,uint8_t*public_key,size_t public_capacity,size_t*public_length){
	mbedtls_ecp_group grp;mbedtls_mpi d;mbedtls_ecp_point q;
	mbedtls_ecp_group_id id;size_t bytes;int ret;
	if(!public_key||!public_length)return EINVAL;
	if((ret=ecdh_group(curve,&id,&bytes))||public_capacity<1+2*bytes)return ret?:EMSGSIZE;
	mbedtls_ecp_group_init(&grp);mbedtls_mpi_init(&d);mbedtls_ecp_point_init(&q);
	ret=mbedtls_ecp_group_load(&grp,id);
	if(!ret)ret=ecdh_private(&d,private_key,private_length,bytes);
	if(!ret)ret=mbedtls_ecp_mul(&grp,&q,&d,&grp.G,ecdh_rng,NULL);
	if(!ret)ret=mbedtls_ecp_point_write_binary(&grp,&q,MBEDTLS_ECP_PF_UNCOMPRESSED,
		public_length,public_key,public_capacity);
	mbedtls_ecp_point_free(&q);mbedtls_mpi_free(&d);mbedtls_ecp_group_free(&grp);
	return ret?EKEYREJECTED:0;
}

int crypto_ecdh_compute(crypto_ecdh_curve curve,const uint8_t*private_key,
	size_t private_length,const uint8_t*peer_public,size_t peer_length,
	uint8_t*secret,size_t secret_capacity,size_t*secret_length){
	mbedtls_ecp_group grp;mbedtls_mpi d;mbedtls_ecp_point q,zq;
	mbedtls_ecp_group_id id;size_t bytes;int ret;
	if(!peer_public||!secret||!secret_length)return EINVAL;
	if((ret=ecdh_group(curve,&id,&bytes))||peer_length!=1+2*bytes||secret_capacity<bytes)return ret?:EINVAL;
	mbedtls_ecp_group_init(&grp);mbedtls_mpi_init(&d);mbedtls_ecp_point_init(&q);mbedtls_ecp_point_init(&zq);
	ret=mbedtls_ecp_group_load(&grp,id);
	if(!ret)ret=ecdh_private(&d,private_key,private_length,bytes);
	if(!ret)ret=mbedtls_ecp_point_read_binary(&grp,&q,peer_public,peer_length);
	if(!ret)ret=mbedtls_ecp_check_pubkey(&grp,&q);
	if(!ret)ret=mbedtls_ecp_mul(&grp,&zq,&d,&q,ecdh_rng,NULL);
	if(!ret)ret=mbedtls_mpi_write_binary(&zq.X,secret,bytes);
	if(!ret)*secret_length=bytes;
	mbedtls_ecp_point_free(&zq);mbedtls_ecp_point_free(&q);mbedtls_mpi_free(&d);mbedtls_ecp_group_free(&grp);
	return ret?EKEYREJECTED:0;
}
