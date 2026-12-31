#include <gtest/gtest.h>

#include <string.h>
#include <unistd.h>

#include <algorithm>

#include <CompressionAlgorithm.h>
#include <DataIO.h>


namespace {

struct Algorithm : BCompressionAlgorithm {
	using BCompressionAlgorithm::BAbstractInputStream;
	using BCompressionAlgorithm::BAbstractOutputStream;
};


// Copies whole blocks of four bytes, and nothing when it has less than that.
template<typename Base>
class BlockStream : public Base {
public:
	BlockStream(BDataIO* io)
		:
		Base(io)
	{
	}

protected:
	virtual status_t ProcessData(const void* input, size_t inputSize,
		void* output, size_t outputSize, size_t& bytesConsumed,
		size_t& bytesProduced)
	{
		size_t size = std::min(inputSize, outputSize) / 4 * 4;
		memcpy(output, input, size);
		bytesConsumed = bytesProduced = size;
		return B_OK;
	}

	virtual status_t FlushPendingData(void*, size_t, size_t& bytesProduced)
	{
		bytesProduced = 0;
		return B_OK;
	}
};


// Hands out at most three bytes a call.
class SlowInput : public BMallocIO {
public:
	virtual ssize_t Read(void* buffer, size_t size)
	{
		return BMallocIO::Read(buffer, std::min(size, (size_t)3));
	}
};

}	// namespace


// A stream that never returns is killed by the alarm.
#define EXPECT_FINISHES(statement) \
	EXPECT_EXIT({ alarm(3); bool ok = [&]() -> bool statement(); \
		_exit(ok ? 0 : 1); }, testing::ExitedWithCode(0), "")


TEST(BAbstractInputStream, ReadsMoreWhenTheInputIsTooShort)
{
	EXPECT_FINISHES({
		SlowInput source;
		source.Write("abcdefgh", 8);
		source.Seek(0, SEEK_SET);
		BlockStream<Algorithm::BAbstractInputStream> stream(&source);
		stream.Init(16);
		char data[8];
		return stream.Read(data, 8) == 8 && memcmp(data, "abcdefgh", 8) == 0;
	});
}


TEST(BAbstractInputStream, FullBufferWithoutProgressIsAnError)
{
	EXPECT_FINISHES({
		SlowInput source;
		source.Write("abcdefgh", 8);
		source.Seek(0, SEEK_SET);
		BlockStream<Algorithm::BAbstractInputStream> stream(&source);
		stream.Init(3);
		char data[8];
		return stream.Read(data, 8) == B_ERROR;
	});
}


TEST(BAbstractOutputStream, WritesOutWhenTheRoomIsTooSmall)
{
	EXPECT_FINISHES({
		BMallocIO target;
		BlockStream<Algorithm::BAbstractOutputStream> stream(&target);
		stream.Init(6);
		return stream.Write("abcdefgh", 8) == 8 && stream.Flush() == B_OK
			&& target.BufferLength() == 8
			&& memcmp(target.Buffer(), "abcdefgh", 8) == 0;
	});
}


TEST(BAbstractOutputStream, EmptyBufferWithoutProgressIsAnError)
{
	EXPECT_FINISHES({
		BMallocIO target;
		BlockStream<Algorithm::BAbstractOutputStream> stream(&target);
		stream.Init(3);
		return stream.Write("abcdefgh", 8) == B_ERROR;
	});
}
