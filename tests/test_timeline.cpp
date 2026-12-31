// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "timeline-math.hpp"
#include "check.hpp"

using namespace mc;

int main()
{
	const int64_t s = 1000000;
	EditRange r;
	r.Init(60 * s, 10 * s, 0, 2 * s, 3 * s);
	CHECK(r.start == 10 * s && r.end == 60 * s);
	r.SetStart(100 * s); /* cannot pass the end */
	CHECK(r.start == 60 * s - EditRange::kMinLen);
	CHECK(r.fadeIn + r.fadeOut <= r.Length());
	r.Init(60 * s, 10 * s, 20 * s, 2 * s, 3 * s);
	r.SetFadeIn(100 * s); /* stops at the fade out */
	CHECK(r.fadeIn == 7 * s);
	r.SetFadeOut(-5);
	CHECK(r.fadeOut == 0);
	r.SetEnd(0);
	CHECK(r.end == 10 * s + EditRange::kMinLen);
	r.SetEnd(99 * s);
	CHECK(r.end == 60 * s);
	r.Init(50000, 0, 0, 0, 0); /* shorter than the minimum length */
	r.SetStart(40000);
	CHECK(r.start == 0 && r.end == 50000);

	TimelineView v;
	v.duration = 3600e6;
	v.left = 14;
	v.width = 800;
	v.ShowAll();
	CHECK_NEAR(v.X(1800e6), 414, 1e-6);
	CHECK_NEAR(v.T(414), 1800e6, 1);
	const double under = v.T(300);
	for (int i = 0; i < 60; i++)
		v.Zoom(0.8, 300);
	CHECK_NEAR(v.T(300), under, 1); /* the point under the mouse stays */
	CHECK_NEAR(v.span, 200000, 1);
	v.Zoom(1e9, 300);
	CHECK_NEAR(v.span, v.duration, 1);
	CHECK_NEAR(v.first, 0, 1);
	CHECK_NEAR(v.RulerStep(80), 600e6, 1);

	r.Init(60 * s, 10 * s, 20 * s, 0, 2 * s);
	v.duration = 60e6;
	v.ShowAll();
	const double sx = v.X(10e6), ex = v.X(20e6);
	CHECK(HitTest(r, v, sx + 2, Row::Middle, 9) == Handle::Start);
	CHECK(HitTest(r, v, sx + 2, Row::FadeKnobs, 9) == Handle::FadeIn); /* also with no fade yet */
	CHECK(HitTest(r, v, ex - 2, Row::Middle, 9) == Handle::End);
	CHECK(HitTest(r, v, v.X(18e6), Row::FadeKnobs, 9) == Handle::FadeOut);
	CHECK(HitTest(r, v, (sx + ex) / 2, Row::FadeKnobs, 9) == Handle::Playhead);
	r.Init(60 * s, 10 * s, 20 * s, 0, 2 * s, 3 * s, 4 * s);
	CHECK(HitTest(r, v, v.X(13e6), Row::AudioKnobs, 9) == Handle::AudioIn);
	CHECK(HitTest(r, v, v.X(16e6), Row::AudioKnobs, 9) == Handle::AudioOut);
	r.SetAudioIn(100 * s);
	CHECK(r.audioIn == 6 * s && r.fadeIn == 0 && r.fadeOut == 2 * s);
	r.SetEnd(15 * s); /* both pairs are fitted, each on its own */
	CHECK(r.audioIn == 3 * s && r.audioOut == 2 * s && r.fadeOut == 2 * s);
	/* playhead at 10 s in a view of 6 s */
	TimelineView f;
	f.duration = 60e6;
	f.width = 600;
	f.first = 5e6;
	f.span = 6e6;
	f.Follow(10.9e6, 10.97e6, true); /* still in view */
	CHECK_NEAR(f.first, 5e6, 0);
	f.Follow(10.97e6, 11.03e6, true); /* runs out of it: next page */
	CHECK_NEAR(f.first, 11.03e6 - 0.6e6, 1);
	f.Pan(2000); /* scrolled away while playing: stays */
	const double away = f.first;
	f.Follow(11.03e6, 11.06e6, true);
	CHECK_NEAR(f.first, away, 0);
	f.Follow(11.06e6, 11.06e6 + 1000, false);
	CHECK_NEAR(f.first, away, 0);
	f.Follow(11.06e6, 2e6, true); /* jump: shown */
	CHECK(f.Shows(2e6));
	printf("timeline: %d failures\n", fails);
	return fails;
}
