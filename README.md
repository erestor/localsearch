localsearch
===========
A header-only C++ framework for implementing local search algorithms for optimization problems.
You supply the solution and the steps of your problem, the framework supplies the search.

What does it give you?
----------------------
- Algorithm base with starting, stopping, pausing, timing and nesting
- Tabu search template
- RNA (random non-ascendent) search template, optionally walking several replicas in parallel
- Simulated annealing template, optionally annealing several replicas in parallel
- Chained search running other algorithms in cycles
- Factory creating algorithms by name from a configuration tree
- Thread-safe store of the current, best and feasible solutions
- Events telling the application what the algorithms are doing

Requirements
------------
- C++23 (it is developed with MSVC and also built with Emscripten)
- [Boost](https://www.boost.org) property_tree for the configuration
- [ctoolhu](https://github.com/erestor/ctoolhu) for events, random numbers, singletons, timers and thread helpers

There is nothing to build. Add the repository folder to the include path and include what you need,
e.g. `#include <localsearch/algorithm/tabu_search.hpp>`.

Building the tests
------------------
The tests use [GoogleTest](https://github.com/google/googletest) and are in `test/`.

1. Check out ctoolhu next to this repository and put Boost in `../boost/boost_1_87_0`.
2. Open `Localsearch.slnx` in Visual Studio. The `Localsearch.Test` project compiles as C++23.
3. vcpkg (manifest mode, `vcpkg.json`) installs GoogleTest.
4. Build and run `Localsearch.Test`.

Concepts
--------
- **Solution** is your class holding one state of the problem. The algorithms need it to be copyable and to provide
  `getFitness()` and `isFeasible()`. `Algorithm::ISolution` is the interface the events and the store refer to.
- **Fitness** (`Algorithm::Fitness`) is a non-negative number, lower is better and zero is a perfect solution,
  at which every algorithm stops. `Fitness::delta_t` is the signed change of fitness made by a step.
- **Algorithm** derives from `Algorithm::AlgorithmBase<Solution>` and implements `_run`, which returns true if it improved
  the solution. It is started with `start(solution)` and controlled with `stopAsync()`, `pauseAsync()` and `resumeAsync()`.
- **Configuration** of an algorithm is a `boost::property_tree::ptree` given to its constructor. Two settings are common
  to all algorithms:

| Key | Default | Meaning |
|---|---|---|
| `keepFeasible` | false | once the solution is feasible, the algorithm must not make it infeasible |
| `benchmark` | false | the run must be reproducible, so the algorithms use a single thread whatever `concurrency` says |

Algorithms
----------
Each template leaves the problem-specific part to private virtual functions that you override in a derived class.

### Tabu search
`Algorithm::TabuSearch::Searcher<Solution, Step>` in `algorithm/tabu_search.hpp`. `Step` derives from
`Algorithm::IStep<Solution>`. In every step the searcher asks for the best steps available, executes one of them
and makes it tabu for a random number of following steps. A tabu step can still be taken if it improves
the best solution found (aspiration). The search ends after `maxSteps` steps without improvement.

| Override | Purpose |
|---|---|
| `_getBestSteps(Solution &)` | return the equally good best steps from the current solution, using `isTabu` and `isAspiration` to filter them |
| `_chooseStep(steps)` | choose one of them, a random one by default |
| `_init(Solution &)` | prepare for the search, return false if it cannot run |

| Key | Default | Meaning |
|---|---|---|
| `maxSteps` | 500 | steps without improvement after which the search ends |
| `dynamicAdaptationThreshold` | 10 | steps before dynamic adaptation kicks in, passed on in the `StepExecuted` event |
| `tabuLower`, `tabuUpper` | 20, 30 | range from which the number of steps a step stays tabu is drawn |
| `tabuShortTerm` | 1 | number of the most recent steps that are always tabu |

### RNA search
`Algorithm::RNA::Searcher<Solution>` in `algorithm/rna_search.hpp`. A random walk that never worsens the fitness:
each step either improves it or leaves it as it was. The search ends after `maxSteps` steps without improvement.

Several replicas of the solution can be walked in parallel, each on its own thread and with its own random numbers.
They walk in rounds of `syncSteps`; after a round that improved the fitness the best replica replaces the others.
The walk starts with two replicas and adapts their number to what the last one adds to the gain of a round, up to
`concurrency`: early in a steep descent all replicas gain about the same and more of them are wasted, later
the improvements get rare and more replicas find them sooner.

| Override | Purpose |
|---|---|
| `_walk(Solution &)` | execute a random step that does not worsen the fitness and return its delta (zero or negative). It is called from several threads at once, each with its own solution |
| `_init(Solution &)` | prepare for the search, return false if it cannot run |

| Key | Default | Meaning |
|---|---|---|
| `maxSteps` | 1000 | steps without improvement after which the search ends |
| `concurrency` | 0 | maximal number of replicas, 0 = all hardware threads (at most 16), 1 = a single walk on the calling thread |
| `syncSteps` | 1000 | steps the replicas walk before they are compared |
| `growMargin` | 0.5 | the replicas double when the last one adds at least this part of a single replica's gain |
| `shrinkMargin` | 0.3 | the replicas halve when the last one of the first half would add less than this part |
| `tickFrequency` | 1000 | steps between `Tick` events; a single walk reports its improvements with the ticks |
| `minGain` | 0 | experimental: the search also ends when walking as long again would gain less than this part of the fitness, 0 = never |

### Simulated annealing
`Algorithm::Annealing::Searcher<Solution>` in `algorithm/annealing.hpp`. A random walk that keeps a worsening step
with probability exp(-delta / temperature). The temperature is in units of fitness and falls geometrically from
the start to the end temperature in `coolingSteps` steps, after which the algorithm ends.

- The start temperature of the first run can be estimated: a copy of the solution is shuffled by random steps and
  the mean worsening of the worsening ones gives the temperature as `sampleFactor * meanWorsening ^ sampleExponent`.
  The defaults were fitted on school timetables, check them for other problems.
- When the algorithm is started again (e.g. in the next cycle of a chained search), it can reheat to a lower
  temperature than in the first run.
- Several replicas of the solution can be annealed in parallel, each on its own thread and with its own random numbers.
  They are independent and share only the best solution found.
- With `acceptWorse` off the solution never ends worse than it started.
- The algorithm fires the `Tick` event of the RNA search.

| Override | Purpose |
|---|---|
| `_walk(Solution &, float temperature)` | execute a random step, keep it if it does not worsen the fitness or with the probability above if it does, undo it otherwise. Return the delta of the kept step, 0 if it was undone. It is called from several threads at once, each with its own solution |
| `_shuffle(Solution &)` | execute a random step and keep it whatever it does, used for sampling. By default it calls `_walk` with the highest temperature |
| `_init(Solution &)` | prepare for annealing, return false if it cannot run |

| Key | Default | Meaning |
|---|---|---|
| `startTemperature`, `endTemperature` | 60, 10 | temperatures of the first run |
| `coolingSteps` | 1000000 | steps it takes to cool from the start to the end temperature |
| `sampleStartTemperature` | true | estimate the start temperature of the first run instead of using `startTemperature` |
| `sampleSteps` | 4000 | random steps the estimate takes, the first half only shuffles the solution |
| `sampleFactor`, `sampleExponent` | 7.2, 0.52 | see above |
| `reheatTemperature` | 0 | start temperature of the second and later runs, 0 = the same as in the first run |
| `reheatEndTemperature`, `reheatSteps` | as in the first run | end temperature and cooling steps of the reheated runs |
| `acceptWorse` | true | when no solution better than the starting one was found, keep the annealed solution although it is worse. The best solution found is restored otherwise |
| `concurrency` | 0 | number of replicas, 0 = all hardware threads (at most 16), 1 = a single one on the calling thread |
| `tickFrequency` | 1000 | steps between `Tick` events |

### Chained search
`Algorithm::ChainedSearch::Searcher<Solution>` in `algorithm/chained_search.hpp`. It runs an optional initial algorithm
once and then the listed algorithms one after another in a loop, until `cycles` loops in a row bring no improvement.
The algorithms are created by the factory, so they must be registered. The common settings are passed on to them.

```json
{
	"name": "my_chain",
	"config": {
		"repeat": 1,
		"cycles": 4,
		"initial": { "name": "my_generation", "config": {} },
		"algorithms": [
			{ "name": "my_rna", "config": { "maxSteps": 5000 } },
			{ "name": "my_tabu", "config": { "maxSteps": 1500, "tabuLower": 30, "tabuUpper": 50 } },
			{ "name": "my_annealing", "config": { "coolingSteps": 2000000 } }
		]
	}
}
```

| Key | Default | Meaning |
|---|---|---|
| `repeat` | 1 | how many times the whole search is repeated from the starting solution if no perfect solution is found |
| `cycles` | 4 | loops without improvement after which the search ends, negative = never |
| `initial` | none | algorithm run once before the loop, e.g. one generating the first solution |
| `algorithms` | | the chain |

Factory
-------
`factory.hpp` creates algorithms by name. Register each concrete algorithm once, usually next to its implementation:

```cpp
#include <localsearch/algorithm/rna_search.hpp>
#include <localsearch/factory.hpp>

class MyRna final : public Algorithm::RNA::Searcher<MySolution> {

  public:

	using Algorithm::RNA::Searcher<MySolution>::Searcher;

	const std::string &name() const final
	{
		static std::string name{"My RNA"};
		return name;
	}

  private:

	Algorithm::Fitness::delta_t _walk(MySolution &solution) const final
	{
		return solution.executeRandomNonWorseningStep();
	}
};

const bool registered = Algorithm::SingleFactory<MySolution>::Instance().registerAlgorithm("my_rna",
	[](const boost::property_tree::ptree &pt) {
		return std::make_unique<MyRna>(pt);
	});
```

`Algorithm::create<MySolution>(definition, parent)` then creates an algorithm from a tree with the `name` and `config`
nodes shown above, and `algorithm->start(solution)` runs it.

Events
------
The algorithms report through the ctoolhu event system. Subscribe to what you need:

| Event | Fired |
|---|---|
| `Algorithm::Events::Started`, `Finished` | when an algorithm starts and ends |
| `Algorithm::Events::CurrentSolutionChanged` | when the solution the algorithm works on changed |
| `Algorithm::Events::BestSolutionFound` | when the solution is the best one so far |
| `Algorithm::Events::FeasibleSolutionFound` | when the solution is the best feasible one so far |
| `Algorithm::RNA::Events::Tick` | every `tickFrequency` steps of RNA search and annealing |
| `Algorithm::TabuSearch::Events::*` | before and after each tabu step, when several equally good steps were found, when a cycle was detected and when the search finished |

The solution events of the parallel algorithms refer to the solution the algorithm was started with and are never fired
from two threads at once. Annealing replicas fire them from their own threads, so the handlers must not assume the thread
that started the algorithm.

Store
-----
`Algorithm::Store<Solution>` in `store.hpp` keeps the current, best and feasible solutions for an application that
runs the search on a worker thread. Access it through `Algorithm::lockStore(store)`.

Threads and random numbers
--------------------------
- The random numbers come from the ctoolhu random engine, which is shared and locked. The replicas of RNA search
  and annealing install an engine of their own for their thread (`Ctoolhu::Random::ThreadEngine`), seeded from
  the shared one, so they do not wait for each other.
- Your steps are then executed on several threads at once, each on its own copy of the solution. Whatever they share
  outside the solution must be safe for that.
- With Emscripten the replicas run on the ctoolhu thread pool instead of `std::async`.

Who uses it?
------------
- <a href="https://skolaris.net">Skolaris: Online school timetable software</a>

Licence
-------
- MIT
