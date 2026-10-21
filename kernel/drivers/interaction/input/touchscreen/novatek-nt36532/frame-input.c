/* SPDX-License-Identifier: GPL-2.0-only */
/* Novatek NT36532 raw-frame processing and multitouch reporting. */

#define TAG "novatek-nt36532"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include "novatek-nt36532.h"

typedef struct nvt_blob{
	uint32_t weight;
	uint32_t wcol;
	uint32_t wrow;
	uint32_t cells;
	uint32_t x;
	uint32_t y;
	int32_t peak;
}nvt_blob;

static bool nvt_frame_valid(nvt_ts*ts,const uint8_t*frame){
	uint32_t length=nvt_get_le32(frame+NVT_FRAME_CRC_LEN);
	uint32_t complement=nvt_get_le32(frame+NVT_FRAME_CRC_LEN_BAR);
	if(length!=~complement)return false;
	if(frame[NVT_FRAME_DATA_TYPE]!=NVT_FRAME_TYPE_FINGER)return false;
	return frame[NVT_FRAME_NUM_COL]==ts->cols&&frame[NVT_FRAME_NUM_ROW]==ts->rows;
}

static bool nvt_covered(const nvt_ts*ts,unsigned cell){
	return !!(ts->covered[cell/64U]&BIT(cell%64U));
}

static void nvt_set_covered(nvt_ts*ts,unsigned cell){
	ts->covered[cell/64U]|=BIT(cell%64U);
}

/* Ask for the idle scan after a quiet spell and for the active one on the first touch. */
static void nvt_op_activity(nvt_ts*ts,bool touched){
	if(touched){
		ts->quiet_frames=0;
		if(ts->op_idle)ts->op_request=NVT_OP_ACTIVE;
	}else if(!ts->op_idle&&++ts->quiet_frames>=NVT_IDLE_FRAMES)ts->op_request=NVT_OP_IDLE;
}

/* Switch the scan mode between frames, never inside one. */
static void nvt_apply_op_mode(nvt_ts*ts){
	uint8_t mode=ts->op_request;
	int r;
	if(!mode)return;
	ts->op_request=0;
	ts->quiet_frames=0;
	r=nvt_command(ts,NVT_CMD_OP_MODE,mode);
	if(r)dev_warn(&ts->dev,"scan mode %u failed: %s",(unsigned)mode,strerror(r));
	else ts->op_idle=mode==NVT_OP_IDLE;
}

static void nvt_track_baseline(nvt_ts*ts,unsigned cells){
	for(unsigned i=0;i<cells;i++){
		int difference=ts->diff[i];
		if(nvt_covered(ts,i)||(difference<0?-difference:difference)>=NVT_BASELINE_LIMIT)continue;
		if(ts->diff[i]>0)ts->baseline[i]++;
		else if(ts->diff[i]<0)ts->baseline[i]--;
	}
}

static unsigned nvt_find_contacts(nvt_ts*ts,nvt_blob*blobs){
	static const int8_t dcol[]={-1,1,0,0};
	static const int8_t drow[]={0,0,-1,1};
	unsigned cells=ts->cols*ts->rows;
	unsigned found=0;
	memzero(ts->covered,((NVT_MAX_CELLS+63U)/64U)*sizeof(*ts->covered));
	for(unsigned i=0;i<cells&&found<NVT_MAX_FINGERS;i++){
		nvt_blob*blob=&blobs[found];
		unsigned top=0;
		if(ts->diff[i]<NVT_TOUCH_ON||nvt_covered(ts,i))continue;
		memzero(blob,sizeof(*blob));
		nvt_set_covered(ts,i);
		ts->stack[top++]=(uint16_t)i;
		while(top){
			unsigned cell=ts->stack[--top];
			unsigned column=cell%ts->cols;
			unsigned row=cell/ts->cols;
			uint32_t weight=(uint32_t)(ts->diff[cell]-NVT_TOUCH_OFF);
			blob->weight+=weight;
			blob->wcol+=weight*column;
			blob->wrow+=weight*row;
			blob->cells++;
			blob->peak=MAX(blob->peak,ts->diff[cell]);
			for(unsigned k=0;k<ARRAY_SIZE(dcol);k++){
				int next_column=(int)column+dcol[k];
				int next_row=(int)row+drow[k];
				unsigned next;
				if(next_column<0||next_column>=(int)ts->cols||next_row<0||next_row>=(int)ts->rows)continue;
				next=(unsigned)next_row*ts->cols+(unsigned)next_column;
				if(nvt_covered(ts,next)||ts->diff[next]<NVT_TOUCH_OFF)continue;
				nvt_set_covered(ts,next);
				ts->stack[top++]=(uint16_t)next;
			}
		}
		if(blob->weight&&blob->cells>1U)found++;
	}
	return found;
}

static void nvt_assign_slots(nvt_ts*ts,const nvt_blob*blobs,unsigned count,int*slots){
	uint32_t taken=0;
	for(unsigned i=0;i<count;i++){
		uint64_t best=(uint64_t)NVT_TRACK_DIST*NVT_TRACK_DIST;
		int match=-1;
		slots[i]=-1;
		for(unsigned slot=0;slot<NVT_MAX_FINGERS;slot++){
			int64_t dx;
			int64_t dy;
			uint64_t distance;
			if(!ts->contacts[slot].active||(taken&BIT(slot)))continue;
			dx=(int64_t)blobs[i].x-ts->contacts[slot].x;
			dy=(int64_t)blobs[i].y-ts->contacts[slot].y;
			distance=(uint64_t)(dx*dx+dy*dy);
			if(distance>best)continue;
			best=distance;
			match=(int)slot;
		}
		if(match>=0){
			slots[i]=match;
			taken|=BIT((unsigned)match);
		}
	}
	for(unsigned i=0;i<count;i++)if(slots[i]<0){
		unsigned slot;
		for(slot=0;slot<NVT_MAX_FINGERS&&(taken&BIT(slot));slot++);
		if(slot<NVT_MAX_FINGERS){
			slots[i]=(int)slot;
			taken|=BIT(slot);
		}
	}
}

static unsigned nvt_int_sqrt(unsigned value){
	unsigned root=0;
	unsigned bit=1U<<30;
	while(bit>value)bit>>=2;
	while(bit){
		if(value>=root+bit){
			value-=root+bit;
			root=(root>>1)+bit;
		}else root>>=1;
		bit>>=2;
	}
	return root;
}

static void nvt_report_frame(nvt_ts*ts,const uint8_t*frame){
	nvt_blob blobs[NVT_MAX_FINGERS];
	int slots[NVT_MAX_FINGERS];
	bool live[NVT_MAX_FINGERS]={false};
	unsigned cells=ts->cols*ts->rows;
	unsigned pitch=(ts->prop.max_x+1U)/ts->cols;
	unsigned count;
	bool touched=false;
	for(unsigned i=0;i<NVT_MAX_FINGERS;i++)touched|=ts->contacts[i].active;
	for(unsigned i=0;i<cells;i++){
		int16_t raw=(int16_t)nvt_get_le16(frame+NVT_FRAME_HDR_LEN+i*2U);
		if(!ts->baseline_valid)ts->baseline[i]=raw;
		ts->diff[i]=(int16_t)(raw-ts->baseline[i]);
	}
	if(!ts->baseline_valid){
		ts->baseline_valid=true;
		return;
	}
	count=nvt_find_contacts(ts,blobs);
	for(unsigned i=0;i<count;i++){
		nvt_blob*blob=&blobs[i];
		blob->x=(uint32_t)(((uint64_t)(2U*blob->wcol+blob->weight)*(ts->prop.max_x+1U))/((uint64_t)blob->weight*2U*ts->cols));
		blob->y=(uint32_t)(((uint64_t)(2U*blob->wrow+blob->weight)*(ts->prop.max_y+1U))/((uint64_t)blob->weight*2U*ts->rows));
		blob->x=MIN(blob->x,ts->prop.max_x);
		blob->y=MIN(blob->y,ts->prop.max_y);
	}
	nvt_assign_slots(ts,blobs,count,slots);
	for(unsigned i=0;i<count;i++){
		nvt_blob*blob=&blobs[i];
		unsigned slot;
		if(slots[i]<0)continue;
		slot=(unsigned)slots[i];
		input_mt_slot(&ts->input,slot);
		input_mt_report_slot_state(&ts->input,MT_TOOL_FINGER,true);
		touchscreen_report_pos(&ts->input,&ts->prop,blob->x,blob->y,true);
		input_report_abs(&ts->input,ABS_MT_TOUCH_MAJOR,(int)(nvt_int_sqrt(blob->cells)*pitch));
		input_report_abs(&ts->input,ABS_MT_PRESSURE,MIN(blob->peak,NVT_PRESSURE_MAX));
		ts->contacts[slot].x=blob->x;
		ts->contacts[slot].y=blob->y;
		live[slot]=true;
	}
	for(unsigned i=0;i<NVT_MAX_FINGERS;i++){
		if(!live[i]&&ts->contacts[i].active){
			input_mt_slot(&ts->input,i);
			input_mt_report_slot_inactive(&ts->input);
		}
		ts->contacts[i].active=live[i];
	}
	/* A frame with no contact now and none before has nothing to say. */
	touched|=count>0;
	if(touched){
		input_mt_sync_frame(&ts->input);
		input_sync(&ts->input);
	}
	nvt_op_activity(ts,touched);
	nvt_track_baseline(ts,cells);
}

int nvt_process_frame(nvt_ts*ts){
	size_t length=NVT_FRAME_HDR_LEN+ts->cols*ts->rows*2U;
	const uint8_t*frame=ts->frame_rx+1U+NVT_DUMMY_BYTES;
	int r;
	CHKRET(mutex_lock(&ts->lock));
	if(!__atomic_load_n(&ts->running,__ATOMIC_ACQUIRE))r=0;
	else{
		r=nvt_read_raw_frame(ts,length);
		if(!r&&nvt_frame_valid(ts,frame))nvt_report_frame(ts,frame);
		if(!r)nvt_apply_op_mode(ts);
	}
	mutex_unlock(&ts->lock);
	return r;
}
