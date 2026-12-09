#include "support.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace Algorithm;
using namespace Algorithm::Tests;

namespace {

	auto config(float startTemperature, float endTemperature, int coolingSteps, unsigned int concurrency = 1)
	{
		boost::property_tree::ptree pt;
		pt.put("startTemperature", startTemperature);
		pt.put("endTemperature", endTemperature);
		pt.put("coolingSteps", coolingSteps);
		pt.put("sampleStartTemperature", false);
		pt.put("concurrency", concurrency);
		return pt;
	}

	//walk that never changes the solution
	int stay(TestSolution &, float)
	{
		return 0;
	}

	//walk worsening the fitness by one in each step
	int ascend(TestSolution &solution, float)
	{
		++solution.value;
		return 1;
	}

	//walk improving the fitness by one in each of the given number of steps and worsening it by one in each step after them
	auto descendThenAscend(int descendingSteps)
	{
		return [descendingSteps](TestSolution &solution, float) {
			const int delta{solution.steps++ < descendingSteps ? -1 : 1};
			solution.value += delta;
			return delta;
		};
	}

	constexpr unsigned int replicaCounts[]{1, 3};

} //ns

TEST(AnnealingTest, Constructor_EndTemperatureIsZero_Throws)
{
	EXPECT_THROW((TestAnnealing{config(5, 0, 100), stay}), std::runtime_error);
}

TEST(AnnealingTest, Constructor_StartTemperatureIsBelowEndTemperature_Throws)
{
	EXPECT_THROW((TestAnnealing{config(5, 10, 100), stay}), std::runtime_error);
}

TEST(AnnealingTest, Constructor_NoCoolingSteps_Throws)
{
	EXPECT_THROW((TestAnnealing{config(10, 5, 0), stay}), std::runtime_error);
}

TEST(AnnealingTest, Constructor_ReheatTemperatureIsBelowEndTemperature_Throws)
{
	auto pt = config(10, 5, 100);
	pt.put("reheatTemperature", 2);
	EXPECT_THROW((TestAnnealing{pt, stay}), std::runtime_error);
}

TEST(AnnealingTest, Constructor_SamplingWithoutSampleSteps_Throws)
{
	auto pt = config(10, 5, 100);
	pt.put("sampleStartTemperature", true);
	pt.put("sampleSteps", 1);
	EXPECT_THROW((TestAnnealing{pt, stay}), std::runtime_error);
}

TEST(AnnealingTest, Start_CoolsGeometricallyFromStartToEndTemperature)
{
	TestSolution solution{10};
	std::vector<float> temperatures;
	TestAnnealing sut{config(80, 10, 3), [&temperatures](TestSolution &, float temperature) {
		temperatures.push_back(temperature);
		return 0;
	}};

	//Act
	sut.start(solution);

	//Assert
	//the temperature halves in each step, the end temperature is the one after the last step
	ASSERT_EQ(temperatures.size(), 3u);
	EXPECT_FLOAT_EQ(temperatures[0], 80);
	EXPECT_FLOAT_EQ(temperatures[1], 40);
	EXPECT_FLOAT_EQ(temperatures[2], 20);
}

TEST(AnnealingTest, Start_SamplingStartTemperature_StartsFromTheSampledTemperatureAndKeepsTheSolution)
{
	TestSolution solution{10};
	auto pt = config(60, 1, 3);
	pt.put("sampleStartTemperature", true);
	pt.put("sampleSteps", 10);
	pt.put("sampleFactor", 2);
	pt.put("sampleExponent", 0.5);
	std::vector<float> temperatures;
	TestAnnealing sut{pt, [&temperatures](TestSolution &walked, float temperature) {
		if (temperature == std::numeric_limits<float>::max()) {
			//a sampling step, which worsens the fitness by 4
			walked.value += 4;
			return 4;
		}
		temperatures.push_back(temperature);
		return 0;
	}};

	//Act
	sut.start(solution);

	//Assert
	ASSERT_FALSE(temperatures.empty());
	EXPECT_FLOAT_EQ(temperatures.front(), 4); //2 * 4 ^ 0.5
	EXPECT_EQ(solution.value, 10);
}

TEST(AnnealingTest, Start_SecondRunWithReheatTemperature_StartsFromIt)
{
	TestSolution solution{10};
	auto pt = config(60, 10, 2);
	pt.put("reheatTemperature", 20);
	std::vector<float> temperatures;
	TestAnnealing sut{pt, [&temperatures](TestSolution &, float temperature) {
		temperatures.push_back(temperature);
		return 0;
	}};

	//Act
	sut.start(solution);
	sut.start(solution);

	//Assert
	ASSERT_EQ(temperatures.size(), 4u);
	EXPECT_FLOAT_EQ(temperatures[0], 60);
	EXPECT_FLOAT_EQ(temperatures[2], 20);
}

TEST(AnnealingTest, Start_StopRequested_Ends)
{
	TestSolution solution{10};
	IAlgorithm *algorithm{nullptr};
	TestAnnealing sut{config(60, 10, 1000000), [&algorithm](TestSolution &walked, float) {
		if (++walked.steps == 5)
			algorithm->stopAsync();

		return 0;
	}};
	algorithm = &sut;
	sut.start(solution);
	EXPECT_EQ(solution.steps, 5);
}

TEST(AnnealingTest, Start_FitnessReachesZero_Ends)
{
	TestSolution solution{3};
	TestAnnealing sut{config(60, 10, 1000000), descendThenAscend(3)};
	EXPECT_TRUE(sut.start(solution));
	EXPECT_EQ(solution.steps, 3);
}

TEST(AnnealingTest, Start_FiresTickEveryTickFrequencySteps)
{
	for (auto const replicas : replicaCounts) {
		const EventRecorder recorder;
		TestSolution solution{10};
		auto pt = config(60, 10, 100, replicas);
		pt.put("tickFrequency", 10);
		TestAnnealing sut{pt, stay};
		sut.start(solution);
		EXPECT_EQ(recorder.ticks(), 10) << replicas << " replicas"; //only one of the replicas fires them
	}
}

TEST(AnnealingTest, Start_NothingBetterFound_KeepsTheAnnealedSolutionByDefault)
{
	for (auto const replicas : replicaCounts) {
		TestSolution solution{10};
		TestAnnealing sut{config(60, 10, 5, replicas), ascend};
		EXPECT_FALSE(sut.start(solution));
		EXPECT_EQ(solution.value, 15) << replicas << " replicas";
	}
}

TEST(AnnealingTest, Start_NothingBetterFoundAndNotAcceptingWorse_RestoresTheStartingSolution)
{
	for (auto const replicas : replicaCounts) {
		TestSolution solution{10};
		auto pt = config(60, 10, 5, replicas);
		pt.put("acceptWorse", false);
		TestAnnealing sut{pt, ascend};
		EXPECT_FALSE(sut.start(solution));
		EXPECT_EQ(solution.value, 10) << replicas << " replicas";
	}
}

TEST(AnnealingTest, Start_WalkLeavesTheBestSolution_RestoresIt)
{
	for (auto const replicas : replicaCounts) {
		const EventRecorder recorder;
		TestSolution solution{10};
		TestAnnealing sut{config(60, 10, 10, replicas), descendThenAscend(6)};

		//Act
		auto const improved = sut.start(solution);

		//Assert
		EXPECT_TRUE(improved);
		EXPECT_EQ(solution.value, 4) << replicas << " replicas";
		auto const best = recorder.best();
		EXPECT_EQ(EventRecorder::fitnesses(best), (std::vector{9, 8, 7, 6, 5, 4})) << replicas << " replicas";
		EXPECT_TRUE(std::ranges::all_of(best, [&solution](auto const &record) { return record.solution == &solution; }));
	}
}

TEST(AnnealingTest, Start_WalkLeavesFeasibleSolution_ReportsIt)
{
	for (auto const replicas : replicaCounts) {
		const EventRecorder recorder;
		TestSolution solution{10};
		solution.feasibleMin = solution.feasibleMax = 6;
		TestAnnealing sut{config(60, 10, 10, replicas), descendThenAscend(6)};

		//Act
		sut.start(solution);

		//Assert
		auto const feasible = recorder.feasible();
		EXPECT_EQ(EventRecorder::fitnesses(feasible), std::vector{6}) << replicas << " replicas";
		EXPECT_TRUE(std::ranges::all_of(feasible, [&solution](auto const &record) { return record.solution == &solution; }));
	}
}

TEST(AnnealingTest, Start_Benchmark_AnnealsTheSolutionItself)
{
	TestSolution solution{10};
	auto pt = config(60, 10, 5, 8);
	pt.put("benchmark", true);
	TestAnnealing sut{pt, [](TestSolution &walked, float) {
		++walked.steps;
		return 0;
	}};
	sut.start(solution);
	EXPECT_EQ(solution.steps, 5);
}

TEST(AnnealingTest, Start_ReplicaReachesZero_StopsTheOtherReplicas)
{
	TestSolution solution{10};
	std::atomic<int> steps{0};
	std::atomic<std::thread::id> descending{};
	TestAnnealing sut{config(60, 10, 2000000, 4), [&steps, &descending](TestSolution &walked, float) {
		++steps;
		std::thread::id nobody{};
		descending.compare_exchange_strong(nobody, std::this_thread::get_id());
		if (descending != std::this_thread::get_id())
			return 0;

		//only the replica that walked first improves
		--walked.value;
		return -1;
	}};

	//Act
	auto const improved = sut.start(solution);

	//Assert
	EXPECT_TRUE(improved);
	EXPECT_EQ(solution.value, 0);
	EXPECT_LT(steps.load(), 1000000);
}

TEST(AnnealingTest, Start_ReplicaThrows_StopsTheOtherReplicas)
{
	TestSolution solution{10};
	std::atomic<int> steps{0};
	TestAnnealing sut{config(60, 10, 2000000, 4), [&steps](TestSolution &, float) {
		if (++steps == 100)
			throw std::runtime_error{"walk failed"};

		return 0;
	}};

	//Act
	EXPECT_THROW(sut.start(solution), std::runtime_error);

	//Assert
	EXPECT_LT(steps.load(), 1000000);
}

TEST(AnnealingTest, Start_StopRequestedWithReplicas_Ends)
{
	TestSolution solution{10};
	auto pt = config(60, 10, 2000000, 4);
	pt.put("tickFrequency", 10);
	std::atomic<int> steps{0};
	IAlgorithm *algorithm{nullptr};
	TestAnnealing sut{pt, [&steps, &algorithm](TestSolution &, float) {
		if (++steps == 50)
			algorithm->stopAsync();

		return 0;
	}};
	algorithm = &sut;
	sut.start(solution);
	EXPECT_LT(steps.load(), 1000000);
}
