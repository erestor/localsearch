#ifndef _algorithm_replicas_included_
#define _algorithm_replicas_included_

#include <algorithm>
#include <thread>
#include <utility>

#ifdef __EMSCRIPTEN__
#include <ctoolhu/thread/async.hpp>
#include <ctoolhu/thread/future.hpp>
#else
#include <future>
#endif

//What the algorithms walking several replicas of the solution in parallel have in common.
namespace Algorithm::Replicas {

	constexpr auto const MaxConcurrency = 16u;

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

	//Returns how many replicas to walk for the configured concurrency, where 0 stands for all hardware threads.
	//A benchmark gets one, as the replicas make the result depend on the number of threads and their timing.
	inline unsigned int count(unsigned int concurrency, bool benchmark)
	{
		return benchmark ? 1u : std::min(MaxConcurrency, std::max(concurrency > 0 ? concurrency : std::thread::hardware_concurrency(), 1u));
	}

} //ns Algorithm::Replicas

#endif //file guard
