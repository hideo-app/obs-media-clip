// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Clip editor: preview with sound, timeline and exact values. It lives inside
// the OBS properties window of the source, in place of the plain preview.

#pragma once

#include <obs-module.h>

#include <string>

/* Label of the "Edit clip" button with an invisible mark of the source, used
 * to find the properties window that belongs to it. */
std::string EditorButtonText(unsigned id);

/* Puts the editor in the properties window that is being opened. OBS has no
 * API for this: if the window is not the expected one, the button stays. */
void EmbedClipEditor(obs_source_t *source, unsigned id);

/* Editor in a window of its own. UI thread, blocks until it is closed. */
void RunClipEditor(obs_source_t *source);
