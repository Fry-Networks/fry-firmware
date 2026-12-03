// Builds lib/fry_ui/display_model.cpp into display-enabled envs only.
#if defined(FRY_HAS_DISPLAY)
#include "fry_inc.h"
#include FRY_INC_LIB(display_model.cpp)
#endif
