/* test_qol_help.c -- QoL 17-20. */
#include "drakkhen/qol_help.h"
#include "drakkhen/qol_settings.h"
#include <stdio.h>
#include <string.h>
#include <limits.h>
static int fails, checks;
#define CHECK(c) do{checks++; if(!(c)){fails++; printf("FAIL %d %s\n",__LINE__,#c);}}while(0)
int main(int argc, char **argv)
{
    if (argc > 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    qol_help_settings_t h; qol_help_defaults(&h);
    CHECK(h.durability_warning && h.breakage_percent==100 && h.friendly_protection && h.wait_ticks==60);
    h.breakage_percent=999; h.wait_ticks=0; qol_help_sanitize(&h);
    CHECK(h.breakage_percent==400 && h.wait_ticks==1);
    CHECK(qol_manual_page_count()==6);
    CHECK(strstr(qol_manual_page_body(0),"E manual")!=NULL);
    CHECK(qol_manual_clamp_page(-5)==0 && qol_manual_clamp_page(99)==5);
    dk_char_record_t rec; memset(&rec,0,sizeof rec); rec.jades=100;
    rec.items[0].id=1; rec.items[0].flags=0x80|0x40; rec.items[0].power=15; rec.items[0].price=7; rec.items[0].variant=5;
    rec.items[1].id=1; rec.items[1].flags=0x40; rec.items[1].power=5; /* not worn */
    CHECK(qol_durability_warning_count(&rec)==1);
    char buf[96]; CHECK(qol_format_durability_warning(buf,sizeof buf,&rec)>0 && strstr(buf,"may break"));
    CHECK(qol_breakage_limit(40,100)==40 && qol_breakage_limit(40,50)==20 && qol_breakage_limit(40,0)==0);
    int cost=-1; CHECK(qol_repair_worn_armour(&rec,&cost)==1 && cost==7 && rec.jades==93 && rec.items[0].power==25);
    CHECK(qol_durability_warning_count(&rec)==0);
    rec.jades=0; rec.items[0].power=10; CHECK(qol_repair_worn_armour(&rec,&cost)==0 && cost==0);
    qol_friendly_guard_t g; qol_friendly_guard_init(&g,true);
    CHECK(!qol_friendly_guard_check(&g,42,true,true));
    CHECK(qol_friendly_guard_check(&g,42,true,true));
    CHECK(qol_friendly_guard_check(&g,43,false,true));
    CHECK(!qol_friendly_guard_check(&g,44,true,true));
    int i; for(i=0;i<QOL_FRIENDLY_WINDOW_FRAMES;i++) qol_friendly_guard_tick(&g);
    CHECK(!qol_friendly_guard_check(&g,44,true,true));
    qol_friendly_guard_init(&g,false); CHECK(qol_friendly_guard_check(&g,1,true,true));
    int limits[9]={10,10,10,10,10,10,10,10,10};
    qol_wait_result_t w=qol_wait_advance(8,9,limits,3);
    CHECK(w.clock_a==0 && w.clock_tick==1 && w.hours_crossed==1);
    w=qol_wait_advance(0,0,limits,0); CHECK(w.clock_a==0&&w.hours_crossed==0);
    /* Manual wording, wait normalisation, guard key. */
    CHECK(strstr(qol_manual_page_body(1),"over 2 levels")!=NULL);
    CHECK(strstr(qol_manual_page_body(1),"2+ levels")==NULL);
    CHECK(strstr(qol_manual_page_body(4),"any key stops")==NULL);
    CHECK(strstr(qol_manual_page_body(1),"K grid outdoors")!=NULL);
    CHECK(strstr(qol_manual_page_body(1),"indoors click")!=NULL);
    CHECK(strstr(qol_manual_page_body(0),"zone progress")==NULL);
    CHECK(strstr(qol_manual_page_body(4),"each press twice")!=NULL);
    w=qol_wait_advance(99,-3,limits,0);
    CHECK(w.clock_a==0&&w.clock_tick==0&&w.hours_crossed==0);
    CHECK(qol_friendly_key(0,1)!=qol_friendly_key(1,1));
    CHECK(qol_friendly_key(1,1)!=qol_friendly_key(1,2));
    CHECK(qol_friendly_guard_global()!=NULL);
    qol_settings_t s; qol_settings_defaults(&s);
    CHECK(s.help.breakage_percent==100 && s.help.wait_ticks==60);
    CHECK(s.help.auto_pause);
    /* Durability scaling: 50% warns below 10, 200%
     * below 42, 0% suppresses warning and repair. */
    memset(&rec,0,sizeof rec); rec.jades=100;
    rec.items[0].id=1; rec.items[0].flags=0x80|0x40;
    rec.items[0].power=15; rec.items[0].price=7;
    CHECK(qol_durability_warning_count_ex(&rec,100)==1);
    CHECK(qol_durability_warning_count_ex(&rec,50)==0);
    rec.items[0].power=30;
    CHECK(qol_durability_warning_count_ex(&rec,100)==0);
    CHECK(qol_durability_warning_count_ex(&rec,200)==1);
    CHECK(qol_durability_warning_count_ex(&rec,0)==0);
    CHECK(qol_repair_worn_armour_ex(&rec,&cost,0)==0 && cost==0 &&
          rec.jades==100 && rec.items[0].power==30);
    CHECK(strstr(qol_manual_page_body(4),"A: save slots")!=NULL); /* Wired */
    /* Friendly identity + two-phase pre/apply. */
    {
        dk_char_record_t a,b;
        memset(&a,0,sizeof a); memset(&b,0,sizeof b);
        memcpy(a.name,"NPCONE",7); memcpy(b.name,"NPCTWO",7);
        a.hp_max=b.hp_max=50; a.level=b.level=3;
        a.class_mask_monster=b.class_mask_monster=2;
        CHECK(qol_friendly_identity_key(0,105,&a)!=
              qol_friendly_identity_key(0,105,&b));
        CHECK(qol_friendly_identity_key(0,105,&a)==
              qol_friendly_identity_key(0,105,&a));
        CHECK(qol_friendly_identity_key(0,105,&a)!=
              qol_friendly_identity_key(1,105,&a));
        qol_friendly_guard_init(&g,true);
        int k=qol_friendly_identity_key(0,105,&a);
        CHECK(!qol_friendly_guard_check_pre(&g,k,true,true));
        CHECK(qol_friendly_guard_check_pre(&g,k,true,true));
        CHECK(qol_friendly_guard_check_apply(&g,k,true,true));
        CHECK(!qol_friendly_guard_check_apply(&g,k,true,true));
    }
    /* Extreme arguments: no overflow, no billion-step loop. */
    CHECK(qol_breakage_limit(INT_MAX,400)==INT_MAX);
    CHECK(qol_friendly_key(INT_MAX,INT_MAX)==1000000999);
    { int lim[9]={60,70,80,40,40,40,40,40,40};
      qol_wait_result_t big=qol_wait_advance(0,0,lim,INT_MAX);
      qol_wait_result_t cyc=qol_wait_advance(0,0,lim,459);
      CHECK(cyc.clock_a==0 && cyc.clock_tick==0 && cyc.hours_crossed==9);
      CHECK(big.hours_crossed>4000000 && big.clock_a>=0 && big.clock_a<=8);
      int huge[9]={INT_MAX,INT_MAX,INT_MAX,INT_MAX,INT_MAX,INT_MAX,INT_MAX,INT_MAX,INT_MAX};
      qol_wait_result_t hw=qol_wait_advance(0,0,huge,INT_MAX);
      CHECK(hw.clock_tick==INT_MAX && hw.hours_crossed==0); }
    /* Extreme identity fields and an over-limit clock tick
     * must not overflow signed arithmetic. */
    CHECK(qol_friendly_identity_key(INT_MAX,INT_MAX,NULL)>=0);
    CHECK(qol_friendly_identity_key(INT_MAX,INT_MAX,NULL)!=
          qol_friendly_identity_key(INT_MAX-1,INT_MAX,NULL));
    { int lim[9]={60,60,60,60,60,60,60,60,60};
      qol_wait_result_t w2=qol_wait_advance(0,INT_MAX,lim,1);
      CHECK(w2.clock_a==1 && w2.clock_tick==0 && w2.hours_crossed==1);
      w2=qol_wait_advance(8,60,lim,1);
      CHECK(w2.clock_a==0 && w2.clock_tick==0 && w2.hours_crossed==1); }
    printf("qol_help %d checks %d fails\n",checks,fails);
    return fails?1:0;
}
