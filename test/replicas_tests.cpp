#include <localsearch/algorithm/replicas.hpp>
#include <gtest/gtest.h>
#include <algorithm>
#include <functional>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace Algorithm;

TEST(ReplicasTest, Count_Benchmark_GivesOne)
{
	EXPECT_EQ(Replicas::count(8, true), 1u);
}

TEST(ReplicasTest, Count_ConcurrencyGiven_GivesIt)
{
	EXPECT_EQ(Replicas::count(4, false), 4u);
}

TEST(ReplicasTest, Count_ZeroConcurrency_GivesTheHardwareThreads)
{
	EXPECT_EQ(Replicas::count(0, false), std::max(std::thread::hardware_concurrency(), 1u));
}

TEST(ReplicasTest, RunAsync_JobThrows_FutureRethrows)
{
	auto task = Replicas::runAsync([] { throw std::runtime_error{"job failed"}; });
	EXPECT_THROW(task.get(), std::runtime_error);
}

TEST(ReplicasTest, RunAll_JobThrows_Rethrows)
{
	auto const job = [](size_t i) {
		if (i == 2)
			throw std::runtime_error{"job failed"};
	};
	EXPECT_THROW(Replicas::runAll(4, job), std::runtime_error);
}

TEST(ReplicasTest, RunAll_RunsTheFirstReplicaOnTheCallingThread)
{
	std::vector<std::thread::id> threads(4);
	Replicas::runAll(threads.size(), [&threads](size_t i) { threads[i] = std::this_thread::get_id(); });
	EXPECT_EQ(threads[0], std::this_thread::get_id());
	for (size_t i = 1; i < threads.size(); ++i)
		EXPECT_NE(threads[i], std::this_thread::get_id());
}

TEST(ReplicasTest, RunAll_RunsTheJobOfEachReplicaOnce)
{
	std::vector<int> runs(4);
	Replicas::runAll(runs.size(), [&runs](size_t i) { ++runs[i]; });
	EXPECT_EQ(runs, (std::vector<int>{1, 1, 1, 1}));
}

TEST(ReplicasTest, Seed_SameEngine_GivesTheSameSeeds)
{
	auto const seeds = [] {
		const Ctoolhu::Random::ThreadEngine engine{5};
		return std::vector<unsigned int>{Replicas::seed(), Replicas::seed(), Replicas::seed()};
	};
	auto const first = seeds();
	EXPECT_EQ(seeds(), first);
	EXPECT_NE(first[0], first[1]);
}

TEST(ReplicasTest, RunAsync_RunsTheJobWithItsArguments)
{
	int result{0};
	Replicas::runAsync([](int &target, int value) { target = value; }, std::ref(result), 5).get();
	EXPECT_EQ(result, 5);
}
