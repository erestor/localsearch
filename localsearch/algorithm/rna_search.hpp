#ifndef _algorithm_rna_search_included_
#define _algorithm_rna_search_included_

#include "base.hpp"
#include "config.hpp"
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
#include <thread>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <ctoolhu/thread/async.hpp>
#include <ctoolhu/thread/future.hpp>
#else
#include <future>
#endif

namespace Algorithm::RNA {

	namespace Private {

		constexpr auto const MaxConcurrency = 16u;

		//avoid using std::async for emscripten build, see comment in Ctoolhu
		template <typename... Args>
		auto runAsync(Args &&... args)
		{
	#ifdef __EMSCRIPTEN__
			return Ctoolhu::Thread::Future<void>{Ctoolhu::Thread::Async(std::forward<Args>(args)...)};
	#else
			return std::async(std::forward<Args>(args)...);
	#endif
		}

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
			_config.concurrency = pt.get("concurrency", 1u);
			_config.syncSteps = std::max(1, pt.get("syncSteps", 10000));
			_config.roundLog = pt.get("roundLog", std::string{});
			_config.adaptive = pt.get("adaptive", false);
			_config.growMargin = pt.get("growMargin", 0.5);
			_config.shrinkMargin = pt.get("shrinkMargin", 0.3);
		}

		struct Config : Algorithm::Config {
			int maxSteps;
			int tickFrequency; //how many steps between ticks, the solution events of a single replica are fired with the ticks
			unsigned int concurrency; //maximal number of replicas walked in parallel, each on its own thread, 0 uses all hardware threads
			int syncSteps; //how many steps the replicas walk before they are compared
			std::string roundLog; //experimental: file to which the fitness of the replicas is written after each round
			bool adaptive; //experimental: start with two replicas and adapt their number to what the last one contributes
			double growMargin; //experimental: the number of replicas doubles when the last one adds at least this part of a replica's gain
			double shrinkMargin; //experimental: the number of replicas halves when the last one of the half would add less than this part
		};

		const Config &getConfig() const noexcept { return _config; }

	  private:

		bool _run(Solution &solution) noexcept(false) final
		{
			const Fitness startingFitness{solution.getFitness()};
			Fitness bestFeasible{solution.isFeasible() ? startingFitness : Fitness::worst()}; //holds the fitness of the best feasible solution found so far
			if (!_init(solution))
				return false;

			auto const replicas = std::min(Private::MaxConcurrency,
				std::max(_config.concurrency > 0 ? _config.concurrency : std::thread::hardware_concurrency(), 1u));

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
			while (!this->isStopRequested() && !solution.getFitness().isZero() && (noImprovements < maxSteps)) {
				noImprovements++;
				executedSteps++;
				if (_checkedWalk(solution) < 0) {
					noImprovements = 0;
					improved = true;
					unreported = true;
				}
				if (executedSteps % _config.tickFrequency == 0) {
					report();
					Ctoolhu::Event::Fire<Events::Tick>();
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
			std::vector<std::unique_ptr<Solution>> replicas;
			for (auto i = 0u; i < replicaCount; ++i)
				replicas.push_back(std::make_unique<Solution>(solution));

			//The number of active replicas follows what a replica adds to the gain of a round, relative to the gain of a lone replica.
			//Each further replica adds less, so both decisions are judged at the same count: the replicas double when the last
			//active one adds enough, and halve when the last one of the first half would not have added enough.
			size_t active{_config.adaptive ? std::min<size_t>(2, replicaCount) : replicaCount};
			std::vector<double> gains;
			double lastGain{0};
			double halfGain{0};
			double meanGain{0};
			int statRounds{0};

			auto const job = [this](Solution &replica, unsigned int seed) {
				const Ctoolhu::Random::ThreadEngine engine{seed};
				for (int step = 0; step < _config.syncSteps && !replica.getFitness().isZero(); ++step)
					_checkedWalk(replica);
			};

			Fitness best{solution.getFitness()};
			bool improved{false};
			int executedSteps{0};
			int noImprovements{0};
			std::vector<unsigned int> seeds(replicas.size());
			std::vector<decltype(Private::runAsync(job, std::ref(solution), 0u))> tasks;
			std::ofstream roundLog;
			if (!_config.roundLog.empty())
				roundLog.open(_config.roundLog, std::ios::app);

			while (!this->isStopRequested() && !best.isZero() && (noImprovements < _config.maxSteps)) {
				//the seeds come from the shared engine, so that the walk follows from its seed
				for (auto &seed : seeds)
					seed = static_cast<unsigned int>(Ctoolhu::Random::IntGenerator{0, std::numeric_limits<int>::max()}());

				tasks.clear();
				for (size_t i = 1; i < active; ++i)
					tasks.push_back(Private::runAsync(job, std::ref(*replicas[i]), seeds[i]));

				job(*replicas[0], seeds[0]);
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
				if (_config.adaptive && active > 1) {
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
				if ((*leader)->getFitness() < best) {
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
							*replicas[i] = *replicas[0];

						active = wanted;
						lastGain = halfGain = meanGain = 0;
						statRounds = 0;
					}
				}
				auto const ticks = (executedSteps + _config.syncSteps) / _config.tickFrequency - executedSteps / _config.tickFrequency;
				executedSteps += _config.syncSteps;
				for (int tick = 0; tick < ticks; ++tick)
					Ctoolhu::Event::Fire<Events::Tick>();
			}
			return improved;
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
