// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Clip editor logic without Qt: the edited range with its constraints, and the
// zoomable mapping between time and pixels. Times are microseconds.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mc {

/* Always valid: 0 <= start < end <= duration, fades fit in the clip. */
struct EditRange {
	static constexpr int64_t kMinLen = 100000;

	int64_t duration = 0;
	int64_t start = 0, end = 0;
	int64_t fadeIn = 0, fadeOut = 0;
	int64_t audioIn = 0, audioOut = 0; /* used if the sound has its own fades */

	int64_t MinLen() const { return std::min(kMinLen, duration); }
	int64_t Length() const { return end - start; }

	void Init(int64_t dur, int64_t s, int64_t e, int64_t in, int64_t out, int64_t aIn = 0, int64_t aOut = 0)
	{
		duration = std::max<int64_t>(1, dur);
		end = e > 0 ? std::min(e, duration) : duration;
		start = std::clamp<int64_t>(s, 0, duration);
		if (start >= end)
			start = 0; /* same rule as the playback */
		fadeIn = std::max<int64_t>(0, in);
		fadeOut = std::max<int64_t>(0, out);
		audioIn = std::max<int64_t>(0, aIn);
		audioOut = std::max<int64_t>(0, aOut);
		FitFades();
	}
	void SetStart(int64_t t)
	{
		start = std::clamp<int64_t>(t, 0, std::max<int64_t>(0, end - MinLen()));
		FitFades();
	}
	void SetEnd(int64_t t)
	{
		end = std::clamp<int64_t>(t, std::min(duration, start + MinLen()), duration);
		FitFades();
	}
	void SetFadeIn(int64_t d) { fadeIn = std::clamp<int64_t>(d, 0, Length() - fadeOut); }
	void SetFadeOut(int64_t d) { fadeOut = std::clamp<int64_t>(d, 0, Length() - fadeIn); }
	void SetAudioIn(int64_t d) { audioIn = std::clamp<int64_t>(d, 0, Length() - audioOut); }
	void SetAudioOut(int64_t d) { audioOut = std::clamp<int64_t>(d, 0, Length() - audioIn); }

private:
	void Fit(int64_t &in, int64_t &out) const
	{
		const int64_t len = Length(), sum = in + out;
		if (sum <= len)
			return;
		in = (int64_t)((double)in * (double)len / (double)sum);
		out = std::min(out, len - in);
	}
	void FitFades()
	{
		Fit(fadeIn, fadeOut);
		Fit(audioIn, audioOut);
	}
};

struct TimelineView {
	double duration = 1; /* us */
	double first = 0;    /* time at the left edge */
	double span = 1;     /* time shown */
	double left = 0, width = 1; /* pixels */

	double MinSpan() const { return std::min(duration, 200000.0); }

	void ShowAll()
	{
		first = 0;
		span = duration;
	}
	double X(double t) const { return left + (t - first) / span * width; }
	double T(double x) const { return std::clamp(first + (x - left) / width * span, 0.0, duration); }
	/* factor < 1 zooms in; the time under x stays there */
	void Zoom(double factor, double x)
	{
		const double k = std::clamp((x - left) / width, 0.0, 1.0);
		const double t = first + k * span;
		span = std::clamp(span * factor, MinSpan(), duration);
		first = t - k * span;
		Clamp();
	}
	void Pan(double pixels)
	{
		first += pixels / width * span;
		Clamp();
	}
	void Reveal(double t)
	{
		if (t < first || t > first + span)
			first = t - span * 0.1;
		Clamp();
	}
	bool Shows(double t) const { return t >= first && t <= first + span; }
	/* The playhead moved. While playing the view goes along only if it was
	 * showing it: who scrolled elsewhere stays there. A jump (play from the
	 * start, a point typed in) is always shown. */
	void Follow(double from, double to, bool playing)
	{
		if (std::fabs(to - from) > 500000 || (playing && Shows(from)))
			Reveal(to);
	}
	void Clamp() { first = std::clamp(first, 0.0, std::max(0.0, duration - span)); }

	/* Round step for the ruler, at least minPixels apart. */
	double RulerStep(double minPixels) const
	{
		static const double steps[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1,   2,    5,    10,
					       15,   30,   60,   120, 300, 600, 900, 1800, 3600, 7200};
		const double want = minPixels * span / width / 1e6;
		for (double s : steps)
			if (s >= want)
				return s * 1e6;
		return std::ceil(want / 7200) * 7200 * 1e6;
	}
};

enum class Handle { None, Start, End, FadeIn, FadeOut, AudioIn, AudioOut, Playhead };

/* Part of the track under the mouse: only the edges have fade knobs. */
enum class Row { FadeKnobs, Middle, AudioKnobs };

/* The fade knobs are on the top edge of the clip, those of the sound on the
 * bottom edge, start / end on the sides:
 * the row under the mouse decides between them when they overlap. */
inline Handle HitTest(const EditRange &r, const TimelineView &v, double x, Row row, double reach)
{
	const double sx = v.X((double)r.start), ex = v.X((double)r.end);
	if (row != Row::Middle) {
		const bool sound = row == Row::AudioKnobs;
		const double ix = v.X((double)(r.start + (sound ? r.audioIn : r.fadeIn)));
		const double ox = v.X((double)(r.end - (sound ? r.audioOut : r.fadeOut)));
		const double di = std::fabs(x - ix), dO = std::fabs(x - ox);
		if (std::min(di, dO) <= reach) {
			/* same spot: the one that can move that way */
			const bool in = di == dO ? x < ix : di < dO;
			return sound ? (in ? Handle::AudioIn : Handle::AudioOut) : (in ? Handle::FadeIn : Handle::FadeOut);
		}
	}
	const double ds = std::fabs(x - sx), de = std::fabs(x - ex);
	if (std::min(ds, de) <= reach)
		return ds < de || (ds == de && x < sx) ? Handle::Start : Handle::End;
	return Handle::Playhead;
}

} // namespace mc
