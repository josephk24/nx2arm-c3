// nx2arm-c3: which game this runtime was built for. Crysis 3 Remastered and Crysis Remastered (1) stay apart (the player's rule): the C3 touch HUD, its keys and
// its menu tabs (CRYSIS, HUD) only in Crysis 3's runtime; every other game, Crysis 1 included, keeps nx2Arm's own.
#include "game_profile.h"
int dm_is_c3(void);
int dm_is_c3(void) { return DM_GAME_PROGRAM_ID == 0x0100CD3010AE2000ull; }
