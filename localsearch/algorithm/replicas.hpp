#ifndef _algorithm_replicas_included_
#define _algorithm_replicas_included_

#include <ctoolhu/random/generator.hpp>
#include <algorithm>
#include <cstddef>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <ctoolhu/thread/async.hpp>
#include <ctoolhu/thread/future.hpp>
#else
#include <future>
#endif

//What the algorithms walking several replicas of the solution in parallel have in common.
namespace Algorithm::Replicas {

	//Runs a job of a replica on another thread, returns the future to wait for.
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

	//Runs the job of each replica, which is given the index of the replica, and waits for all of them.
	//The first replica runs on the calling thread, each of the others on its own.
	template <typename Job>
	void runAll(size_t count, const Job &job)
	{
		std::vector<decltype(runAsync(job, size_t{}))> tasks;
		for (size_t i = 1; i < count; ++i)
			tasks.push_back(runAsync(job, i));

		job(0);
		for (auto &task : tasks)
			task.get();
	}

	//Returns a seed for the random engine of a replica.
	//It comes from the engine of the calling thread, so that the walk of the replicas follows from its seed.
	inline unsigned int seed()
	{
		return static_cast<unsigned int>(Ctoolhu::Random::IntGenerator{0, std::numeric_limits<int>::max()}());
	}

	//Returns how many replicas to walk for the configured concurrency, where 0 stands for all hardware threads.
	//A benchmark gets one, as the replicas make the result depend on the number of threads and their timing.
	inline unsigned int count(unsigned int concurrency, bool benchmark)
	{
		return benchmark ? 1u : std::max(concurrency > 0 ? concurrency : std::thread::hardware_concurrency(), 1u);
	}

} //ns Algorithm::Replicas

#endif //file guard
