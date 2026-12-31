// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-player.hpp"

#include <chrono>
#include <cmath>

namespace mc {

/* Pictures and sound are handed over slightly early, with exact timestamps. */
static constexpr uint64_t kLeadNs = 8000000;
/* Later than this (slow disk, heavy decoding): shift the clock, do not rush. */
static constexpr uint64_t kMaxLateNs = 150000000;

ClipPlayer::ClipPlayer(Callbacks callbacks) : cb(std::move(callbacks))
{
	thread = std::thread([this]() { Run(); });
}

ClipPlayer::~ClipPlayer()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		quit = true;
	}
	reader.Abort();
	cond.notify_all();
	thread.join();
}

/* ---- any thread ---------------------------------------------------------- */

void ClipPlayer::SetParams(const ClipParams &p)
{
	std::lock_guard<std::mutex> lock(mutex);
	const bool reopen = p.path != params.path || p.hwDecode != params.hwDecode;
	const bool newSound = p.soundPath != params.soundPath;
	const int64_t oldStart = start;
	params = p;
	if (reopen) {
		commands.open = true;
		starting = starting || state == PlayState::Playing;
		info = MediaInfo(); /* no longer valid */
	} else {
		ResolveRange(params, info.durationUs, start, end);
		if (start != oldStart && state != PlayState::Playing)
			commands.prime = true;
		if (newSound)
			commands.sound = true;
		commands.wake = true;
	}
	cond.notify_all();
}

ClipParams ClipPlayer::GetParams() const
{
	std::lock_guard<std::mutex> lock(mutex);
	return params;
}

void ClipPlayer::Restart()
{
	std::lock_guard<std::mutex> lock(mutex);
	commands.stop = false;
	commands.pause.reset();
	commands.seek.reset();
	commands.restart = true;
	stopping = false;
	starting = !params.path.empty();
	cond.notify_all();
}

void ClipPlayer::SetPaused(bool paused)
{
	std::lock_guard<std::mutex> lock(mutex);
	commands.pause = paused;
	if (!paused && state != PlayState::Playing && state != PlayState::Paused)
		starting = !params.path.empty();
	cond.notify_all();
}

void ClipPlayer::Stop()
{
	std::lock_guard<std::mutex> lock(mutex);
	StopLocked();
	cond.notify_all();
}

void ClipPlayer::StopLocked()
{
	commands.restart = false;
	commands.pause.reset();
	commands.seek.reset();
	commands.stop = true;
	starting = false;
	stopping = true;
}

void ClipPlayer::Seek(int64_t us)
{
	std::lock_guard<std::mutex> lock(mutex);
	commands.seek = std::max<int64_t>(0, us); /* only the latest one counts */
	cond.notify_all();
}

void ClipPlayer::FadeOutAndStop(int64_t durationUs)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (state != PlayState::Playing) {
		StopLocked();
	} else if (manualStart < 0 && !tailStart) {
		manualStart = PositionLocked();
		manualLen = std::max<int64_t>(1, durationUs);
		commands.wake = true;
	}
	cond.notify_all();
}

void ClipPlayer::SetReady(bool ready)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (ready == keepReady)
		return;
	keepReady = ready;
	commands.ready = true;
	cond.notify_all();
}

ClipPlayer::Status ClipPlayer::GetStatus() const
{
	std::lock_guard<std::mutex> lock(mutex);
	Status s;
	s.state = state;
	s.positionUs = PositionLocked();
	s.startUs = state == PlayState::Playing ? runStart : start;
	s.endUs = end;
	s.gain = GainLocked(s.positionUs);
	s.starting = starting;
	s.stopping = stopping;
	s.leaving = tailStart != 0;
	s.info = info;
	return s;
}

int64_t ClipPlayer::PositionLocked() const
{
	if (state != PlayState::Playing)
		return anchorPos;
	const uint64_t now = cb.now();
	const int64_t pos = now > anchorOs ? anchorPos + (int64_t)((now - anchorOs) / 1000) : anchorPos;
	return std::min(pos, EndLocked());
}

/* End of the range, or of a "fade out and stop" that comes first. */
int64_t ClipPlayer::EndLocked() const
{
	return manualStart >= 0 ? std::min(end, manualStart + manualLen) : end;
}

double ClipPlayer::GainLocked(int64_t pos) const
{
	double g = FadeGain(pos, runStart, end, params.fadeInUs, params.fadeOutUs);
	if (manualStart >= 0)
		g *= std::clamp(1.0 - (double)(pos - manualStart) / (double)manualLen, 0.0, 1.0);
	return g;
}

/* ---- player thread ------------------------------------------------------- */

void ClipPlayer::Run()
{
	for (;;) {
		Commands c;
		bool playing;
		{
			std::unique_lock<std::mutex> lock(mutex);
			cond.wait(lock, [this]() { return quit || commands.Any() || state == PlayState::Playing; });
			if (quit)
				return;
			c = commands;
			commands = Commands();
		}
		if (c.Any())
			Handle(c);
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (!commands.restart && !commands.open && !commands.pause)
				starting = false;
			if (!commands.stop)
				stopping = false;
			playing = state == PlayState::Playing;
		}
		if (playing)
			Step();
	}
}

void ClipPlayer::Handle(const Commands &c)
{
	PlayState was;
	int64_t clipStart;
	bool ready;
	{
		std::lock_guard<std::mutex> lock(mutex);
		was = state;
		ready = keepReady;
	}
	if (c.open)
		Open();
	if (!reader.IsOpen()) {
		if (!released)
			return;
		if (ready || c.restart || c.sound || c.seek || (c.pause && !*c.pause)) {
			if (!Reopen(!c.seek && !c.sound))
				return;
		} else {
			if (c.stop) {
				std::unique_lock<std::mutex> lock(mutex);
				clipStart = start;
				lock.unlock();
				SetIdle(PlayState::Stopped, clipStart);
				cb.stopped();
			}
			return;
		}
	}
	if (c.sound && !c.open)
		ChangeSound();
	{
		std::lock_guard<std::mutex> lock(mutex);
		clipStart = start;
	}

	if (c.stop) {
		SetIdle(PlayState::Stopped, clipStart);
		cb.stopped();
		PrimeIdle(clipStart);
	} else if (c.restart || (c.open && was == PlayState::Playing)) {
		StartFrom(clipStart);
	} else if ((c.prime || c.open) && was != PlayState::Paused) {
		PrimeIdle(clipStart);
	}

	if (c.pause && *c.pause) {
		std::lock_guard<std::mutex> lock(mutex);
		if (state == PlayState::Playing && !tailStart) { /* over: nothing to pause */
			anchorPos = PositionLocked();
			state = PlayState::Paused;
		}
	}

	if (c.seek) {
		bool playing;
		{
			std::lock_guard<std::mutex> lock(mutex);
			playing = state == PlayState::Playing;
			manualStart = -1;
		}
		if (playing) {
			StartFrom(*c.seek);
		} else {
			ShowPicture(*c.seek);
		}
	}

	if (c.pause && !*c.pause) {
		std::unique_lock<std::mutex> lock(mutex);
		if (state == PlayState::Paused) {
			if (anchorPos >= start && anchorPos < EndLocked()) {
				runStart = start;
				anchorOs = cb.now();
				state = PlayState::Playing;
				lock.unlock();
				cb.started();
			} else {
				lock.unlock();
				StartFrom(clipStart);
			}
		} else if (state != PlayState::Playing) {
			lock.unlock();
			StartFrom(clipStart);
		}
	}
	Release();
}

/* Closes the file if the clip neither plays nor has to be ready. */
void ClipPlayer::Release()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (keepReady || state == PlayState::Playing || !reader.IsOpen())
			return;
	}
	pending.clear();
	primedAt = -1;
	reader.Close();
	released = true;
}

/* Opens a released file as if it had never been closed. */
bool ClipPlayer::Reopen(bool prime)
{
	std::string path, soundPath, error;
	bool hw;
	{
		std::lock_guard<std::mutex> lock(mutex);
		path = params.path;
		soundPath = params.soundPath;
		hw = params.hwDecode;
	}
	if (!reader.Open(path, hw, soundPath, error)) {
		/* still released: the next start tries again */
		SetIdle(PlayState::Error, 0);
		cb.error(error);
		return false;
	}
	released = false;
	bool failed, paused;
	int64_t pos;
	{
		std::lock_guard<std::mutex> lock(mutex);
		failed = state == PlayState::Error;
		paused = state == PlayState::Paused;
		info = reader.Info();
		ResolveRange(params, info.durationUs, start, end);
		if (failed) {
			state = PlayState::Stopped;
			anchorPos = start;
		}
		pos = paused ? anchorPos : start;
	}
	if (failed)
		cb.opened(reader.Info());
	if (prime) {
		Prime(pos);
		if (paused)
			primedAt = -1;
	}
	return true;
}

void ClipPlayer::Open()
{
	std::string path, soundPath;
	bool hw;
	{
		std::lock_guard<std::mutex> lock(mutex);
		path = params.path;
		soundPath = params.soundPath;
		hw = params.hwDecode;
		info = MediaInfo();
	}
	pending.clear();
	primedAt = -1;
	reader.Close();
	released = false;
	SetIdle(PlayState::None, 0);
	cb.stopped();
	if (path.empty())
		return;

	std::string error;
	if (!reader.Open(path, hw, soundPath, error)) {
		SetIdle(PlayState::Error, 0);
		cb.error(error);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(mutex);
		info = reader.Info();
		ResolveRange(params, info.durationUs, start, end);
		anchorPos = start;
		state = PlayState::Stopped;
	}
	cb.opened(reader.Info());
}

/* The clip goes on from where it is, with the other sound. */
void ClipPlayer::ChangeSound()
{
	std::string path;
	{
		std::lock_guard<std::mutex> lock(mutex);
		path = params.soundPath;
	}
	reader.SetSound(path);

	int64_t pos;
	{
		std::lock_guard<std::mutex> lock(mutex);
		info = reader.Info();
		ResolveRange(params, info.durationUs, start, end);
		pos = state == PlayState::Playing || state == PlayState::Paused ? PositionLocked() : start;
	}
	primedAt = -1;
	Prime(pos);
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (state == PlayState::Playing) {
			primedAt = -1;
			anchorPos = pos;
			anchorOs = cb.now() + kLeadNs;
		} else if (state == PlayState::Paused) {
			primedAt = -1;
		} else if (state == PlayState::Stopped) {
			anchorPos = pos;
		}
	}
	cb.opened(reader.Info());
}

/* Gets the clip ready so that the next start is immediate. */
void ClipPlayer::Prime(int64_t us)
{
	if (primedAt == us)
		return;
	pending.clear();
	reader.SeekExact(us);
	lastEnd = us;
	Fetch();
	primedAt = us;
}

/* The same for a clip that is not about to start, if it is worth it. */
void ClipPlayer::PrimeIdle(int64_t us)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!keepReady)
			return;
	}
	Prime(us);
}

void ClipPlayer::StartFrom(int64_t us)
{
	Prime(us);
	primedAt = -1;
	volume = -1;
	{
		std::lock_guard<std::mutex> lock(mutex);
		manualStart = -1;
		tailStart = 0;
		runStart = start;
		anchorPos = us;
		anchorOs = cb.now() + kLeadNs;
		state = PlayState::Playing;
	}
	cb.started();
}

void ClipPlayer::ShowPicture(int64_t us)
{
	SetIdle(PlayState::Paused, us);
	Prime(us);
	primedAt = -1;
	if (!reader.Info().hasVideo)
		return;
	/* the sound that comes before the picture stays queued */
	for (size_t i = 0; i < 64; i++) {
		if (i >= pending.size() && !Fetch())
			return;
		if (pending[i].isVideo) {
			cb.video(pending[i], cb.now(), true);
			pending.erase(pending.begin() + i);
			return;
		}
	}
}

void ClipPlayer::SetIdle(PlayState s, int64_t pos)
{
	std::lock_guard<std::mutex> lock(mutex);
	state = s;
	anchorPos = pos;
	manualStart = -1;
	tailStart = 0;
}

bool ClipPlayer::Fetch()
{
	MediaItem item;
	if (!reader.Next(item))
		return false;
	lastEnd = std::max(lastEnd, item.isVideo ? item.pts + reader.Info().frameUs : item.EndUs());
	pending.push_back(std::move(item));
	return true;
}

/* false when a command arrives first */
bool ClipPlayer::WaitUntil(uint64_t os)
{
	std::unique_lock<std::mutex> lock(mutex);
	for (;;) {
		if (quit || commands.Any())
			return false;
		const uint64_t now = cb.now();
		if (now >= os)
			return true;
		cond.wait_for(lock, std::chrono::nanoseconds(os - now));
	}
}

void ClipPlayer::Step()
{
	const bool more = !pending.empty() || Fetch();

	int64_t clipEnd, clipStart, rangeEnd, pos0;
	uint64_t os0;
	{
		std::lock_guard<std::mutex> lock(mutex);
		clipStart = runStart;
		rangeEnd = end;
		clipEnd = EndLocked();
		if (!more && clipEnd == kNoEnd) /* file of unknown duration */
			clipEnd = rangeEnd = end = lastEnd;
		pos0 = anchorPos;
		os0 = anchorOs;
	}
	auto osTime = [&](int64_t pos) {
		return (uint64_t)((int64_t)os0 + (pos - pos0) * 1000);
	};

	if (!more || pending.front().pts >= clipEnd) {
		if (WaitUntil(osTime(std::max(clipEnd, pos0))))
			Finish();
		return;
	}

	MediaItem &item = pending.front();
	uint64_t ts = osTime(item.pts);
	if (!WaitUntil(ts - kLeadNs))
		return;
	{
		/* the end was moved on during the tail */
		std::lock_guard<std::mutex> lock(mutex);
		tailStart = 0;
	}
	const uint64_t now = cb.now();
	if (now > ts + kMaxLateNs) {
		std::lock_guard<std::mutex> lock(mutex);
		anchorOs += now - ts;
		ts = now;
	}

	if (item.isVideo) {
		cb.video(item, ts, false);
	} else {
		int64_t fadeIn, fadeOut, mStart, mLen;
		double newVolume;
		{
			std::lock_guard<std::mutex> lock(mutex);
			fadeIn = params.SoundIn();
			fadeOut = params.SoundOut();
			mStart = manualStart;
			mLen = manualLen;
			newVolume = std::pow(10.0, params.volumeDb / 20);
		}
		const size_t samples = item.Samples();
		size_t keep = samples;
		if (item.EndUs() > clipEnd)
			keep = std::min(samples, (size_t)((clipEnd - item.pts) * item.sampleRate / 1000000));
		/* a change is spread over the block: a step would click */
		const double oldVolume = volume < 0 ? newVolume : volume;
		volume = newVolume;
		for (size_t i = 0; i < keep; i++) {
			const int64_t t = item.pts + (int64_t)i * 1000000 / item.sampleRate;
			double g = FadeGain(t, clipStart, rangeEnd, fadeIn, fadeOut);
			if (mStart >= 0)
				g *= std::clamp(1.0 - (double)(t - mStart) / (double)mLen, 0.0, 1.0);
			g *= oldVolume + (newVolume - oldVolume) * (double)(i + 1) / (double)keep;
			if (g != 1.0)
				for (auto &p : item.planes)
					p[i] *= (float)g;
		}
		for (auto &p : item.planes)
			p.resize(keep);
		if (keep)
			cb.audio(item, ts);
	}
	pending.pop_front();
}

void ClipPlayer::Finish()
{
	bool loop;
	int64_t clipStart, clipEnd;
	uint64_t tailEnd = 0;
	{
		std::lock_guard<std::mutex> lock(mutex);
		loop = params.loop && manualStart < 0;
		if (!loop && params.tailUs > 0 && info.hasVideo) {
			if (!tailStart)
				tailStart = cb.now();
			tailEnd = tailStart + (uint64_t)params.tailUs * 1000;
		} else {
			tailStart = 0;
		}
		clipStart = start;
		clipEnd = EndLocked();
	}
	if (tailEnd && !WaitUntil(tailEnd))
		return; /* a command: back here after it, if it changes nothing */
	if (loop) {
		primedAt = -1;
		Prime(clipStart);
		primedAt = -1;
		std::lock_guard<std::mutex> lock(mutex);
		/* keep the cadence: the next round starts where this one ended */
		anchorOs += (uint64_t)std::max<int64_t>(0, clipEnd - anchorPos) * 1000;
		anchorPos = clipStart;
		runStart = clipStart;
		return;
	}
	{
		/* keep manualStart: the faded picture must not come back */
		std::lock_guard<std::mutex> lock(mutex);
		state = PlayState::Ended;
		tailStart = 0;
		anchorPos = clipEnd;
	}
	cb.ended();
	PrimeIdle(clipStart);
	Release();
}

} // namespace mc
