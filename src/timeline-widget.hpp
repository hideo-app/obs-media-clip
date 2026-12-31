// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Timeline of the clip editor: ruler, waveform, start / end handles, fade
// knobs (picture on top, sound at the bottom) and playhead. Wheel zooms, Shift + wheel or middle drag scrolls.

#pragma once

#include "timeline-math.hpp"

#include <QWidget>

#include <functional>
#include <vector>

class TimelineWidget : public QWidget {
public:
	explicit TimelineWidget(QWidget *parent = nullptr);

	mc::EditRange range;
	int64_t playhead = 0;
	bool audioFades = false; /* show the knobs of the sound */

	float volume = 1.0f;     /* height of the waveform */

	std::function<void(mc::Handle)> onRangeChanged; /* while dragging */
	std::function<void(int64_t)> onSeek;

	void Reset();
	void SetPlayhead(int64_t us, bool playing);
	void SetPeaks(std::vector<float> peaks, int64_t binUs);
	bool Dragging() const { return drag != mc::Handle::None; }

	QSize sizeHint() const override { return QSize(700, 116); }
	QSize minimumSizeHint() const override { return QSize(300, 100); }

protected:
	void paintEvent(QPaintEvent *) override;
	void resizeEvent(QResizeEvent *) override;
	void mousePressEvent(QMouseEvent *) override;
	void mouseMoveEvent(QMouseEvent *) override;
	void mouseReleaseEvent(QMouseEvent *) override;
	void mouseDoubleClickEvent(QMouseEvent *) override;
	void wheelEvent(QWheelEvent *) override;

private:
	mc::Handle HandleAt(const QPointF &p) const;
	void DragTo(double x);
	void UpdateCursor(const QPointF &p);
	QRectF Track() const;

	mc::TimelineView view;
	std::vector<float> peaks;
	int64_t peakBinUs = 10000;
	mc::Handle drag = mc::Handle::None;
	double dragOffset = 0; /* us between the mouse and the grabbed point */
	bool panning = false;
	double panX = 0;
};

/* 1:02:03.456 */
QString FormatTime(int64_t us, int decimals = 3);
