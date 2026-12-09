#ifndef _algorithm_test_support_included_
#define _algorithm_test_support_included_

#include <localsearch/algorithm/annealing.hpp>
#include <localsearch/algorithm/rna_search.hpp>
#include <localsearch/events/events.h>
#include <localsearch/events/rna_search_events.h>
#include <localsearch/fitness.hpp>
#include <localsearch/interface/isolution.h>
#include <ctoolhu/event/free_subscriber.hpp>
#include <boost/property_tree/ptree.hpp>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Algorithm::Tests {

	//Solution whose fitness is a plain number, changed by the walks the tests supply.
	class TestSolution final : public ISolution {

	  public:

		explicit TestSolution(int fitness)
			: value{fitness} {}

		TestSolution(const TestSolution &src)
		:
			ISolution{},
			value{src.value},
			steps{src.steps},
			feasibleMin{src.feasibleMin},
			feasibleMax{src.feasibleMax}
		{
			++copies;
		}

		TestSolution &operator=(const TestSolution &src)
		{
			value = src.value;
			steps = src.steps;
			feasibleMin = src.feasibleMin;
			feasibleMax = src.feasibleMax;
			return *this;
		}

		bool normalize() final { return false; }
		Fitness getFitness() final { return Fitness{value}; }
		bool isFeasible() final { return value >= feasibleMin && value <= feasibleMax; }
		void markDirty() final {}
		void load(const boost::property_tree::ptree &) final {}
		void save(boost::property_tree::ptree &) final {}
		void save(boost::property_tree::ptree &) const final {}

		int value; //the fitness
		int steps{0}; //for the walks to count the steps of this solution

		//the solution is feasible when its fitness is in this range, which is empty by default
		int feasibleMin{1};
		int feasibleMax{0};

		static inline std::atomic<int> copies{0}; //how many solutions were created as copies
	};

	//Records the events fired by the algorithms. The solution events are recorded with the fitness the solution has when they fire.
	class EventRecorder {

	  public:

		struct Record {
			int fitness;
			ISolution *solution;
		};

		EventRecorder()
		{
			_subscriber.Subscribe<Events::BestSolutionFound>([this](Events::BestSolutionFound *ev) { _add(_best, ev->solutionPtr); });
			_subscriber.Subscribe<Events::FeasibleSolutionFound>([this](Events::FeasibleSolutionFound *ev) { _add(_feasible, ev->solutionPtr); });
			_subscriber.Subscribe<RNA::Events::Tick>([this](RNA::Events::Tick *) { ++_ticks; });
		}

		auto best() const { return _copy(_best); }
		auto feasible() const { return _copy(_feasible); }
		int ticks() const noexcept { return _ticks; }

		//fitness of the solutions in the order of the events
		static std::vector<int> fitnesses(const std::vector<Record> &records)
		{
			std::vector<int> result;
			for (auto const &record : records)
				result.push_back(record.fitness);

			return result;
		}

	  private:

		void _add(std::vector<Record> &records, ISolution *solution)
		{
			std::lock_guard _{_mutex};
			records.push_back({solution->getFitness().value(), solution});
		}

		std::vector<Record> _copy(const std::vector<Record> &records) const
		{
			std::lock_guard _{_mutex};
			return records;
		}

		Ctoolhu::Event::FreeSubscriber _subscriber;
		mutable std::mutex _mutex; //the replicas fire the events from their own threads
		std::vector<Record> _best;
		std::vector<Record> _feasible;
		std::atomic<int> _ticks{0};
	};

	//RNA search walking by the function the test supplies.
	class TestRna final : public RNA::Searcher<TestSolution> {

	  public:

		using walk_t = std::function<Fitness::delta_t(TestSolution &)>;

		TestRna(const boost::property_tree::ptree &pt, walk_t walk)
		:
			RNA::Searcher<TestSolution>{pt},
			_walkFunction{std::move(walk)}
		{
		}

		const std::string &name() const final
		{
			static const std::string name{"Test RNA"};
			return name;
		}

	  private:

		Fitness::delta_t _walk(TestSolution &solution) const final { return _walkFunction(solution); }

		walk_t _walkFunction;
	};

	//Annealing walking by the function the test supplies.
	class TestAnnealing final : public Annealing::Searcher<TestSolution> {

	  public:

		using walk_t = std::function<Fitness::delta_t(TestSolution &, float temperature)>;

		TestAnnealing(const boost::property_tree::ptree &pt, walk_t walk)
		:
			Annealing::Searcher<TestSolution>{pt},
			_walkFunction{std::move(walk)}
		{
		}

		const std::string &name() const final
		{
			static const std::string name{"Test annealing"};
			return name;
		}

	  private:

		Fitness::delta_t _walk(TestSolution &solution, float temperature) const final { return _walkFunction(solution, temperature); }

		walk_t _walkFunction;
	};

} //ns Algorithm::Tests

#endif //file guard
