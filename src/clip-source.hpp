// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// The "Media Clip" source. Pictures go through a hidden async child source, so
// OBS does the colour conversion; the clip source draws it with the fade.

#pragma once

#include "clip-player.hpp"
#include "placement.hpp"

#include <obs-module.h>
#include <graphics/vec4.h>

#include <memory>

#define MC_SOURCE_ID "media_clip_source"

/* setting: instance used by the clip editor (starts paused, no fades while paused) */
#define MC_S_EDITOR "editor_preview"

class ClipSource {
public:
	ClipSource(obs_data_t *settings, obs_source_t *source);
	~ClipSource();

	void Update(obs_data_t *settings);
	void Activate();
	void Deactivate();
	void Show(bool on);
	void VideoTick();
	void VideoRender();
	uint32_t Width() const;
	uint32_t Height() const;
	gs_color_space ColorSpace(size_t count, const gs_color_space *preferred) const;
	void EnumActive(obs_source_enum_proc_t cb, void *param);

	mc::ClipPlayer &Player() { return *player; }
	void FadeOutAndStop();
	/* The editor is shown inside the properties window: no button needed. */
	std::atomic<const void *> embedded{nullptr};
	obs_properties_t *Properties();

	static mc::ClipParams ReadParams(obs_data_t *settings);

private:
	void SetOnAir(bool on);
	void UpdateReady();
	void CheckOnAir();
	void ReadCanvas();
	bool Framed() const;
	void TickCover(const mc::ClipPlayer::Status &s);
	void CheckCrop();
	gs_texture_t *CropPicture(uint32_t w, uint32_t h);
	void DrawPicture(gs_texture_t *cropped);
	mc::Placement PlaceVideo(uint32_t w, uint32_t h) const;
	void OutputVideo(const mc::MediaItem &item, uint64_t ts, bool still);
	void OutputAudio(const mc::MediaItem &item, uint64_t ts, bool jump, size_t before);

	obs_source_t *source;
	obs_source_t *child = nullptr;
	std::unique_ptr<mc::ClipPlayer> player;
	std::atomic<uint16_t> maxLuminance{0};
	std::atomic<int> width{0}, height{0};
	std::atomic<mc::Fit> fit{mc::Fit::Original};
	std::atomic<mc::Crop> crop{mc::Crop()};
	std::atomic<bool> blackBackground{false};
	std::atomic<uint32_t> canvasWidth{0}, canvasHeight{0};
	std::atomic<bool> clearOnEnd{true};
	std::atomic<int64_t> fadeOutUs{0};

	/* The black frame that fades on its own, with background_fade > 0. */
	std::atomic<int64_t> backgroundFadeUs{0};
	std::atomic<int64_t> fadeInUs{0};
	std::atomic<float> cover{0.0f};      /* opacity of the whole frame */
	std::atomic<bool> covering{false};   /* there is a frame, even with no picture */
	std::atomic<bool> entering{false};   /* just gone on air: from zero */
	std::atomic<bool> softStop{false};   /* stopped with a fade while not playing */
	uint64_t coverAt = 0;

	bool restartOnActivate = true;

	/* graphics thread; see CheckOnAir() */
	std::atomic<bool> onAir{false};
	std::atomic<bool> shown{false};
	bool seen = false;  /* found in the output since it went on air */
	bool stale = false; /* OBS still counts it as active by mistake */
	int missing = 0;
	uint64_t checkedAt = 0;

	const unsigned editorId;
	bool editor = false;
	uint64_t audioEnd = 0; /* player thread: end of the last sound sent */
	bool queued = false; /* player thread: pictures sent since the last still */

	/* graphics thread */
	std::atomic<float> gain{1.0f};
	std::atomic<bool> toTransparent{false};
	std::atomic<uint32_t> fadeColor{0xFF000000};
	gs_texrender_t *texrender = nullptr;
	gs_texrender_t *cropTarget = nullptr; /* only for a fitted crop */

	obs_hotkey_pair_id hkPlay = OBS_INVALID_HOTKEY_PAIR_ID;
	obs_hotkey_id hkRestart = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id hkStop = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id hkFade = OBS_INVALID_HOTKEY_ID;
};

bool RegisterClipSource();
void FreeClipSource();
