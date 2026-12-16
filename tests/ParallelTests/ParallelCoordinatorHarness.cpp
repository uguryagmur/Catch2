
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_config.hpp>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_spec.hpp>
#include <catch2/internal/catch_context.hpp>
#include <catch2/internal/catch_parallel_coordinator.hpp>
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_replay.hpp>
#include <catch2/internal/catch_parallel_worker.hpp>
#include <catch2/internal/catch_unique_ptr.hpp>

#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "ParallelHarnessCommon.hpp"

namespace {

    char const* const kHarnessWorkerModeEnv = "PARALLEL_HARNESS_WORKER_MODE";

    std::vector<char const*> stripCoordinatorArgument( int argc,
                                                       char* argv[] ) {
        std::vector<char const*> stripped;
        stripped.reserve( static_cast<std::size_t>( argc ) );
        stripped.push_back( argv[0] );
        int start = 1;
        if ( argc > 1 && std::string( argv[1] ) == "--coordinator" ) {
            start = 2;
        }
        for ( int i = start; i < argc; ++i ) {
            stripped.push_back( argv[i] );
        }
        return stripped;
    }

    int runWorkerHarness( int argc, char* argv[] ) {
        char const* const mode = std::getenv( kHarnessWorkerModeEnv );
        if ( mode != nullptr ) {
            std::string const modeString( mode );
            if ( modeString == "hang" ) {
                std::this_thread::sleep_for( std::chrono::seconds( 30 ) );
                return 0;
            }
            if ( modeString == "exit" ) { return 0; }
        }

        auto const args = stripCoordinatorArgument( argc, argv );
        Catch::Session session;
        int const applyResult = session.applyCommandLine(
            static_cast<int>( args.size() ), args.data() );
        if ( applyResult != 0 ) { return applyResult; }

        Catch::Detail::unique_ptr<Catch::Config> config;
        return Catch::Detail::Parallel::runWorker( session.configData(),
                                                   config );
    }

    int runCoordinatorHarness( int argc, char* argv[] ) {
        auto const args = stripCoordinatorArgument( argc, argv );
        Catch::Session session;
        int const applyResult = session.applyCommandLine(
            static_cast<int>( args.size() ), args.data() );
        if ( applyResult != 0 ) { return applyResult; }

        std::vector<char const*> originalArgv;
        originalArgv.reserve( static_cast<std::size_t>( argc ) );
        for ( int i = 0; i < argc; ++i ) {
            originalArgv.push_back( argv[i] );
        }
        Catch::Detail::Parallel::rememberCommandLine(
            static_cast<int>( originalArgv.size() ), originalArgv.data() );

        Catch::Config& config = session.config();
        Catch::getCurrentMutableContext().setConfig( &config );

        Catch::Detail::Parallel::ReplayEngine engine(
            ParallelHarness::makeHarnessReporter( config ), config );
        engine.runStarting();

        std::vector<Catch::TestCaseHandle const*> list;
        Catch::TestSpec::Matches matches;
        ParallelHarness::buildHarnessTestList( config, list, matches );
        engine.setRunList( list );

        auto const result = Catch::Detail::Parallel::runProcessCoordinator(
            engine, config, list );
        if ( result.fatalError ) { return 1; }

        bool hadUnmatched = false;
        for ( auto const& match : matches ) {
            if ( match.tests.empty() ) {
                hadUnmatched = true;
                engine.noMatchingTestCases( match.name );
            }
        }

        engine.runEnded();
        return ParallelHarness::harnessExitCode(
            engine.exitCodeTotals(), hadUnmatched, config );
    }

} // namespace

int main( int argc, char* argv[] ) {
    if ( Catch::Detail::Parallel::isWorkerProcess() ) {
        return runWorkerHarness( argc, argv );
    }

    if ( argc > 1 && std::string( argv[1] ) == "--coordinator" ) {
        return runCoordinatorHarness( argc, argv );
    }

    return Catch::Session().run( argc, argv );
}
