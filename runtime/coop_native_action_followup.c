#include "coop_native_action_followup.h"
#include <stdint.h>
#include <string.h>

static uint32_t word(const unsigned char *p){uint32_t value;memcpy(&value,p,4);return value;}
int xcx_native_action_followup_queue(const void *bytes,size_t size,unsigned required){
    if(!bytes || size!=XCX_NATIVE_FOLLOWUP_QUEUE_BYTES || !required || required>32)return 0;
    const unsigned char *q=bytes;
    unsigned free_count=word(q+0x5d0),count=word(q+0x5d4);
    if(free_count>32 || count>32 || free_count+count!=32 || free_count<required || q[0x28] || q[0x5ac])return 0;
    unsigned char seen[33]={0};unsigned cursor=q[0x29],previous=0,walked=0;
    while(cursor){
        if(cursor>32 || seen[cursor] || ++walked>count)return 0;
        seen[cursor]=1;const unsigned char *node=q+44*cursor;
        if(node[0x28]!=cursor || node[0x2a]!=previous)return 0;
        previous=cursor;cursor=node[0x29];
    }
    if(walked!=count || previous!=q[0x2a])return 0;
    for(unsigned i=1;i<=free_count;i++){
        unsigned index=q[0x5ac+i];
        if(!index || index>32 || seen[index])return 0;
        seen[index]=1;
    }
    for(unsigned i=1;i<=32;i++)if(!seen[i])return 0;
    return 1;
}
