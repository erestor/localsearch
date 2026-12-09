#include <localsearch/algorithm/replicas.hpp>
#include <gtest/gtest.h>
#include <functional>
#include <stdexcept>

using namespace Algorithm;

TEST(ReplicasTest, Count_Benchmark_GivesOne)
{
	EXPECT_EQ(Replicas::count(8, true), 1u);
}

TEST(ReplicasTest, Count_ConcurrencyGiven_GivesIt)
{
	EXPECT_EQ(Replicas::count(4, false), 4u);
}

TEST(ReplicasTest, Count_ConcurrencyAboveMaximum_GivesTheMaximum)
{
	EXPECT_EQ(Replicas::count(100, false), Replicas::MaxConcurrency);
}

TEST(ReplicasTest, Count_ZeroConcurrency_GivesTheHardwareThreadsUpToTheMaximum)
{
	auto const count = Replicas::count(0, false);
	EXPECT_GE(count, 1u);
	EXPECT_LE(count, Replicas::MaxConcurrency);
}

TEST(ReplicasTest, RunAsync_JobThrows_FutureRethrows)
{
	auto task = Replicas::runAsync([] { throw std::runtime_error{"job failed"}; });
	EXPECT_THROW(task.get(), std::runtime_error);
}

TEST(ReplicasTest, RunAsync_RunsTheJobWithItsArguments)
{
	int result{0};
	Replicas::runAsync([](int &target, int value) { target = value; }, std::ref(result), 5).get();
	EXPECT_EQ(result, 5);
}
