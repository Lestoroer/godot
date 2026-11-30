// lestoroer#bead-filler
#include "register_types.h"

#include "bead_filler_simulation.h"

#include "core/object/class_db.h"

void initialize_bead_filler_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	GDREGISTER_CLASS(BeadFillerSimulation);
}

void uninitialize_bead_filler_module(ModuleInitializationLevel p_level) {
}
