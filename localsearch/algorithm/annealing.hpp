#ifndef _algorithm_annealing_included_
#define _algorithm_annealing_included_

#include "base.hpp"
#include "config.hpp"
#include "replicas.hpp"
#include "../fitness.hpp"
#include "../events/events.h"
#include "../events/rna_search_events.h"
#include <ctoolhu/event/events.h>
#include <ctoolhu/event/firer.hpp>
#include <ctoolhu/random/generator.hpp>
#include <boost/property_tree/ptree.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace Algorithm::Annealing {

	//Simulated annealing algorithm
	//A worsening step is kept with probability exp(-delta / temperature), the temperature falls geometrically.
	//The solution never ends worse than it started, unless configured not to restore the best one.
	//The first run anneals from the start temperature, the following ones only reheat to a lower temperature if one is configured.
	//The start temperature can be estimated from the worsening of random steps.
	//Several replicas of the solution can be annealed in parallel, each with its own random numbers. They share only the best solution found.
	//The ticks are RNA::Events::Tick, fired by one of the replicas.
	template <class Solution>
	class Searcher : public AlgorithmBase<Solution> {

	  public:

		explicit Searcher(const boost::property_tree::ptree &pt)
		{
			_config.load(pt);
			_config.startTemperature = pt.get("startTemperature", 60.0f);
			_config.endTemperature = pt.get("endTemperature", 10.0f);
			_config.coolingSteps = pt.get("coolingSteps", 1000000);
			_config.reheatTemperature = pt.get("reheatTemperature", 0.0f);
			_config.reheatEndTemperature = pt.get("reheatEndTemperature", _config.endTemperature);
			_config.reheatSteps = pt.get("reheatSteps", _config.coolingSteps);
			_config.acceptWorse = pt.get("acceptWorse", true);
			_config.tickFrequency = std::max(1, pt.get("tickFrequency", 1000));
			_config.concurrency = pt.get("concurrency", 0u);
			_config.sampleStartTemperature = pt.get("sampleStartTemperature", true);
			_config.sampleSteps = pt.get("sampleSteps", 4000);
			_config.sampleFactor = pt.get("sampleFactor", 7.2f); //fitted on 25 school timetables
			_config.sampleExponent = pt.get("sampleExponent", 0.52f);
			if (!(_config.endTemperature > 0 && _config.startTemperature >= _config.endTemperature && _config.coolingSteps > 0))
				throw std::runtime_error("Annealing needs 0 < endTemperature <= startTemperature and coolingSteps > 0");

			if (_config.reheatTemperature != 0 && !(_config.reheatEndTemperature > 0 && _config.reheatTemperature >= _config.reheatEndTemperature && _config.reheatSteps > 0))
				throw std::runtime_error("Annealing needs 0 < reheatEndTemperature <= reheatTemperature and reheatSteps > 0");

			if (_config.sampleStartTemperature && !(_config.sampleSteps > 1 && _config.sampleFactor > 0))
				throw std::runtime_error("Annealing needs sampleSteps > 1 and sampleFactor > 0 to sample the start temperature");
		}

		struct Config : Algorithm::Config {
			float startTemperature; //in units of fitness
			float endTemperature;
			int coolingSteps; //how many steps it takes to cool from the start temperature to the end temperature
			float reheatTemperature; //start temperature of the second and later runs, 0 to use the same as in the first run
			float reheatEndTemperature;
			int reheatSteps;
			int tickFrequency; //how many steps between ticks
			//maximal number of replicas annealed in parallel, each on its own thread, 0 uses all hardware threads, always 1 in benchmark mode
			unsigned int concurrency;
			int sampleSteps; //how many random steps the estimate takes, the first half only shuffles the solution
			float sampleFactor; //the estimate is sampleFactor * (mean worsening) ^ sampleExponent
			float sampleExponent;
			bool acceptWorse; //keep current solution at the end even if it's worse than original
			bool sampleStartTemperature; //whether the start temperature of the first run is estimated from the worsening of random steps
		};

		const Config &getConfig() const noexcept { return _config; }

	  private:

		//what the replicas of a run share
		struct Run {
			Solution &solution; //the solution the algorithm was started with, the events refer to it
			const std::unique_ptr<Solution> bestSolution; //don't use the stack as the solution may be large
			Fitness best;
			Fitness bestFeasible{Fitness::worst()};
			const double startTemperature;
			const double cooling; //factor applied to the temperature after each step
			const int coolingSteps;
			const unsigned int replicas; //how many copies of the solution are annealed in parallel
			const int stopCheckFrequency; //how many steps between checks of the stop request, which locks
			bool improved{false};
			std::atomic<int> executedSteps{0}; //of all replicas
			std::atomic<bool> stop{false};
			std::mutex mutex; //guards the solutions and what is known about them
		};

		bool _run(Solution &solution) final
		{
			if (!_init(solution))
				return false;

			const bool reheating{_firstRunDone && _config.reheatTemperature > 0};
			if (_config.sampleStartTemperature && !reheating && _sampledStartTemperature == 0)
				_sampledStartTemperature = _sampleStartTemperature(solution);

			auto const firstTemperature = _config.sampleStartTemperature ? _sampledStartTemperature : _config.startTemperature;
			auto const startTemperature = reheating ? _config.reheatTemperature : firstTemperature;
			auto const endTemperature = std::min(startTemperature, reheating ? _config.reheatEndTemperature : _config.endTemperature);
			auto const coolingSteps = reheating ? _config.reheatSteps : _config.coolingSteps;
			_firstRunDone = true;

			auto const replicas = Replicas::count(_config.concurrency, _config.benchmark);
			Run run{
				.solution = solution,
				.bestSolution = std::make_unique<Solution>(solution),
				.best = solution.getFitness(),
				.startTemperature = startTemperature,
				.cooling = std::pow(static_cast<double>(endTemperature) / startTemperature, 1.0 / coolingSteps), //float is too coarse
				.coolingSteps = coolingSteps,
				.replicas = replicas,
				.stopCheckFrequency = replicas > 1 ? _config.tickFrequency : 1,
				.stop = this->isStopRequested()
			};

			if (replicas > 1)
				_annealReplicas(run);
			else
				_anneal(solution, run, true);

			Ctoolhu::Event::Fire(Ctoolhu::Event::Message{this->name() + ": " + std::to_string(run.executedSteps.load()) + " steps in "
				+ std::to_string(this->elapsedTime().count()) + " ms, ended at " + std::to_string(solution.getFitness().value())
				+ ", best " + std::to_string(run.best.value()) + (run.improved ? " (improved)" : "")});

			if (run.best < solution.getFitness() && (run.improved || !_config.acceptWorse))
				solution = *run.bestSolution;

			return run.improved;
		}

		//Anneals copies of the solution, each on its own thread and with its own random engine, so that the threads neither wait
		//for each other nor depend on each other's timing. The solution is left as the replica that ended best.
		void _annealReplicas(Run &run) const
		{
			std::vector<std::unique_ptr<Solution>> replicas;
			std::vector<unsigned int> seeds;
			for (auto i = 0u; i < run.replicas; ++i) {
				replicas.push_back(std::make_unique<Solution>(run.solution));
				seeds.push_back(static_cast<unsigned int>(Ctoolhu::Random::IntGenerator{0, std::numeric_limits<int>::max()}()));
			}
			auto const job = [this, &run](Solution &replica, unsigned int seed, bool leading) {
				const Ctoolhu::Random::ThreadEngine engine{seed};
				try {
					_anneal(replica, run, leading);
				}
				catch (...) {
					run.stop = true; //otherwise the error would wait for the other replicas to cool down
					throw;
				}
			};

			std::vector<decltype(Replicas::runAsync(job, std::ref(run.solution), 0u, false))> tasks;
			for (auto i = 1u; i < run.replicas; ++i)
				tasks.push_back(Replicas::runAsync(job, std::ref(*replicas[i]), seeds[i], false));

			job(*replicas[0], seeds[0], true);
			for (auto &task : tasks)
				task.get();

			auto const ended = std::ranges::min_element(replicas, {}, [](auto const &replica) { return replica->getFitness(); });
			run.solution = **ended;
		}

		//Cools the current solution down, which is either the solution of the run or its replica.
		void _anneal(Solution &current, Run &run, bool leading) const
		{
			auto best = current.getFitness();
			auto bestFeasible = Fitness::worst();
			double temperature{run.startTemperature};
			int executedSteps{0};
			while (executedSteps < run.coolingSteps && !current.getFitness().isZero() && !run.stop) {
				executedSteps++;
				_walk(current, static_cast<float>(temperature));
				temperature *= run.cooling;

				auto const fitness = current.getFitness();
				const bool isBest{fitness < best};
				const bool isBestFeasible{fitness < bestFeasible && current.isFeasible()};
				if (isBest)
					best = fitness;

				if (isBestFeasible)
					bestFeasible = fitness;

				if (isBest || isBestFeasible)
					_report(current, run);

				if (leading && executedSteps % _config.tickFrequency == 0)
					Ctoolhu::Event::Fire<RNA::Events::Tick>();

				if (executedSteps % run.stopCheckFrequency == 0 && this->isStopRequested())
					run.stop = true;
			}
			if (current.getFitness().isZero())
				run.stop = true; //nothing left for the other replicas to find

			run.executedSteps += executedSteps;
		}

		//Makes a solution that is the best one of its replica known, if it is the best one of the run as well.
		//The events refer to the solution of the run, so a replica is copied to it first.
		void _report(Solution &current, Run &run) const
		{
			std::lock_guard _{run.mutex};
			auto const fitness = current.getFitness();
			const bool isBest{fitness < run.best};
			const bool isBestFeasible{fitness < run.bestFeasible && current.isFeasible()};
			if (!isBest && !isBestFeasible)
				return;

			if (&current != &run.solution)
				run.solution = current;

			if (isBest) {
				run.best = fitness;
				*run.bestSolution = current;
				run.improved = true;
				Ctoolhu::Event::Fire(Algorithm::Events::CurrentSolutionChanged { &run.solution, this->elapsedTime() });
				Ctoolhu::Event::Fire(Algorithm::Events::BestSolutionFound { &run.solution, this->elapsedTime() });
			}
			if (isBestFeasible) {
				run.bestFeasible = fitness;
				Ctoolhu::Event::Fire(Algorithm::Events::FeasibleSolutionFound { &run.solution, this->elapsedTime() });
			}
		}

		//Shuffles a copy of the solution by random steps, all of them kept, and measures the mean worsening of the worsening ones.
		//The temperature at which the cooling lowers the fitness most follows this value.
		float _sampleStartTemperature(const Solution &solution) const
		{
			Solution shuffled{solution};
			float worsening{0};
			int worseningSteps{0};
			for (int step = 0; step < _config.sampleSteps && !this->isStopRequested(); ++step) {
				auto const delta = _shuffle(shuffled);
				if (delta > 0 && step >= _config.sampleSteps / 2) {
					worsening += static_cast<float>(delta);
					worseningSteps++;
				}
			}
			if (worseningSteps == 0)
				return _config.startTemperature;

			auto const meanWorsening = worsening / worseningSteps;
			auto const temperature = _config.sampleFactor * std::pow(meanWorsening, _config.sampleExponent);
			Ctoolhu::Event::Fire(Ctoolhu::Event::Message{this->name() + ": sampled mean worsening " + std::to_string(meanWorsening)
				+ ", start temperature " + std::to_string(temperature)});

			return temperature;
		}

		//Prepare for annealing, if necessary.
		//Return false if algorithm cannot run.
		virtual bool _init(Solution &) { return true; }

		//Execute a random step and keep it if it does not worsen the fitness, or with probability exp(-delta / temperature) if it does.
		//Return the fitness delta of the step, 0 if it was not kept. It is called from several threads at once, each with its own solution.
		virtual Fitness::delta_t _walk(Solution &, float temperature) const = 0;

		//Execute a random step and keep it whatever it does to the fitness, used to sample the start temperature.
		//Return the fitness delta of the step.
		virtual Fitness::delta_t _shuffle(Solution &solution) const
		{
			return _walk(solution, std::numeric_limits<float>::max());
		}

		Config _config;
		float _sampledStartTemperature{0}; //0 if not sampled yet
		bool _firstRunDone{false};
	};

} //ns Algorithm::Annealing

#endif //file guard
