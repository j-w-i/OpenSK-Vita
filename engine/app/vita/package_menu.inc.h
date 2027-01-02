/* Use the engine's resident debug font before any converted UI has loaded. */
#include "app/vita/osmod.h"
static int om_menu_present(void){
    for(int i=0;i<om_count();i++)if(om_present(i))return 1;
    return 0;
}
static void om_frame(void){
    osk_gfx_begin_frame();
    osk_gfx_rect(0,0,960,544,0xff201915u);
    osk_gfx_debug_text(54,42,0xfff0e7d2u,"OpenSK   /   Mod packages");
    osk_gfx_rect(54,79,852,2,0xff8c7351u);
}
static u64 om_draw_at;
static int om_progress(const OmProgress *p){
    u64 now=osk_time_us();
    if(om_draw_at && now-om_draw_at<80000)return 1;
    om_draw_at=now;
    OskInput in;
    osk_input_poll(&in);
    if(in.pressed&OSK_BTN_CIRCLE)return 0;
    unsigned width=p->total?(unsigned)(820*(p->prior+p->done)/p->total):0;
    om_frame();
    osk_gfx_debug_text(70,192,0xffffffffu,"Checking %s  (%d/%d)",p->id,p->number,p->count);
    osk_gfx_rect(70,247,820,8,0xff443932u);
    if(width)osk_gfx_rect(70,247,(int)width,8,0xffe4d399u);
    osk_gfx_debug_text(70,303,0xffffffffu,"Circle  Cancel check");
    osk_gfx_end_frame();
    return 1;
}
static void om_choose(void){
    int ids[OM_CAP],n=0,row=0;
    for(int i=0;i<om_count();i++)if(om_present(i))ids[n++]=i;
    if(!n)return;
    OskInput in;
    osk_input_poll(&in);
    const char *notice=NULL;
    for(;;){
        osk_input_poll(&in);
        unsigned b=in.pressed;
        if(b&OSK_BTN_CIRCLE){om_bypass();return;}
        if(b&OSK_BTN_UP)row=(row+n-1)%n;
        if(b&OSK_BTN_DOWN)row=(row+1)%n;
        if(b)notice=NULL;
        if(b&OSK_BTN_CROSS)om_switch(ids[row]);
        if(b&OSK_BTN_START){
            int bad;
            om_draw_at=0;
            if(om_prepare(om_progress,&bad)){
                if(om_save())return;
                notice="Could not save. Retry or skip this launch.";
            }else{
                for(int k=0;k<n;k++)if(ids[k]==bad)row=k;
                if(bad<0)notice="Check cancelled.";
            }
        }
        om_frame();
        int top=row/8*8;
        for(int j=top;j<n&&j<top+8;j++){
            int i=ids[j],y=111+37*(j-top);
            if(j==row)osk_gfx_rect(52,y-6,856,34,0xff594632u);
            const char *status=om_present(i)<0?"Invalid":om_on(i)?"On":om_wanted(i)?"Blocked":"Off";
            osk_gfx_debug_text(68,y,0xffffffffu,"%s %s",row==j?">":" ",om_id(i));
            osk_gfx_debug_text(763,y,0xffe4d399u,"%s",status);
        }
        const char *detail=om_problem(ids[row]);
        if(!*detail)detail="Mesh or texture pack";
        osk_gfx_debug_text(56,426,0xffe4d399u,"%s",notice?notice:detail);
        osk_gfx_rect(54,464,852,2,0xff8c7351u);
        osk_gfx_debug_text(56,486,0xffffffffu,"X  Toggle     Start  Check and apply     Circle  Skip once");
        osk_gfx_end_frame();
    }
}
