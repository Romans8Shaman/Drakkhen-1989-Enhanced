#include "drakkhen/qol_interface.h"

int qol_modern_button(int zone, int button)
{
    /* Play area (1) and spell bar (6): left acts. */
    if ((zone == 1 || zone == 6) && (button == 1 || button == 2))
        return button == 1 ? 2 : 1;
    return button;
}

const char *qol_zone_label(int zone)
{
    switch (zone) {
    case 1: return "LEFT: ATTACK/CAST  RIGHT: MOVE/SELECT";
    case 2: case 3: case 4: case 5:
        return "LEFT: SELECT  RIGHT: CHARACTER SHEET";
    case 6: return "LEFT: WEAPON/SPELL  RIGHT: PREV/NEXT SPELL";
    case 7: return "CLICK: CLEAR MESSAGE";
    case 8: return "ACTION BUTTONS: HOVER FOR NAME";
    case 9: return "CLICK: CHOOSE CASTER ROW";
    default: return "";
    }
}

const char *qol_grid_cell_label(int cell)
{
    static const char *labels[9] = {
        "TALK", "ENTER", "STEAL", "TAKE", "AUTO-ATTACK",
        "MAGIC ITEM", "SEARCH", "EXIT", "MENU"
    };
    if (cell < 0 || cell > 8) return "";
    return labels[cell];
}
