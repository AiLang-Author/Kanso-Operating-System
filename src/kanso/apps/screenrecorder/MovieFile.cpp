#include "MovieFile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <setjmp.h>

#include <jpeglib.h>

namespace {

const int kJpegQuality = 85;
const unsigned long kJpegStart = 512 * 1024;
// Leave room in the 32-bit RIFF size for the index written at close.
const long kSizeCeiling = 0xF0000000L;

struct JpegErr {
	jpeg_error_mgr	pub;
	jmp_buf			jump;
};

struct Encoder;

struct MemDest {
	jpeg_destination_mgr	pub;
	Encoder*				enc;
};

struct Encoder {
	jpeg_compress_struct	info;
	JpegErr					err;
	MemDest					dest;
	int						ready;
	uint8_t*				jpeg;
	unsigned long			jpegCap;
	unsigned long			jpegLen;
	uint8_t*				prev;
	size_t					prevBytes;
	int						prevStride;
	int						havePrev;
};

void
JpegBail(j_common_ptr info)
{
	JpegErr* err = (JpegErr*)info->err;
	longjmp(err->jump, 1);
}

void
InitDest(j_compress_ptr info)
{
	MemDest* dest = (MemDest*)info->dest;
	dest->pub.next_output_byte = dest->enc->jpeg;
	dest->pub.free_in_buffer = dest->enc->jpegCap;
}

boolean
EmptyDest(j_compress_ptr info)
{
	MemDest* dest = (MemDest*)info->dest;
	Encoder* enc = dest->enc;
	unsigned long used = enc->jpegCap - dest->pub.free_in_buffer;
	unsigned long cap = enc->jpegCap * 2;
	uint8_t* grown = (uint8_t*)realloc(enc->jpeg, cap);
	if (grown == NULL)
		return FALSE;
	enc->jpeg = grown;
	enc->jpegCap = cap;
	dest->pub.next_output_byte = grown + used;
	dest->pub.free_in_buffer = cap - used;
	return TRUE;
}

void
TermDest(j_compress_ptr info)
{
	MemDest* dest = (MemDest*)info->dest;
	dest->enc->jpegLen = dest->enc->jpegCap - dest->pub.free_in_buffer;
}

void
Put16(FILE* file, uint16_t value)
{
	unsigned char bytes[2];
	bytes[0] = (unsigned char)(value & 255);
	bytes[1] = (unsigned char)((value >> 8) & 255);
	fwrite(bytes, 1, 2, file);
}

void
Put32(FILE* file, uint32_t value)
{
	unsigned char bytes[4];
	bytes[0] = (unsigned char)(value & 255);
	bytes[1] = (unsigned char)((value >> 8) & 255);
	bytes[2] = (unsigned char)((value >> 16) & 255);
	bytes[3] = (unsigned char)((value >> 24) & 255);
	fwrite(bytes, 1, 4, file);
}

void
Four(FILE* file, const char* tag)
{
	fwrite(tag, 1, 4, file);
}

void
Patch32(FILE* file, long at, uint32_t value)
{
	long back = ftell(file);
	fseek(file, at, SEEK_SET);
	Put32(file, value);
	fseek(file, back, SEEK_SET);
}

}  // namespace

MovieFile::MovieFile()
	:
	fFile(NULL),
	fEncoder(NULL),
	fIndex(NULL),
	fIndexCount(0),
	fIndexCap(0),
	fWidth(0),
	fHeight(0),
	fFps(0),
	fFrames(0),
	fCaptured(0),
	fHaveLast(0),
	fMaxChunk(0),
	fLastSize(0),
	fMoviData(0),
	fRiffSizeAt(0),
	fAvihFramesAt(0),
	fAvihBufferAt(0),
	fStrhLengthAt(0),
	fMoviSizeAt(0)
{
	fError[0] = '\0';
}

MovieFile::~MovieFile()
{
	DestroyEncoder();
	if (fFile != NULL) {
		fclose((FILE*)fFile);
		fFile = NULL;
	}
	free(fIndex);
}

const char*
MovieFile::Error() const
{
	return fError;
}

int
MovieFile::Frames() const
{
	return fFrames;
}

int
MovieFile::Captured() const
{
	return fCaptured;
}

int
MovieFile::Fail(const char* text)
{
	snprintf(fError, sizeof(fError), "%s", text);
	return -1;
}

int
MovieFile::StartEncoder()
{
	Encoder* volatile enc = (Encoder*)calloc(1, sizeof(Encoder));
	if (enc == NULL)
		return Fail("out of memory");
	enc->jpegCap = kJpegStart;
	enc->jpeg = (uint8_t*)malloc(enc->jpegCap);
	if (enc->jpeg == NULL) {
		free(enc);
		return Fail("out of memory");
	}
	enc->info.err = jpeg_std_error(&enc->err.pub);
	enc->err.pub.error_exit = JpegBail;
	if (setjmp(enc->err.jump) != 0) {
		if (enc->ready)
			jpeg_destroy_compress(&enc->info);
		free(enc->jpeg);
		free(enc);
		return Fail("the encoder could not be started");
	}
	jpeg_create_compress(&enc->info);
	enc->ready = 1;
	enc->info.image_width = (JDIMENSION)fWidth;
	enc->info.image_height = (JDIMENSION)fHeight;
	enc->info.input_components = 4;
	enc->info.in_color_space = JCS_EXT_BGRA;
	jpeg_set_defaults(&enc->info);
	jpeg_set_quality(&enc->info, kJpegQuality, TRUE);
	enc->info.dct_method = JDCT_FASTEST;
	enc->dest.enc = enc;
	enc->dest.pub.init_destination = InitDest;
	enc->dest.pub.empty_output_buffer = EmptyDest;
	enc->dest.pub.term_destination = TermDest;
	enc->info.dest = (jpeg_destination_mgr*)&enc->dest;
	fEncoder = enc;
	return 0;
}

void
MovieFile::DestroyEncoder()
{
	Encoder* enc = (Encoder*)fEncoder;
	if (enc == NULL)
		return;
	if (enc->ready)
		jpeg_destroy_compress(&enc->info);
	free(enc->jpeg);
	free(enc->prev);
	free(enc);
	fEncoder = NULL;
}

int
MovieFile::Open(const char* path, int width, int height, int framesPerSecond)
{
	if (fFile != NULL)
		return Fail("a movie is already open");
	if (path == NULL || path[0] == '\0')
		return Fail("the movie has no path");
	if (width < 2 || height < 2)
		return Fail("the picture is too small");
	if ((width & 1) != 0 || (height & 1) != 0)
		return Fail("the picture size must be even");
	if (framesPerSecond < 1 || framesPerSecond > 60)
		return Fail("the frame rate is out of range");

	FILE* file = fopen(path, "wb");
	if (file == NULL)
		return Fail("the movie file could not be created");
	setvbuf(file, NULL, _IOFBF, 1024 * 1024);
	fFile = file;
	fWidth = width;
	fHeight = height;
	fFps = framesPerSecond;
	fFrames = 0;
	fCaptured = 0;
	fHaveLast = 0;
	fMaxChunk = 0;
	fError[0] = '\0';

	// RIFF size is patched when the movie is closed.
	Four(file, "RIFF");
	fRiffSizeAt = ftell(file);
	Put32(file, 0);
	Four(file, "AVI ");

	Four(file, "LIST");
	Put32(file, 192);
	Four(file, "hdrl");
	Four(file, "avih");
	Put32(file, 56);
	Put32(file, (uint32_t)(1000000 / framesPerSecond));
	fAvihBufferAt = ftell(file);
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 0x110);
	fAvihFramesAt = ftell(file);
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 1);
	Put32(file, 0);
	Put32(file, (uint32_t)width);
	Put32(file, (uint32_t)height);
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 0);

	Four(file, "LIST");
	Put32(file, 116);
	Four(file, "strl");
	Four(file, "strh");
	Put32(file, 56);
	Four(file, "vids");
	Four(file, "MJPG");
	Put32(file, 0);
	Put16(file, 0);
	Put16(file, 0);
	Put32(file, 0);
	Put32(file, 1);
	Put32(file, (uint32_t)framesPerSecond);
	Put32(file, 0);
	fStrhLengthAt = ftell(file);
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 0xffffffff);
	Put32(file, 0);
	Put16(file, 0);
	Put16(file, 0);
	Put16(file, (uint16_t)width);
	Put16(file, (uint16_t)height);

	Four(file, "strf");
	Put32(file, 40);
	Put32(file, 40);
	Put32(file, (uint32_t)width);
	Put32(file, (uint32_t)height);
	Put16(file, 1);
	Put16(file, 24);
	Four(file, "MJPG");
	Put32(file, (uint32_t)(width * height * 3));
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 0);
	Put32(file, 0);

	Four(file, "LIST");
	fMoviSizeAt = ftell(file);
	Put32(file, 0);
	Four(file, "movi");
	fMoviData = ftell(file);
	if (StartEncoder() != 0) {
		fclose(file);
		fFile = NULL;
		return -1;
	}
	return 0;
}

int
MovieFile::AddIndex(uint32_t offset, uint32_t size)
{
	if (fIndexCount == fIndexCap) {
		int cap = fIndexCap == 0 ? 512 : fIndexCap * 2;
		IndexEntry* grown = (IndexEntry*)realloc(fIndex,
			(size_t)cap * sizeof(IndexEntry));
		if (grown == NULL)
			return Fail("out of memory");
		fIndex = grown;
		fIndexCap = cap;
	}
	fIndex[fIndexCount].offset = offset;
	fIndex[fIndexCount].size = size;
	fIndexCount++;
	if (size > fMaxChunk)
		fMaxChunk = size;
	fFrames++;
	return 0;
}

int
MovieFile::AppendChunk(int countCapture)
{
	Encoder* enc = (Encoder*)fEncoder;
	FILE* file = (FILE*)fFile;
	long headerAt = ftell(file);
	if (headerAt < 0 || headerAt > kSizeCeiling)
		return Fail("The movie reached 4 GB and was saved.");
	Four(file, "00dc");
	Put32(file, (uint32_t)enc->jpegLen);
	if (fwrite(enc->jpeg, 1, enc->jpegLen, file) != enc->jpegLen)
		return Fail("the movie could not be written");
	if ((enc->jpegLen & 1) != 0)
		fputc(0, file);
	// Offset of the chunk header from the 'movi' fourcc.
	uint32_t offset = (uint32_t)(headerAt - (fMoviData - 4));
	fLastSize = (uint32_t)enc->jpegLen;
	fHaveLast = 1;
	if (countCapture)
		fCaptured++;
	return AddIndex(offset, fLastSize);
}

int
MovieFile::RepeatLast()
{
	if (fFile == NULL)
		return Fail("the movie is not open");
	if (!fHaveLast || fEncoder == NULL)
		return Fail("there is no frame to hold");
	Encoder* enc = (Encoder*)fEncoder;
	enc->jpegLen = fLastSize;
	return AppendChunk(0);
}

int
MovieFile::WriteFrame(const uint8_t* bgra, int stride)
{
	if (fFile == NULL)
		return Fail("the movie is not open");
	if (bgra == NULL || stride < fWidth * 4)
		return Fail("the frame is incomplete");

	Encoder* volatile enc = (Encoder*)fEncoder;
	size_t bytes = (size_t)stride * (size_t)fHeight;
	if (enc->havePrev && enc->prevStride == stride && enc->prevBytes == bytes
		&& memcmp(enc->prev, bgra, bytes) == 0)
		return RepeatLast();

	if (setjmp(enc->err.jump) != 0) {
		jpeg_abort_compress(&enc->info);
		return Fail("a frame could not be encoded");
	}
	jpeg_start_compress(&enc->info, TRUE);
	while (enc->info.next_scanline < enc->info.image_height) {
		JSAMPROW row = (JSAMPROW)(bgra
			+ (size_t)enc->info.next_scanline * (size_t)stride);
		jpeg_write_scanlines(&enc->info, &row, 1);
	}
	jpeg_finish_compress(&enc->info);

	if (enc->prevBytes != bytes || enc->prev == NULL) {
		free(enc->prev);
		enc->prev = (uint8_t*)malloc(bytes);
		enc->prevBytes = enc->prev == NULL ? 0 : bytes;
		enc->havePrev = 0;
	}
	if (enc->prev != NULL) {
		memcpy(enc->prev, bgra, bytes);
		enc->prevStride = stride;
		enc->havePrev = 1;
	}
	return AppendChunk(1);
}

int
MovieFile::Close()
{
	DestroyEncoder();
	if (fFile == NULL)
		return Fail("the movie is not open");
	FILE* file = (FILE*)fFile;
	if (fFrames == 0) {
		fclose(file);
		fFile = NULL;
		return Fail("nothing was recorded");
	}

	long moviEnd = ftell(file);
	uint32_t moviSize = (uint32_t)(moviEnd - fMoviSizeAt - 4);
	Patch32(file, fMoviSizeAt, moviSize);
	Patch32(file, fAvihFramesAt, (uint32_t)fFrames);
	Patch32(file, fAvihBufferAt, fMaxChunk * (uint32_t)fFps);
	// Suggested buffer size sits 12 bytes after the frame count in avih,
	// and 4 bytes after the length in strh.
	Patch32(file, fAvihFramesAt + 12, fMaxChunk);
	Patch32(file, fStrhLengthAt, (uint32_t)fFrames);
	Patch32(file, fStrhLengthAt + 4, fMaxChunk);

	Four(file, "idx1");
	Put32(file, (uint32_t)fIndexCount * 16);
	for (int i = 0; i < fIndexCount; i++) {
		Four(file, "00dc");
		Put32(file, 0x10);
		Put32(file, fIndex[i].offset);
		Put32(file, fIndex[i].size);
	}
	long end = ftell(file);
	Patch32(file, fRiffSizeAt, (uint32_t)(end - 8));
	if (fflush(file) != 0 || ferror(file) != 0) {
		fclose(file);
		fFile = NULL;
		return Fail("the movie could not be written");
	}
	fclose(file);
	fFile = NULL;
	return 0;
}
