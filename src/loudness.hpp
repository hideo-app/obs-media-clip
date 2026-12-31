// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Loudness of a part of a file (ITU-R BS.1770-4 / EBU R128 integrated) and the
// volume that brings it to the common level.

#pragma once

#include "media-decoder.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

namespace mc {

constexpr double kTargetLufs = -16.0;
constexpr double kMaxPeakDb = -1.0; /* louder peaks would be cut */
constexpr double kMinVolumeDb = -60.0, kMaxVolumeDb = 30.0;
constexpr double kSilence = -INFINITY;

struct Biquad {
	double b0, b1, b2, a1, a2;
};

/* Fed with consecutive samples of the same format. */
class LoudnessMeter {
public:
	LoudnessMeter(int sampleRate, int channels);
	/* first sample and number of samples of the item */
	void Add(const MediaItem &item, size_t from, size_t count);
	double Lufs() const; /* kSilence if there is nothing to hear */
	double PeakDb() const { return peak > 0 ? 20 * std::log10(peak) : kSilence; }

private:
	struct State {
		double z[2][2] = {};
	};
	const Biquad shelf, highPass;
	const std::vector<double> weights;
	const size_t stepLength; /* 100 ms */
	std::vector<State> states;
	std::vector<double> steps; /* mean square of each step */
	double sum = 0;
	size_t filled = 0;
	double peak = 0;
};

/* Volume for the target level, less if the peaks would go over the limit. */
inline double NormalizeVolume(double lufs, double peakDb, bool &limited)
{
	const double wanted = kTargetLufs - lufs, most = kMaxPeakDb - peakDb;
	limited = most < wanted;
	/* rounded down, to the step of the field */
	return std::clamp(std::floor(std::min(wanted, most) * 10 + 1e-6) / 10, kMinVolumeDb, kMaxVolumeDb);
}

/* Measures a range in the background. */
class LoudnessReader {
public:
	/* the sound file if it can be opened, else the media file: as the player */
	LoudnessReader(const std::string &path, const std::string &soundPath, int64_t startUs, int64_t endUs);
	~LoudnessReader();

	const int64_t startUs, endUs;
	bool Done() const { return done; }
	double Progress() const { return progress; }
	/* once done */
	double Lufs() const { return lufs; }
	double PeakDb() const { return peakDb; }

private:
	void Run(const std::string &path, const std::string &soundPath);

	MediaDecoder decoder;
	std::atomic<bool> done{false};
	std::atomic<double> progress{0};
	double lufs = kSilence, peakDb = kSilence;
	std::thread thread;
};

} // namespace mc
