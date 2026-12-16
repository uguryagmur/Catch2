
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_user_config.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_replay.hpp>
#include <catch2/internal/catch_parallel_runner.hpp>
#include <catch2/internal/catch_parallel_scheduler.hpp>
#include <catch2/internal/catch_parallel_threads.hpp>
#include <catch2/internal/catch_stdstreams.hpp>

#include <ostream>
#include <string>
#include <vector>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
#if defined( CATCH_CONFIG_PARALLEL_THREADS ) && \
    defined( CATCH_CONFIG_THREAD_SAFE_ASSERTIONS )
                constexpr bool kThreadBackendAvailable = true;
#else
                constexpr bool kThreadBackendAvailable = false;
#endif

                char const* const kParallelAbortError =
                    "--abort/--abortx cannot be combined with --parallel "
                    "greater than 1";
                char const* const kParallelProcessesUnavailableError =
                    "Parallel test execution with worker processes is not "
                    "supported on this platform";
                char const* const kParallelThreadsUnavailableError =
                    "--parallel-mode threads requires Catch2 to be built with "
                    "CATCH_CONFIG_PARALLEL_THREADS and "
                    "CATCH_CONFIG_THREAD_SAFE_ASSERTIONS";
                char const* const kParallelThreadsTimeoutError =
                    "--parallel-timeout is not supported with "
                    "--parallel-mode threads";
                char const* const kParallelTimeoutRequiresProcessesError =
                    "--parallel-timeout requires worker processes, which are "
                    "not supported on this platform";
                char const* const kParallelThreadsCaptureError =
                    "--parallel-mode threads cannot be used with reporters or "
                    "listeners that capture stdout/stderr (for example XML, "
                    "JSON, JUnit, SonarQube, TeamCity); use --parallel-mode "
                    "processes";
                char const* const kParallelUnavailableError =
                    "Parallel test execution is not supported on this "
                    "platform";

                struct ParallelModeSelection {
                    bool useThreads = false;
                    std::string error;
                    // Reporter-dependent rejections are reported with a
                    // "Catch2 --parallel: " prefix, unlike the option
                    // rejections validated before starting a run.
                    bool prefixedError = false;
                };

                ParallelModeSelection
                selectParallelMode( Config const& config,
                                    bool reporterCapturesStdOut ) {
                    ParallelModeSelection selection;
                    if ( config.parallelWorkers() <= 1 ) { return selection; }

                    if ( config.abortAfter() != -1 ) {
                        selection.error = kParallelAbortError;
                        return selection;
                    }

                    bool const processesAvailable = processBackendAvailable();
                    switch ( config.parallelMode() ) {
                    case ParallelMode::Processes:
                        if ( !processesAvailable ) {
                            selection.error =
                                kParallelProcessesUnavailableError;
                        }
                        break;
                    case ParallelMode::Threads:
                        if ( !kThreadBackendAvailable ) {
                            selection.error = kParallelThreadsUnavailableError;
                        } else if ( config.parallelTimeoutSeconds() > 0 ) {
                            selection.error = kParallelThreadsTimeoutError;
                        } else if ( reporterCapturesStdOut ) {
                            selection.error = kParallelThreadsCaptureError;
                            selection.prefixedError = true;
                        } else {
                            selection.useThreads = true;
                        }
                        break;
                    case ParallelMode::Auto:
                        if ( kThreadBackendAvailable &&
                             !reporterCapturesStdOut &&
                             config.parallelTimeoutSeconds() == 0 ) {
                            selection.useThreads = true;
                        } else if ( processesAvailable ) {
                            selection.useThreads = false;
                        } else if ( !kThreadBackendAvailable ) {
                            selection.error = kParallelUnavailableError;
                        } else if ( reporterCapturesStdOut ) {
                            selection.error = kParallelThreadsCaptureError;
                            selection.prefixedError = true;
                        } else {
                            selection.error =
                                kParallelTimeoutRequiresProcessesError;
                        }
                        break;
                    }
                    return selection;
                }
            } // namespace

            std::string validateParallelOptions( Config const& config,
                                                 bool reporterCapturesStdOut ) {
                ParallelModeSelection const mode =
                    selectParallelMode( config, reporterCapturesStdOut );
                if ( mode.error.empty() ) { return {}; }
                if ( mode.prefixedError ) {
                    return "Catch2 --parallel: " + mode.error;
                }
                return mode.error;
            }

            ParallelRunResult runParallelTests( IEventListenerPtr&& reporter,
                                                Config const& config,
                                                TestListBuilder buildList ) {
                ReplayEngine engine( CATCH_MOVE( reporter ), config );
                bool const redirectsStdOut =
                    engine.reporterPreferences().shouldRedirectStdOut;
                ParallelModeSelection const mode =
                    selectParallelMode( config, redirectsStdOut );
                if ( !mode.error.empty() ) {
                    Catch::cerr() << "Catch2 --parallel: " << mode.error << '\n'
                                  << std::flush;
                    ParallelRunResult result;
                    result.totals = engine.exitCodeTotals();
                    result.fatalError = true;
                    return result;
                }

                engine.runStarting();

                std::vector<TestCaseHandle const*> runList;
                TestSpec::Matches matches;
                buildList( config, runList, matches );
                engine.setRunList( runList );

                bool const useThreads = mode.useThreads;
                if ( config.verbosity() >= Verbosity::High && useThreads ) {
                    std::size_t const workerCount =
                        Scheduler::effectiveWorkerCount(
                            static_cast<std::size_t>(
                                config.parallelWorkers() ),
                            runList.size(),
                            0 );
                    Catch::cerr()
                        << "Running " << runList.size() << " test cases on "
                        << workerCount << " worker threads\n"
                        << std::flush;
                }

                ParallelRunResult result =
                    useThreads
                        ? runThreadCoordinator( engine, config, runList )
                        : runProcessCoordinator( engine, config, runList );
                if ( result.fatalError ) { return result; }

                bool hadUnmatchedTestSpecs = false;
                for ( auto const& match : matches ) {
                    if ( match.tests.empty() ) {
                        hadUnmatchedTestSpecs = true;
                        engine.noMatchingTestCases( match.name );
                    }
                }
                engine.runEnded();
                result.totals = engine.exitCodeTotals();
                result.hadUnmatchedTestSpecs = hadUnmatchedTestSpecs;
                return result;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
