#ifndef _algorithm_tabu_search_events_included_
#define _algorithm_tabu_search_events_included_

#include "../fitness.hpp"
#include <chrono>
#include <string>

namespace Algorithm {

	class ISolution;

	namespace TabuSearch::Events {

		struct Finished {
			ISolution *currentSolutionPtr;
			int executedSteps;
			std::chrono::milliseconds elapsedTime;
		};

		struct BeforeStep {
			ISolution *currentSolutionPtr;
		};

		//executes after a single tabu search step is performed
		struct StepExecuted {
			int dynamicAdaptationThreshold;
			ISolution *currentSolutionPtr;
			std::string stepDescription;
			bool keepFeasible;
		};

		struct AfterStep {
			int noImprovements;
			Algorithm::Fitness currentFitness;
			Algorithm::Fitness bestFitness;
		};

		//fires when several equally good steps were found, before the searcher chooses one of them (the choice need not be random)
		struct MultipleBestStepsFound {
			int size; //number of equally good steps
		};

		struct CycleDetected {
			int stepsSinceLastImprovement;
		};

	} //ns TabuSearch::Events

} //ns Algorithm

#endif //file guard
