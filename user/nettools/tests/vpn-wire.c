// SPDX-License-Identifier: GPL-2.0-only
#include<arpa/inet.h>
#include<endian.h>
#include<netinet/ip.h>
#include<netinet/udp.h>
#include<poll.h>
#include<sys/socket.h>
#include<unistd.h>
#include<monocypher.h>
#include"../../../kernel/network/wireguard/protocol.h"
#include"../shared/network.h"
#include"tests.h"

static const uint8_t alice[32]={
	0x77,0x07,0x6d,0x0a,0x73,0x18,0xa5,0x7d,0x3c,0x16,0xc1,0x72,0x51,0xb2,0x66,0x45,
	0xdf,0x4c,0x2f,0x87,0xeb,0xc0,0x99,0x2a,0xb1,0x77,0xfb,0xa5,0x1d,0xb9,0x2c,0x2a,
};
static const uint8_t bob[32]={
	0x5d,0xab,0x08,0x7e,0x62,0x4a,0x8a,0x4b,0x79,0xe1,0x7f,0x8b,0x83,0x80,0x0e,0xe6,
	0x6f,0x3b,0xb1,0x29,0x26,0x18,0xb6,0xfd,0x1c,0x2f,0x8b,0x27,0xff,0x88,0xe0,0xeb,
};

static bool equal_hex(const void*data,size_t length,const char*hex){
	uint8_t expected[sizeof(struct wg_init)];
	size_t decoded;
	return length<=sizeof(expected)&&!net_hex_decode(hex,expected,sizeof(expected),&decoded)&&
		decoded==length&&!memcmp(data,expected,length);
}

static __attribute__((noinline)) void run_vectors(struct test_result*t,const struct wg_identity*responder){
	struct wg_identity initiator;
	struct wg_handshake h={.index=htole32(0x40302010)};
	struct wg_init request={.type=htole32(WG_INIT),.sender=h.index};
	struct wg_response response={.type=htole32(WG_RESPONSE),.sender=htole32(0x80706050),.receiver=h.index};
	struct wg_session i={0},r={0};
	const uint8_t stamp[12]={0x40,0,0,0,0x67,0x68,0,0x0a};
	uint8_t last[12]={0},ephemeral[32],data[21];
	bool ok;
	/* Expected bytes generated with Python hashlib and cryptography. */
	for(unsigned j=0;j<32;j++){
		h.ephemeral[j]=32+j;
		ephemeral[j]=64+j;
	}
	ok=wg_identity_init(&initiator,alice,responder->public)&&
		wg_noise_initiate(&initiator,&request,&h.noise,h.ephemeral,stamp);
	test_check(t,ok&&equal_hex(&request,sizeof(request),
		"0100000010203040358072d6365880d1aeea329adf9121383851ed21a28e3b75e965d0d2cd166254"
		"c4d95d121b13f6ff24fe1e983a4c71ae6c55e2763a0d1de7643d6725687b49e7a55fea10050d69b8b"
		"69a79893d649b339434a506fc486797f7b0e3c4216219940dc762bcfa603aabd59140f540e0ebe00c0"
		"29f1ca5e6f251bc983adf00000000000000000000000000000000"),"VPN wire: Noise initiation vector");
	ok=wg_noise_reply(responder,&request,&response,ephemeral,last,&r);
	test_check(t,ok&&equal_hex(&response,sizeof(response),
		"02000000506070801020304079a631eede1bf9c98f12032cdeadd0e7a079398fc786b88cc846ec89"
		"af85a51aaa1b145908ff86d0b34782d099e3362012d456b159ab621fe935e5ac0e6ddb4400000000000000000000000000000000"),
		"VPN wire: Noise response vector");
	test_check(t,wg_noise_finish(&initiator,&h,&response,&i)&&!memcmp(i.tx,r.rx,32)&&!memcmp(i.rx,r.tx,32)&&
		equal_hex(i.tx,32,"5fe2f81f7ce2ce8bc9e3aad973312d721c7c36d77fd0c26342a45319c8069f89")&&
		equal_hex(i.rx,32,"e429173227a0a4509b3489e27f4a61d6d8e1ebc91761bb9cf48c647ba9fbde5a"),
		"VPN wire: directional transport keys match reference");
	test_check(t,!wg_noise_reply(responder,&request,&response,ephemeral,last,&r),
		"VPN wire: repeat initiation timestamp is rejected");
	wg_aead_seal(data,(const uint8_t*)"hello",5,i.tx,33,NULL,0);
	test_check(t,equal_hex(data,sizeof(data),"0596501d5d7a7359015aa85f11e9c347e9526bf3ca"),
		"VPN wire: reference transport AEAD vector");
	test_check(t,wg_replay_accept(&i,32)&&wg_replay_accept(&i,31)&&!wg_replay_accept(&i,32)&&
		wg_replay_accept(&i,UINT64_C(1)<<45)&&!wg_replay_accept(&i,32)&&
		!wg_replay_accept(&i,WG_REJECT_MESSAGES),"VPN wire: bounded replay window and counter ceiling");
}

static int bind_udp(const char*ip,uint16_t port){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(port)};
	int fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	if(inet_pton(AF_INET,ip,&address.sin_addr)!=1||bind(fd,(struct sockaddr*)&address,sizeof(address))){
		close(fd);
		return -1;
	}
	return fd;
}

static int send_to(int fd,const char*ip,uint16_t port,const void*data,size_t size){
	struct sockaddr_in address={.sin_family=AF_INET,.sin_port=htons(port)};
	if(inet_pton(AF_INET,ip,&address.sin_addr)!=1)return -1;
	return sendto(fd,data,size,0,(struct sockaddr*)&address,sizeof(address))==(ssize_t)size?0:-1;
}

static ssize_t receive(int fd,void*data,size_t size,int ms){
	struct pollfd p={.fd=fd,.events=POLLIN};
	if(poll(&p,1,ms)!=1||!(p.revents&POLLIN))return -1;
	return recv(fd,data,size,MSG_DONTWAIT);
}

static uint16_t header_checksum(const void*data,size_t length){
	const uint8_t*bytes=data;
	unsigned sum=0;
	for(size_t i=0;i<length;i+=2)sum+=((unsigned)bytes[i]<<8)|bytes[i+1];
	while(sum>>16)sum=(sum&0xffff)+(sum>>16);
	return htons((uint16_t)~sum);
}

static int send_inner(int fd,uint32_t receiver,const uint8_t key[32],uint64_t counter,
	bool wrong_source,bool wrong_tag){
	struct iphdr ip={.version=4,.ihl=5,.ttl=64,.protocol=IPPROTO_UDP};
	struct udphdr udp={.source=htons(51906),.dest=htons(51905),.len=htons(sizeof(udp)+1)};
	struct wg_data header={.type=htole32(WG_DATA),.receiver=receiver,.counter=htole64(counter)};
	uint8_t plain[32]={0},wire[sizeof(header)+sizeof(plain)+WG_TAG_SIZE];
	ip.tot_len=htons(sizeof(ip)+sizeof(udp)+1);
	inet_pton(AF_INET,wrong_source?"198.18.7.3":"198.18.7.2",&ip.saddr);
	inet_pton(AF_INET,"198.18.7.1",&ip.daddr);
	ip.check=header_checksum(&ip,sizeof(ip));
	memcpy(plain,&ip,sizeof(ip));
	memcpy(plain+sizeof(ip),&udp,sizeof(udp));
	plain[sizeof(ip)+sizeof(udp)]=0x42;
	memcpy(wire,&header,sizeof(header));
	wg_aead_seal(wire+sizeof(header),plain,sizeof(plain),key,counter,NULL,0);
	if(wrong_tag)wire[sizeof(wire)-1]^=1;
	return send_to(fd,"127.0.0.1",51901,wire,sizeof(wire));
}

static __attribute__((noinline)) void test_responder(struct test_result*t,const struct wg_identity*peer,int fd,int app){
	struct wg_handshake h={.index=htole32(79),.ephemeral={11}};
	struct wg_init init={.type=htole32(WG_INIT),.sender=h.index};
	struct wg_init forged;
	struct wg_response reply;
	struct wg_session keys={0};
	uint8_t stamp[12]={0x40,0,0,0,0x67,0x68,0,0x0a},byte;
	bool ok=wg_noise_initiate(peer,&init,&h.noise,h.ephemeral,stamp);
	forged=init;
	forged.static_box[0]^=1;
	wg_mac(forged.mac1,peer->mac_out,&forged,offsetof(struct wg_init,mac1));
	ok=ok&&
		!send_to(fd,"127.0.0.1",51901,&forged,sizeof(forged))&&
		!send_to(fd,"127.0.0.1",51901,&init,sizeof(init))&&
		receive(fd,&reply,sizeof(reply),1500)==sizeof(reply)&&le32toh(reply.type)==WG_RESPONSE&&
		reply.receiver==init.sender&&wg_noise_finish(peer,&h,&reply,&keys);
	test_check(t,ok,"VPN wire: forged initiation with a valid MAC does not block re-handshake");
	if(!ok)return;
	test_check(t,!send_inner(fd,reply.sender,keys.tx,0,false,false)&&receive(app,&byte,1,1500)==1&&byte==0x42,
		"VPN wire: responder accepts data under the new session key");
	for(unsigned i=0;i<2;i++){
		test_check(t,!send_to(fd,"127.0.0.1",51901,&init,sizeof(init))&&receive(fd,&reply,sizeof(reply),150)<0,
			"VPN wire: replayed handshake never produces a response");
	}
}

__attribute__((noinline)) void test_vpn_wire(struct test_result*t){
	struct wg_identity responder;
	struct wg_init init;
	struct wg_response reply={.type=htole32(WG_RESPONSE),.sender=htole32(77)};
	struct wg_session keys={0};
	uint8_t wire[WG_WIRE_MAX],ephemeral[32]={17},stamp[12]={0},public[32],byte=0x56;
	int peer=-1,application=-1;
	bool got=false;
	ssize_t n;
	crypto_x25519_public_key(public,alice);
	if(!wg_identity_init(&responder,bob,public)){
		test_check(t,false,"VPN wire: create peer identity");
		return;
	}
	run_vectors(t,&responder);
	peer=bind_udp("127.0.0.1",51902);
	application=bind_udp("198.18.7.1",51905);
	test_check(t,peer>=0&&application>=0,"VPN wire: bind peer and tunnel-side UDP sockets");
	if(peer<0||application<0)goto out;
	got=!send_to(application,"198.18.7.2",51906,&byte,1)&&
		receive(peer,&init,sizeof(init),3000)==sizeof(init)&&le32toh(init.type)==WG_INIT;
	test_check(t,got,"VPN wire: sending to the peer route starts a UDP handshake");
	if(!got)goto out;
	reply.receiver=init.sender;
	if(!wg_noise_reply(&responder,&init,&reply,ephemeral,stamp,&keys)){
		test_check(t,false,"VPN wire: peer authenticates the kernel initiation");
		goto out;
	}
	reply.empty_box[0]^=1;
	wg_mac(reply.mac1,responder.mac_out,&reply,offsetof(struct wg_response,mac1));
	test_check(t,!send_to(peer,"127.0.0.1",51901,&reply,sizeof(reply))&&receive(peer,wire,sizeof(wire),150)<0,
		"VPN wire: invalid handshake tag leaves queued data unsent");
	reply.empty_box[0]^=1;
	wg_mac(reply.mac1,responder.mac_out,&reply,offsetof(struct wg_response,mac1));
	got=false;
	if(send_to(peer,"127.0.0.1",51901,&reply,sizeof(reply)))goto data_check;
	for(unsigned j=0;j<2;j++){
		struct wg_data h;
		n=receive(peer,wire,sizeof(wire),2000);
		if(n<(ssize_t)(sizeof(h)+WG_TAG_SIZE))break;
		memcpy(&h,wire,sizeof(h));
		if(le32toh(h.type)!=WG_DATA||h.receiver!=reply.sender||
		   !wg_aead_open(wire+sizeof(h),wire+sizeof(h),n-sizeof(h),keys.rx,le64toh(h.counter),NULL,0))
			break;
		if(n>=(ssize_t)(sizeof(h)+WG_TAG_SIZE+sizeof(struct iphdr)+sizeof(struct udphdr)+1)){
			struct iphdr inner;
			memcpy(&inner,wire+sizeof(h),sizeof(inner));
			got=inner.saddr==inet_addr("198.18.7.1")&&inner.daddr==inet_addr("198.18.7.2")&&
				wire[sizeof(h)+sizeof(struct iphdr)+sizeof(struct udphdr)]==byte;
		}
	}
data_check:
	test_check(t,got,"VPN wire: authenticated response releases encrypted IPv4 traffic");
	if(!got)goto out;
	test_check(t,!send_inner(peer,init.sender,keys.tx,1,true,false)&&receive(application,&byte,1,150)<0,
		"VPN wire: authenticated packet outside AllowedIPs is dropped");
	test_check(t,!send_inner(peer,init.sender,keys.tx,2,false,true)&&receive(application,&byte,1,150)<0,
		"VPN wire: invalid transport tag does not reach UDP");
	test_check(t,!send_inner(peer,init.sender,keys.tx,2,false,false)&&receive(application,&byte,1,1500)==1&&byte==0x42,
		"VPN wire: correct packet with the same nonce reaches the tunnel-side socket");
	test_check(t,!send_inner(peer,init.sender,keys.tx,2,false,false)&&receive(application,&byte,1,150)<0,
		"VPN wire: replay cannot deliver another UDP payload");
	test_check(t,!send_inner(peer,init.sender,keys.tx,4,false,false)&&receive(application,&byte,1,1500)==1&&
		!send_inner(peer,init.sender,keys.tx,3,false,false)&&receive(application,&byte,1,1500)==1,
		"VPN wire: authenticated out-of-order data within the window is accepted");
	test_responder(t,&responder,peer,application);
out:
	if(peer>=0)close(peer);
	if(application>=0)close(application);
}
