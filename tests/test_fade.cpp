// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-params.hpp"
#include "check.hpp"

using namespace mc;

int main()
{
	/* 10 s clip from 5 s to 15 s, 2 s in, 1 s out */
	const int64_t s = 1000000;
	auto g = [&](double t) { return FadeGain((int64_t)(t * s), 5 * s, 15 * s, 2 * s, 1 * s); };
	CHECK_NEAR(g(4), 0, 0);
	CHECK_NEAR(g(5), 0, 0);
	CHECK_NEAR(g(6), 0.5, 1e-9);
	CHECK_NEAR(g(7), 1, 0);
	CHECK_NEAR(g(14), 1, 0);
	CHECK_NEAR(g(14.75), 0.25, 1e-9);
	CHECK_NEAR(g(15), 0, 0);
	CHECK_NEAR(g(16), 0, 0);

	/* no fades: always visible, also at the very end */
	CHECK_NEAR(FadeGain(15 * s, 5 * s, 15 * s, 0, 0), 1, 0);
	/* unknown end */
	CHECK_NEAR(FadeGain(100 * s, 0, kNoEnd, s, s), 1, 0);
	/* fades longer than the clip: shortened to 2/3 s + 1/3 s */
	CHECK_NEAR(FadeGain(666667, 0, s, 4 * s, 2 * s), 1, 1e-5);
	CHECK_NEAR(FadeGain(333333, 0, s, 4 * s, 2 * s), 0.5, 1e-5);

	int64_t a, b;
	ClipParams p;
	ResolveRange(p, 10 * s, a, b);
	CHECK(a == 0 && b == 10 * s);
	p.startUs = 3 * s;
	p.endUs = 20 * s;
	ResolveRange(p, 10 * s, a, b);
	CHECK(a == 3 * s && b == 10 * s);
	p.startUs = 12 * s;
	ResolveRange(p, 10 * s, a, b);
	CHECK(a == 0 && b == 10 * s);
	p.endUs = 0;
	ResolveRange(p, 0, a, b);
	CHECK(a == 12 * s && b == kNoEnd);
	printf("fade: %d failures\n", fails);
	return fails;
}
