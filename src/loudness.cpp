// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "loudness.hpp"

namespace mc {

static constexpr double kPi = 3.14159265358979323846;

/* K-weighting for any sample rate; at 48 kHz these are the values of BS.1770 */
static Biquad Shelf(int rate)
{
	const double k = std::tan(kPi * 1681.974450955533 / rate), q = 0.7071752369554196;
	const double vh = std::pow(10.0, 3.999843853973347 / 20), vb = std::pow(vh, 0.4996667741545416);
	const double a0 = 1 + k / q + k * k;
	return {(vh + vb * k / q + k * k) / a0, 2 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
		2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
}

static Biquad HighPass(int rate)
{
	const double k = std::tan(kPi * 38.13547087602444 / rate), q = 0.5003270373238773;
	const double a0 = 1 + k / q + k * k;
	return {1, -2, 1, 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
}

/* OBS channel layouts: no LFE, rear and side channels count more */
static std::vector<double> Weights(int channels)
{
	const double s = 1.41;
	switch (channels) {
	case 1: return {2}; /* OBS plays it on both sides */
	case 3: return {1, 1, 0};
	case 4: return {1, 1, 1, s};
	case 5: return {1, 1, 1, 0, s};
	case 6: return {1, 1, 1, 0, s, s};
	case 8: return {1, 1, 1, 0, s, s, s, s};
	default: return std::vector<double>(channels, 1.0);
	}
}

LoudnessMeter::LoudnessMeter(int rate, int channels)
	: shelf(Shelf(rate)),
	  highPass(HighPass(rate)),
	  weights(Weights(channels)),
	  stepLength((size_t)std::max(1, rate / 10)),
	  states(channels)
{
}

void LoudnessMeter::Add(const MediaItem &item, size_t from, size_t count)
{
	auto run = [](const Biquad &f, double (&z)[2], double x) {
		const double y = f.b0 * x + z[0];
		z[0] = f.b1 * x - f.a1 * y + z[1];
		z[1] = f.b2 * x - f.a2 * y;
		return y;
	};
	const size_t channels = std::min(states.size(), item.planes.size());
	for (size_t i = from; i < from + count; i++) {
		for (size_t c = 0; c < channels; c++) {
			const double x = item.planes[c][i];
			peak = std::max(peak, std::fabs(x));
			const double y = run(highPass, states[c].z[1], run(shelf, states[c].z[0], x));
			sum += weights[c] * y * y;
		}
		if (++filled == stepLength) {
			steps.push_back(sum / (double)stepLength);
			sum = 0;
			filled = 0;
		}
	}
}

double LoudnessMeter::Lufs() const
{
	auto level = [](double power) { return power > 0 ? -0.691 + 10 * std::log10(power) : kSilence; };
	/* blocks of 400 ms every 100 ms; a shorter clip is a single block */
	std::vector<double> blocks;
	for (size_t i = 0; i + 4 <= steps.size(); i++)
		blocks.push_back((steps[i] + steps[i + 1] + steps[i + 2] + steps[i + 3]) / 4);
	if (blocks.empty()) {
		double total = sum;
		for (double s : steps)
			total += s * (double)stepLength;
		const size_t samples = steps.size() * stepLength + filled;
		if (samples)
			blocks.push_back(total / (double)samples);
	}
	/* silence does not count, nor do the parts 10 LU below the average */
	auto average = [&](double gate) {
		double total = 0;
		size_t n = 0;
		for (double b : blocks)
			if (level(b) > gate) {
				total += b;
				n++;
			}
		return n ? level(total / (double)n) : kSilence;
	};
	const double all = average(-70);
	return all == kSilence ? all : average(std::max(-70.0, all - 10));
}

LoudnessReader::LoudnessReader(const std::string &path, const std::string &soundPath, int64_t start, int64_t end)
	: startUs(start), endUs(end)
{
	thread = std::thread([this, path, soundPath]() {
		Run(path, soundPath);
		done = true;
	});
}

LoudnessReader::~LoudnessReader()
{
	decoder.abort = true;
	thread.join();
}

void LoudnessReader::Run(const std::string &path, const std::string &soundPath)
{
	std::string error;
	if ((soundPath.empty() || !decoder.Open(soundPath, false, true, error)) &&
	    !decoder.Open(path, false, true, error))
		return;
	decoder.SeekExact(startUs);
	std::unique_ptr<LoudnessMeter> meter;
	MediaItem item;
	while (!decoder.abort && decoder.Next(item) && item.pts < endUs) {
		if (item.isVideo || !item.Samples())
			continue;
		if (!meter)
			meter = std::make_unique<LoudnessMeter>(item.sampleRate, (int)item.planes.size());
		const size_t left = (size_t)((endUs - item.pts) * item.sampleRate / 1000000);
		meter->Add(item, 0, std::min(item.Samples(), left));
		progress = std::clamp((double)(item.pts - startUs) / (double)(endUs - startUs), 0.0, 1.0);
	}
	if (meter) {
		lufs = meter->Lufs();
		peakDb = meter->PeakDb();
	}
}

} // namespace mc
