# Agent Instructions

## Project Overview

localsearch is a header-only C++ framework for local search algorithms. It is used by GAScheduler, the computation module
of Skolaris, which supplies the problem-specific parts (solutions, steps and concrete searchers).

- **Language**: C++, compiled by its consumers as C++23 (MSVC, `stdcpp23`)
- **Libraries**: Boost 1.87 (property_tree for configuration), ctoolhu (events, random selection, singletons, timers, strong ids)
- **Tests**: Google Test (vcpkg port `gtest`, declared in `vcpkg.json`) in `test/`, built by `Localsearch.Test.vcxproj`.
  They cover RNA search, annealing and the replicas; the rest is exercised by the GAScheduler tests and console runs

Layout of `localsearch`:

- `algorithm/` - algorithm templates: `AlgorithmBase` in `base.hpp` (start, stop, pause, timing, nesting), tabu search
  with its tabu list, RNA (random non-ascendent) search, simulated annealing, `replicas.hpp` with what the algorithms walking
  parallel replicas share, chained search, the null algorithm and `Config` with the settings shared by all algorithms
- `interface/` - abstract interfaces (`IAlgorithm`, `IAlgorithmExec`, `ISolution`, `IStep`, `IStore`)
- `events/` - event structs fired by the algorithms
- `factory.hpp` - registry creating algorithms by name from a property tree configuration
- `fitness.hpp` - the `Fitness` strong type
- `store.hpp` - thread-safe storage of the current, best and feasible solutions

## Consumers
- GAScheduler (`../gascheduler`) includes the headers as `<localsearch/...>`, derives concrete searchers from the templates,
  registers them with `SingleFactory`, reads their configuration from JSON and subscribes to the events.
- Everything in this repository is public API for GAScheduler. Removing or renaming a class, virtual hook, config key,
  event or event field breaks its build or silently changes its configuration. Make such changes together with the
  matching GAScheduler change and point them out, so that both repositories are merged in step.

## Build and verify
- Prerequisites: Visual Studio 2026 with the C++ workload, Boost 1.87 in `../boost/boost_1_87_0`,
  and the `ctoolhu` and `gascheduler` repositories checked out next to this one.
- `Algorithm.vcxproj` only lists the headers and compiles nothing, so building it does not check the code.
- Build and run the tests of this repository: `MSBuild.exe Localsearch.slnx /p:Configuration=Debug /p:Platform=Win32`,
  then `Debug\Localsearch.Test.exe`. The first build restores Google Test in vcpkg manifest mode with the vcpkg bundled
  in Visual Studio, into the ignored `vcpkg_installed` folder.
- Verify changes by building GAScheduler against this checkout:
  `MSBuild.exe ..\gascheduler\GAScheduler.slnx /p:Configuration=Debug /p:Platform=Win32`
  (MSBuild is in `C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin`),
  then run `..\gascheduler\Debug\Skolaris.Test.exe`.
- Templates are compiled only when instantiated, so code that GAScheduler does not use is not checked by its build.
- Builds use warning level 4. Do not introduce new warnings.
- Do not modify `ctoolhu` or `gascheduler` unless the task explicitly requires it.

## Change policy
- Keep changes as non-intrusive as possible. Change only what the task requires.
- Do not refactor, rename, reformat, or reorder unrelated code, and do not modify unrelated files.
- Follow the coding patterns already used in the surrounding file and neighbouring classes. Mirror their naming and structure
  instead of introducing new patterns.
- Do not add libraries or dependencies unless the task requires them.
- When adding or removing headers, update `Algorithm.vcxproj` and `Algorithm.vcxproj.filters`.
  When adding or removing test files, update `Localsearch.Test.vcxproj`.

## Tests
- Test files are `test/<subject>_tests.cpp`. Name tests `Method_Conditions_Result` in a suite named after the class
  (`TEST(RnaSearchTest, Start_WalkWorsens_Throws)`).
- `test/support.hpp` has the solution, the searchers taking the walk as a function and the event recorder the tests share.
  Keep the walks deterministic where the test does not need random numbers.
- When a test guards a fix, check that it fails with the fix temporarily reverted.
- Always add an empty line after a multi-line statement, such as a multi-line initialisation or a long chained call.
  Do not add the empty line when the next line is a closing brace.
- Performance matters: the search loops run a step at a time for long periods. Avoid allocations, copies and
  virtual calls per step beyond the existing hooks.

## Design
- Algorithms derive from `AlgorithmBase<Solution>` and implement the private virtual `_run`, which returns true if the
  solution was improved.
- The templates are customised through private virtual hooks (`_init`, `_getBestSteps`, `_chooseStep`, `_walk`).
  Give a hook a default implementation where a sensible one exists, and document what it must return.
- Each algorithm has a `Config` struct derived from `Algorithm::Config`, loaded in the constructor with
  `pt.get("key", default)`. Settings of `Algorithm::Config` are propagated to the algorithms of a chained search.
- An algorithm can be started more than once (e.g. in every cycle of a chained search). Keep run state in locals or reset it
  at the start of `_run`, never in the config.
- Loops must check `this->isStopRequested()` so that stopping and pausing work.
- Notify consumers with event structs from `events/`, fired with `Ctoolhu::Event::Fire(...)`. Events are plain data;
  document on the struct when it fires.
- Use `Fitness` and `Fitness::delta_t` for fitness values instead of raw ints.
- Use `assert` for preconditions and invariants. Throw `std::logic_error` when the solution behaves inconsistently at run time
  (e.g. unexpected fitness after a step) and `std::runtime_error` when an algorithm cannot be registered.

## Code style
- Adhere to existing code patterns.
- Avoid code repetition.
- Use tabs (width 4) and CRLF line endings.
- Never reformat existing code.
- Keep lines under 140 characters long in most cases, but allow slightly longer lines where a line break would hurt readability.
- Start comments with lowercase unless they comprise multiple sentences. Omit the space between `//` and the text.
- Close namespaces with `} //ns` followed by the namespace name.

### Naming
- Classes, structs and namespaces: PascalCase (`AlgorithmBase`, `Algorithm::TabuSearch`). Interfaces start with `I` (`ISolution`).
- Methods and functions: camelCase (`isStopRequested`).
- Private and protected members, including private methods: underscore prefix and camelCase (`_tabuList`, `_getNextStep`).
- Type aliases: snake_case, usually with a `_t` suffix (`algorithm_ptr_t`, `delta_t`).
- Files: snake_case (`tabu_search.hpp`).

### Files and headers
- Header guards use `#ifndef _algorithm_file_name_included_` / `#define _algorithm_file_name_included_` and end with
  `#endif //file guard`, not `#pragma once`.
- Templates and header-only classes use `.hpp`. Interfaces and event structs use `.h`.
- Include order: headers of this library (relative paths), third-party headers (`<ctoolhu/...>`, `<boost/...>`),
  then standard headers.

### Layout
- Opening braces of namespaces, classes and control statements go on the same line.
  Function and constructor bodies defined out of line, or spanning several lines, put the brace on the next line.
- Access specifiers are indented by two spaces and surrounded by blank lines, in the order public, protected, private.
- Place all private members at the bottom of a class.
- Always use braces around multi-line blocks, even if they contain only one statement. Omit braces for single-line blocks.

### Language
- Prefer `auto` in declarations and brace initialisation (`Type value{...}`).
- Use `const` whenever possible: for local variables, parameters and member functions.
- In parameter and member declarations attach `&` and `*` to the name (`const Solution &solution`).
- Mark functions that cannot throw `noexcept`.
- Prefer smart pointers and RAII. Raw pointers are used only as non-owning references.
