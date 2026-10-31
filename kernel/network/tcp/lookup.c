#include "tcp-private.h"

bool tcp_exact_match_locked(const tcp_endpoint*endpoint,const inet_flow*flow,uint32_t ifindex){
	uint32_t bound_ifindex;
	if(
		!endpoint||!flow||!endpoint->registered||endpoint->closed||endpoint->state==TCP_LISTEN||endpoint->state==TCP_CLOSE||
		endpoint->flow.local.port!=flow->local.port||endpoint->flow.remote.port!=flow->remote.port||
		endpoint->flow.local.address.family!=flow->local.address.family||
		!inet_address_equal(&endpoint->flow.local.address,&flow->local.address)||
		!inet_address_equal(&endpoint->flow.remote.address,&flow->remote.address)||
		(endpoint->flow.local.ifindex&&endpoint->flow.local.ifindex!=ifindex)
	)return false;
	if(tcp_endpoint_ifindex_locked(endpoint,&bound_ifindex)!=0)return false;
	return !bound_ifindex||bound_ifindex==ifindex||
		(inet_ifindex_loopback(ifindex)&&
		inet_address_is_local(&flow->local.address,bound_ifindex));
}

/* tcp_table_lock is held; endpoint is protected by its state mutex. */
bool tcp_tuple_conflict_locked(const tcp_endpoint*endpoint,const inet_flow*flow,uint32_t ifindex){
	for(tcp_endpoint*other=tcp_table[tcp_port_hash(flow->local.port)];other;other=other->table_next){
		bool conflict;
		if(other==endpoint)continue;
		spinlock_lock(&other->lock);
		conflict=tcp_exact_match_locked(other,flow,ifindex);
		spinlock_unlock(&other->lock);
		if(conflict)return true;
	}
	return false;
}

/* tcp_table_lock and endpoint->lock are held by the caller. */
bool tcp_listener_ifindex_conflict_locked(const tcp_endpoint*endpoint,uint32_t ifindex){
	for(tcp_endpoint*other=tcp_table[tcp_port_hash(endpoint->flow.local.port)];other;other=other->table_next){
		uint32_t other_ifindex;
		bool conflict=false;
		if(other==endpoint)continue;
		spinlock_lock(&other->lock);
		if(
			other->registered&&!other->closed&&other->state==TCP_LISTEN&&other->flow.local.port==endpoint->flow.local.port&&
			tcp_binding_overlap(&other->bind_address,other->v6_only,&endpoint->bind_address,endpoint->v6_only)&&
			tcp_endpoint_ifindex_locked(other,&other_ifindex)==0&&(!ifindex||!other_ifindex||ifindex==other_ifindex)&&
			!(endpoint->reuse_port&&other->reuse_port&&endpoint->owner&&other->owner&&
			endpoint->owner->creator_uid==other->owner->creator_uid)
		)conflict=true;
		spinlock_unlock(&other->lock);
		if(conflict)return true;
	}
	return false;
}

bool tcp_listener_conflict_locked(const tcp_endpoint*endpoint){
	uint32_t ifindex;
	if(tcp_endpoint_ifindex_locked(endpoint,&ifindex)!=0)return true;
	return tcp_listener_ifindex_conflict_locked(endpoint,ifindex);
}

static int tcp_listener_score_locked(const tcp_endpoint*endpoint,const inet_flow*flow,uint32_t ifindex){
	inet_address bind_address;
	uint32_t bound_ifindex;
	int score=0;
	if(
		!endpoint||!flow||!endpoint->registered||endpoint->closed||endpoint->state!=TCP_LISTEN||
		endpoint->flow.local.port!=flow->local.port
	)return -1;
	if(!tcp_binding_wire_address(endpoint,flow->local.address.family,&bind_address))return -1;
	if(!inet_address_is_any(&bind_address)){
		if(!inet_address_equal(&bind_address,&flow->local.address))return -1;
		score+=2;
	}
	if(tcp_endpoint_ifindex_locked(endpoint,&bound_ifindex)!=0)return -1;
	if(bound_ifindex){
		if(
			bound_ifindex!=ifindex&&
			!(inet_ifindex_loopback(ifindex)&&
			inet_address_is_local(&flow->local.address,bound_ifindex))
		)return -1;
		score+=1;
	}
	return score;
}

tcp_endpoint*tcp_lookup_exact(const inet_flow*flow,uint32_t ifindex){
	tcp_endpoint*endpoint,*found=NULL;
	spinlock_lock(&tcp_table_lock);
	for(endpoint=tcp_table[tcp_port_hash(flow->local.port)];endpoint;endpoint=endpoint->table_next){
		spinlock_lock(&endpoint->lock);
		if(tcp_exact_match_locked(endpoint,flow,ifindex))found=tcp_endpoint_get(endpoint);
		spinlock_unlock(&endpoint->lock);
		if(found)break;
	}
	spinlock_unlock(&tcp_table_lock);
	return found;
}

tcp_endpoint*tcp_lookup_listener(const inet_flow*flow,uint32_t ifindex){
	tcp_endpoint*endpoint,*best=NULL;
	size_t best_count=0,target=0,count=0;
	int score,best_score=-1;
	spinlock_lock(&tcp_table_lock);
	for(endpoint=tcp_table[tcp_port_hash(flow->local.port)];endpoint;endpoint=endpoint->table_next){
		spinlock_lock(&endpoint->lock);
		score=tcp_listener_score_locked(endpoint,flow,ifindex);
		spinlock_unlock(&endpoint->lock);
		if(score>best_score){
			best=endpoint;
			best_score=score;
			best_count=score>=0?1U:0U;
		}else if(score>=0&&score==best_score)best_count++;
	}
	if(best_count>1){
		target=tcp_flow_hash(flow,ifindex)%best_count;
		best=NULL;
		for(endpoint=tcp_table[tcp_port_hash(flow->local.port)];endpoint;endpoint=endpoint->table_next){
			spinlock_lock(&endpoint->lock);
			score=tcp_listener_score_locked(endpoint,flow,ifindex);
			spinlock_unlock(&endpoint->lock);
			if(score==best_score&&count++==target){
				best=endpoint;
				break;
			}
		}
	}
	if(best)tcp_endpoint_get(best);
	spinlock_unlock(&tcp_table_lock);
	return best;
}

size_t tcp_parse_mss(const uint8_t*options,size_t length,size_t fallback){
	size_t offset=0;
	while(offset<length){
		uint8_t kind=options[offset],option_length;
		uint16_t value;
		if(kind==TCPOPT_EOL)break;
		if(kind==TCPOPT_NOP){
			offset++;
			continue;
		}
		if(length-offset<2||(option_length=options[offset+1])<2||option_length>length-offset)break;
		if(kind==TCPOPT_MAXSEG&&option_length==TCPOLEN_MAXSEG){
			memcpy(&value,options+offset+2,sizeof(value));
			value=ntohs(value);
			if(value)return value;
		}
		offset+=option_length;
	}
	return fallback;
}

uint8_t tcp_parse_window_scale(const uint8_t*options,size_t length){
	size_t offset=0;
	while(offset<length){
		uint8_t kind=options[offset],option_length;
		if(kind==TCPOPT_EOL)break;
		if(kind==TCPOPT_NOP){
			offset++;
			continue;
		}
		if(length-offset<2||(option_length=options[offset+1])<2||option_length>length-offset)break;
		if(kind==TCPOPT_WINDOW&&option_length==TCPOLEN_WINDOW)
			return (uint8_t)MIN(options[offset+2],TCP_MAX_WINSHIFT);
		offset+=option_length;
	}
	return UINT8_MAX;
}
