#include <gtest/gtest.h>

#include <string.h>

#include <new>

#include <Job.h>

using BSupportKit::BJob;


namespace {

class TestJob : public BJob {
public:
	TestJob()
		:
		BJob("test")
	{
	}

protected:
	virtual status_t Execute()
	{
		return B_OK;
	}
};

}	// namespace


TEST(BJob, ResultIsNoInitUntilRun)
{
	alignas(TestJob) char memory[sizeof(TestJob)];
	memset(memory, 0, sizeof(memory));
		// 0 is B_OK, so an unset result would look like success

	TestJob* job = new (memory) TestJob;
	EXPECT_EQ(job->Result(), B_NO_INIT);
	EXPECT_EQ(job->Run(), B_OK);
	EXPECT_EQ(job->Result(), B_OK);
	job->~TestJob();
}


TEST(BJob, DependencyOnNothingIsBadValue)
{
	TestJob job;
	EXPECT_EQ(job.AddDependency(NULL), B_BAD_VALUE);
	EXPECT_EQ(job.RemoveDependency(NULL), B_BAD_VALUE);
	EXPECT_TRUE(job.IsRunnable());

	TestJob other;
	EXPECT_EQ(job.AddDependency(&other), B_OK);
	EXPECT_FALSE(job.IsRunnable());
	EXPECT_EQ(other.DependantJobAt(0), &job);
	EXPECT_EQ(job.RemoveDependency(&other), B_OK);
	EXPECT_TRUE(job.IsRunnable());
	EXPECT_EQ(other.DependantJobAt(0), nullptr);
}
