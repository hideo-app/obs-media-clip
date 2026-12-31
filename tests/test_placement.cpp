// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "placement.hpp"
#include "check.hpp"

#include <cstdio>

using namespace mc;

static bool Is(const Placement &p, int width, int height, int left, int top, int cx, int cy)
{
	const bool ok = p.width == width && p.height == height && p.left == left && p.top == top && p.cx == cx &&
			p.cy == cy;
	if (!ok)
		printf("%dx%d, picture %d,%d %dx%d\n", p.width, p.height, p.left, p.top, p.cx, p.cy);
	return ok;
}

int main()
{
	const Crop none;
	CHECK(Is(Place(640, 480, none, Fit::Original, 1920, 1080), 640, 480, 0, 0, 640, 480));
	CHECK(Is(Place(640, 480, none, Fit::Height, 1920, 1080), 1920, 1080, 240, 0, 1440, 1080));
	CHECK(Is(Place(640, 480, none, Fit::Width, 1920, 1080), 1920, 1080, 0, -180, 1920, 1440));

	/* 16:9 with black bars inside: useful picture 3840x1728 */
	const Crop bars{216, 216, 0, 0};
	Placement p = Place(3840, 2160, bars, Fit::Height, 1920, 1080);
	CHECK(Is(p, 1920, 1080, -240, 0, 2400, 1080));
	CHECK_NEAR(p.y, -135, 1e-9);
	CHECK_NEAR(p.scaleY, 0.625, 1e-9);
	CHECK(Is(Place(3840, 2160, bars, Fit::Width, 1920, 1080), 1920, 1080, 0, 108, 1920, 864));
	CHECK(Is(Place(3840, 2160, bars, Fit::Original, 1920, 1080), 3840, 1728, 0, 0, 3840, 1728));

	/* one side only: the rest is centred */
	p = Place(640, 360, {0, 0, 160, 0}, Fit::Height, 1280, 720);
	CHECK(Is(p, 1280, 720, 160, 0, 960, 720));
	CHECK_NEAR(p.x, 160 - 320, 1e-9);

	/* refused */
	for (const Crop &c : {Crop{180, 180, 0, 0}, Crop{0, 0, 640, 0}, Crop{0, 0, 2000000000, 2000000000}, Crop{-1, 0, 0, 0}}) {
		CHECK(!CropFits(c, 640, 360));
		CHECK(Is(Place(640, 360, c, Fit::Original, 1280, 720), 640, 360, 0, 0, 640, 360));
	}
	CHECK(Is(Place(640, 360, {179, 180, 0, 639}, Fit::Original, 1280, 720), 1, 1, 0, 0, 1, 1));
	printf("placement: %d failures\n", fails);
	return fails;
}
