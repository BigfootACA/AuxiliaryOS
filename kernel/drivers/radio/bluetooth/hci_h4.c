/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<kernel/bluetooth/hci_uart.h>

void h4_recv_reset(struct h4_recv*state){
	kfree_skb(state->skb);
	state->skb=NULL;
	state->pkt=NULL;
	state->have=state->need=0;
}

int h4_recv_buf(struct hci_dev*hdev,struct h4_recv*s,const uint8_t*data,size_t count,
	const struct h4_recv_pkt*packets,unsigned num_packets){
	int r=0;
	if(!hdev||!s||(!data&&count)||!packets)return EINVAL;
	while(count){
		if(!s->pkt){
			uint8_t type=*data++;
			count--;
			for(unsigned i=0;i<num_packets;i++)if(packets[i].type==type){s->pkt=&packets[i];break;}
			if(!s->pkt){
				if(s->unknown&&!s->unknown(hdev,type))continue;
				r=EPROTO;goto fail;
			}
			if(s->pkt->hlen>sizeof(s->header)||s->pkt->loff+s->pkt->lsize>s->pkt->hlen||
				(s->pkt->lsize!=0&&s->pkt->lsize!=1&&s->pkt->lsize!=2)){
				r=EINVAL;goto fail;
			}
		}
		if(!s->skb){
			unsigned n=MIN(count,s->pkt->hlen-s->have);
			memcpy(s->header+s->have,data,n);
			s->have+=n;data+=n;count-=n;
			if(s->have<s->pkt->hlen)break;
			unsigned body=s->pkt->lsize==2?bt_get_le16(s->header+s->pkt->loff):
				s->pkt->lsize==1?s->header[s->pkt->loff]:0;
			s->need=s->pkt->hlen+body;
			if(s->need>s->pkt->maxlen){r=EMSGSIZE;goto fail;}
			s->skb=bt_skb_alloc(s->need,GFP_KERNEL);
			if(!s->skb){r=ENOMEM;goto fail;}
			hci_skb_pkt_type(s->skb)=s->pkt->type;
			skb_put_data(s->skb,s->header,s->pkt->hlen);
		}
		unsigned n=MIN(count,s->need-s->skb->len);
		skb_put_data(s->skb,data,n);
		data+=n;count-=n;
		if(s->skb->len==s->need){
			struct sk_buff*skb=s->skb;
			const struct h4_recv_pkt*pkt=s->pkt;
			s->skb=NULL;
			h4_recv_reset(s);
			r=pkt->recv?pkt->recv(hdev,skb):hci_recv_frame(hdev,skb);
			if(r)return r;
		}
	}
	return 0;
fail:
	h4_recv_reset(s);
	return r;
}
