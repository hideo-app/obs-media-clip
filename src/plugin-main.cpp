// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-source.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("media-clip", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Media Clip";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Module.Description");
}

bool obs_module_load(void)
{
	RegisterClipSource();
	blog(LOG_INFO, "[media-clip] loaded");
	return true;
}

void obs_module_unload(void)
{
	FreeClipSource();
}
