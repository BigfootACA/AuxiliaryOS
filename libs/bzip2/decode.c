/* SPDX-License-Identifier: bzip2-1.0.6 */
/* Decompression-only subset of bzlib.c. */

#define BZ_NO_STDIO 1
#include"upstream/bzlib_private.h"

static int bz_config_ok(void){
	if(sizeof(int)!=4)return 0;
	if(sizeof(short)!=2)return 0;
	if(sizeof(char)!=1)return 0;
	return 1;
}

static Bool unRLE_obuf_to_output_FAST(DState*s){
	UChar k1;

	if(s->blockRandomised){
		while(True){
			while(True){
				if(s->strm->avail_out==0)return False;
				if(s->state_out_len==0)break;
				*((UChar*)(s->strm->next_out))=s->state_out_ch;
				BZ_UPDATE_CRC(s->calculatedBlockCRC,s->state_out_ch);
				s->state_out_len--;
				s->strm->next_out++;
				s->strm->avail_out--;
				s->strm->total_out_lo32++;
				if(s->strm->total_out_lo32==0)s->strm->total_out_hi32++;
			}

			if(s->nblock_used==s->save_nblock+1)return False;
			if(s->nblock_used>s->save_nblock+1)return True;

			s->state_out_len=1;
			s->state_out_ch=s->k0;
			BZ_GET_FAST(k1); BZ_RAND_UPD_MASK;
			k1^=BZ_RAND_MASK; s->nblock_used++;
			if(s->nblock_used==s->save_nblock+1)continue;
			if(k1!=s->k0){s->k0=k1; continue;}

			s->state_out_len=2;
			BZ_GET_FAST(k1); BZ_RAND_UPD_MASK;
			k1^=BZ_RAND_MASK; s->nblock_used++;
			if(s->nblock_used==s->save_nblock+1)continue;
			if(k1!=s->k0){s->k0=k1; continue;}

			s->state_out_len=3;
			BZ_GET_FAST(k1); BZ_RAND_UPD_MASK;
			k1^=BZ_RAND_MASK; s->nblock_used++;
			if(s->nblock_used==s->save_nblock+1)continue;
			if(k1!=s->k0){s->k0=k1; continue;}

			BZ_GET_FAST(k1); BZ_RAND_UPD_MASK;
			k1^=BZ_RAND_MASK; s->nblock_used++;
			s->state_out_len=((Int32)k1)+4;
			BZ_GET_FAST(s->k0); BZ_RAND_UPD_MASK;
			s->k0^=BZ_RAND_MASK; s->nblock_used++;
		}
	}else{
		UInt32 c_calculatedBlockCRC=s->calculatedBlockCRC;
		UChar c_state_out_ch=s->state_out_ch;
		Int32 c_state_out_len=s->state_out_len;
		Int32 c_nblock_used=s->nblock_used;
		Int32 c_k0=s->k0;
		UInt32*c_tt=s->tt;
		UInt32 c_tPos=s->tPos;
		char*cs_next_out=s->strm->next_out;
		unsigned int cs_avail_out=s->strm->avail_out;
		Int32 ro_blockSize100k=s->blockSize100k;
		UInt32 avail_out_INIT=cs_avail_out;
		Int32 s_save_nblockPP=s->save_nblock+1;
		unsigned int total_out_lo32_old;

		while(True){
			if(c_state_out_len>0){
				while(True){
					if(cs_avail_out==0)goto return_notr;
					if(c_state_out_len==1)break;
					*((UChar*)(cs_next_out))=c_state_out_ch;
					BZ_UPDATE_CRC(c_calculatedBlockCRC,c_state_out_ch);
					c_state_out_len--;
					cs_next_out++;
					cs_avail_out--;
				}
				s_state_out_len_eq_one:
				{
					if(cs_avail_out==0){
						c_state_out_len=1; goto return_notr;
					}
					*((UChar*)(cs_next_out))=c_state_out_ch;
					BZ_UPDATE_CRC(c_calculatedBlockCRC,c_state_out_ch);
					cs_next_out++;
					cs_avail_out--;
				}
			}
			if(c_nblock_used>s_save_nblockPP)return True;

			if(c_nblock_used==s_save_nblockPP){
				c_state_out_len=0; goto return_notr;
			}
			c_state_out_ch=c_k0;
			BZ_GET_FAST_C(k1); c_nblock_used++;
			if(k1!=c_k0){
				c_k0=k1; goto s_state_out_len_eq_one;
			}
			if(c_nblock_used==s_save_nblockPP)
				goto s_state_out_len_eq_one;

			c_state_out_len=2;
			BZ_GET_FAST_C(k1); c_nblock_used++;
			if(c_nblock_used==s_save_nblockPP)continue;
			if(k1!=c_k0){c_k0=k1; continue;}

			c_state_out_len=3;
			BZ_GET_FAST_C(k1); c_nblock_used++;
			if(c_nblock_used==s_save_nblockPP)continue;
			if(k1!=c_k0){c_k0=k1; continue;}

			BZ_GET_FAST_C(k1); c_nblock_used++;
			c_state_out_len=((Int32)k1)+4;
			BZ_GET_FAST_C(c_k0); c_nblock_used++;
		}

		return_notr:
		total_out_lo32_old=s->strm->total_out_lo32;
		s->strm->total_out_lo32+=(avail_out_INIT-cs_avail_out);
		if(s->strm->total_out_lo32<total_out_lo32_old)
			s->strm->total_out_hi32++;

		s->calculatedBlockCRC=c_calculatedBlockCRC;
		s->state_out_ch=c_state_out_ch;
		s->state_out_len=c_state_out_len;
		s->nblock_used=c_nblock_used;
		s->k0=c_k0;
		s->tt=c_tt;
		s->tPos=c_tPos;
		s->strm->next_out=cs_next_out;
		s->strm->avail_out=cs_avail_out;
	}
	return False;
}

Int32 BZ2_indexIntoF(Int32 indx,Int32*cftab){
	Int32 nb=0,na=256,mid;
	do{
		mid=(nb+na)>>1;
		if(indx>=cftab[mid])nb=mid; else na=mid;
	}while(na-nb!=1);
	return nb;
}

void BZ2_hbCreateDecodeTables(Int32*limit,Int32*base,Int32*perm,UChar*length,
	Int32 minLen,Int32 maxLen,Int32 alphaSize
){
	Int32 pp=0,i,j,vec;
	for(i=minLen;i<=maxLen;i++)
		for(j=0;j<alphaSize;j++)
			if(length[j]==i){perm[pp]=j; pp++;}

	for(i=0;i<BZ_MAX_CODE_LEN;i++)base[i]=0;
	for(i=0;i<alphaSize;i++)base[length[i]+1]++;
	for(i=1;i<BZ_MAX_CODE_LEN;i++)base[i]+=base[i-1];
	for(i=0;i<BZ_MAX_CODE_LEN;i++)limit[i]=0;
	vec=0;
	for(i=minLen;i<=maxLen;i++){
		vec+=(base[i+1]-base[i]);
		limit[i]=vec-1;
		vec<<=1;
	}
	for(i=minLen+1;i<=maxLen;i++)
		base[i]=((limit[i-1]+1)<<1)-base[i];
}

int bz2_decode_init(bz_stream*strm,int verbosity,int small){
	DState*s;
	if(!bz_config_ok())return BZ_CONFIG_ERROR;
	if(!strm)return BZ_PARAM_ERROR;
	if(small)return BZ_PARAM_ERROR;
	if(verbosity<0||verbosity>4)return BZ_PARAM_ERROR;
	if(!strm->bzalloc||!strm->bzfree)return BZ_PARAM_ERROR;
	s=BZALLOC(sizeof(DState));
	if(!s)return BZ_MEM_ERROR;
	s->strm=strm;
	strm->state=s;
	s->state=BZ_X_MAGIC_1;
	s->bsLive=0;
	s->bsBuff=0;
	s->calculatedCombinedCRC=0;
	strm->total_in_lo32=0;
	strm->total_in_hi32=0;
	strm->total_out_lo32=0;
	strm->total_out_hi32=0;
	s->smallDecompress=False;
	s->ll4=NULL;
	s->ll16=NULL;
	s->tt=NULL;
	s->currBlockNo=0;
	s->verbosity=verbosity;
	return BZ_OK;
}

int bz2_decode(bz_stream*strm){
	Bool corrupt;
	DState*s;
	if(!strm)return BZ_PARAM_ERROR;
	s=strm->state;
	if(!s)return BZ_PARAM_ERROR;
	if(s->strm!=strm)return BZ_PARAM_ERROR;

	while(True){
		if(s->state==BZ_X_IDLE)return BZ_SEQUENCE_ERROR;
		if(s->state==BZ_X_OUTPUT){
			corrupt=unRLE_obuf_to_output_FAST(s);
			if(corrupt)return BZ_DATA_ERROR;
			if(s->nblock_used==s->save_nblock+1&&s->state_out_len==0){
				BZ_FINALISE_CRC(s->calculatedBlockCRC);
				if(s->calculatedBlockCRC!=s->storedBlockCRC)
					return BZ_DATA_ERROR;
				s->calculatedCombinedCRC=
					(s->calculatedCombinedCRC<<1)|
					(s->calculatedCombinedCRC>>31);
				s->calculatedCombinedCRC^=s->calculatedBlockCRC;
				s->state=BZ_X_BLKHDR_1;
			}else return BZ_OK;
		}
		if(s->state>=BZ_X_MAGIC_1){
			Int32 r=BZ2_decompress(s);
			if(r==BZ_STREAM_END){
				if(s->calculatedCombinedCRC!=s->storedCombinedCRC)
					return BZ_DATA_ERROR;
				return r;
			}
			if(s->state!=BZ_X_OUTPUT)return r;
		}
	}

	AssertH(0,6001);
	return 0;
}

int bz2_decode_end(bz_stream*strm){
	DState*s;
	if(!strm)return BZ_PARAM_ERROR;
	s=strm->state;
	if(!s)return BZ_PARAM_ERROR;
	if(s->strm!=strm)return BZ_PARAM_ERROR;
	if(s->tt)BZFREE(s->tt);
	if(s->ll16)BZFREE(s->ll16);
	if(s->ll4)BZFREE(s->ll4);
	BZFREE(strm->state);
	strm->state=NULL;
	return BZ_OK;
}
