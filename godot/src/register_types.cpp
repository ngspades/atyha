// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ngspades contributors
#include <gdextension_interface.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>

#include "atyha_godot.h"

using namespace godot;

static void initialize_atyha_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	GDREGISTER_ABSTRACT_CLASS(Atyha);
	GDREGISTER_CLASS(AtyhaHost);
	GDREGISTER_CLASS(AtyhaJoiner);
	GDREGISTER_CLASS(AtyhaLister);
}

static void uninitialize_atyha_module(ModuleInitializationLevel p_level) {
}

extern "C" {
GDExtensionBool GDE_EXPORT atyha_library_init(GDExtensionInterfaceGetProcAddress p_get_proc_address, GDExtensionClassLibraryPtr p_library,
		GDExtensionInitialization *r_initialization) {
	godot::GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);
	init_obj.register_initializer(initialize_atyha_module);
	init_obj.register_terminator(uninitialize_atyha_module);
	init_obj.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);
	return init_obj.init();
}
}
