// Builds lib/fry_ui/display_renderer_v2.cpp into display-enabled envs only.
#if defined(FRY_HAS_DISPLAY)
#include "fry_inc.h"
#include FRY_INC_LIB(display_renderer_v2.cpp)
#endif
