/*
** Firing program files: check of a whole file before it replaces another one, decoding of the steps
**
** No Arduino dependency: tested by test/run.sh on a PC
**
** One step per line: temperature:ramp:hold (degrees C:minutes:minutes). Everything after # is a comment, in UTF-8
*/
#pragma once
#include <stdint.h>
#include <stddef.h>

#define PROFILE_MAX_TIME 9999       // minutes, for a ramp or a hold
#define PROFILE_MAX_LINE 14         // 1111:1111:1111

typedef enum {    // the first ones have the same numbers as what Load_program() returns
  PROFILE_OK,
  PROFILE_LONG_LINE=2,
  PROFILE_BAD_STEP,
  PROFILE_TOO_HOT,
  PROFILE_BAD_TEXT,
  PROFILE_TOO_MANY,
  PROFILE_EMPTY
} PROFILE_ERROR;

struct PROFILE_CHECK {
  PROFILE_ERROR error;
  uint16_t line;      // where the error is, from 1. 0 = the whole file
  uint16_t steps;
};


// Length of the UTF-8 character at p, 0 if it is not a valid one
//
inline uint8_t utf8_char_len(const char *p, size_t len){
const uint8_t *c=(const uint8_t*)p;
uint8_t n;
  if(!len) return 0;
  if(c[0]<0x80) return 1;
  if(c[0]>=0xC2 && c[0]<=0xDF) n=2;
  else if((c[0]&0xF0)==0xE0) n=3;
  else if(c[0]>=0xF0 && c[0]<=0xF4) n=4;
  else return 0;
  if(len<n) return 0;
  for(uint8_t a=1;a<n;a++) if((c[a]&0xC0)!=0x80) return 0;
  if((c[0]==0xE0 && c[1]<0xA0) || (c[0]==0xED && c[1]>0x9F) || (c[0]==0xF0 && c[1]<0x90) || (c[0]==0xF4 && c[1]>0x8F)) return 0;
  return n;
}


inline bool profile_is_control(char c){
  return (uint8_t)c<32 || c==127;
}


// Copy a text that goes to the screen or to JSON: never half a character at the end, nothing invalid inside
//
inline void utf8_copy(char *dst, const char *src, size_t size){
size_t len=0,pos=0;
  if(!size) return;
  while(src[len]) len++;
  while(len){
    uint8_t n=utf8_char_len(src,len);
    if(pos+(n ? n : 1)>=size) break;
    if(!n || profile_is_control(*src)){
      dst[pos++]=n ? ' ' : '?';
      n=1;
    }else for(uint8_t a=0;a<n;a++) dst[pos++]=src[a];
    src+=n;
    len-=n;
  }
  dst[pos]='\0';
}


// Decode a step, without its comment and the spaces around: exactly 3 numbers
//
inline PROFILE_ERROR profile_step(const char *txt, size_t len, uint16_t max_temp, uint16_t step[3]){
uint8_t field=0,digits=0;
  if(len>PROFILE_MAX_LINE) return PROFILE_LONG_LINE;
  step[0]=step[1]=step[2]=0;
  for(size_t a=0;a<len;a++){
    if(txt[a]==':'){
      if(!digits || ++field>2) return PROFILE_BAD_STEP;
      digits=0;
    }else if(txt[a]>='0' && txt[a]<='9'){
      if(++digits>4) return PROFILE_BAD_STEP;     // 9999 at most, so it always fits
      step[field]=step[field]*10+(txt[a]-'0');
    }else return PROFILE_BAD_STEP;
  }
  if(field!=2 || !digits) return PROFILE_BAD_STEP;
  return step[0]>max_temp ? PROFILE_TOO_HOT : PROFILE_OK;
}


// Check a whole file in memory
//
inline PROFILE_CHECK profile_check(const char *txt, size_t len, uint16_t max_temp, uint16_t max_steps){
PROFILE_CHECK res={PROFILE_OK,0,0};
size_t pos=0;
  while(pos<len){
    size_t start=pos,end;
    res.line++;
    while(pos<len && txt[pos]!='\n'){
      uint8_t n=utf8_char_len(txt+pos,len-pos);
      if(!n || (profile_is_control(txt[pos]) && txt[pos]!='\t' && txt[pos]!='\r')){
        res.error=PROFILE_BAD_TEXT;
        return res;
      }
      pos+=n;
    }
    for(end=start;end<pos && txt[end]!='#';end++);
    pos++;    // end of line
    while(start<end && (txt[start]==' ' || profile_is_control(txt[start]))) start++;
    while(end>start && (txt[end-1]==' ' || profile_is_control(txt[end-1]))) end--;
    if(start==end) continue;    // empty, or only a comment

    uint16_t step[3];
    if((res.error=profile_step(txt+start,end-start,max_temp,step))) return res;
    if(++res.steps>max_steps){
      res.error=PROFILE_TOO_MANY;
      return res;
    }
  }
  res.line=0;
  if(!res.steps) res.error=PROFILE_EMPTY;
  return res;
}
