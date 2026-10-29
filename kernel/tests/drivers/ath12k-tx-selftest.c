/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-tx-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"

static uint32_t word(const void*data,unsigned offset){
	uint32_t value;
	memcpy(&value,data+offset,4);
	return le32toh(value);
}

static void post_completion(struct ath12k_dp*dp,unsigned queue,dma_addr_t dma,unsigned cookie,unsigned flags){
	struct ath12k_ring*ring=&dp->ring[ATH12K_DP_COMPLETE+queue];
	uint32_t*desc=(uint32_t*)ring->desc.cpu+ring->position;
	memset(desc,0,ring->layout.words*4);
	dma+=ATH12K_TX_PREFIX;
	desc[0]=htole32(dma),desc[1]=htole32((dma>>32)|(5U<<8)|(cookie<<12));
	desc[2]=htole32(flags);
	*(uint32_t*)ring->remote.cpu=htole32((ring->position+ring->layout.words)%ring->total);
}

static int prepare(struct ath12k_pci*ar,struct ath12k_dp**owner){
	int r=ath12k_dp_alloc(ar,owner);
	if(r)return r;
	if((r=ath12k_dp_program(*owner,0x17a50040,7,0,1)))return r;
	(*owner)->htt_version=true;
	return 0;
}

static int tx_selftest(void){
	static uint8_t storage[2176],payload[64],eapol[153],dhcp[360];
	uint32_t descriptor[8],raw[8]={0};
	struct ath12k_packet wire={.cpu=storage,.dma=0x1234567800ULL,.cookie=0xabcde};
	struct ath12k_tx_request q={.bank=6,.vdev=3,.pdev=2,.lmac=1,.ast=0x12345,
		.hash=10,.tid=7,.encap=ATH12K_TX_NATIVE,.cipher=7};
	struct ath12k_tx_result result;
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_dp*dp=NULL;
	struct ath12k_packet*found;
	void*mapping=zalloc(1U<<20);
	unsigned checks=0;
	int r=ENOMEM;
	if(!mapping)return r;
	ar=(struct ath12k_pci){.pdev=&pdev,.bar_size=1U<<20,.bar=mapping};
	spinlock_init(&ar.window_lock);
	memset(payload,0x5a,sizeof(payload));
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor)));
	check(word(descriptor,0)==0x34567880&&word(descriptor,4)==(0x12|(5U<<8)|(0xabcdeU<<12)));
	check(word(descriptor,8)==24&&word(descriptor,12)==(0x1019U<<16));
	check(word(descriptor,16)==64&&word(descriptor,20)==0x03000271&&word(descriptor,24)==0xa12345);
	check(!word(descriptor,28)&&!word(storage,0)&&!word(storage,24)&&!word(storage,28));
	check(!memcmp(storage+128,payload,sizeof(payload)));
	q.encap=ATH12K_TX_RAW,q.cipher=0;
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor)));
	check(word(descriptor,12)==(0x1019U<<16)&&word(descriptor,16)==72);
	check(!word(storage,0)&&word(storage,24)==0x34567880&&word(storage,28)==0x00400112);
	check(!memcmp(storage+128,payload,sizeof(payload)));
	q.cipher=7;
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor)));
	check(word(storage,28)==0x00403912);
	memset(eapol,0,sizeof(eapol));
	eapol[0]=0x08,eapol[1]=0x01,eapol[24]=0xaa,eapol[25]=0xaa,eapol[26]=3;
	eapol[30]=0x88,eapol[31]=0x8e,eapol[32]=2;
	q.tid=16;
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,eapol,sizeof(eapol),descriptor,sizeof(descriptor)));
	check(word(descriptor,16)==72&&word(storage,28)==(sizeof(eapol)<<16|0x3912));
	check(word(descriptor,20)==0x03000201&&!(word(descriptor,20)&BIT(8)));
	q.encap=ATH12K_TX_NATIVE;
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,eapol,sizeof(eapol),descriptor,sizeof(descriptor)));
	check(word(descriptor,0)==0x34567880&&word(descriptor,8)==24&&word(descriptor,16)==sizeof(eapol));
	check(!word(storage,28)&&!memcmp(storage+128,eapol,sizeof(eapol)));
	memset(dhcp,0,sizeof(dhcp));
	dhcp[0]=8,dhcp[1]=0x41;
	memcpy(dhcp+24,"\xaa\xaa\3\0\0\0\x08\0",8);
	q=(struct ath12k_tx_request){.ast=47,.hash=15,.tid=16,.encap=ATH12K_TX_NATIVE,.cipher=6};
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,dhcp,sizeof(dhcp),descriptor,sizeof(descriptor)));
	check(word(descriptor,0)==0x34567880&&word(descriptor,4)==(0x12|(5U<<8)|(0xabcdeU<<12)));
	check(!word(descriptor,8)&&word(descriptor,12)==0x10000&&word(descriptor,16)==360);
	check(word(descriptor,20)==1&&word(descriptor,24)==0xf0002f&&!word(descriptor,28));
	check(!word(storage,28)&&!memcmp(storage+128,dhcp,sizeof(dhcp)));
	uint32_t native[8];
	memcpy(native,descriptor,sizeof(native));
	q.cipher=7;
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,dhcp,sizeof(dhcp),descriptor,sizeof(descriptor)));
	check(!memcmp(native,descriptor,sizeof(native)));
	q.lookup_override=true;
	check(!ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,dhcp,sizeof(dhcp),descriptor,sizeof(descriptor)));
	check(word(descriptor,24)==0x1f0002f);
	q.lookup_override=false;
	q.encap=3;
	check(ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,eapol,sizeof(eapol),descriptor,sizeof(descriptor))==EINVAL);
	q.encap=ATH12K_TX_NATIVE;
	check(ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,23,descriptor,sizeof(descriptor))==EMSGSIZE);
	check(ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,31)==EMSGSIZE);
	check(ath12k_tx_descriptor(&wire,191,&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor))==EMSGSIZE);
	q.hash=16;
	check(ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor))==EINVAL);
	q.hash=10,wire.dma++;
	check(ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor))==ERANGE);
	wire.dma=(1ULL<<40)-128;
	check(ath12k_tx_descriptor(&wire,sizeof(storage),&q,5,payload,sizeof(payload),descriptor,sizeof(descriptor))==ERANGE);
	raw[0]=htole32(0x34567800),raw[1]=htole32(0x12|(0xabcdeU<<12));
	check(!ath12k_tx_completion(raw,sizeof(raw),&result)&&result.dma==0x1234567800ULL&&result.cookie==0xabcde);
	raw[2]=htole32(14U<<13);
	check(!ath12k_tx_completion(raw,sizeof(raw),&result)&&result.reason==14&&!result.module);
	raw[2]=htole32(3);
	check(!ath12k_tx_completion(raw,sizeof(raw),&result)&&result.module==3);
	for(unsigned module=0;module<=3;module+=3)for(unsigned reason=0;reason<16;reason++){
		raw[2]=htole32(module|(reason<<13));
		check(!ath12k_tx_completion(raw,sizeof(raw),&result)&&result.module==module&&result.reason==reason);
	}
	check(!strcmp(ath12k_tx_status_name(0,1),"CMD_REMOVE_MPDU"));
	check(!strcmp(ath12k_tx_status_name(3,1),"DROP"));
	check(!strcmp(ath12k_tx_status_name(3,2),"TTL"));
	check(!strcmp(ath12k_tx_status_name(3,6),"VDEVID_MISMATCH"));
	check(!strcmp(ath12k_tx_status_name(3,15),"UNKNOWN"));
	check(!strcmp(ath12k_tx_status_name(1,1),"UNKNOWN"));
	raw[2]=htole32(BIT(30));
	check(ath12k_tx_completion(raw,sizeof(raw),&result)==EBADMSG);
	check(ath12k_tx_completion(raw,31,&result)==EBADMSG);
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	for(unsigned chip=0;chip<2;chip++)for(unsigned phase=0;phase<7;phase++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		q=(struct ath12k_tx_request){.ast=23,.hash=4,.tid=3,.encap=ATH12K_TX_NATIVE,.cipher=7};
		check(!prepare(&ar,&dp));
		check(ath12k_dp_tx(dp,&q,payload,sizeof(payload))==ENOTCONN&&!dp->tx_posted);
		check(ath12k_dp_tx_bank(dp,7)==EINVAL);
		check(!ath12k_dp_tx_bank(dp,0)&&dp->tx_banks==1);
		uint32_t value;
		check(!ath12k_pci_read32(&ar,0xa4408c,&value)&&value==0x4a02);
		check(dp->tx_bank_config[0]==0x4a02);
		q.encap=ATH12K_TX_RAW;
		check(ath12k_dp_tx(dp,&q,payload,sizeof(payload))==EOPNOTSUPP&&!dp->tx_posted);
		q.encap=ATH12K_TX_NATIVE;
		if(phase==6)ar.bar=NULL;
		r=ath12k_dp_tx(dp,&q,payload,sizeof(payload));
		ar.bar=mapping;
		check(r==(phase==6?EIO:0)&&dp->tx_posted==1);
		struct ath12k_packet*p=&dp->tx->packet[0];
		unsigned id=p->cookie;
		if(phase==6){
			check(!dp->tx_queued&&!ath12k_packet_lookup(dp->tx,id,p->dma,&found));
			check(ath12k_dp_free(&dp,false)==EBUSY&&dp->tx->published);
		}else if(phase==4){
			for(unsigned i=1;i<512;i++)check(!ath12k_dp_tx(dp,&q,payload,sizeof(payload)));
			check(dp->tx_posted==512&&dp->tx_owner[511].ring==1);
			check(ath12k_dp_tx(dp,&q,payload,sizeof(payload))==EAGAIN&&dp->tx_posted==512);
			for(unsigned i=0;i<2;i++){
				struct ath12k_ring*ring=&dp->ring[ATH12K_DP_TX+i];
				*(uint32_t*)ring->remote.cpu=htole32(ring->position);
			}
			check(!ath12k_dp_tx_poll(dp)&&dp->tx_posted==512);
			struct ath12k_packet*last=&dp->tx->packet[511];
			unsigned old=last->cookie;
			post_completion(dp,1,last->dma,old,0);
			check(!ath12k_dp_tx_poll(dp)&&dp->tx_posted==511&&dp->tx_acked==1);
			check(!ath12k_dp_tx(dp,&q,payload,sizeof(payload))&&dp->tx_posted==512&&last->cookie!=old);
			post_completion(dp,1,last->dma,old,0);
			check(ath12k_dp_tx_poll(dp)==EBADMSG&&dp->tx_posted==512);
			check(!ath12k_packet_lookup(dp->tx,last->cookie,last->dma,&found));
		}else if(phase>=1&&phase<=3){
			post_completion(dp,phase==2?1:0,phase==1?p->dma+1:p->dma,id,phase==3?BIT(30):0);
			check(ath12k_dp_tx_poll(dp)==EBADMSG&&dp->tx_posted==1&&!dp->tx_completed);
			check(!ath12k_packet_lookup(dp->tx,id,p->dma,&found));
		}else{
			struct ath12k_ring*source=&dp->ring[ATH12K_DP_TX];
			*(uint32_t*)source->remote.cpu=htole32(source->position);
			check(!ath12k_dp_tx_poll(dp)&&dp->tx_posted==1);
			check(!ath12k_packet_lookup(dp->tx,id,p->dma,&found));
			post_completion(dp,0,p->dma,id,phase==5?14U<<13:0);
			check(!ath12k_dp_tx_poll(dp)&&!dp->tx_posted&&dp->tx_completed==1);
			check(dp->tx_acked==(phase==5?0U:1U)&&dp->tx_failed==(phase==5?1U:0U));
			check(ath12k_packet_lookup(dp->tx,id,p->dma,&found)==EBADMSG);
			if(phase==5){
				q.cipher=7;
				check(!ath12k_dp_tx(dp,&q,payload,sizeof(payload)));
				p=&dp->tx->packet[1];
				post_completion(dp,0,p->dma,p->cookie,3);
				check(!ath12k_dp_tx_poll(dp)&&!dp->tx_posted&&dp->tx_fw_completed==1&&dp->tx_failed==1&&dp->tx_acked==1);
				check(dp->tx_reasons[0][14]==1&&dp->tx_reasons[1][0]==1);
			}else{
				post_completion(dp,0,p->dma,id,0);
				check(ath12k_dp_tx_poll(dp)==EBADMSG&&!dp->tx_posted&&dp->tx_completed==1);
			}
		}
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	check(!prepare(&ar,&dp)&&!ath12k_dp_tx_bank(dp,0));
	q=(struct ath12k_tx_request){.ast=47,.hash=15,.tid=16,.encap=ATH12K_TX_NATIVE,.cipher=6};
	for(unsigned i=0;i<96;i++){
		unsigned source=i/48,reason=(i/3)%16;
		struct ath12k_packet*p=&dp->tx->packet[i];
		struct ath12k_ring*ring=&dp->ring[ATH12K_DP_TX];
		check(!ath12k_dp_tx(dp,&q,dhcp,sizeof(dhcp)));
		check(dp->tx_owner[i].cipher==6&&dp->tx_owner[i].length==sizeof(dhcp));
		*(uint32_t*)ring->remote.cpu=htole32(ring->position);
		post_completion(dp,0,p->dma,p->cookie,(source?3:0)|(reason<<13));
		check(!ath12k_dp_tx_poll(dp)&&dp->tx_completed==i+1&&!dp->tx_posted);
		check(dp->tx_reasons[source][reason]==i%3+1);
	}
	check(dp->tx_completed==96&&dp->tx_queued==96&&dp->tx_fw_completed==48);
	check(dp->tx_acked==6&&dp->tx_failed==90&&dp->tx_logged[6]==2);
	for(unsigned source=0;source<2;source++)for(unsigned reason=0;reason<16;reason++)
		check(dp->tx_reasons[source][reason]==3);
	check(!ath12k_dp_free(&dp,true)&&!dp);
	log_info("ath12k TX ownership self-test: %u checks passed",checks);
	r=0;
out:
	ar.bar=mapping;
	if(dp){int cleanup=ath12k_dp_free(&dp,true);if(cleanup)return cleanup;}
	free(mapping);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_tx,"ath12k-tx","ath12k TCL submission and WBM ownership",tx_selftest,SELFTEST_DEFAULT);
