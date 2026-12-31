// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Plays the selected range of a file in real time on its own thread. Does not
// depend on OBS: pictures and sound are handed over through callbacks.

#pragma once

#include "clip-params.hpp"
#include "clip-reader.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace mc {

enum class PlayState { None, Playing, Paused, Stopped, Ended, Error };

class ClipPlayer {
public:
	/* All called from the player thread, without locks held. */
	struct Callbacks {
		std::function<uint64_t()> now; /* ns, same clock as the timestamps */
		/* still: picture to hold, the clip is not playing */
		std::function<void(const MediaItem &, uint64_t ts, bool still)> video;
		std::function<void(const MediaItem &, uint64_t ts)> audio; /* faded, with the volume */
		std::function<void(const MediaInfo &)> opened; /* also after a new sound file */
		std::function<void(const std::string &)> error;
		std::function<void()> started;
		std::function<void()> stopped;
		std::function<void()> ended;
	};

	explicit ClipPlayer(Callbacks callbacks);
	~ClipPlayer();
	ClipPlayer(const ClipPlayer &) = delete;
	ClipPlayer &operator=(const ClipPlayer &) = delete;

	/* Volume, fades, end and loop change on the fly, a new start point from the next
	 * start on; a new file restarts the clip if it is playing, a new sound
	 * file does not. */
	void SetParams(const ClipParams &p);
	ClipParams GetParams() const;
	void Restart();
	void SetPaused(bool paused);
	void Stop();
	/* Shows the picture at a file position; keeps playing if it was. */
	void Seek(int64_t us);
	void FadeOutAndStop(int64_t durationUs);
	/* Ready (default): the next start is immediate, at the cost of an open
	 * decoder. Otherwise the file is closed whenever the clip is not playing,
	 * and opened again when needed; state, position and info stay. */
	void SetReady(bool ready);

	struct Status {
		PlayState state = PlayState::None;
		int64_t positionUs = 0; /* in the file */
		int64_t startUs = 0;
		int64_t endUs = 0; /* kNoEnd if unknown */
		double gain = 1.0;
		bool starting = false; /* told to play, not playing yet: opening the file */
		bool stopping = false; /* told to stop, not done yet */
		bool leaving = false;  /* playing the tail */
		MediaInfo info;
	};
	Status GetStatus() const;

private:
	struct Commands {
		bool open = false;
		bool sound = false; /* other sound file */
		bool prime = false; /* start point changed while idle */
		bool restart = false;
		bool stop = false;
		bool wake = false;
		bool ready = false; /* SetReady() called */
		std::optional<bool> pause;
		std::optional<int64_t> seek;
		bool Any() const { return open || sound || prime || restart || stop || wake || ready || pause || seek; }
	};

	void Run();
	void Handle(const Commands &c);
	void Step();
	void Open();
	void ChangeSound();
	bool Reopen(bool prime);
	void Release();
	void PrimeIdle(int64_t us);
	void Prime(int64_t us);
	void StartFrom(int64_t us);
	void ShowPicture(int64_t us);
	void Finish();
	bool WaitUntil(uint64_t os);
	bool Fetch();

	int64_t PositionLocked() const;
	int64_t EndLocked() const;
	void StopLocked();
	double GainLocked(int64_t pos) const;
	void SetIdle(PlayState s, int64_t pos);

	const Callbacks cb;

	mutable std::mutex mutex;
	std::condition_variable cond;
	Commands commands;
	ClipParams params;
	MediaInfo info;
	int64_t start = 0, end = kNoEnd;
	int64_t runStart = 0; /* start point of the clip being played */
	PlayState state = PlayState::None;
	uint64_t anchorOs = 0; /* playing: file position anchorPos at time anchorOs */
	int64_t anchorPos = 0; /* otherwise: current position */
	int64_t manualStart = -1, manualLen = 0; /* fade out and stop */
	uint64_t tailStart = 0; /* playing the tail since then */
	bool starting = false, stopping = false;
	bool keepReady = true;
	bool quit = false;

	/* player thread only */
	ClipReader reader;
	std::deque<MediaItem> pending;
	int64_t primedAt = -1; /* pending holds the clip from this position */
	int64_t lastEnd = 0;
	double volume = -1; /* in use; negative: none yet */
	bool released = false; /* closed by Release() */

	std::thread thread;
};

} // namespace mc
