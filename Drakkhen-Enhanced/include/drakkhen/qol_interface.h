/* qol_interface.h -- Enhanced modern mouse mapping and
 * plain hover labels for the main-screen buttons. */
#ifndef DRAKKHEN_QOL_INTERFACE_H
#define DRAKKHEN_QOL_INTERFACE_H
#ifdef __cplusplus
extern "C" {
#endif
/* Play area (zone 1) and spell bar (zone 6): left click
 * acts (attack/cast/toggle), right click moves/selects/
 * steps. Other zones keep the original mapping. */
int qol_modern_button(int zone, int button);
const char *qol_zone_label(int zone);
/* 3x3 action grid, cells 0..8: talk, enter, steal, take,
 * auto-attack, magic item, search, exit, menu. */
const char *qol_grid_cell_label(int cell);
#ifdef __cplusplus
}
#endif
#endif
