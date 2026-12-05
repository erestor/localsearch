#ifndef _algorithm_tabu_search_included_
#define _algorithm_tabu_search_included_

#include "base.hpp"
#include "config.hpp"
#include "tabu_list.hpp"
#include "../events/tabu_search_events.h"
#include "../events/events.h"
#include "../interface/isolution.h"
#include "../interface/istep.h"
#include <ctoolhu/event/firer.hpp>
#include <ctoolhu/random/selector.hpp>
#include <boost/property_tree/ptree.hpp>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Algorithm::TabuSearch {

	template <class Solution, class Step, class Enable = void>
	class Searcher;

	//Tabu search algorithm
	template <class Solution, class Step>
	class Searcher<Solution, Step, typename std::enable_if<std::is_base_of<IStep<Solution>, Step>::value>::type> : public AlgorithmBase<Solution> {

	  public:

		explicit Searcher(const boost::property_tree::ptree &pt) : _tabuList(pt)
		{
			_config.load(pt);
			_config.maxSteps = pt.get("maxSteps", 500);
			_config.dynamicAdaptationThreshold = pt.get("dynamicAdaptationThreshold", 10);
		}

		struct Config : Algorithm::Config {
			int maxSteps;
			int dynamicAdaptationThreshold; //how many steps before dynamic adaptation kicks in
		};

		const Config &getConfig() const noexcept { return _config; }

		//Assesses given step in the context of the running algorithm to see if it's a candidate for continuation.
		//Returns true if the step is tabu and can't be taken as the next one, unless it's an aspiration step.
		bool isTabu(const Step &step) const
		{
			return _tabuList.isTabu(step);
		}

		//aspiration steps are those that improve the best solution
		bool isAspiration(const Step &step, Fitness currentFitness) const
		{
			return (currentFitness + step.delta()) < _bestFitness;
		}

	  protected:

		void executeStep(Solution &solution, std::shared_ptr<Step> step)
		{
			step->execute(solution);
			_tabuList.insert(std::move(step));
		}

		auto const &tabuList() const noexcept { return _tabuList; }

	  private:

		//execute the algorithm
		bool _run(Solution &solution) noexcept(false) final
		{
			_tabuList.clear();
			_bestSolutionPtr = std::make_unique<Solution>(solution);
			_bestFitness = _bestSolutionPtr->getFitness();
			Fitness bestFeasible{solution.isFeasible() ? solution.getFitness() : Fitness::worst()}; //holds the fitness of the best feasible solution found so far
			if (!_init(solution))
				return false;

			const int maxSteps{_config.maxSteps};
			bool improved{false};
			int executedSteps{0};
			int noImprovements{0};
			while (!this->isStopRequested() && !_bestSolutionPtr->getFitness().isZero() && (noImprovements < maxSteps)) {
				noImprovements++;
				auto possibleSteps = _getBestSteps(solution);

				//update the tabu list now so that new entries added when executing the step stay intact for next step
				//also to possibly allow some steps for next move in case no steps have just been found
				_tabuList.shift();

				auto nextStep = _getNextStep(possibleSteps);
				if (nextStep) {
					//can be null if there are no possible steps at this point - might be all tabu
					Ctoolhu::Event::Fire(Events::BeforeStep{&solution});

					//record step data before execution
					std::ostringstream s;
					nextStep->dump(s);

					const Fitness expected{solution.getFitness() + nextStep->delta()};
					executeStep(solution, std::move(nextStep));
					executedSteps++;
					const Fitness actual{solution.getFitness()};
					if (actual != expected)
						throw std::logic_error("Algorithm::TabuSearch::Searcher::run: unexpected fitness after step execution");

					Ctoolhu::Event::Fire(Events::StepExecuted {
						_config.dynamicAdaptationThreshold,
						&solution,
						s.str(),
						_config.keepFeasible
					});

					Ctoolhu::Event::Fire(Algorithm::Events::CurrentSolutionChanged { &solution, this->elapsedTime() });

					bool foundBest{false};
					if (actual == _bestSolutionPtr->getFitness()) {
						//check for cycling, but only compare structure if the fitness is the same, comparison can be computationally expensive
						if (solution == *_bestSolutionPtr)
							Ctoolhu::Event::Fire(Events::CycleDetected { noImprovements });

						if (noImprovements == maxSteps && _retainsFeasibility(solution)) {
							//this is the last step, accept current solution as the best to improve success chances of chained algorithm,
							//which will continue from this solution as opposed to try with the original solution again
							foundBest = true;
						}
					}
					//check if new best solution was found, in that case store it
					else if (actual < _bestSolutionPtr->getFitness() && _retainsFeasibility(solution)) {
						noImprovements = 0;
						improved = true;
						foundBest = true;
					}
					if (foundBest) {
						*_bestSolutionPtr = solution;
						_bestFitness = actual;
						Ctoolhu::Event::Fire(Algorithm::Events::BestSolutionFound { &solution, this->elapsedTime() });
					}
					if (solution.isFeasible() && actual < bestFeasible) {
						bestFeasible = actual;
						Ctoolhu::Event::Fire(Algorithm::Events::FeasibleSolutionFound { &solution, this->elapsedTime() });
					}
				}
				Ctoolhu::Event::Fire(Events::AfterStep { noImprovements, solution.getFitness(), _bestSolutionPtr->getFitness() });
			}

			//Cycle is finished with some solution, make sure we use one with the best fitness found, preferring current to the saved best if equal.
			//The reason is that next algorithm in the chain can have a chance to work on a different solution than in the previous cycle.
			if (solution.getFitness() > _bestSolutionPtr->getFitness()) {
				solution = *_bestSolutionPtr;
				Ctoolhu::Event::Fire(Algorithm::Events::CurrentSolutionChanged { &solution, this->elapsedTime() });
			}

			Ctoolhu::Event::Fire(Events::Finished { &solution, executedSteps, this->elapsedTime() });
			return improved;
		}

		//returns the next step the solution should take, chosen from the container
		std::shared_ptr<Step> _getNextStep(const std::vector<std::shared_ptr<Step>> &steps) const
		{
			switch (steps.size()) {
				case 0:
					//no valid steps found, can happen for extremely short timetables when all moves are tabu e.g.
					return nullptr;
				case 1:
					return steps[0];
				default: {
					Ctoolhu::Event::Fire(Events::MultipleBestStepsFound { static_cast<int>(steps.size()) });
					return _chooseStep(steps);
				}
			}
		}

		bool _retainsFeasibility(Solution &solution) const
		{
			return !_config.keepFeasible || !_bestSolutionPtr->isFeasible() || solution.isFeasible();
		}

		//Prepare for getting best steps, if necessary.
		//Return false if algorithm cannot run.
		virtual bool _init(Solution &) { return true; }

		//get container with continuation steps for the tabu search
		virtual std::vector<std::shared_ptr<Step>> _getBestSteps(Solution &) const = 0;

		//choose the next step from several equally good ones, a random one by default
		virtual std::shared_ptr<Step> _chooseStep(const std::vector<std::shared_ptr<Step>> &steps) const
		{
			return Ctoolhu::Random::Select(steps);
		}

		Config _config;
		std::unique_ptr<Solution> _bestSolutionPtr; //holds best solution found so far
		Fitness _bestFitness; //fitness of the best solution, kept aside for isAspiration which is called for each assessed step
		TabuList<Step> _tabuList; //list of tabu steps
	};

} //ns Algorithm::TabuSearch

#endif //file guard
