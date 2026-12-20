#ifndef SCREENRECORDER_MOVIE_FILE_H
#define SCREENRECORDER_MOVIE_FILE_H

#include <stdint.h>

// Motion JPEG in an AVI file. The image libraries decode video and do not
// encode it, and they mux only ogg and wav. libjpeg-turbo encodes a frame
// when the picture changes. An unchanged picture writes that JPEG again, so
// the movie stays at a constant frame rate without encoding the same image.
class MovieFile {
public:
							MovieFile();
							~MovieFile();

			int				Open(const char* path, int width, int height,
								int framesPerSecond);
			int				WriteFrame(const uint8_t* bgra, int stride);
			// One more index entry for the JPEG just written. Used when the
			// grab loop fell behind the clock, so playback time stays real.
			int				RepeatLast();
			int				Close();

			int				Frames() const;
			int				Captured() const;
			const char*		Error() const;

private:
			struct IndexEntry {
				uint32_t	offset;
				uint32_t	size;
			};

			int				Fail(const char* text);
			int				StartEncoder();
			void			DestroyEncoder();
			int				AddIndex(uint32_t offset, uint32_t size);
			int				AppendChunk(int countCapture);

			void*			fFile;
			void*			fEncoder;
			IndexEntry*		fIndex;
			int				fIndexCount;
			int				fIndexCap;
			int				fWidth;
			int				fHeight;
			int				fFps;
			int				fFrames;
			int				fCaptured;
			int				fHaveLast;
			uint32_t		fMaxChunk;
			uint32_t		fLastSize;
			long			fMoviData;
			long			fRiffSizeAt;
			long			fAvihFramesAt;
			long			fAvihBufferAt;
			long			fStrhLengthAt;
			long			fMoviSizeAt;
			char			fError[160];
};

#endif
