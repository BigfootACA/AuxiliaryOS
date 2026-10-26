/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<monocypher-ed25519.h>
#include<mbedtls/ecdh.h>
#include<stdio.h>
#include<string.h>

static const char version[]="SSH-2.0-AuxiliaryOS_1";
static const char*kexes="curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-s-v00@openssh.com";
static const char*hosts="ssh-ed25519,rsa-sha2-512,rsa-sha2-256";
static const char*ciphers="chacha20-poly1305@openssh.com,aes256-gcm@openssh.com";

int ssh_identify(sshconn*c){
	char line[256];
	snprintf(line,sizeof(line),"%s\r\n",version);
	if(ssh_network(c,line,strlen(line),true))return -1;
	for(size_t n=0;n<sizeof(c->client)-1;n++){
		char ch;
		if(ssh_network(c,&ch,1,false)||!ch)return -1;
		if(ch=='\n'){
			if(n&&c->client[n-1]=='\r')n--;
			c->client[n]=0;
			return strncmp(c->client,"SSH-2.0-",8)?-1:0;
		}
		if((unsigned char)ch<32&&ch!='\r')return -1;
		c->client[n]=ch;
	}
	return -1;
}

static bool contains(sshbuf list,const char*name){
	size_t n=strlen(name),at=0;
	if(list.bad)return false;
	while(at<list.len){
		size_t end=at;
		while(end<list.len&&list.d[end]!=',')end++;
		if(end-at==n&&!memcmp(list.d+at,name,n))return true;
		at=end+1;
	}
	return false;
}

static int choose(sshbuf list,const char*allowed,char*out,size_t size){
	size_t at=0;
	sshbuf supported=ssh_view(allowed,strlen(allowed));
	while(at<list.len){
		size_t end=at;
		while(end<list.len&&list.d[end]!=',')end++;
		if(end==at||memchr(list.d+at,0,end-at))return -1;
		if(end-at<size){
			memcpy(out,list.d+at,end-at);out[end-at]=0;
			if(contains(supported,out))return 0;
		}
		at=end+1;
	}
	return -1;
}

static int derive(sshbuf*secret,const uint8_t hash[32],const uint8_t session[32],
	unsigned letter,uint8_t*out,size_t size){
	sshbuf b={0};
	uint8_t digest[32];
	ssh_put(&b,secret->d,secret->len);ssh_put(&b,hash,32);ssh_u8(&b,letter);ssh_put(&b,session,32);
	int r=-1;
	if(b.bad||ssh_hash(b.d,b.len,digest,false))goto done;
	size_t done=size<32?size:32;
	memcpy(out,digest,done);
	if(size>done){
		ssh_reset(&b);ssh_put(&b,secret->d,secret->len);ssh_put(&b,hash,32);ssh_put(&b,out,done);
		if(b.bad||ssh_hash(b.d,b.len,digest,false))goto done;
		memcpy(out+done,digest,size-done);
	}
	r=0;
done:
	explicit_bzero(digest,sizeof(digest));ssh_free(&b);return r;
}

int ssh_kex(sshconn*c,sshbuf*peer){
	sshbuf local={0},remote={0},packet={0},host={0},transcript={0},secret={0},sign={0};
	mbedtls_ecp_group group;
	mbedtls_ecp_point pub,client;
	mbedtls_mpi priv,shared,num,n,e;
	uint8_t cookie[16],server[32],raw[32],hash[32],digest[64],signature[512];
	char hostalg[32],in[64],out[64],selected[64];
	sshcipher incoming={0},outgoing={0};
	int r=-1;
	bool first=!c->established;
	int64_t deadline=c->deadline;
	if(!deadline)c->deadline=ssh_now()+30000;
	mbedtls_ecp_group_init(&group);mbedtls_ecp_point_init(&pub);mbedtls_ecp_point_init(&client);
	mbedtls_mpi_init(&priv);mbedtls_mpi_init(&shared);mbedtls_mpi_init(&num);
	mbedtls_mpi_init(&n);mbedtls_mpi_init(&e);
	if(ssh_random(NULL,cookie,16))goto done;
	ssh_u8(&local,20);ssh_put(&local,cookie,16);ssh_text(&local,kexes);ssh_text(&local,hosts);
	ssh_text(&local,ciphers);ssh_text(&local,ciphers);ssh_text(&local,"hmac-sha2-256");
	ssh_text(&local,"hmac-sha2-256");ssh_text(&local,"none");ssh_text(&local,"none");
	ssh_text(&local,"");ssh_text(&local,"");ssh_u8(&local,0);ssh_u32(&local,0);
	if(ssh_send(c,&local))goto done;
	if(peer)ssh_put(&remote,peer->d,peer->len);
	else for(;;){
		if(ssh_recv(c,&remote))goto done;
		if(remote.len&&remote.d[0]==20)break;
		if(first||!remote.len||remote.d[0]==1)goto done;
		if(remote.d[0]>=2&&remote.d[0]<=4)continue;
		if(ssh_queue(c,&remote))goto done;
	}
	sshbuf scan=ssh_view(remote.d,remote.len);
	if(ssh_get8(&scan)!=20||scan.len<17)goto done;
	scan.pos=17;
	sshbuf lists[10];
	for(unsigned i=0;i<10;i++)lists[i]=ssh_getstring(&scan);
	unsigned guess=ssh_get8(&scan);
	if(ssh_get32(&scan)||!ssh_done(&scan)||
		choose(lists[0],"curve25519-sha256,curve25519-sha256@libssh.org",selected,sizeof(selected))||
		choose(lists[1],hosts,hostalg,sizeof(hostalg))||
		choose(lists[2],ciphers,in,sizeof(in))||choose(lists[3],ciphers,out,sizeof(out))||
		!contains(lists[6],"none")||!contains(lists[7],"none"))goto done;
	if(!c->established){
		c->strict=contains(lists[0],"kex-strict-c-v00@openssh.com");
		if(!c->strict||c->in.seq!=1)goto done;
	}
	if(guess){
		size_t first=strlen(selected);
		bool good=lists[0].len>=first&&!memcmp(lists[0].d,selected,first)&&
			(lists[0].len==first||lists[0].d[first]==',');
		good=good&&lists[1].len>=strlen(hostalg)&&!memcmp(lists[1].d,hostalg,strlen(hostalg))&&
			(lists[1].len==strlen(hostalg)||lists[1].d[strlen(hostalg)]==',');
		if(!good&&ssh_recv(c,&packet))goto done;
	}
	if(ssh_recv(c,&packet))goto done;
	sshbuf request=ssh_view(packet.d,packet.len);
	if(ssh_get8(&request)!=30)goto done;
	sshbuf clientkey=ssh_getstring(&request);
	if(!ssh_done(&request)||clientkey.len!=32)goto done;
	if(mbedtls_ecp_group_load(&group,MBEDTLS_ECP_DP_CURVE25519)||
		mbedtls_ecdh_gen_public(&group,&priv,&pub,ssh_random,NULL)||
		mbedtls_mpi_write_binary_le(&pub.MBEDTLS_PRIVATE(X),server,32))goto done;
	memcpy(raw,clientkey.d,32);raw[31]&=127;
	if(mbedtls_mpi_read_binary_le(&client.MBEDTLS_PRIVATE(X),raw,32)||
		mbedtls_mpi_lset(&client.MBEDTLS_PRIVATE(Z),1)||
		mbedtls_ecdh_compute_shared(&group,&shared,&client,&priv,ssh_random,NULL)||
		mbedtls_mpi_write_binary_le(&shared,raw,32))goto done;
	unsigned nonzero=0;
	for(unsigned i=0;i<32;i++)nonzero|=raw[i];
	if(!nonzero||mbedtls_mpi_read_binary(&num,raw,32))goto done;
	ssh_mpint(&secret,&num);
	if(!strcmp(hostalg,"ssh-ed25519")){
		ssh_text(&host,"ssh-ed25519");ssh_string(&host,c->keys->pub,32);
	}else{
		if(mbedtls_rsa_export(&c->keys->rsa,&n,NULL,NULL,NULL,&e))goto done;
		ssh_text(&host,"ssh-rsa");ssh_mpint(&host,&e);ssh_mpint(&host,&n);
	}
	ssh_text(&transcript,c->client);ssh_text(&transcript,version);
	ssh_string(&transcript,remote.d,remote.len);ssh_string(&transcript,local.d,local.len);
	ssh_string(&transcript,host.d,host.len);ssh_string(&transcript,clientkey.d,32);
	ssh_string(&transcript,server,32);ssh_put(&transcript,secret.d,secret.len);
	if(transcript.bad||secret.bad||host.bad||ssh_hash(transcript.d,transcript.len,hash,false))goto done;
	if(!c->established)memcpy(c->session,hash,32);
	ssh_text(&sign,hostalg);
	if(!strcmp(hostalg,"ssh-ed25519")){
		crypto_ed25519_sign(signature,c->keys->ed,hash,32);ssh_string(&sign,signature,64);
	}else{
		mbedtls_md_type_t md=!strcmp(hostalg,"rsa-sha2-512")?MBEDTLS_MD_SHA512:MBEDTLS_MD_SHA256;
		int hashed=ssh_hash(hash,32,digest,md==MBEDTLS_MD_SHA512);
		if(hashed||mbedtls_rsa_pkcs1_sign(&c->keys->rsa,ssh_random,NULL,md,
			md==MBEDTLS_MD_SHA512?64:32,digest,signature))goto done;
		ssh_string(&sign,signature,mbedtls_rsa_get_len(&c->keys->rsa));
	}
	r=-1;
	ssh_reset(&packet);ssh_u8(&packet,31);ssh_string(&packet,host.d,host.len);
	ssh_string(&packet,server,32);ssh_string(&packet,sign.d,sign.len);
	if(ssh_send(c,&packet))goto done;
	incoming.kind=!strcmp(in,"chacha20-poly1305@openssh.com")?1:2;
	outgoing.kind=!strcmp(out,"chacha20-poly1305@openssh.com")?1:2;
	if(derive(&secret,hash,c->session,'A',incoming.iv,12)||derive(&secret,hash,c->session,'B',outgoing.iv,12)||
		derive(&secret,hash,c->session,'C',incoming.key,incoming.kind==1?64:32)||
		derive(&secret,hash,c->session,'D',outgoing.key,outgoing.kind==1?64:32))goto done;
	ssh_reset(&packet);ssh_u8(&packet,21);
	if(ssh_send(c,&packet))goto done;
	explicit_bzero(&c->out,sizeof(c->out));c->out=outgoing;
	if(ssh_recv(c,&packet)||packet.len!=1||packet.d[0]!=21)goto done;
	explicit_bzero(&c->in,sizeof(c->in));c->in=incoming;c->established=true;c->epoch++;
	if(first){
		ssh_reset(&packet);ssh_u8(&packet,7);ssh_u32(&packet,1);
		ssh_text(&packet,"server-sig-algs");ssh_text(&packet,hosts);
		/* EXT_INFO is sent only when the peer requested it. */
		if(contains(lists[0],"ext-info-c")&&ssh_send(c,&packet))goto done;
	}
	r=0;
done:
	ssh_free(&local);ssh_free(&remote);ssh_free(&packet);ssh_free(&host);
	ssh_free(&transcript);ssh_free(&secret);ssh_free(&sign);
	mbedtls_ecp_group_free(&group);mbedtls_ecp_point_free(&pub);mbedtls_ecp_point_free(&client);
	mbedtls_mpi_free(&priv);mbedtls_mpi_free(&shared);mbedtls_mpi_free(&num);
	mbedtls_mpi_free(&n);mbedtls_mpi_free(&e);
	explicit_bzero(raw,sizeof(raw));explicit_bzero(signature,sizeof(signature));
	explicit_bzero(digest,sizeof(digest));explicit_bzero(&incoming,sizeof(incoming));
	explicit_bzero(&outgoing,sizeof(outgoing));c->deadline=deadline;return r;
}
