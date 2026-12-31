// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Reads a clip: a media file and, if there is one, the file that replaces its
// sound. Both start at time 0; the length is the one of the media file, unless
// that has no video: then only the sound file is played.

#pragma once

#include "media-decoder.hpp"

namespace mc {

class ClipReader {
public:
	/* A sound file that cannot be opened is not an error: the original sound
	 * is used, see MediaInfo::soundError. */
	bool Open(const std::string &path, bool hwDecode, const std::string &soundPath, std::string &error);
	/* Another sound file, or none if empty. A seek must follow. */
	void SetSound(const std::string &soundPath);
	void Close();
	bool IsOpen() const { return media.IsOpen(); }
	const MediaInfo &Info() const { return info; }

	bool SeekExact(int64_t us);
	/* Next picture or audio block in presentation order; false at the end. */
	bool Next(MediaItem &out);

	/* From any thread, for good: aborts blocking file access. */
	void Abort() { media.abort = sound.abort = true; }

private:
	/* A file and its next item. */
	struct Input {
		MediaItem item;
		bool has = false;
		bool Peek(MediaDecoder &d)
		{
			if (!has)
				has = d.Next(item);
			return has;
		}
	};

	MediaDecoder media, sound;
	Input mediaIn, soundIn;
	bool useMedia = false;
	MediaInfo info;
};

} // namespace mc
