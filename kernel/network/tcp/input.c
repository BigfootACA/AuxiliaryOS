#include "tcp-private.h"
#include<kernel/ns/capable.h>

static size_t tcp_rx_chunk_length(const tcp_rx_chunk*chunk){
	return chunk&&chunk->length>=chunk->offset?
		chunk->length-chunk->offset:0;
}

static bool tcp_rx_room_locked(
	const tcp_endpoint*endpoint,const tcp_rx_chunk*chunk,size_t length
){
	size_t bytes,charge;
	if(unlikely(!endpoint||!chunk||!length))return false;
	if(
		endpoint->receive_bytes>endpoint->receive_limit||
		endpoint->out_of_order_bytes>endpoint->receive_limit-endpoint->receive_bytes
	)return false;
	bytes=endpoint->receive_bytes+endpoint->out_of_order_bytes;
	if(length>endpoint->receive_limit-bytes)return false;
	if(
		endpoint->receive_charge>endpoint->receive_limit||
		endpoint->out_of_order_charge>endpoint->receive_limit-endpoint->receive_charge
	)return false;
	charge=endpoint->receive_charge+endpoint->out_of_order_charge;
	return chunk->charge<=endpoint->receive_limit-charge;
}

static bool tcp_rx_prune_locked(tcp_endpoint *endpoint, const tcp_rx_chunk *incoming,
				size_t length, list_queue *pruned)
{
	bool removed = false;

	/* Do not discard queued data if the incoming allocation still cannot fit. */
	if (endpoint->receive_charge > endpoint->receive_limit ||
	    incoming->charge > endpoint->receive_limit - endpoint->receive_charge)
		return false;
	while (endpoint->out_of_order.tail && !tcp_rx_room_locked(endpoint, incoming, length)) {
		container_val(chunk, endpoint->out_of_order.tail, tcp_rx_chunk, node);

		list_queue_remove(&endpoint->out_of_order, &chunk->node);
		endpoint->out_of_order_bytes -= tcp_rx_chunk_length(chunk);
		endpoint->out_of_order_charge -= chunk->charge;
		if (endpoint->out_of_order_chunks)
			endpoint->out_of_order_chunks--;
		list_queue_push(pruned, &chunk->node);
		removed = true;
	}
	if (removed) {
		endpoint->duplicate_sack_valid = false;
		endpoint->duplicate_sack = (tcp_sack_block) { 0 };
	}
	return removed;
}

void tcp_input_account_locked(tcp_endpoint*endpoint,size_t payload){
	if(endpoint->segments_in<UINT32_MAX)endpoint->segments_in++;
	if(payload&&endpoint->data_segments_in<UINT32_MAX)
		endpoint->data_segments_in++;
}

void tcp_receive_mss_reset_locked(tcp_endpoint*endpoint){
	if(!endpoint)return;
	endpoint->receive_mss=MAX(
		(size_t)1,MIN(endpoint->local_mss,(size_t)TCP_MSS_DEFAULT)
	);
	endpoint->receive_last_segment=0;
}

void tcp_receive_mss_update_locked(
	tcp_endpoint*endpoint,size_t payload,uint8_t flags
){
	size_t previous,limit,minimum,measured;
	if(!endpoint||!payload)return;
	if(!endpoint->receive_mss)tcp_receive_mss_reset_locked(endpoint);
	limit=MAX(endpoint->local_mss,(size_t)1);
	minimum=MIN(limit,(size_t)TCP_RECEIVE_MSS_MIN);
	measured=MIN(payload,limit);
	previous=endpoint->receive_last_segment;
	endpoint->receive_last_segment=0;
	if(payload>=endpoint->receive_mss){
		endpoint->receive_mss=measured;
		return;
	}
	if(
		payload>=minimum&&
		!(flags&(TH_FIN|TH_URG|TH_SYN|TH_PUSH))
	){
		endpoint->receive_last_segment=payload;
		if(payload==previous)endpoint->receive_mss=measured;
	}
}

void tcp_receive_rtt_reset_locked(tcp_endpoint*endpoint){
	if(!endpoint)return;
	endpoint->receive_rtt_sequence=0;
	endpoint->receive_rtt_started_ms=0;
	endpoint->receive_rtt_us=0;
	endpoint->receive_rtt_measure_active=false;
}

void tcp_receive_rtt_measure_locked(tcp_endpoint*endpoint,uint64_t now){
	uint64_t elapsed,sample;
	size_t window;
	if(!endpoint)return;
	if(
		endpoint->receive_rtt_measure_active&&
		tcp_seq_before(endpoint->rcv_nxt,endpoint->receive_rtt_sequence)
	)return;
	if(endpoint->receive_rtt_measure_active){
		elapsed=now>=endpoint->receive_rtt_started_ms?
			now-endpoint->receive_rtt_started_ms:0;
		sample=elapsed>UINT32_MAX/1000U?
			UINT32_MAX:MAX(elapsed,UINT64_C(1))*1000U;
		if(!endpoint->receive_rtt_us||sample<endpoint->receive_rtt_us)
			endpoint->receive_rtt_us=(uint32_t)sample;
	}
	window=tcp_receive_window_bytes_locked(endpoint);
	endpoint->receive_rtt_sequence=endpoint->rcv_nxt+
		(uint32_t)MIN(window,(size_t)UINT32_MAX);
	endpoint->receive_rtt_started_ms=now;
	endpoint->receive_rtt_measure_active=true;
}

static void tcp_rx_advance_account_locked(tcp_endpoint*endpoint,size_t length){
	endpoint->bytes_received_total=UINT64_MAX-length<endpoint->bytes_received_total?
		UINT64_MAX:endpoint->bytes_received_total+length;
}

static void tcp_rx_insert_before(
	list_queue*queue,list*before,list*item
){
	item->next=before;
	item->prev=before?before->prev:queue->tail;
	if(item->prev)item->prev->next=item;
	else queue->head=item;
	if(before)before->prev=item;
	else queue->tail=item;
	queue->count++;
}

static void tcp_sack_block_extend(
	tcp_sack_block*block,uint32_t left,uint32_t right
){
	if(!block||!tcp_seq_before(left,right))return;
	if(!tcp_seq_before(block->left,block->right)){
		*block=(tcp_sack_block){.left=left,.right=right};
		return;
	}
	if(tcp_seq_after(left,block->right)||tcp_seq_after(block->left,right))return;
	if(tcp_seq_before(left,block->left))block->left=left;
	if(tcp_seq_after(right,block->right))block->right=right;
}

size_t tcp_rx_queue_out_of_order_locked(
	tcp_endpoint*endpoint,tcp_rx_chunk*chunk,uint32_t sequence,size_t length,
	tcp_sack_block*duplicate
){
	list*node;
	if(duplicate)*duplicate=(tcp_sack_block){0};
	if(unlikely(
		!endpoint||!chunk||!length||length>UINT32_MAX||
		chunk->offset>chunk->length||length>chunk->length-chunk->offset||
		!tcp_seq_after(sequence,endpoint->rcv_nxt)
	))return 0;
	if (endpoint->out_of_order_chunks >= TCP_RX_OOO_CHUNKS_MAX)
		return 0;
	if(endpoint->out_of_order_segments<UINT32_MAX)
		endpoint->out_of_order_segments++;
	for(node=endpoint->out_of_order.head;node;node=node->next){
		container_val(existing,node,tcp_rx_chunk,node);
		size_t existing_length=tcp_rx_chunk_length(existing);
		uint32_t existing_end=existing->sequence+(uint32_t)existing_length;
		uint32_t end=sequence+(uint32_t)length;
		if(!tcp_seq_before(sequence,existing_end))continue;
		if(!tcp_seq_after(end,existing->sequence))break;
		if(!tcp_seq_before(sequence,existing->sequence)){
			size_t overlap=(size_t)(existing_end-sequence);
			tcp_sack_block_extend(
				duplicate,sequence,
				tcp_seq_before(end,existing_end)?end:existing_end
			);
			if(overlap>=length)return 0;
			chunk->offset+=overlap;
			sequence+=(uint32_t)overlap;
			length-=overlap;
			continue;
		}
		tcp_sack_block_extend(
			duplicate,existing->sequence,
			tcp_seq_before(end,existing_end)?end:existing_end
		);
		length=(size_t)(existing->sequence-sequence);
		break;
	}
	if(!length||!tcp_rx_room_locked(endpoint,chunk,length))return 0;
	chunk->sequence=sequence;
	chunk->length=chunk->offset+length;
	tcp_rx_insert_before(&endpoint->out_of_order,node,&chunk->node);
	endpoint->out_of_order_bytes+=length;
	endpoint->out_of_order_charge+=chunk->charge;
	endpoint->out_of_order_chunks++;
	if(!++endpoint->receive_sack_generation)
		endpoint->receive_sack_generation=1;
	chunk->sack_generation=endpoint->receive_sack_generation;
	return length;
}

static size_t tcp_rx_promote_limit_locked(
	tcp_endpoint*endpoint,bool limited,uint32_t limit
){
	size_t promoted=0;
	while(endpoint&&endpoint->out_of_order.head){
		tcp_rx_chunk*chunk;
		size_t length,stored_length;
		container_val(found,endpoint->out_of_order.head,tcp_rx_chunk,node);
		chunk=found;
		if(chunk->sequence!=endpoint->rcv_nxt)break;
		stored_length=tcp_rx_chunk_length(chunk);
		length=stored_length;
		if(unlikely(!length))break;
		if(limited){
			if(!tcp_seq_before(chunk->sequence,limit))break;
			if(tcp_seq_after(
				chunk->sequence+(uint32_t)length,limit
			))length=(size_t)(limit-chunk->sequence);
		}
		if(unlikely(!length))break;
		list_queue_remove(&endpoint->out_of_order,&chunk->node);
		endpoint->out_of_order_bytes-=stored_length;
		endpoint->out_of_order_charge-=chunk->charge;
		if (endpoint->out_of_order_chunks)
			endpoint->out_of_order_chunks--;
		chunk->length=chunk->offset+length;
		list_queue_push(&endpoint->receive,&chunk->node);
		endpoint->receive_bytes+=length;
		endpoint->receive_charge+=chunk->charge;
		tcp_rx_advance_account_locked(endpoint,length);
		endpoint->rcv_nxt+=(uint32_t)length;
		promoted+=length;
	}
	if(promoted)wait_queue_wake_all(&endpoint->read_wait);
	return promoted;
}

size_t tcp_rx_promote_locked(tcp_endpoint*endpoint){
	return tcp_rx_promote_limit_locked(endpoint,false,0);
}

bool tcp_parse_sack_permitted(const uint8_t*options,size_t length){
	size_t offset=0;
	while(offset<length){
		uint8_t kind=options[offset],option_length;
		if(kind==TCPOPT_EOL)break;
		if(kind==TCPOPT_NOP){
			offset++;
			continue;
		}
		if(length-offset<2||(option_length=options[offset+1])<2||option_length>length-offset)break;
		if(kind==TCPOPT_SACK_PERMITTED&&option_length==TCPOLEN_SACK_PERMITTED)
			return true;
		offset+=option_length;
	}
	return false;
}

size_t tcp_parse_sack_blocks(
	const uint8_t*options,size_t length,tcp_sack_block*blocks,size_t capacity
){
	size_t offset=0;
	if(!options||!blocks||!capacity)return 0;
	while(offset<length){
		uint8_t kind=options[offset],option_length;
		if(kind==TCPOPT_EOL)break;
		if(kind==TCPOPT_NOP){
			offset++;
			continue;
		}
		if(length-offset<2||(option_length=options[offset+1])<2||option_length>length-offset)break;
		if(
			kind==TCPOPT_SACK&&option_length>=TCP_SACK_OPTION_BASE+TCP_SACK_BLOCK_LENGTH&&
			!((option_length-TCP_SACK_OPTION_BASE)%TCP_SACK_BLOCK_LENGTH)
		){
			size_t count=MIN(
				(size_t)(option_length-TCP_SACK_OPTION_BASE)/TCP_SACK_BLOCK_LENGTH,
				capacity
			);
			for(size_t i=0;i<count;i++){
				uint32_t left,right;
				memcpy(
					&left,options+offset+TCP_SACK_OPTION_BASE+
						i*TCP_SACK_BLOCK_LENGTH,sizeof(left)
				);
				memcpy(
					&right,options+offset+TCP_SACK_OPTION_BASE+
						i*TCP_SACK_BLOCK_LENGTH+sizeof(left),sizeof(right)
				);
				blocks[i]=(tcp_sack_block){
					.left=ntohl(left),
					.right=ntohl(right),
				};
			}
			return count;
		}
		offset+=option_length;
	}
	return 0;
}

void tcp_dsack_record_locked(
	tcp_endpoint*endpoint,uint32_t left,uint32_t right
){
	if(!endpoint||!endpoint->sack_enabled||!tcp_seq_before(left,right))return;
	if(!++endpoint->duplicate_sack_generation)
		endpoint->duplicate_sack_generation=1;
	endpoint->duplicate_sack=(tcp_sack_block){.left=left,.right=right};
	endpoint->duplicate_sack_valid=true;
}

typedef struct tcp_sack_candidate{
	tcp_sack_block block;
	uint32_t generation;
}tcp_sack_candidate;

static bool tcp_sack_generation_after(uint32_t first,uint32_t second){
	return (int32_t)(first-second)>0;
}

static void tcp_sack_candidate_insert(
	tcp_sack_candidate*candidates,size_t*count,size_t capacity,
	const tcp_sack_block*block,uint32_t generation
){
	size_t current,position=0;
	if(!candidates||!count||!capacity||!block)return;
	current=*count;
	while(position<current){
		if(!tcp_sack_generation_after(candidates[position].generation,generation))break;
		position++;
	}
	if(position>=capacity)return;
	if(current<capacity)current++;
	for(size_t index=current-1U;index>position;index--)
		candidates[index]=candidates[index-1U];
	candidates[position]=(tcp_sack_candidate){
		.block=*block,
		.generation=generation,
	};
	*count=current;
}

size_t tcp_sack_blocks_locked(
	tcp_endpoint*endpoint,tcp_sack_block*blocks,size_t capacity,
	uint32_t*generation
){
	const list*node;
	tcp_sack_candidate candidates[TCP_SACK_BLOCK_MAX]={0};
	tcp_sack_block current={0};
	size_t candidate_count=0,count=0,ordinary_capacity;
	uint32_t current_generation=0;
	bool current_valid=false;
	if(generation)*generation=0;
	if(!endpoint||!blocks||!capacity||!endpoint->sack_enabled)return 0;
	if(endpoint->duplicate_sack_valid){
		blocks[count++]=endpoint->duplicate_sack;
		if(generation)*generation=endpoint->duplicate_sack_generation;
	}
	ordinary_capacity=MIN(
		capacity-count,(size_t)TCP_SACK_BLOCK_MAX-count
	);
	if(!ordinary_capacity)return count;
	for(node=endpoint->out_of_order.head;node;node=node->next){
		container_val(chunk,node,tcp_rx_chunk,node);
		size_t length=tcp_rx_chunk_length(chunk);
		uint32_t right=chunk->sequence+(uint32_t)length;
		if(!length)continue;
		if(current_valid&&!tcp_seq_after(chunk->sequence,current.right)){
			if(tcp_seq_after(right,current.right))current.right=right;
			if(tcp_sack_generation_after(chunk->sack_generation,current_generation))
				current_generation=chunk->sack_generation;
			continue;
		}
		if(current_valid)tcp_sack_candidate_insert(
			candidates,&candidate_count,ordinary_capacity,
			&current,current_generation
		);
		current=(tcp_sack_block){
			.left=chunk->sequence,
			.right=right,
		};
		current_generation=chunk->sack_generation;
		current_valid=true;
	}
	if(current_valid)tcp_sack_candidate_insert(
		candidates,&candidate_count,ordinary_capacity,
		&current,current_generation
	);
	for(size_t index=0;index<candidate_count;index++)
		blocks[count++]=candidates[index].block;
	return count;
}

static bool tcp_sack_is_dsack(
	uint32_t acknowledgement,const tcp_sack_block*blocks,size_t count
){
	if(!blocks||!count||!tcp_seq_before(blocks[0].left,blocks[0].right))
		return false;
	if(tcp_seq_before(blocks[0].left,acknowledgement))return true;
	return count>1&&!tcp_seq_before(blocks[0].left,blocks[1].left)&&
		!tcp_seq_after(blocks[0].right,blocks[1].right);
}

size_t tcp_sack_update_locked(
	tcp_endpoint*endpoint,uint32_t acknowledgement,
	const tcp_sack_block*blocks,size_t count
){
	uint32_t highest_sacked=0;
	uint32_t reordering_sequence=0;
	size_t marked=0;
	bool reordering=false;
	if(!endpoint||!blocks||!count||!endpoint->sack_enabled)return 0;
	uint32_t sent=tcp_sent_sequence_locked(endpoint);
	bool had_sacked=tcp_highest_sacked_locked(endpoint,&highest_sacked);
	count=MIN(count,(size_t)TCP_SACK_BLOCK_MAX);
	if(tcp_sack_is_dsack(acknowledgement,blocks,count)){
		uint32_t length=blocks[0].right-blocks[0].left;
		size_t mss=tcp_effective_mss_locked(endpoint);
		uint64_t duplicates=((uint64_t)length+mss-1U)/mss;
		endpoint->dsack_dups=(uint32_t)MIN(
			(uint64_t)endpoint->dsack_dups+duplicates,(uint64_t)UINT32_MAX
		);
	}
	for(size_t i=0;i<count;i++){
		const tcp_sack_block*block=&blocks[i];
		list*node;
		if(
			!tcp_seq_after(block->left,acknowledgement)||
			!tcp_seq_after(block->right,block->left)||
			tcp_seq_after(block->right,sent)
		)continue;
		for(node=endpoint->retransmit.head;node;node=node->next){
			container_val(segment,node,tcp_tx_segment,node);
			if(
				!segment->payload_length||
				segment->acknowledged_payload>=segment->payload_length||
				segment->sacked
			)continue;
			size_t remaining=segment->payload_length-
				segment->acknowledged_payload;
			uint32_t left=segment->sequence+
				(has_bit(segment->flags,TH_SYN)?1U:0U)+
				(uint32_t)segment->acknowledged_payload;
			uint32_t right=left+(uint32_t)remaining;
			if(
				!tcp_seq_after(block->left,left)&&
				!tcp_seq_before(block->right,right)
			){
				if(
					!segment->retransmitted&&had_sacked&&
					tcp_seq_before(left,highest_sacked)
				){
					if(!reordering||tcp_seq_before(left,reordering_sequence))
						reordering_sequence=left;
					reordering=true;
				}
				tcp_segment_delivered_locked(endpoint,segment);
				segment->sacked=true;
				endpoint->sacked_bytes+=remaining;
				marked++;
			}
		}
	}
	if(reordering)tcp_reordering_record_locked(
		endpoint,reordering_sequence,highest_sacked
	);
	return marked;
}

static uint32_t tcp_receive_sequence_locked(const tcp_endpoint*endpoint){
	if(endpoint&&endpoint->receive.head){
		container_val(chunk,endpoint->receive.head,tcp_rx_chunk,node);
		return chunk->sequence;
	}
	return endpoint?endpoint->rcv_nxt:0;
}

static void tcp_urgent_capture_locked(
	tcp_endpoint*endpoint,uint32_t sequence,const uint8_t*data,size_t length
){
	if(
		!endpoint||endpoint->urgent_data!=TCP_URG_NOTYET||!data||!length||
		tcp_seq_before(endpoint->urgent_sequence,sequence)||
		!tcp_seq_before(endpoint->urgent_sequence,sequence+(uint32_t)length)
	)return;
	endpoint->urgent_data=TCP_URG_VALID|
		data[(uint32_t)(endpoint->urgent_sequence-sequence)];
	wait_queue_wake_all(&endpoint->read_wait);
}

void tcp_urgent_update_locked(
	tcp_endpoint*endpoint,uint32_t sequence,uint16_t pointer,
	const uint8_t*data,size_t length
){
	uint32_t copied,urgent_sequence;
	bool newer;
	if(unlikely(!endpoint))return;
	urgent_sequence=sequence+(pointer?(uint32_t)pointer-1U:0U);
	copied=tcp_receive_sequence_locked(endpoint);
	newer=!tcp_seq_before(urgent_sequence,copied)&&
		(!endpoint->urgent_data||tcp_seq_after(
			urgent_sequence,endpoint->urgent_sequence
		));
	if(newer){
		endpoint->urgent_sequence=urgent_sequence;
		endpoint->urgent_data=TCP_URG_NOTYET;
	}
	tcp_urgent_capture_locked(endpoint,sequence,data,length);
}

bool tcp_urgent_at_mark_locked(const tcp_endpoint*endpoint){
	return endpoint&&endpoint->urgent_data&&
		endpoint->urgent_sequence==tcp_receive_sequence_locked(endpoint);
}

bool tcp_reset_acceptable_locked(
	const tcp_endpoint*endpoint,uint32_t sequence
){
	const list*node;
	uint32_t rightmost=0;
	bool found=false;
	if(!endpoint)return false;
	if(sequence==endpoint->rcv_nxt)return true;
	if(
		sequence==endpoint->rcv_nxt-1U&&
		(endpoint->state==TCP_CLOSE_WAIT||endpoint->state==TCP_LAST_ACK||
		endpoint->state==TCP_CLOSING)
	)return true;
	if(!endpoint->sack_enabled)return false;
	for(node=endpoint->out_of_order.head;node;node=node->next){
		container_val(chunk,node,tcp_rx_chunk,node);
		size_t length=tcp_rx_chunk_length(chunk);
		uint32_t right=chunk->sequence+(uint32_t)length;
		if(length&&(!found||tcp_seq_after(right,rightmost))){
			rightmost=right;
			found=true;
		}
	}
	return found&&sequence==rightmost;
}

int tcp_send_reset(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,size_t sequence_length
){
	uint8_t hop_limit=flow&&flow->local.address.family==AF_INET6?64:IPDEFTTL;
	if(has_bit(flags,TH_RST))return 0;
	if(has_bit(flags,TH_ACK))return tcp_control_output(
		flow,acknowledgement,0,TH_RST,0,0,hop_limit,false
	);
	return tcp_control_output(
		flow,0,sequence+(uint32_t)sequence_length,TH_RST|TH_ACK,
		0,0,hop_limit,false
	);
}

bool tcp_ack_schedule_locked(
	tcp_endpoint*endpoint,uint8_t flags,bool accepted_data,
	bool out_of_order,bool promoted_data
){
	bool immediate=has_bit(flags,TH_FIN)||!accepted_data||
		endpoint->quickack||endpoint->ack_pending||out_of_order||
		promoted_data||endpoint->out_of_order.head;
	if(immediate){
		if(endpoint->quickack&&accepted_data&&!out_of_order)
			endpoint->quickack--;
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
		return true;
	}
	endpoint->ack_pending=true;
	endpoint->ack_deadline=timer_read_milliseconds()+
		tcp_delayed_ack_timeout_locked(endpoint);
	wait_queue_wake(&tcp_timer_wait);
	return false;
}

/*
 * Whether to answer a segment that is not acceptable. One that is empty may be
 * the answer to one of ours, and two ends that see each other out of place
 * would go on forever: answer such only so often, as Linux does.
 */
static bool tcp_answer_ack_locked(tcp_endpoint*endpoint,uint64_t now,bool empty){
	if(!empty)return true;
	if(endpoint->answer_ack_ms&&now-endpoint->answer_ack_ms<TCP_ANSWER_ACK_MS)return false;
	endpoint->answer_ack_ms=now?:1U;
	return true;
}

int tcp_input_endpoint(
	tcp_endpoint*endpoint,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t peer_mss,uint8_t peer_wscale,
	bool peer_sack_permitted,
	const tcp_sack_block*peer_sack_blocks,size_t peer_sack_count,
	uint16_t urgent_pointer,const uint8_t*data,size_t data_length,size_t gro_size
){
	tcp_rx_chunk*chunk=NULL;
	tcp_tx_segment*retransmit=NULL;
	list_queue retired=list_queue_initiator;
	list_queue discarded=list_queue_initiator;
	list_queue pruned = list_queue_initiator;
	list*discarded_node;
	inet_flow flow;
	uint32_t ack_sequence=0,ack_send_sequence=0,sack_generation=0;
	uint32_t fin_sequence=sequence+(uint32_t)data_length;
	size_t wire_data_length=data_length;
	uint16_t receive_window=0;
	uint8_t hop_limit=0;
	tcp_sack_block sack_blocks[TCP_SACK_BLOCK_MAX];
	size_t sack_count=0;
	bool dont_route=false,send_ack=false,send_reset=false;
	bool close_now=false,accept_child=false;
	bool accepted_data=false,duplicate_ack=false,out_of_order=false;
	bool flush_nagle=false,promoted_data=false;
	bool empty=!data_length&&!has_bit(flags,TH_FIN);
	uint64_t now=timer_read_milliseconds();
	int abort_error=0,r=0;
	if(data_length){
		if(unlikely(data_length>SIZE_MAX-sizeof(*chunk)))return SETERR(ENOMEM);
		chunk=malloc(sizeof(*chunk)+data_length);
		if(unlikely(!chunk)){
			spinlock_lock(&endpoint->lock);
			tcp_input_account_locked(endpoint,wire_data_length);
			spinlock_unlock(&endpoint->lock);
			return SETERR(ENOMEM);
		}
		chunk->charge=sizeof(*chunk)+data_length;
		chunk->offset=0;
		chunk->length=data_length;
		memcpy(chunk->data,data,data_length);
	}
	spinlock_lock(&endpoint->lock);
	flow=endpoint->flow;
	hop_limit=endpoint->hop_limit;
	dont_route=endpoint->dont_route;
	tcp_input_account_locked(endpoint,wire_data_length);
	if(
		endpoint->closed||endpoint->state==TCP_CLOSE||endpoint->state==TCP_LISTEN
	)goto unlock;
	if(endpoint->state==TCP_SYN_SENT){
		bool ack_set=has_bit(flags,TH_ACK);
		bool ack_acceptable=ack_set&&acknowledgement==tcp_sent_sequence_locked(endpoint);
		if(ack_set&&!ack_acceptable){
			if(!has_bit(flags,TH_RST))send_reset=true;
			goto unlock;
		}
		if(has_bit(flags,TH_RST)){
			if(ack_acceptable)abort_error=ECONNREFUSED;
			goto unlock;
		}
		if(!has_bit(flags,TH_SYN)||!ack_acceptable)goto unlock;
		endpoint->irs=sequence;
		endpoint->rcv_nxt=sequence+1U;
		endpoint->peer_mss = MAX((size_t)TCP_RECEIVE_MSS_MIN, peer_mss);
		tcp_ack_update_locked(
			endpoint,sequence,acknowledgement,window,&retired,&close_now,NULL
		);
		endpoint->snd_wscale=peer_wscale<=TCP_MAX_WINSHIFT?peer_wscale:0;
		endpoint->window_scale_enabled=peer_wscale<=TCP_MAX_WINSHIFT;
		endpoint->sack_enabled=peer_sack_permitted;
		endpoint->state=TCP_ESTABLISHED;
		tcp_receive_mss_reset_locked(endpoint);
		tcp_receive_rtt_reset_locked(endpoint);
		tcp_congestion_reset_locked(endpoint);
		endpoint->last_data_sent_ms=now;
		endpoint->last_data_received_ms=now;
		endpoint->last_ack_received_ms=now;
		tcp_keepalive_touch_locked(endpoint,now);
		endpoint->connect_ready=true;
		tcp_owner_state_locked(endpoint,SOCKET_CONNECTED);
		tcp_wake_all_locked(endpoint);
		send_ack=true;
		goto snapshot_ack;
	}
	if(has_bit(flags,TH_RST)){
		if(tcp_reset_acceptable_locked(endpoint,sequence)){
			abort_error=ECONNRESET;
			goto unlock;
		}
		if(tcp_sequence_in_receive_window_locked(endpoint,sequence)){
			send_ack=tcp_answer_ack_locked(endpoint,now,true);
			goto snapshot_ack;
		}
		goto unlock;
	}
	if(endpoint->state==TCP_SYN_RECV){
		if(has_bit(flags,TH_SYN)){
			if(!tcp_answer_ack_locked(endpoint,now,true))goto unlock;
			if(!has_bit(flags,TH_ACK)&&sequence==endpoint->irs&&endpoint->retransmit.head){
				container_val(
					segment,endpoint->retransmit.head,tcp_tx_segment,node
				);
				tcp_retransmit_account_locked(endpoint,segment);
				retransmit=tcp_tx_get(segment);
				goto unlock;
			}
			send_ack=true;
			goto snapshot_ack;
		}
		if(!has_bit(flags,TH_ACK)||acknowledgement!=tcp_sent_sequence_locked(endpoint)||sequence!=endpoint->rcv_nxt)goto unlock;
		tcp_ack_update_locked(
			endpoint,sequence,acknowledgement,window,&retired,&close_now,NULL
		);
		endpoint->state=TCP_ESTABLISHED;
		tcp_receive_mss_reset_locked(endpoint);
		tcp_receive_rtt_reset_locked(endpoint);
		tcp_congestion_reset_locked(endpoint);
		endpoint->last_data_sent_ms=now;
		endpoint->last_ack_received_ms=now;
		tcp_keepalive_touch_locked(endpoint,now);
		if(endpoint->defer_accept_retries){
			uint64_t timeout=(uint64_t)tcp_defer_accept_seconds(
				endpoint->defer_accept_retries
			)*1000U;
			endpoint->defer_accept_pending=true;
			endpoint->defer_deadline=timer_read_milliseconds()+timeout;
			wait_queue_wake(&tcp_timer_wait);
		}else accept_child=true;
		tcp_wake_all_locked(endpoint);
	}
	if(endpoint->state==TCP_TIME_WAIT&&has_bit(flags,TH_FIN)&&sequence+(uint32_t)data_length+1U==endpoint->rcv_nxt){
		endpoint->state_deadline=timer_read_milliseconds()+TCP_TIME_WAIT_MS;
		wait_queue_wake(&tcp_timer_wait);
		send_ack=true;
		goto snapshot_ack;
	}
	/* RFC 5961: challenge an unexpected SYN in a synchronized state. */
	if(has_bit(flags,TH_SYN)){
		send_ack=tcp_answer_ack_locked(endpoint,now,true);
		goto snapshot_ack;
	}
	out_of_order=tcp_seq_after(sequence,endpoint->rcv_nxt);
	if(out_of_order&&!tcp_sequence_in_receive_window_locked(endpoint,sequence)){
		send_ack=tcp_answer_ack_locked(endpoint,now,empty);
		goto snapshot_ack;
	}
	if(out_of_order)send_ack=!empty;
	else if(tcp_seq_before(sequence,endpoint->rcv_nxt)){
		size_t sequence_space=data_length+
			(has_bit(flags,TH_FIN)?1U:0U);
		uint32_t duplicate=endpoint->rcv_nxt-sequence;
		size_t duplicate_data=MIN((size_t)duplicate,data_length);
		if(duplicate_data)tcp_dsack_record_locked(
			endpoint,sequence,sequence+(uint32_t)duplicate_data
		);
		if((size_t)duplicate>=sequence_space||duplicate>data_length){
			send_ack=tcp_answer_ack_locked(endpoint,now,empty);
			goto snapshot_ack;
		}
		if(chunk)chunk->offset+=(size_t)duplicate;
		data_length-=(size_t)duplicate;
	}
	if(!has_bit(flags,TH_ACK)){
		goto unlock;
	}
	/* RFC 5961: of data never sent, or older than any window the peer had. */
	if(
		tcp_seq_after(acknowledgement,tcp_sent_sequence_locked(endpoint))||
		tcp_seq_before(acknowledgement,endpoint->snd_una-(TCP_MAXWIN<<endpoint->snd_wscale))
	){
		send_ack=tcp_answer_ack_locked(endpoint,now,true);
		goto snapshot_ack;
	}
	/* An old one says nothing, but data held back until now comes with one. */
	if(empty&&tcp_seq_before(acknowledgement,endpoint->snd_una))goto snapshot_ack;
	if(wire_data_length)
		tcp_receive_mss_update_locked(endpoint,gro_size?:wire_data_length,flags);
	endpoint->last_ack_received_ms=now;
	if(has_bit(flags,TH_URG))tcp_urgent_update_locked(
		endpoint,sequence,urgent_pointer,data,wire_data_length
	);
	else tcp_urgent_capture_locked(endpoint,sequence,data,wire_data_length);
	duplicate_ack=tcp_duplicate_ack_locked(
		endpoint,sequence,acknowledgement,flags,window,data_length
	);
	(void)tcp_sack_update_locked(
		endpoint,acknowledgement,peer_sack_blocks,peer_sack_count
	);
	tcp_keepalive_touch_locked(endpoint,now);
	tcp_ack_update_locked(
		endpoint,sequence,acknowledgement,window,&retired,&close_now,
		&retransmit
	);
	if(duplicate_ack)
		retransmit=tcp_duplicate_ack_update_locked(endpoint);
	if(data_length||has_bit(flags,TH_FIN)){
		size_t receive_window, sequence_offset, accepted_length;
		bool fin_acceptable;
		bool receive_state = !endpoint->peer_fin &&
			(endpoint->state == TCP_ESTABLISHED ||
			endpoint->state == TCP_FIN_WAIT1 ||
			endpoint->state == TCP_FIN_WAIT2);

		/* Reclaim later data before a zero window can reject its missing prefix. */
		if (receive_state && !endpoint->read_shutdown && !out_of_order && data_length &&
		    tcp_rx_prune_locked(endpoint, chunk, data_length, &pruned))
			send_ack = true;
		receive_window = tcp_receive_window_bytes_locked(endpoint);
		sequence_offset = out_of_order ? (size_t)(sequence - endpoint->rcv_nxt) : 0;
		accepted_length = sequence_offset < receive_window ?
			MIN(data_length, receive_window - sequence_offset) : 0;
		fin_acceptable = !out_of_order && has_bit(flags, TH_FIN) &&
			accepted_length == data_length && accepted_length < receive_window;
		if(accepted_length&&endpoint->read_shutdown&&(endpoint->released||endpoint->state!=TCP_ESTABLISHED)){
			send_reset=true;
			abort_error=ECONNRESET;
			goto unlock;
		}
		if(!receive_state){
			send_ack=true;
			goto snapshot_ack;
		}
		if(accepted_length&&out_of_order){
			tcp_sack_block duplicate={0};
			size_t queued=tcp_rx_queue_out_of_order_locked(
				endpoint,chunk,sequence,accepted_length,&duplicate
			);
			if(tcp_seq_before(duplicate.left,duplicate.right))
				tcp_dsack_record_locked(endpoint,duplicate.left,duplicate.right);
			if(queued){
				accepted_data=true;
				chunk=NULL;
			}
		}else if(accepted_length){
			if(endpoint->out_of_order.head){
				container_val(
					first,endpoint->out_of_order.head,tcp_rx_chunk,node
				);
				accepted_length=MIN(
					accepted_length,(size_t)(first->sequence-endpoint->rcv_nxt)
				);
			}
			if(accepted_length&&tcp_rx_room_locked(endpoint,chunk,accepted_length)){
				chunk->sequence=endpoint->rcv_nxt;
				chunk->length=chunk->offset+accepted_length;
				list_queue_push(&endpoint->receive,&chunk->node);
				endpoint->receive_bytes+=accepted_length;
				endpoint->receive_charge+=chunk->charge;
				tcp_rx_advance_account_locked(endpoint,accepted_length);
				endpoint->rcv_nxt+=(uint32_t)accepted_length;
				accepted_data=true;
				chunk=NULL;
				promoted_data=tcp_rx_promote_limit_locked(
					endpoint,has_bit(flags,TH_FIN),fin_sequence
				)!=0;
				wait_queue_wake_all(&endpoint->read_wait);
			}
		}
		if(
			fin_acceptable&&(!data_length||accepted_data)&&
			endpoint->rcv_nxt==fin_sequence
		){
			endpoint->rcv_nxt++;
			endpoint->peer_fin=true;
			discarded=endpoint->out_of_order;
			endpoint->out_of_order=(list_queue)list_queue_initiator;
			endpoint->out_of_order_bytes=0;
			endpoint->out_of_order_charge=0;
			endpoint->out_of_order_chunks = 0;
			wait_queue_wake_all(&endpoint->read_wait);
			switch(endpoint->state){
				case TCP_ESTABLISHED:endpoint->state=TCP_CLOSE_WAIT;break;
				case TCP_FIN_WAIT1:
					if(endpoint->fin_acked)
						tcp_enter_time_wait_locked(endpoint);
					else endpoint->state=TCP_CLOSING;
					break;
				case TCP_FIN_WAIT2:tcp_enter_time_wait_locked(endpoint);break;
				default:break;
			}
		}
		if(
			endpoint->defer_accept_pending&&
			((accepted_data&&!out_of_order)||endpoint->peer_fin)
		){
			endpoint->defer_accept_pending=false;
			endpoint->defer_deadline=0;
			accept_child=true;
		}
		if(accepted_data&&!out_of_order){
			endpoint->last_data_received_ms=now;
			tcp_receive_rtt_measure_locked(endpoint,now);
		}
		if(tcp_ack_schedule_locked(
			endpoint,flags,accepted_data,out_of_order,promoted_data
		))send_ack=true;
	}
	snapshot_ack:
	flush_nagle=tcp_nagle_flush_ready_locked(endpoint);
	if(send_ack){
		endpoint->ack_pending=false;
		endpoint->ack_deadline=0;
		ack_sequence=endpoint->rcv_nxt;
		ack_send_sequence=tcp_acceptable_sequence_locked(endpoint);
		receive_window=tcp_receive_window_locked(endpoint);
		flow=endpoint->flow;
		hop_limit=endpoint->hop_limit;
		dont_route=endpoint->dont_route;
		sack_count=tcp_sack_blocks_locked(
			endpoint,sack_blocks,ARRAY_SIZE(sack_blocks),&sack_generation
		);
	}
	unlock:
	spinlock_unlock(&endpoint->lock);
	if(chunk)free(chunk);
	while ((discarded_node = list_queue_pop(&pruned)))
		list_queue_push(&discarded, discarded_node);
	while((discarded_node=list_queue_pop(&discarded))){
		container_val(discarded_chunk,discarded_node,tcp_rx_chunk,node);
		tcp_rx_free(discarded_chunk);
	}
	tcp_tx_retired_put(&retired);
	if(abort_error){
		if(retransmit){
			tcp_tx_put(retransmit);
			retransmit=NULL;
		}
		tcp_endpoint_abort(endpoint,abort_error);
		if(!send_reset)return 0;
		r=tcp_send_reset(
			&flow,sequence,acknowledgement,flags,
			data_length+(has_bit(flags,TH_SYN)?1U:0U)+
				(has_bit(flags,TH_FIN)?1U:0U)
		);
		return r;
	}
	if(send_reset)return tcp_send_reset(
		&flow,sequence,acknowledgement,flags,
		data_length+(has_bit(flags,TH_SYN)?1U:0U)+
			(has_bit(flags,TH_FIN)?1U:0U)
	);
	if(accept_child&&!tcp_child_accept_ready(endpoint)){
		bool pending;
		spinlock_lock(&endpoint->lock);
		pending=endpoint->on_syn_queue;
		spinlock_unlock(&endpoint->lock);
		if(pending)tcp_endpoint_abort(endpoint,ECONNABORTED);
		return 0;
	}
	if(retransmit){
		r=tcp_retransmit_output(endpoint,retransmit);
		tcp_tx_put(retransmit);
	}
	if(flush_nagle&&!r)r=tcp_flush_nagle(endpoint);
	if(send_ack){
		int ack_result=tcp_control_output_sack(
			&flow,ack_send_sequence,ack_sequence,receive_window,
			sack_blocks,sack_count,hop_limit,dont_route
		);
		if(!ack_result)
			tcp_control_ack_sent(endpoint,ack_sequence,sack_generation);
		else{
			tcp_ack_output_failed(endpoint,ack_sequence,ack_result);
			if(!r&&!tcp_output_error_retryable(ack_result))r=ack_result;
		}
	}
	if(close_now){
		(void)tcp_child_unlink(endpoint);
		tcp_table_remove(endpoint);
	}
	if(r)return SETERR(r);
	return 0;
}

int tcp_segment_output(
	const inet_flow*flow,const tcp_tx_segment*segment,uint8_t hop_limit,
	bool nonblock,bool dont_route
){
	inet_flow selected;
	inet_route route;
	struct tcphdr header;
	const uint8_t*data;
	size_t header_length,max_payload,offset=0;
	int r;
	if(unlikely(!flow||!segment))RET(EINVAL);
	r=inet_flow_output(
		flow,IPPROTO_TCP,segment->packet,segment->length,hop_limit,
		nonblock,false,dont_route
	);
	if(r!=EMSGSIZE||!segment->payload_length||(segment->flags&(TH_SYN|TH_URG)))return r;
	selected=*flow;
	if(inet_flow_route(&selected,&route,dont_route)!=0)return errno?:r;
	if(route.transport_mtu<=TCP_HEADER_MIN||segment->length<=route.transport_mtu)return r;
	header_length=segment->length-segment->payload_length;
	if(unlikely(header_length<TCP_HEADER_MIN||header_length>segment->length))
		return r;
	memcpy(&header,segment->packet,sizeof(header));
	data=segment->packet+header_length;
	max_payload=route.transport_mtu-TCP_HEADER_MIN;
	while(offset<segment->payload_length){
		tcp_tx_segment*part;
		size_t take=MIN(segment->payload_length-offset,max_payload);
		uint8_t flags=segment->flags;
		if(offset+take<segment->payload_length)flags&=~(TH_FIN|TH_PUSH);
		part=tcp_segment_new(
			&selected,segment->sequence+(uint32_t)offset,
			ntohl(header.ack_seq),flags,ntohs(header.window),0,
			data+offset,take
		);
		if(unlikely(!part))return errno?:ENOMEM;
		r=inet_flow_output(
			&selected,IPPROTO_TCP,part->packet,part->length,hop_limit,
			nonblock,false,dont_route
		);
		tcp_tx_put(part);
		if(r)return r;
		offset+=take;
	}
	return 0;
}

/* Send a queued segment, which counts as sent from here on. */
int tcp_tx_output(
	tcp_endpoint*endpoint,const inet_flow*flow,tcp_tx_segment*segment,
	uint8_t hop_limit,bool nonblock,bool dont_route
){
	if(unlikely(!endpoint||!segment))RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	segment->output_begun=true;
	spinlock_unlock(&endpoint->lock);
	return tcp_segment_output(flow,segment,hop_limit,nonblock,dont_route);
}

int tcp_retransmit_snapshot(
	tcp_endpoint*endpoint,const tcp_tx_segment*segment,
	tcp_tx_segment**copy,inet_flow*flow,uint8_t*hop_limit,bool*dont_route
){
	const uint8_t*data;
	uint32_t sequence;
	uint32_t acknowledgement;
	uint16_t window;
	uint8_t flags,window_scale;
	size_t header_length,payload_offset=0,payload_length,mss;
	if(unlikely(
		!endpoint||!segment||!copy||!flow||!hop_limit||!dont_route
	))RET(EINVAL);
	*copy=NULL;
	spinlock_lock(&endpoint->lock);
	if(!segment->queued||endpoint->closed){
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	header_length=segment->length-segment->payload_length;
	if(unlikely(
		header_length<TCP_HEADER_MIN||header_length>segment->length
	)){
		spinlock_unlock(&endpoint->lock);
		RET(EINVAL);
	}
	*flow=endpoint->flow;
	sequence=segment->sequence;
	flags=segment->flags;
	if(has_bit(flags,TH_SYN)&&tcp_seq_after(endpoint->snd_una,sequence)){
		flags&=~TH_SYN;
		sequence++;
	}
	if(
		segment->payload_length&&
		tcp_seq_after(endpoint->snd_una,sequence)
	){
		payload_offset=MIN(
			(size_t)(endpoint->snd_una-sequence),segment->payload_length
		);
		sequence+=(uint32_t)payload_offset;
	}
	payload_length=segment->payload_length-payload_offset;
	if(!payload_length&&!(flags&(TH_SYN|TH_FIN))){
		spinlock_unlock(&endpoint->lock);
		return 0;
	}
	acknowledgement=endpoint->rcv_nxt;
	window=has_bit(flags,TH_SYN)?tcp_syn_receive_window_locked(endpoint):
		tcp_receive_window_locked(endpoint);
	mss=has_bit(flags,TH_SYN)?endpoint->local_mss:0;
	window_scale=TCP_WINDOW_SCALE_NONE;
	if(has_bit(flags,TH_SYN)&&
		(endpoint->state==TCP_SYN_SENT||endpoint->window_scale_enabled))
		window_scale=endpoint->rcv_wscale;
	*hop_limit=endpoint->hop_limit;
	*dont_route=endpoint->dont_route;
	data=segment->packet+header_length+payload_offset;
	spinlock_unlock(&endpoint->lock);
	*copy=tcp_segment_new_scaled(
		flow,sequence,acknowledgement,flags,window,mss,window_scale,
		data,payload_length
	);
	if(unlikely(!*copy))return errno?:ENOMEM;
	return 0;
}

int tcp_retransmit_output(
	tcp_endpoint*endpoint,tcp_tx_segment*segment
){
	tcp_tx_segment*copy;
	inet_flow flow;
	uint64_t now;
	uint8_t hop_limit;
	bool dont_route;
	int r=tcp_retransmit_snapshot(
		endpoint,segment,&copy,&flow,&hop_limit,&dont_route
	);
	if(r||!copy)return r;
	now=timer_read_milliseconds();
	spinlock_lock(&endpoint->lock);
	segment->output_begun=true;
	spinlock_unlock(&endpoint->lock);
	r=tcp_segment_output(&flow,copy,hop_limit,true,dont_route);
	if(!r){
		spinlock_lock(&endpoint->lock);
		if(segment->queued&&!segment->delivered)
			tcp_rate_segment_sent_time_locked(endpoint,segment,now,false);
		spinlock_unlock(&endpoint->lock);
		tcp_segment_ack_sent(endpoint,copy);
	}
	tcp_tx_put(copy);
	return r;
}

int tcp_control_output(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint8_t flags,uint16_t window,size_t mss,uint8_t hop_limit,
	bool dont_route
){
	if(unlikely(flags&~(TH_ACK|TH_RST)))RET(EINVAL);
	tcp_tx_segment*segment=tcp_segment_new(
		flow,sequence,acknowledgement,flags,window,mss,NULL,0
	);
	int r;
	if(!segment)return errno?:ENOMEM;
	r=tcp_segment_output(flow,segment,hop_limit,true,dont_route);
	tcp_tx_put(segment);
	return r;
}

int tcp_control_output_sack(
	const inet_flow*flow,uint32_t sequence,uint32_t acknowledgement,
	uint16_t window,const tcp_sack_block*blocks,size_t count,
	uint8_t hop_limit,bool dont_route
){
	tcp_tx_segment*segment=tcp_segment_new_sack(
		flow,sequence,acknowledgement,TH_ACK,window,blocks,count
	);
	int r;
	if(!segment)return errno?:ENOMEM;
	r=tcp_segment_output(flow,segment,hop_limit,true,dont_route);
	tcp_tx_put(segment);
	return r;
}

static bool tcp_address_bindable(
	const inet_address*address,uint32_t ifindex
){
	inet_address native;
	uint32_t ipv4;
	if(!address)return false;
	native=*address;
	if(inet_address_is_ipv4_mapped(address,&ipv4))
		inet_address_set_ipv4(&native,ipv4);
	return inet_address_is_any(&native)||
		inet_address_is_local(&native,ifindex);
}

int tcp_set_bound_ifindex(socket*sock,uint32_t ifindex){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_flow flow;
	uint32_t effective;
	int r=0;
	if(unlikely(!endpoint))RET(EINVAL);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if((r=tcp_ifindex_merge(ifindex,endpoint->bind_ifindex,&effective))!=0){
		/* A bind-time IPv6 scope cannot be replaced by a device option. */
	}
	/* Keep the bound address on a device that owns it, stricter than Linux. */
	else if(endpoint->bound&&!tcp_address_bindable(&endpoint->bind_address,effective))r=EADDRNOTAVAIL;
	else if(endpoint->bound){
		flow=endpoint->flow;
		flow.local.ifindex=effective;
		if(endpoint->state==TCP_LISTEN){
			if(tcp_listener_ifindex_conflict_locked(endpoint,effective))
				r=EADDRINUSE;
		}else if(endpoint->state==TCP_CLOSE){
			if(tcp_bind_conflict_locked(
				endpoint,&endpoint->bind_address,endpoint->flow.local.port,effective,true
			))r=EADDRINUSE;
		}else if(tcp_tuple_conflict_locked(endpoint,&flow,effective))
			r=EADDRINUSE;
		if(!r){
			endpoint->bound_ifindex=effective;
			endpoint->flow.local.ifindex=effective;
		}
	}
	if(!r)__atomic_store_n(&sock->bound_ifindex,ifindex,__ATOMIC_RELEASE);
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}

int tcp_bind(socket*sock,const socket_address*address){
	tcp_endpoint*endpoint=sock?sock->private:NULL;
	inet_endpoint_address local;
	uint32_t ifindex;
	int r;
	if(unlikely(!endpoint||!address))RET(EINVAL);
	CHKRET(inet_address_parse(
		(sa_family_t)sock->domain,address,false,&local
	));
	if((r=tcp_ifindex_merge(
		local.ifindex,
		__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE),&ifindex
	))!=0)return r;
	if(!tcp_address_bindable(&local.address,ifindex))RET(EADDRNOTAVAIL);
	if (!socket_bind_port_allowed(sock,local.port))
		RET(EACCES);
	CHKRET(mutex_lock(&endpoint->state_lock));
	spinlock_lock(&tcp_table_lock);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(endpoint->state!=TCP_CLOSE)r=EINVAL;
	else if(endpoint->v6_only&&inet_address_is_ipv4_mapped(&local.address,NULL))r=EINVAL;
	else r=tcp_bind_port_locked(
		endpoint,&local.address,local.port,ifindex,true
	);
	if(!r)endpoint->bind_ifindex=local.ifindex;
	spinlock_unlock(&endpoint->lock);
	spinlock_unlock(&tcp_table_lock);
	mutex_unlock(&endpoint->state_lock);
	if(r)return SETERR(r);
	return 0;
}
