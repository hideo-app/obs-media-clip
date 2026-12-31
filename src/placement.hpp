// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Where the video goes: cropped, then as it is or fitted to the canvas.

#pragma once

#include <algorithm>
#include <cmath>

namespace mc {

/* how the picture fills the canvas */
enum class Fit { Original, Width, Height };

/* pixels of the video as it is seen, after its rotation */
struct Crop {
	int top = 0, bottom = 0, left = 0, right = 0;
	bool Any() const { return top > 0 || bottom > 0 || left > 0 || right > 0; }
};

/* A crop that leaves nothing of the picture is not used at all. */
inline bool CropFits(const Crop &c, int width, int height)
{
	return c.top >= 0 && c.bottom >= 0 && c.left >= 0 && c.right >= 0 &&
	       (long long)c.left + c.right < width && (long long)c.top + c.bottom < height;
}

struct Placement {
	int width = 0, height = 0;        /* size of the source */
	double x = 0, y = 0;              /* top left corner of the whole video */
	double scaleX = 1, scaleY = 1;
	int left = 0, top = 0, cx = 0, cy = 0; /* what is left of it after the crop */
};

/* In the middle of the canvas, on whole pixels for sharp borders. */
inline Placement Place(int width, int height, Crop crop, Fit fit, int canvasWidth, int canvasHeight)
{
	if (!CropFits(crop, width, height))
		crop = Crop();
	const int w = width - crop.left - crop.right, h = height - crop.top - crop.bottom;
	Placement p;
	p.width = p.cx = w;
	p.height = p.cy = h;
	if (fit != Fit::Original && w > 0 && h > 0) {
		const double scale = fit == Fit::Width ? (double)canvasWidth / w : (double)canvasHeight / h;
		p.width = canvasWidth;
		p.height = canvasHeight;
		p.cx = std::max(1, (int)std::lround(w * scale));
		p.cy = std::max(1, (int)std::lround(h * scale));
		p.left = (int)std::floor((canvasWidth - p.cx) / 2.0);
		p.top = (int)std::floor((canvasHeight - p.cy) / 2.0);
		p.scaleX = (double)p.cx / w;
		p.scaleY = (double)p.cy / h;
	}
	p.x = p.left - crop.left * p.scaleX;
	p.y = p.top - crop.top * p.scaleY;
	return p;
}

} // namespace mc
