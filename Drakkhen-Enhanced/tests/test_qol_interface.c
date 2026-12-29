#include "drakkhen/qol_interface.h"
#include <stdio.h>
#include <string.h>
static int checks, failures;
static void check(int ok, const char *what){checks++; if(!ok){failures++; printf("FAIL %s\n",what);}}
int main(void){
    check(qol_modern_button(1,2)==1 && qol_modern_button(1,1)==2,"play area left acts");
    check(qol_modern_button(6,2)==1,"spell bar left toggles");
    check(qol_modern_button(2,2)==2,"portrait left selects unchanged");
    check(qol_modern_button(7,2)==2,"message zone unchanged");
    check(strcmp(qol_grid_cell_label(0),"TALK")==0 && strcmp(qol_grid_cell_label(1),"ENTER")==0 && strcmp(qol_grid_cell_label(2),"STEAL")==0 && strcmp(qol_grid_cell_label(3),"TAKE")==0 && strcmp(qol_grid_cell_label(4),"AUTO-ATTACK")==0 && strcmp(qol_grid_cell_label(5),"MAGIC ITEM")==0 && strcmp(qol_grid_cell_label(6),"SEARCH")==0 && strcmp(qol_grid_cell_label(7),"EXIT")==0 && strcmp(qol_grid_cell_label(8),"MENU")==0,"grid labels match dispatch");
    check(qol_zone_label(1)[0]=='L',"zone label present");
    check(strstr(qol_zone_label(6),"PREV/NEXT")!=0,"spell bar label: both halves");
    check(strstr(qol_zone_label(9),"CASTER")!=0,"spell row label names action");
    printf("qol_interface: %d checks, %d failures\n",checks,failures);
    return failures?1:0;
}
