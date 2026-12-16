
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_HARNESS_COMMON_HPP_INCLUDED
#define CATCH_PARALLEL_HARNESS_COMMON_HPP_INCLUDED

#include <catch2/catch_config.hpp>
#include <catch2/catch_session.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_spec.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/interfaces/catch_interfaces_reporter_factory.hpp>
#include <catch2/internal/catch_enforce.hpp>
#include <catch2/internal/catch_istream.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_reporter_registry.hpp>
#include <catch2/internal/catch_sharding.hpp>
#include <catch2/internal/catch_test_case_registry_impl.hpp>
#include <catch2/reporters/catch_reporter_multi.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace ParallelHarness {

    inline Catch::IEventListenerPtr
    createHarnessReporter( std::string const& reporterName,
                           Catch::ReporterConfig&& config ) {
        auto reporter = Catch::getRegistryHub().getReporterRegistry().create(
            reporterName, CATCH_MOVE( config ) );
        CATCH_ENFORCE( reporter,
                       "No reporter registered with name: '" << reporterName
                                                             << '\'' );
        return reporter;
    }

    // Mirrors Session's prepareReporters so that the loopback run creates the
    // exact same reporter/listener stack as a serial run.
    inline Catch::IEventListenerPtr
    makeHarnessReporter( Catch::Config const& config ) {
        Catch::IConfig const* configPtr = &config;
        if ( Catch::getRegistryHub()
                 .getReporterRegistry()
                 .getListeners()
                 .empty() &&
             config.getProcessedReporterSpecs().size() == 1 ) {
            auto const& spec = config.getProcessedReporterSpecs()[0];
            return createHarnessReporter(
                spec.name,
                Catch::ReporterConfig( configPtr,
                                       Catch::makeStream( spec.outputFilename ),
                                       spec.colourMode,
                                       spec.verbosity,
                                       spec.customOptions ) );
        }

        auto multi =
            Catch::Detail::make_unique<Catch::MultiReporter>( configPtr );

        auto const& listeners =
            Catch::getRegistryHub().getReporterRegistry().getListeners();
        for ( auto const& listener : listeners ) {
            multi->addListener( listener->create( configPtr ) );
        }

        for ( auto const& reporterSpec : config.getProcessedReporterSpecs() ) {
            multi->addReporter( createHarnessReporter(
                reporterSpec.name,
                Catch::ReporterConfig(
                    configPtr,
                    Catch::makeStream( reporterSpec.outputFilename ),
                    reporterSpec.colourMode,
                    reporterSpec.verbosity,
                    reporterSpec.customOptions ) ) );
        }

        return Catch::IEventListenerPtr( CATCH_MOVE( multi ) );
    }

    // Mirrors the list-building body of Session's TestGroup so that the
    // loopback run uses the same order, filtering, deduplication and shard as
    // the serial runner.
    inline void
    buildHarnessTestList( Catch::Config const& config,
                          std::vector<Catch::TestCaseHandle const*>& tests,
                          Catch::TestSpec::Matches& matches ) {
        auto const& allTestCases = Catch::getAllTestCasesSorted( config );
        auto const& testSpec = config.testSpec();
        tests.reserve( allTestCases.size() );
        if ( !testSpec.hasFilters() ) {
            for ( auto const& test : allTestCases ) {
                if ( !test.getTestCaseInfo().isHidden() ) {
                    tests.push_back( &test );
                }
            }
        } else {
            matches = testSpec.matchesByFilter( allTestCases, config );
            for ( auto const& match : matches ) {
                tests.insert(
                    tests.end(), match.tests.begin(), match.tests.end() );
            }
            std::sort( tests.begin(), tests.end() );
            tests.erase( std::unique( tests.begin(), tests.end() ),
                         tests.end() );
        }

        tests = Catch::createShard(
            CATCH_MOVE( tests ), config.shardCount(), config.shardIndex() );
    }

    // Mirrors the exit-code computation at the end of Session::runInternal.
    inline int harnessExitCode( Catch::Totals const& totals,
                                bool hadUnmatched,
                                Catch::Config const& config ) {
        if ( hadUnmatched && config.warnAboutUnmatchedTestSpecs() ) {
            return Catch::UnmatchedTestSpecExitCode;
        }

        if ( totals.testCases.total() == 0 &&
             !config.zeroTestsCountAsSuccess() ) {
            return Catch::NoTestsRunExitCode;
        }

        if ( totals.testCases.total() > 0 &&
             totals.testCases.total() == totals.testCases.skipped &&
             !config.zeroTestsCountAsSuccess() ) {
            return Catch::AllTestsSkippedExitCode;
        }

        if ( totals.assertions.failed ) { return Catch::TestFailureExitCode; }
        return 0;
    }

} // namespace ParallelHarness

#endif // CATCH_PARALLEL_HARNESS_COMMON_HPP_INCLUDED
