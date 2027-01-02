/* SELECT shortcut arbitration, shared with HOST tests. Call every frame, even while another UI owns input. */
#ifndef OSK_MENU_INPUT_H
#define OSK_MENU_INPUT_H
#include "platform/input.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct OskMenuInput { u32 previous; f32 hold; int used; } OskMenuInput;
typedef enum OskMenuShortcut {
    OSK_MENU_SHORTCUT_NONE, OSK_MENU_SHORTCUT_TWEEN, OSK_MENU_SHORTCUT_INVENTORY,
    OSK_MENU_SHORTCUT_WAIT, OSK_MENU_SHORTCUT_MAGIC, OSK_MENU_SHORTCUT_CAMERA, OSK_MENU_SHORTCUT_KEY1, OSK_MENU_SHORTCUT_KEY2,
    OSK_MENU_SHORTCUT_MAP, OSK_MENU_SHORTCUT_SKILLS
} OskMenuShortcut;
/* A button that goes down in a menu, a conversation or a loading screen is none of the game's until it is let go (the one that closes
 * the journal may be the player's shout). On the pad as it is, every frame, before osk_ui_controls_apply; `held` starts at 0. */
void osk_menu_let_go(u32 *held, OskInput *in, int playing);
OskMenuShortcut osk_menu_input(OskMenuInput *state, const OskInput *in, f32 dt, int enabled);
#ifdef __cplusplus
}
#endif
#endif
