#include <gtest/gtest.h>

#include <midi2/MidiConsumer.h>
#include <midi2/MidiRoster.h>


namespace {

class TestConsumer : public BMidiLocalConsumer {
public:
	TestConsumer(BMidiEndpoint** found)
		:
		BMidiLocalConsumer("test"),
		fFound(found)
	{
	}

private:
	// This is where another thread could look it up during the destructor.
	virtual ~TestConsumer()
	{
		*fFound = BMidiRoster::FindEndpoint(ID(), true);
	}

	BMidiEndpoint**	fFound;
};

}	// namespace


TEST(BMidiRoster, ReleasedEndpointIsNotFound)
{
	BMidiEndpoint* found = NULL;
	TestConsumer* consumer = new TestConsumer(&found);
	int32 id = consumer->ID();
	BMidiEndpoint* same = BMidiRoster::FindEndpoint(id, true);
	EXPECT_EQ(same, consumer);
	same->Release();
	consumer->Release();
	EXPECT_EQ(found, nullptr);
}
