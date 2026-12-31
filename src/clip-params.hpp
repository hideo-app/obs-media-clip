// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Clip settings and fade math. All times are microseconds of the media file.

#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

namespace mc {

constexpr int64_t kNoEnd = INT64_MAX;

struct ClipParams {
	std::string path;
	std::string soundPath; /* replaces the sound of the file; empty = original */
	bool hwDecode = false;
	bool loop = false;
	int64_t startUs = 0;
	int64_t endUs = 0; /* 0 = end of the file */
	int64_t fadeInUs = 0;
	int64_t fadeOutUs = 0;
	/* sound with its own fades; otherwise it follows the picture */
	bool audioFades = false;
	int64_t audioInUs = 0;
	int64_t audioOutUs = 0;
	double volumeDb = 0;
	/* a video that does not loop goes on for this long after its end, on
	 * its last moment: time for the background to leave */
	int64_t tailUs = 0;

	int64_t SoundIn() const { return audioFades ? audioInUs : fadeInUs; }
	int64_t SoundOut() const { return audioFades ? audioOutUs : fadeOutUs; }
};

/* Playable range for a file of the given duration (0 = unknown). */
inline void ResolveRange(const ClipParams &p, int64_t durationUs, int64_t &start, int64_t &end)
{
	end = durationUs > 0 ? durationUs : kNoEnd;
	if (p.endUs > 0)
		end = std::min(end, p.endUs);
	start = std::max<int64_t>(0, p.startUs);
	/* start past the end: ignore it rather than playing nothing */
	if (start >= end)
		start = 0;
}

/* Linear fade level at time t: 0 = fully faded, 1 = untouched. Fades longer
 * than the clip are shortened in proportion so that they never overlap. */
inline double FadeGain(int64_t t, int64_t start, int64_t end, int64_t fadeIn, int64_t fadeOut)
{
	double in = (double)std::max<int64_t>(0, fadeIn);
	double out = (double)std::max<int64_t>(0, fadeOut);
	const double len = (double)(end - start);
	if (in + out > len && len > 0) {
		const double k = len / (in + out);
		in *= k;
		out *= k;
	}
	double g = 1.0;
	if (in > 0)
		g = std::min(g, (double)(t - start) / in);
	if (out > 0)
		g = std::min(g, (double)(end - t) / out);
	return std::clamp(g, 0.0, 1.0);
}

} // namespace mc
