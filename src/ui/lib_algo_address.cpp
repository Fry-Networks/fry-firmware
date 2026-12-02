// Builds lib/fry_ui/algo_address.cpp into display-enabled envs only.
#if defined(FRY_HAS_DISPLAY)
#include "fry_inc.h"
#include FRY_INC_LIB(algo_address.cpp)
#endif
