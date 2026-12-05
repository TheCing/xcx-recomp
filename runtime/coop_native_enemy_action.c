#include "coop_native_enemy_action.h"
#include <string.h>

static uint16_t le16(const unsigned char *p){return (uint16_t)(p[0]|(uint16_t)p[1]<<8);}
static uint32_t le32(const unsigned char *p){return p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t le64(const unsigned char *p){return le32(p)|(uint64_t)le32(p+4)<<32;}

int xcx_native_enemy_action_open;
int xcx_native_enemy_action_frame_decode(const void *bytes,size_t size,XcxNativeEnemyActionFrame *out){
    if(out)memset(out,0,sizeof *out);
    if(!bytes||!out||size<48||size>XCX_NATIVE_ENEMY_ACTION_FRAME_MAX)return 0;
    const unsigned char *p=bytes;
    if(le64(p)||le32(p+8)!=size-8)return 0;
    XcxNativeEnemyActionFrame frame={0};size_t offset=24;uint64_t actor=0;
    while(offset<size){
        if(frame.count==XCX_NATIVE_ENEMY_ACTION_EVENTS||size-offset<24)return 0;
        uint32_t header=le32(p+offset);
        unsigned record=header==0x20203?24:header==0x20302?32:header==0x20513?48:0;
        if(!record||record>size-offset)return 0;
        const unsigned char *body=p+offset+8;
        XcxNativeEnemyActionEvent *event=&frame.events[frame.count++];
        event->actor_id=le64(body);
        if(!event->actor_id||(actor&&event->actor_id!=actor))return 0;
        actor=event->actor_id;event->subtype=header&255;event->offset=(unsigned)offset;event->size=record;
        if(event->subtype==2){
            event->event=le16(body+8);event->movement=le16(body+10);event->parameter=le64(body+16);
            if(event->event!=0x14&&!xcx_native_enemy_action_open)return 0;
        }else{
            event->target_id=le64(body+8);
            if(event->target_id==event->actor_id)return 0;
            if(event->subtype==0x13){
                event->state=le32(body+16);
                for(unsigned i=0;i<3;i++)event->arguments[i]=le32(body+20+4*i);
                event->tag=le16(body+32);
            }
        }
        offset+=record;
    }
    if(!frame.count)return 0;
    *out=frame;return 1;
}
