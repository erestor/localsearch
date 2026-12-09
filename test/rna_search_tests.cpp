#include "support.hpp"
#include <ctoolhu/random/generator.hpp>
#include <gtest/gtest.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <stdexcept>
#include <vector>

using namespace Algorithm;
using namespace Algorithm::Tests;

namespace {

	auto config(unsigned int concurrency, int maxSteps = 50)
	{
		boost::property_tree::ptree pt;
		pt.put("maxSteps", maxSteps);
		pt.put("concurrency", concurrency);
		pt.put("syncSteps", 100);
		return pt;
	}

	//walk improving the fitness by one in each step until it reaches the floor
	auto descendTo(int floor)
	{
		return [floor](TestSolution &solution) {
			if (solution.value <= floor)
				return 0;

			--solution.value;
			return -1;
		};
	}

	//walk that never changes the solution
	int stay(TestSolution &)
	{
		return 0;
	}

	//adds rounds started at the fitness of 100, after which the replicas have the given fitness
	void addRounds(RNA::Private::Scaling &sut, int rounds, const std::vector<Fitness> &fitnesses)
	{
		for (int round = 0; round < rounds; ++round)
			sut.add(Fitness{100}, fitnesses);
	}

} //ns

TEST(LastWalkerGainTest, SingleWalker_GivesMeanGain)
{
	EXPECT_NEAR(RNA::Private::lastWalkerGain({1, 2, 3}, 1), 2, 1e-9);
}

TEST(LastWalkerGainTest, AllWalkers_GivesWhatTheLastOneAddsToTheBest)
{
	//the best of all three gains is 3, the best of two drawn at random is 2, 3 or 3
	EXPECT_NEAR(RNA::Private::lastWalkerGain({1, 2, 3}, 3), 3 - 8.0 / 3, 1e-9);
}

TEST(LastWalkerGainTest, EqualGains_GivesNothingForFurtherWalkers)
{
	EXPECT_NEAR(RNA::Private::lastWalkerGain({5, 5, 5, 5}, 2), 0, 1e-9);
}

TEST(FlatteningTest, Add_WithoutMinGain_NeverFlattens)
{
	RNA::Private::Flattening sut{0};
	for (int round = 0; round < 100; ++round)
		EXPECT_FALSE(sut.add(Fitness{1000}));
}

TEST(FlatteningTest, Add_SteadyDescent_DoesNotFlatten)
{
	RNA::Private::Flattening sut{0.01};
	for (int round = 0; round < 100; ++round)
		EXPECT_FALSE(sut.add(Fitness{100000 - 100 * round}));
}

TEST(FlatteningTest, Add_FitnessStaysTheSame_FlattensAfterTheWindow)
{
	RNA::Private::Flattening sut{0.1};
	for (int round = 0; round < 20; ++round)
		EXPECT_FALSE(sut.add(Fitness{1000}));

	EXPECT_TRUE(sut.add(Fitness{1000}));
}

TEST(ScalingTest, Count_AtStart_IsTwo)
{
	const RNA::Private::Scaling sut{8, 0.5, 0.3};
	EXPECT_EQ(sut.count(), 2u);
}

TEST(ScalingTest, Add_FewRounds_KeepsTheCount)
{
	RNA::Private::Scaling sut{8, 0.5, 0.3};
	addRounds(sut, 19, {Fitness{100}, Fitness{90}});
	EXPECT_EQ(sut.count(), 2u);
}

TEST(ScalingTest, Add_NoReplicaGains_KeepsTheCount)
{
	RNA::Private::Scaling sut{8, 0.5, 0.3};
	addRounds(sut, 100, {Fitness{100}, Fitness{100}});
	EXPECT_EQ(sut.count(), 2u);
}

TEST(ScalingTest, Add_CountAtMaximum_KeepsTheCount)
{
	RNA::Private::Scaling sut{2, 0.5, 0.3};
	addRounds(sut, 100, {Fitness{100}, Fitness{90}});
	EXPECT_EQ(sut.count(), 2u);
}

TEST(ScalingTest, Add_FurtherReplicasAddNothing_HalvesDownToTwo)
{
	RNA::Private::Scaling sut{8, 0.5, 0.3};
	addRounds(sut, 20, {Fitness{100}, Fitness{90}});
	ASSERT_EQ(sut.count(), 4u);

	//Act
	addRounds(sut, 20, {Fitness{90}, Fitness{90}, Fitness{90}, Fitness{90}});
	const auto halved = sut.count();
	addRounds(sut, 100, {Fitness{90}, Fitness{90}});

	//Assert
	EXPECT_EQ(halved, 2u);
	EXPECT_EQ(sut.count(), 2u);
}

TEST(ScalingTest, Add_LastReplicaAddsEnough_Doubles)
{
	//a lone replica gains 5 on average, the second one adds as much to the best of the two
	RNA::Private::Scaling sut{8, 0.5, 0.3};
	addRounds(sut, 20, {Fitness{100}, Fitness{90}});
	EXPECT_EQ(sut.count(), 4u);
}

TEST(RnaSearchTest, Start_WalkDoesNotImprove_ReturnsFalse)
{
	TestSolution solution{10};
	TestRna sut{config(1), stay};
	EXPECT_FALSE(sut.start(solution));
	EXPECT_EQ(solution.value, 10);
}

TEST(RnaSearchTest, Start_WalkWorsens_Throws)
{
	TestSolution solution{10};
	TestRna sut{config(1), [](TestSolution &walked) {
		++walked.value;
		return 1;
	}};
	EXPECT_THROW(sut.start(solution), std::logic_error);
}

TEST(RnaSearchTest, Start_WalkReturnsWrongDelta_Throws)
{
	TestSolution solution{10};
	TestRna sut{config(1), [](TestSolution &walked) {
		--walked.value;
		return -2;
	}};
	EXPECT_THROW(sut.start(solution), std::logic_error);
}

TEST(RnaSearchTest, Start_SingleWalk_EndsAfterMaxStepsWithoutImprovement)
{
	TestSolution solution{10};
	TestRna sut{config(1, 50), [](TestSolution &walked) {
		++walked.steps;
		return 0;
	}};
	sut.start(solution);
	EXPECT_EQ(solution.steps, 50);
}

TEST(RnaSearchTest, Start_SingleWalk_FiresTickEveryTickFrequencySteps)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	auto pt = config(1, 100);
	pt.put("tickFrequency", 10);
	TestRna sut{pt, stay};
	sut.start(solution);
	EXPECT_EQ(recorder.ticks(), 10);
}

TEST(RnaSearchTest, Start_SingleWalk_ReportsImprovementsWithTheTicks)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	TestRna sut{config(1), descendTo(3)};

	//Act
	sut.start(solution);

	//Assert
	//no tick comes before the walk ends, so the seven improvements are reported at once
	EXPECT_EQ(EventRecorder::fitnesses(recorder.best()), std::vector{3});
}

TEST(RnaSearchTest, Start_SingleWalkLeavesFeasibleSolution_ReportsIt)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	solution.feasibleMin = solution.feasibleMax = 5;
	TestRna sut{config(1), descendTo(3)};

	//Act
	sut.start(solution);

	//Assert
	EXPECT_EQ(EventRecorder::fitnesses(recorder.feasible()), std::vector{5});
	EXPECT_EQ(solution.value, 3);
}

TEST(RnaSearchTest, Start_SingleWalkStaysFeasible_ReportsEachBetterFeasibleSolution)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	solution.feasibleMin = 3;
	solution.feasibleMax = 5;
	TestRna sut{config(1), descendTo(3)};
	sut.start(solution);
	EXPECT_EQ(EventRecorder::fitnesses(recorder.feasible()), (std::vector{5, 4, 3}));
}

TEST(RnaSearchTest, Start_SingleWalk_ReturnsTrueWithImprovedSolution)
{
	TestSolution solution{10};
	TestRna sut{config(1), descendTo(3)};
	EXPECT_TRUE(sut.start(solution));
	EXPECT_EQ(solution.value, 3);
}

TEST(RnaSearchTest, Start_Benchmark_WalksTheSolutionItself)
{
	TestSolution solution{10};
	auto pt = config(8);
	pt.put("benchmark", true);
	TestRna sut{pt, stay};
	TestSolution::copies = 0;
	sut.start(solution);
	EXPECT_EQ(TestSolution::copies.load(), 0);
}

TEST(RnaSearchTest, Start_ReplicasDoNotImprove_ReturnsFalse)
{
	TestSolution solution{10};
	TestRna sut{config(4), stay};
	EXPECT_FALSE(sut.start(solution));
	EXPECT_EQ(solution.value, 10);
}

TEST(RnaSearchTest, Start_ReplicaWalkWorsens_Throws)
{
	TestSolution solution{10};
	TestRna sut{config(4), [](TestSolution &walked) {
		++walked.value;
		return 1;
	}};
	EXPECT_THROW(sut.start(solution), std::logic_error);
}

TEST(RnaSearchTest, Start_Replicas_CreatesOnlyTheReplicasThatWalk)
{
	TestSolution solution{10};
	TestRna sut{config(8), stay};
	TestSolution::copies = 0;

	//Act
	sut.start(solution);

	//Assert
	//the walk starts with two replicas and has no gain to grow by
	EXPECT_EQ(TestSolution::copies.load(), 2);
}

TEST(RnaSearchTest, Start_Replicas_FiresTickEveryTickFrequencySteps)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	auto pt = config(4, 100);
	pt.put("tickFrequency", 10);
	TestRna sut{pt, stay};
	sut.start(solution);
	EXPECT_EQ(recorder.ticks(), 10); //of the single round of 100 steps
}

TEST(RnaSearchTest, Start_StopRequestedDuringRound_EndsTheRound)
{
	TestSolution solution{10};
	auto pt = config(2, 1000000);
	pt.put("syncSteps", 1000000);
	pt.put("tickFrequency", 10);
	std::atomic<int> steps{0};
	IAlgorithm *algorithm{nullptr};
	TestRna sut{pt, [&steps, &algorithm](TestSolution &) {
		if (++steps == 50)
			algorithm->stopAsync();

		return 0;
	}};
	algorithm = &sut;

	//Act
	sut.start(solution);

	//Assert
	EXPECT_LT(steps.load(), 1000);
}

TEST(RnaSearchTest, Start_ReplicaLeavesFeasibleSolution_ReportsIt)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	solution.feasibleMin = solution.feasibleMax = 5;
	TestRna sut{config(4), descendTo(3)};

	//Act
	sut.start(solution);

	//Assert
	auto const feasible = recorder.feasible();
	EXPECT_EQ(EventRecorder::fitnesses(feasible), std::vector{5});
	ASSERT_FALSE(feasible.empty());
	EXPECT_EQ(feasible.front().solution, &solution);
	EXPECT_EQ(solution.value, 3);
}

TEST(RnaSearchTest, Start_ReplicasEndFeasible_ReportTheFeasibleSolution)
{
	const EventRecorder recorder;
	TestSolution solution{10};
	solution.feasibleMin = 0;
	solution.feasibleMax = 5;
	TestRna sut{config(4), descendTo(3)};
	sut.start(solution);
	EXPECT_EQ(EventRecorder::fitnesses(recorder.feasible()), std::vector{3});
}

TEST(RnaSearchTest, Start_ReplicasWalkAtRandom_ReportDescendingBestSolutionsOfTheStartedSolution)
{
	const EventRecorder recorder;
	TestSolution solution{300};
	TestRna sut{config(4, 200), [](TestSolution &walked) {
		if (!Ctoolhu::Random::BoolGenerator{}())
			return 0;

		--walked.value;
		return -1;
	}};

	//Act
	auto const improved = sut.start(solution);

	//Assert
	EXPECT_TRUE(improved);
	EXPECT_EQ(solution.value, 0);
	auto const best = recorder.best();
	auto const fitnesses = EventRecorder::fitnesses(best);
	ASSERT_FALSE(fitnesses.empty());
	EXPECT_EQ(fitnesses.back(), 0);
	EXPECT_TRUE(std::ranges::is_sorted(fitnesses, std::greater{}));
	EXPECT_EQ(std::ranges::adjacent_find(fitnesses), fitnesses.end());
	EXPECT_TRUE(std::ranges::all_of(best, [&solution](auto const &record) { return record.solution == &solution; }));
}
