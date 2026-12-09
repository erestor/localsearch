#ifndef _algorithm_rna_search_included_
#define _algorithm_rna_search_included_

#include "base.hpp"
#include "config.hpp"
#include "replicas.hpp"
#include "../fitness.hpp"
#include "../events/rna_search_events.h"
#include <ctoolhu/random/generator.hpp>
#include <boost/property_tree/ptree.hpp>
#include <algorithm>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <vector>

namespace Algorithm::RNA {

	namespace Private {

		//Expected gain added by the last of count walkers drawn at random from those whose gains are given in ascending order:
		//the expected best gain of count walkers less the expected best gain of count - 1 walkers.
		inline double lastWalkerGain(const std::vector<double> &sortedGains, size_t count)
		{
			auto const expectedBest = [&sortedGains](size_t walkers) {
				double result{0};
				if (walkers == 0)
					return result;

				//the i-th smallest of n gains is the best of the drawn ones with probability C(i - 1, walkers - 1) / C(n, walkers)
				auto const n = sortedGains.size();
				auto probability = static_cast<double>(walkers) / n;
				for (auto i = n; i >= walkers; --i) {
					result += probability * sortedGains[i - 1];
					probability *= static_cast<double>(i - walkers) / (i - 1);
				}
				return result;
			};
			return expectedBest(count) - expectedBest(count - 1);
		}

		//Tells when a descent has flattened, from the fitness after each round of steps.
		//The gain per round over the last quarter of the rounds (at least MinWindow of them) is extended to all the rounds so far,
		//which is about what walking as many rounds again would gain. The descent has flattened when this falls below
		//the given part of the current fitness. The rounds are counted in steps, so the result does not depend on the speed.
		class Flattening {

		  public:

			explicit Flattening(double minGain)
				: _minGain{minGain} {}

			//Adds the fitness after a round, returns true if the descent has flattened.
			bool add(Fitness fitness)
			{
				if (_minGain <= 0)
					return false;

				_history.push_back(fitness);
				if (_history.size() < MinWindow + 1)
					return false;

				auto const rounds = _history.size() - 1;
				auto const window = std::max(MinWindow, rounds / 4);
				auto const gain = _history[rounds - window] - fitness;
				return static_cast<double>(gain) * rounds < _minGain * (fitness - Fitness{}) * window;
			}

		  private:

			static constexpr size_t MinWindow{20};

			double _minGain;
			std::vector<Fitness> _history; //fitness at the start and after each round
		};

	} //ns Private

	//Random Non-Ascendent search algorithm
	//Several replicas of the solution can be walked in parallel, each with its own random numbers.
	//They are compared at regular intervals and the best one, if it improved, replaces all the others.
	template <class Solution>
	class Searcher : public AlgorithmBase<Solution> {

	  public:

		explicit Searcher(const boost::property_tree::ptree &pt)
		{
			_config.load(pt);
			_config.maxSteps = pt.get("maxSteps", 1000);
			_config.tickFrequency = std::max(1, pt.get("tickFrequency", 1000));
			_config.concurrency = pt.get("concurrency", 0u);
			_config.syncSteps = std::max(1, pt.get("syncSteps", 1000));
			_config.roundLog = pt.get("roundLog", std::string{});
			_config.growMargin = pt.get("growMargin", 0.5);
			_config.shrinkMargin = pt.get("shrinkMargin", 0.3);
			_config.minGain = pt.get("minGain", 0.0);
		}

		struct Config : Algorithm::Config {
			int maxSteps;
			int tickFrequency; //how many steps between ticks, the solution events of a single replica are fired with the ticks
			//Maximal number of replicas walked in parallel, each on its own thread, 0 uses all hardware threads, always 1 in benchmark mode.
			//The walk starts with two replicas and adapts their number to what the last one adds.
			unsigned int concurrency;
			int syncSteps; //how many steps the replicas walk before they are compared
			std::string roundLog; //experimental: file to which the fitness of the replicas is written after each round
			double growMargin; //the number of replicas doubles when the last one adds at least this part of a replica's gain
			double shrinkMargin; //the number of replicas halves when the last one of the half would add less than this part
			double minGain; //experimental: the search ends when walking as long again would gain less than this part of the fitness, 0 = never
		};

		const Config &getConfig() const noexcept { return _config; }

	  private:

		bool _run(Solution &solution) noexcept(false) final
		{
			const Fitness startingFitness{solution.getFitness()};
			Fitness bestFeasible{solution.isFeasible() ? startingFitness : Fitness::worst()}; //holds the fitness of the best feasible solution found so far
			if (!_init(solution))
				return false;

			auto const replicas = Replicas::count(_config.concurrency, _config.benchmark);
			if (replicas > 1)
				return _runReplicas(solution, bestFeasible, replicas);

			const int maxSteps{_config.maxSteps};
			bool improved{false};
			int executedSteps{0};
			int noImprovements{0};

			//the improvements are reported with the ticks, as handling the events of every improving step slows a steep descent down a lot
			bool unreported{false};
			auto const report = [&] {
				if (unreported)
					_notifyBest(solution);

				unreported = false;
				_notifyIfFeasible(solution, bestFeasible);
			};
			Private::Flattening flattening{_config.minGain};
			bool flattened{flattening.add(startingFitness)};
			while (!this->isStopRequested() && !solution.getFitness().isZero() && (noImprovements < maxSteps) && !flattened) {
				noImprovements++;
				executedSteps++;
				if (_checkedWalk(solution) < 0) {
					noImprovements = 0;
					improved = true;
					unreported = true;
				}
				//a walk that does not keep the feasibility may leave a feasible solution again, so this cannot wait for the tick
				if (!_config.keepFeasible)
					_notifyIfFeasible(solution, bestFeasible);

				if (executedSteps % _config.tickFrequency == 0) {
					report();
					Ctoolhu::Event::Fire<Events::Tick>();
					flattened = flattening.add(solution.getFitness());
				}
			}
			report();
			assert(solution.getFitness() <= startingFitness && "RNA search should not worsen the solution");
			return improved;
		}

		//Walks copies of the solution in rounds of syncSteps, each copy on its own thread and with its own random engine.
		//After a round that improved the fitness, the best replica becomes the solution and replaces the other replicas.
		//Otherwise the replicas go on from where they are, as they have the same fitness.
		bool _runReplicas(Solution &solution, Fitness bestFeasible, unsigned int replicaCount)
		{
			//a replica is created when it first walks, as copying the solution is expensive and most of the replicas may never be needed
			std::vector<std::unique_ptr<Solution>> replicas(replicaCount);
			std::vector<FeasibleSnapshot> snapshots(replicaCount);

			//The number of active replicas follows what a replica adds to the gain of a round, relative to the gain of a lone replica.
			//Each further replica adds less, so both decisions are judged at the same count: the replicas double when the last
			//active one adds enough, and halve when the last one of the first half would not have added enough.
			size_t active{std::min<size_t>(2, replicaCount)};
			std::vector<double> gains;
			double lastGain{0};
			double halfGain{0};
			double meanGain{0};
			int statRounds{0};
			for (size_t i = 0; i < active; ++i)
				_copy(replicas[i], solution);

			//Walks a round. A feasible solution better than the given one is kept in the snapshot,
			//as a walk that does not keep the feasibility may leave it again before the replicas are compared.
			auto const job = [this](Solution &replica, FeasibleSnapshot &snapshot, Fitness feasibleLimit, unsigned int seed) {
				const Ctoolhu::Random::ThreadEngine engine{seed};
				snapshot.fitness = Fitness::worst();
				auto fitness = replica.getFitness();
				for (int step = 0; step < _config.syncSteps && !fitness.isZero(); ++step) {
					fitness = fitness + _checkedWalk(replica);
					if (!_config.keepFeasible && fitness < feasibleLimit && replica.isFeasible()) {
						feasibleLimit = fitness;
						snapshot.fitness = fitness;
						_copy(snapshot.solution, replica);
					}
					if ((step + 1) % _config.tickFrequency == 0 && this->isStopRequested())
						break;
				}
			};

			Fitness best{solution.getFitness()};
			bool improved{false};
			int executedSteps{0};
			int noImprovements{0};
			std::vector<unsigned int> seeds(replicas.size());
			std::vector<decltype(Replicas::runAsync(job, std::ref(solution), std::ref(snapshots[0]), bestFeasible, 0u))> tasks;
			std::ofstream roundLog;
			if (!_config.roundLog.empty())
				roundLog.open(_config.roundLog, std::ios::app);

			Private::Flattening flattening{_config.minGain};
			bool flattened{flattening.add(best)};
			while (!this->isStopRequested() && !best.isZero() && (noImprovements < _config.maxSteps) && !flattened) {
				//the seeds come from the shared engine, so that the walk follows from its seed
				for (auto &seed : seeds)
					seed = static_cast<unsigned int>(Ctoolhu::Random::IntGenerator{0, std::numeric_limits<int>::max()}());

				tasks.clear();
				for (size_t i = 1; i < active; ++i)
					tasks.push_back(Replicas::runAsync(job, std::ref(*replicas[i]), std::ref(snapshots[i]), bestFeasible, seeds[i]));

				job(*replicas[0], snapshots[0], bestFeasible, seeds[0]);
				for (auto &task : tasks)
					task.get();

				if (roundLog.is_open()) {
					roundLog << this->elapsedTime().count() << ',' << best;
					for (size_t i = 0; i < active; ++i)
						roundLog << ',' << replicas[i]->getFitness();

					roundLog << std::endl;
				}
				noImprovements += _config.syncSteps;
				auto const activeReplicas = std::ranges::subrange(replicas.begin(), replicas.begin() + active);
				auto const leader = std::ranges::min_element(activeReplicas, {}, [](auto const &replica) { return replica->getFitness(); });
				if (active > 1) {
					gains.clear();
					for (auto const &replica : activeReplicas)
						gains.push_back(best - replica->getFitness());

					std::ranges::sort(gains);
					constexpr auto weight = 0.05;
					lastGain += weight * (Private::lastWalkerGain(gains, active) - lastGain);
					halfGain += weight * (Private::lastWalkerGain(gains, active / 2) - halfGain);
					meanGain += weight * (Private::lastWalkerGain(gains, 1) - meanGain);
					++statRounds;
				}
				//the best feasible solution of the round is reported even if it is not the leader or its replica has left it since
				const bool leaderImproved{(*leader)->getFitness() < best};
				const Solution *feasible{nullptr};
				auto feasibleFitness = bestFeasible;
				for (size_t i = 0; i < active; ++i) {
					const bool isFeasible{replicas[i]->isFeasible()};
					auto const fitness = isFeasible ? replicas[i]->getFitness() : snapshots[i].fitness;
					if (fitness < feasibleFitness) {
						feasibleFitness = fitness;
						feasible = isFeasible ? replicas[i].get() : snapshots[i].solution.get();
					}
				}
				if (feasible && !(leaderImproved && feasible == leader->get())) {
					solution = *feasible;
					_notifyIfFeasible(solution, bestFeasible);
				}
				if (leaderImproved) {
					best = (*leader)->getFitness();
					noImprovements = 0;
					improved = true;
					solution = **leader;
					for (auto const &replica : activeReplicas) {
						if (replica != *leader)
							*replica = solution;
					}
					_notifyBest(solution);
					_notifyIfFeasible(solution, bestFeasible);
				}
				if (statRounds >= 20 && meanGain > 0) {
					auto const wanted = lastGain >= _config.growMargin * meanGain ? std::min(active * 2, replicas.size())
						: halfGain < _config.shrinkMargin * meanGain ? std::max<size_t>(active / 2, 2) : active;

					if (wanted != active) {
						for (auto i = active; i < wanted; ++i)
							_copy(replicas[i], *replicas[0]);

						active = wanted;
						lastGain = halfGain = meanGain = 0;
						statRounds = 0;
					}
				}
				flattened = flattening.add(best);
				auto const ticks = (executedSteps + _config.syncSteps) / _config.tickFrequency - executedSteps / _config.tickFrequency;
				executedSteps += _config.syncSteps;
				for (int tick = 0; tick < ticks; ++tick)
					Ctoolhu::Event::Fire<Events::Tick>();
			}
			return improved;
		}

		//a feasible solution a replica walked through during a round
		struct FeasibleSnapshot {
			std::unique_ptr<Solution> solution; //created when first needed
			Fitness fitness{Fitness::worst()}; //worst if there is none
		};

		//Copies the solution to the destination, which is created if it does not exist yet.
		static void _copy(std::unique_ptr<Solution> &dst, const Solution &src)
		{
			if (dst)
				*dst = src;
			else
				dst = std::make_unique<Solution>(src);
		}

		//Walks a step and returns the fitness delta, which is never positive.
		Fitness::delta_t _checkedWalk(Solution &solution) const
		{
			const Fitness original{solution.getFitness()};
			auto const delta = _walk(solution);
			const Fitness actual{solution.getFitness()};
			if (actual != original + delta)
				throw std::logic_error("Algorithm::RNA::Searcher::run: unexpected fitness delta after walk. Expected " + std::to_string(delta) + ", got " + std::to_string(actual - original));

			if (delta > 0)
				throw std::logic_error("Algorithm::RNA::Searcher::run: search step has positive delta");

			return delta;
		}

		void _notifyBest(Solution &solution) const
		{
			Ctoolhu::Event::Fire(Algorithm::Events::CurrentSolutionChanged { &solution, this->elapsedTime() });
			Ctoolhu::Event::Fire(Algorithm::Events::BestSolutionFound { &solution, this->elapsedTime() });
		}

		void _notifyIfFeasible(Solution &solution, Fitness &bestFeasible) const
		{
			if (solution.isFeasible() && solution.getFitness() < bestFeasible) {
				bestFeasible = solution.getFitness();
				Ctoolhu::Event::Fire(Algorithm::Events::FeasibleSolutionFound { &solution, this->elapsedTime() });
			}
		}

		//Prepare for walking, if necessary.
		//Return false if algorithm cannot run.
		virtual bool _init(Solution &) { return true; }

		virtual Fitness::delta_t _walk(Solution &) const = 0;

		Config _config;
	};

} //ns Algorithm::RNA

#endif //file guard
