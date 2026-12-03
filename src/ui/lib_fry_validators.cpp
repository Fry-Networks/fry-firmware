// Builds lib/fry_ui/fry_validators.cpp into display-enabled envs only.
#if defined(FRY_HAS_DISPLAY)
#include "fry_inc.h"
#include FRY_INC_LIB(fry_validators.cpp)
#endif
