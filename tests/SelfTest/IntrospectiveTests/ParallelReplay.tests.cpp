
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/benchmark/detail/catch_benchmark_stats.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_assertion_result.hpp>
#include <catch2/catch_config.hpp>
#include <catch2/catch_section_info.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/internal/catch_enforce.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_replay.hpp>
#include <catch2/internal/catch_stdstreams.hpp>
#include <catch2/internal/catch_test_registry.hpp>
#include <catch2/internal/catch_unique_ptr.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
    using namespace Catch;
    using namespace Catch::Detail::Parallel;

    void prCheckCounts( Counts const& actual, Counts const& expected ) {
        REQUIRE( actual.passed == expected.passed );
        REQUIRE( actual.failed == expected.failed );
        REQUIRE( actual.failedButOk == expected.failedButOk );
        REQUIRE( actual.skipped == expected.skipped );
    }

    void prCheckTotals( Totals const& actual, Totals const& expected ) {
        prCheckCounts( actual.assertions, expected.assertions );
        prCheckCounts( actual.testCases, expected.testCases );
    }

    Counts prCounts( std::uint64_t passed,
                     std::uint64_t failed,
                     std::uint64_t failedButOk,
                     std::uint64_t skipped ) {
        Counts counts;
        counts.passed = passed;
        counts.failed = failed;
        counts.failedButOk = failedButOk;
        counts.skipped = skipped;
        return counts;
    }

    Totals prTotals( Counts assertions, Counts testCases ) {
        Totals totals;
        totals.assertions = assertions;
        totals.testCases = testCases;
        return totals;
    }

    std::string prStr( StringRef value ) {
        return std::string( value.data(), value.size() );
    }

    Message prMsg( MessageType type, std::string payload ) {
        return Message{ type, CATCH_MOVE( payload ) };
    }

    std::string prEncodeSectionStarting( std::string const& name,
                                         char const* file,
                                         std::uint64_t line ) {
        SectionInfo info(
            SourceLineInfo( file, static_cast<std::size_t>( line ) ), name );
        return encodeSectionStarting( info );
    }

    std::string prEncodeSectionEnded( std::string const& name,
                                      char const* file,
                                      std::uint64_t line,
                                      Counts counts,
                                      double duration,
                                      bool missingAssertions ) {
        SectionStats stats(
            SectionInfo(
                SourceLineInfo( file, static_cast<std::size_t>( line ) ),
                name ),
            counts,
            duration,
            missingAssertions );
        return encodeSectionEnded( stats );
    }

    std::string prEncodeAssertionEnded( AssertionInfo const& info,
                                        ResultWas::OfType resultType,
                                        std::string message,
                                        std::string expanded,
                                        std::vector<MessageInfo> messages,
                                        Totals withinTotals ) {
        AssertionResultData data( resultType, LazyExpression( false ) );
        data.message = CATCH_MOVE( message );
        if ( !expanded.empty() ) {
            data.reconstructedExpression = CATCH_MOVE( expanded );
        }
        AssertionResult result( info, CATCH_MOVE( data ) );
        AssertionStats stats( result, {}, withinTotals );
        stats.infoMessages = CATCH_MOVE( messages );
        return encodeAssertionEnded( stats );
    }

    std::string prEncodePartialEnded( TestCaseInfo const& info,
                                      Totals totals,
                                      std::string const& stdOut,
                                      std::string const& stdErr,
                                      bool aborting,
                                      std::uint64_t part ) {
        TestCaseStats stats( info,
                             totals,
                             std::string( stdOut ),
                             std::string( stdErr ),
                             aborting );
        return encodeTestCasePartialEnded( stats, part );
    }

    std::string prEncodeTestCaseEnded( TestCaseInfo const& info,
                                       Totals totals,
                                       std::string const& stdOut,
                                       std::string const& stdErr,
                                       bool aborting ) {
        TestCaseStats stats( info,
                             totals,
                             std::string( stdOut ),
                             std::string( stdErr ),
                             aborting );
        return encodeTestCaseEnded( stats );
    }

    struct PrCaseFixture {
        std::vector<Catch::Detail::unique_ptr<TestCaseInfo>> infos;
        std::vector<TestCaseHandle> handles;

        TestCaseInfo& add( char const* name,
                           char const* tags,
                           char const* file,
                           std::size_t line ) {
            auto info = Catch::Detail::make_unique<TestCaseInfo>(
                StringRef(),
                NameAndTags{ StringRef( name ), StringRef( tags ) },
                SourceLineInfo( file, line ) );
            TestCaseInfo* ptr = info.get();
            infos.push_back( CATCH_MOVE( info ) );
            handles.emplace_back( ptr, nullptr );
            return *ptr;
        }

        std::vector<TestCaseHandle const*> runList() const {
            std::vector<TestCaseHandle const*> list;
            list.reserve( handles.size() );
            for ( TestCaseHandle const& handle : handles ) {
                list.push_back( &handle );
            }
            return list;
        }
    };

    struct PrMessageInfoCapture {
        std::string macroName;
        std::string message;
        std::string file;
        std::size_t line = 0;
        int type = 0;
        unsigned sequence = 0;
    };

    struct PrAssertionCapture {
        std::string macroName;
        std::string file;
        std::size_t line = 0;
        std::string capturedExpression;
        unsigned disposition = 0;
        ResultWas::OfType resultType = ResultWas::Unknown;
        std::string message;
        bool hasExpression = false;
        std::string expanded;
        std::vector<PrMessageInfoCapture> infoMessages;
        Totals totals;
    };

    struct PrSectionCapture {
        std::string name;
        std::string file;
        std::size_t line = 0;
    };

    struct PrSectionEndedCapture {
        std::string name;
        std::string file;
        std::size_t line = 0;
        Counts assertions;
        double durationInSeconds = 0;
        bool missingAssertions = false;
    };

    struct PrTestCaseCapture {
        TestCaseInfo const* testInfo = nullptr;
        std::string name;
        Totals totals;
        std::string stdOut;
        std::string stdErr;
        bool aborting = false;
    };

    struct PrPartialStartingCapture {
        TestCaseInfo const* testInfo = nullptr;
        std::string name;
        std::uint64_t partNumber = 0;
    };

    struct PrPartialEndedCapture {
        std::uint64_t partNumber = 0;
        PrTestCaseCapture stats;
    };

    struct PrBenchmarkInfoCapture {
        std::string name;
        double estimatedDuration = 0;
        int iterations = 0;
        unsigned int samples = 0;
        unsigned int resamples = 0;
        double clockResolution = 0;
        double clockCost = 0;
    };

    struct PrBenchmarkEndedCapture {
        PrBenchmarkInfoCapture info;
        std::vector<double> samplesNs;
        double meanPoint = 0;
        double meanLower = 0;
        double meanUpper = 0;
        double meanCI = 0;
        double stdPoint = 0;
        double stdLower = 0;
        double stdUpper = 0;
        double stdCI = 0;
        int outliers[5] = {};
        double outlierVariance = 0;
    };

    struct PrRunEndedCapture {
        std::string name;
        Totals totals;
        bool aborting = false;
    };

    struct PrCaptureLog {
        std::vector<std::string> sequence;
        std::vector<std::string> runStartNames;
        std::vector<TestCaseInfo const*> testCaseStarts;
        std::vector<std::string> testCaseStartNames;
        std::vector<PrPartialStartingCapture> partialStarts;
        std::vector<PrSectionCapture> sectionStarts;
        std::vector<PrAssertionCapture> assertionStarts;
        std::vector<PrAssertionCapture> assertionEnds;
        std::vector<PrSectionEndedCapture> sectionEnds;
        std::vector<PrPartialEndedCapture> partialEnds;
        std::vector<PrTestCaseCapture> testCaseEnds;
        std::vector<std::string> benchmarkPreparings;
        std::vector<PrBenchmarkInfoCapture> benchmarkStarts;
        std::vector<PrBenchmarkEndedCapture> benchmarkEnds;
        std::vector<std::string> benchmarkFailures;
        std::vector<std::string> fatalErrors;
        std::vector<std::string> noMatching;
        std::vector<PrRunEndedCapture> runEnds;
        std::vector<std::string> skipped;
        std::vector<std::string> invalidSpecs;
    };

    PrAssertionCapture prCaptureAssertionInfo( AssertionInfo const& info ) {
        PrAssertionCapture capture;
        capture.macroName = prStr( info.macroName );
        capture.file = info.lineInfo.file ? std::string( info.lineInfo.file )
                                          : std::string();
        capture.line = info.lineInfo.line;
        capture.capturedExpression = prStr( info.capturedExpression );
        capture.disposition = static_cast<unsigned>( info.resultDisposition );
        return capture;
    }

    PrBenchmarkInfoCapture prCaptureBenchmarkInfo( BenchmarkInfo const& info ) {
        PrBenchmarkInfoCapture capture;
        capture.name = info.name;
        capture.estimatedDuration = info.estimatedDuration;
        capture.iterations = info.iterations;
        capture.samples = info.samples;
        capture.resamples = info.resamples;
        capture.clockResolution = info.clockResolution;
        capture.clockCost = info.clockCost;
        return capture;
    }

    PrTestCaseCapture prCaptureTestCaseStats( TestCaseStats const& stats ) {
        PrTestCaseCapture capture;
        capture.testInfo = stats.testInfo;
        capture.name = stats.testInfo ? stats.testInfo->name : std::string();
        capture.totals = stats.totals;
        capture.stdOut = stats.stdOut;
        capture.stdErr = stats.stdErr;
        capture.aborting = stats.aborting;
        return capture;
    }

    struct PrMockReporter final : IEventListener {
        PrCaptureLog& log;
        std::ostream* mirror = nullptr;
        bool throwOnTestRunEnded = false;

        PrMockReporter( IConfig const* config,
                        PrCaptureLog& log_,
                        ReporterPreferences const& prefs ):
            IEventListener( config ), log( log_ ) {
            m_preferences = prefs;
        }

        void note( char const* name ) {
            log.sequence.emplace_back( name );
            if ( mirror ) { ( *mirror ) << name << ';' << std::flush; }
        }

        void noMatchingTestCases( StringRef spec ) override {
            note( "noMatchingTestCases" );
            log.noMatching.push_back( prStr( spec ) );
        }
        void reportInvalidTestSpec( StringRef spec ) override {
            note( "reportInvalidTestSpec" );
            log.invalidSpecs.push_back( prStr( spec ) );
        }
        void testRunStarting( TestRunInfo const& info ) override {
            note( "testRunStarting" );
            log.runStartNames.push_back( prStr( info.name ) );
        }
        void testCaseStarting( TestCaseInfo const& info ) override {
            note( "testCaseStarting" );
            log.testCaseStarts.push_back( &info );
            log.testCaseStartNames.push_back( info.name );
        }
        void testCasePartialStarting( TestCaseInfo const& info,
                                      std::uint64_t partNumber ) override {
            note( "testCasePartialStarting" );
            PrPartialStartingCapture capture;
            capture.testInfo = &info;
            capture.name = info.name;
            capture.partNumber = partNumber;
            log.partialStarts.push_back( CATCH_MOVE( capture ) );
        }
        void sectionStarting( SectionInfo const& info ) override {
            note( "sectionStarting" );
            PrSectionCapture capture;
            capture.name = info.name;
            capture.file = info.lineInfo.file
                               ? std::string( info.lineInfo.file )
                               : std::string();
            capture.line = info.lineInfo.line;
            log.sectionStarts.push_back( CATCH_MOVE( capture ) );
        }
        void benchmarkPreparing( StringRef name ) override {
            note( "benchmarkPreparing" );
            log.benchmarkPreparings.push_back( prStr( name ) );
        }
        void benchmarkStarting( BenchmarkInfo const& info ) override {
            note( "benchmarkStarting" );
            log.benchmarkStarts.push_back( prCaptureBenchmarkInfo( info ) );
        }
        void benchmarkEnded( BenchmarkStats<> const& stats ) override {
            note( "benchmarkEnded" );
            PrBenchmarkEndedCapture capture;
            capture.info = prCaptureBenchmarkInfo( stats.info );
            for ( Benchmark::FDuration const& sample : stats.samples ) {
                capture.samplesNs.push_back( sample.count() );
            }
            capture.meanPoint = stats.mean.point.count();
            capture.meanLower = stats.mean.lower_bound.count();
            capture.meanUpper = stats.mean.upper_bound.count();
            capture.meanCI = stats.mean.confidence_interval;
            capture.stdPoint = stats.standardDeviation.point.count();
            capture.stdLower = stats.standardDeviation.lower_bound.count();
            capture.stdUpper = stats.standardDeviation.upper_bound.count();
            capture.stdCI = stats.standardDeviation.confidence_interval;
            capture.outliers[0] = stats.outliers.samples_seen;
            capture.outliers[1] = stats.outliers.low_severe;
            capture.outliers[2] = stats.outliers.low_mild;
            capture.outliers[3] = stats.outliers.high_mild;
            capture.outliers[4] = stats.outliers.high_severe;
            capture.outlierVariance = stats.outlierVariance;
            log.benchmarkEnds.push_back( CATCH_MOVE( capture ) );
        }
        void benchmarkFailed( StringRef error ) override {
            note( "benchmarkFailed" );
            log.benchmarkFailures.push_back( prStr( error ) );
        }
        void assertionStarting( AssertionInfo const& info ) override {
            note( "assertionStarting" );
            log.assertionStarts.push_back( prCaptureAssertionInfo( info ) );
        }
        void assertionEnded( AssertionStats const& stats ) override {
            note( "assertionEnded" );
            PrAssertionCapture capture =
                prCaptureAssertionInfo( stats.assertionResult.m_info );
            capture.resultType = stats.assertionResult.getResultType();
            capture.message = prStr( stats.assertionResult.getMessage() );
            capture.hasExpression = stats.assertionResult.hasExpression();
            capture.expanded = stats.assertionResult.getExpandedExpression();
            for ( MessageInfo const& info : stats.infoMessages ) {
                PrMessageInfoCapture message;
                message.macroName = prStr( info.macroName );
                message.message = info.message;
                message.file = info.lineInfo.file
                                   ? std::string( info.lineInfo.file )
                                   : std::string();
                message.line = info.lineInfo.line;
                message.type = static_cast<int>( info.type );
                message.sequence = info.sequence;
                capture.infoMessages.push_back( CATCH_MOVE( message ) );
            }
            capture.totals = stats.totals;
            log.assertionEnds.push_back( CATCH_MOVE( capture ) );
        }
        void sectionEnded( SectionStats const& stats ) override {
            note( "sectionEnded" );
            PrSectionEndedCapture capture;
            capture.name = stats.sectionInfo.name;
            capture.file = stats.sectionInfo.lineInfo.file
                               ? std::string( stats.sectionInfo.lineInfo.file )
                               : std::string();
            capture.line = stats.sectionInfo.lineInfo.line;
            capture.assertions = stats.assertions;
            capture.durationInSeconds = stats.durationInSeconds;
            capture.missingAssertions = stats.missingAssertions;
            log.sectionEnds.push_back( CATCH_MOVE( capture ) );
        }
        void testCasePartialEnded( TestCaseStats const& stats,
                                   std::uint64_t partNumber ) override {
            note( "testCasePartialEnded" );
            PrPartialEndedCapture capture;
            capture.partNumber = partNumber;
            capture.stats = prCaptureTestCaseStats( stats );
            log.partialEnds.push_back( CATCH_MOVE( capture ) );
        }
        void testCaseEnded( TestCaseStats const& stats ) override {
            note( "testCaseEnded" );
            log.testCaseEnds.push_back( prCaptureTestCaseStats( stats ) );
        }
        void testRunEnded( TestRunStats const& stats ) override {
            if ( throwOnTestRunEnded ) { CATCH_ERROR( "reporter boom" ); }
            note( "testRunEnded" );
            PrRunEndedCapture capture;
            capture.name = prStr( stats.runInfo.name );
            capture.totals = stats.totals;
            capture.aborting = stats.aborting;
            log.runEnds.push_back( CATCH_MOVE( capture ) );
        }
        void skipTest( TestCaseInfo const& info ) override {
            note( "skipTest" );
            log.skipped.push_back( info.name );
        }
        void fatalErrorEncountered( StringRef error ) override {
            note( "fatalErrorEncountered" );
            log.fatalErrors.push_back( prStr( error ) );
        }
        void listReporters( std::vector<ReporterDescription> const& ) override {
            note( "listReporters" );
        }
        void listListeners( std::vector<ListenerDescription> const& ) override {
            note( "listListeners" );
        }
        void listTests( std::vector<TestCaseHandle> const& ) override {
            note( "listTests" );
        }
        void listTags( std::vector<TagInfo> const& ) override {
            note( "listTags" );
        }
    };

    TestCaseRecord prMakeMinimalRecord( TestCaseInfo const& info,
                                        std::uint64_t runIndex ) {
        Totals zero;
        TestCaseRecord record;
        record.runIndex = runIndex;
        record.runTotals = zero;
        record.byteSize = 1;
        record.events.push_back(
            prMsg( MessageType::TestCaseStarting, encodeTestCaseStarting() ) );
        record.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                        encodeTestCasePartialStarting( 0 ) ) );
        record.events.push_back(
            prMsg( MessageType::SectionStarting,
                   prEncodeSectionStarting(
                       info.name, info.lineInfo.file, info.lineInfo.line ) ) );
        record.events.push_back(
            prMsg( MessageType::SectionEnded,
                   prEncodeSectionEnded( info.name,
                                         info.lineInfo.file,
                                         info.lineInfo.line,
                                         Counts{},
                                         0.0,
                                         false ) ) );
        record.events.push_back(
            prMsg( MessageType::TestCasePartialEnded,
                   prEncodePartialEnded( info, zero, "", "", false, 0 ) ) );
        record.events.push_back(
            prMsg( MessageType::TestCaseEnded,
                   prEncodeTestCaseEnded( info, zero, "", "", false ) ) );
        return record;
    }

    struct PrStreamCapture {
        std::stringbuf buffer;
        std::streambuf* previousCout;
        std::streambuf* previousCerr;

        PrStreamCapture():
            previousCout( Catch::cout().rdbuf( &buffer ) ),
            previousCerr( Catch::cerr().rdbuf( &buffer ) ) {}

        ~PrStreamCapture() {
            Catch::cout().rdbuf( previousCout );
            Catch::cerr().rdbuf( previousCerr );
        }

        std::string str() const { return buffer.str(); }
    };
} // namespace

TEST_CASE( "ReplayEngine replays a hand-built record in event order",
           "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    TestCaseInfo& caseInfo =
        fixture.add( "alpha-case", "[tag]", "alpha_case.cpp", 11 );

    ConfigData data;
    data.name = "replay-run";
    Config config( data );

    ReporterPreferences prefs;
    prefs.shouldRedirectStdOut = true;
    prefs.shouldReportAllAssertions = true;
    prefs.shouldReportAllAssertionStarts = false;

    PrCaptureLog log;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    ReplayEngine engine( CATCH_MOVE( reporter ), config );

    REQUIRE( engine.reporterPreferences().shouldRedirectStdOut ==
             prefs.shouldRedirectStdOut );
    REQUIRE( engine.reporterPreferences().shouldReportAllAssertions ==
             prefs.shouldReportAllAssertions );
    REQUIRE( engine.reporterPreferences().shouldReportAllAssertionStarts ==
             prefs.shouldReportAllAssertionStarts );
    REQUIRE( &engine.reporter() == mock );

    engine.runStarting();
    engine.setRunList( fixture.runList() );

    AssertionInfo assertionInfo{ StringRef( "REQUIRE" ),
                                 SourceLineInfo( "assert.cpp", 77 ),
                                 StringRef( "lhs == rhs" ),
                                 ResultDisposition::Normal |
                                     ResultDisposition::ContinueOnFailure };

    MessageInfo firstMessage( StringRef( "CAPTURE" ),
                              SourceLineInfo( "msg.cpp", 3 ),
                              ResultWas::Info );
    firstMessage.message = "x = 1";
    firstMessage.sequence = 55;
    MessageInfo secondMessage( StringRef( "WARN" ),
                               SourceLineInfo( "msg.cpp", 4 ),
                               ResultWas::Warning );
    secondMessage.message = "warn message";
    secondMessage.sequence = 999;
    std::vector<MessageInfo> infoMessages;
    infoMessages.push_back( firstMessage );
    infoMessages.push_back( secondMessage );

    Totals const withinTotals =
        prTotals( prCounts( 2, 1, 0, 0 ), prCounts( 0, 0, 0, 0 ) );
    Totals const partTotals =
        prTotals( prCounts( 2, 1, 0, 0 ), prCounts( 1, 0, 0, 0 ) );
    Totals const endTotals =
        prTotals( prCounts( 2, 1, 0, 0 ), prCounts( 1, 0, 0, 0 ) );
    Totals const runTotals =
        prTotals( prCounts( 2, 1, 0, 0 ), prCounts( 1, 0, 0, 0 ) );

    BenchmarkInfo benchmarkInfo;
    benchmarkInfo.name = "bench-name";
    benchmarkInfo.estimatedDuration = 1.25;
    benchmarkInfo.iterations = 7;
    benchmarkInfo.samples = 3;
    benchmarkInfo.resamples = 4;
    benchmarkInfo.clockResolution = 0.5;
    benchmarkInfo.clockCost = 0.25;

    BenchmarkStats<> benchmarkStats;
    benchmarkStats.info = benchmarkInfo;
    benchmarkStats.samples.emplace_back( 1.0 );
    benchmarkStats.samples.emplace_back( 2.5 );
    benchmarkStats.samples.emplace_back( 3.75 );
    benchmarkStats.mean = { Benchmark::FDuration( 11.0 ),
                            Benchmark::FDuration( 10.0 ),
                            Benchmark::FDuration( 12.0 ),
                            0.9 };
    benchmarkStats.standardDeviation = { Benchmark::FDuration( 1.5 ),
                                         Benchmark::FDuration( 1.0 ),
                                         Benchmark::FDuration( 2.0 ),
                                         0.8 };
    benchmarkStats.outliers.samples_seen = 5;
    benchmarkStats.outliers.low_severe = 1;
    benchmarkStats.outliers.low_mild = 2;
    benchmarkStats.outliers.high_mild = 3;
    benchmarkStats.outliers.high_severe = 4;
    benchmarkStats.outlierVariance = 0.125;

    TestCaseRecord record;
    record.runIndex = 0;
    record.runTotals = runTotals;
    record.byteSize = 4096;
    record.events.push_back(
        prMsg( MessageType::TestCaseStarting, encodeTestCaseStarting() ) );
    record.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                    encodeTestCasePartialStarting( 0 ) ) );
    record.events.push_back(
        prMsg( MessageType::SectionStarting,
               prEncodeSectionStarting( "outer", "section.cpp", 5 ) ) );
    record.events.push_back(
        prMsg( MessageType::AssertionStarting,
               encodeAssertionStarting( assertionInfo ) ) );
    record.events.push_back(
        prMsg( MessageType::AssertionEnded,
               prEncodeAssertionEnded( assertionInfo,
                                       ResultWas::ExpressionFailed,
                                       "values differ",
                                       "lhs == 42",
                                       infoMessages,
                                       withinTotals ) ) );
    record.events.push_back(
        prMsg( MessageType::BenchmarkPreparing,
               encodeBenchmarkPreparing( StringRef( "bench-name" ) ) ) );
    record.events.push_back(
        prMsg( MessageType::BenchmarkStarting,
               encodeBenchmarkStarting( benchmarkInfo ) ) );
    record.events.push_back( prMsg( MessageType::BenchmarkEnded,
                                    encodeBenchmarkEnded( benchmarkStats ) ) );
    record.events.push_back(
        prMsg( MessageType::BenchmarkFailed,
               encodeBenchmarkFailed( StringRef( "bench failed text" ) ) ) );
    record.events.push_back(
        prMsg( MessageType::FatalErrorEncountered,
               encodeFatalErrorEncountered( StringRef( "fatal text" ) ) ) );
    record.events.push_back( prMsg(
        MessageType::SectionEnded,
        prEncodeSectionEnded(
            "outer", "section.cpp", 5, prCounts( 2, 1, 0, 0 ), 0.75, true ) ) );
    record.events.push_back(
        prMsg( MessageType::TestCasePartialEnded,
               prEncodePartialEnded(
                   caseInfo, partTotals, "part out", "part err", true, 0 ) ) );
    record.events.push_back(
        prMsg( MessageType::TestCaseEnded,
               prEncodeTestCaseEnded(
                   caseInfo, endTotals, "case out", "case err", false ) ) );

    engine.replay( CATCH_MOVE( record ) );
    engine.runEnded();

    std::vector<std::string> const expectedSequence = {
        "testRunStarting",
        "testCaseStarting",
        "testCasePartialStarting",
        "sectionStarting",
        "assertionStarting",
        "assertionEnded",
        "benchmarkPreparing",
        "benchmarkStarting",
        "benchmarkEnded",
        "benchmarkFailed",
        "fatalErrorEncountered",
        "sectionEnded",
        "testCasePartialEnded",
        "testCaseEnded",
        "testRunEnded" };
    REQUIRE( log.sequence == expectedSequence );

    REQUIRE( log.runStartNames.size() == 1 );
    REQUIRE( log.runStartNames[0] == "replay-run" );

    REQUIRE( log.testCaseStarts.size() == 1 );
    REQUIRE( log.testCaseStarts[0] == &caseInfo );
    REQUIRE( log.testCaseStartNames[0] == "alpha-case" );

    REQUIRE( log.partialStarts.size() == 1 );
    REQUIRE( log.partialStarts[0].testInfo == &caseInfo );
    REQUIRE( log.partialStarts[0].name == "alpha-case" );
    REQUIRE( log.partialStarts[0].partNumber == 0 );

    REQUIRE( log.sectionStarts.size() == 1 );
    REQUIRE( log.sectionStarts[0].name == "outer" );
    REQUIRE( log.sectionStarts[0].file == "section.cpp" );
    REQUIRE( log.sectionStarts[0].line == 5 );

    REQUIRE( log.assertionStarts.size() == 1 );
    REQUIRE( log.assertionStarts[0].macroName == "REQUIRE" );
    REQUIRE( log.assertionStarts[0].file == "assert.cpp" );
    REQUIRE( log.assertionStarts[0].line == 77 );
    REQUIRE( log.assertionStarts[0].capturedExpression == "lhs == rhs" );
    REQUIRE( log.assertionStarts[0].disposition ==
             static_cast<unsigned>( ResultDisposition::Normal |
                                    ResultDisposition::ContinueOnFailure ) );

    REQUIRE( log.assertionEnds.size() == 1 );
    PrAssertionCapture const& assertion = log.assertionEnds[0];
    REQUIRE( assertion.macroName == "REQUIRE" );
    REQUIRE( assertion.file == "assert.cpp" );
    REQUIRE( assertion.line == 77 );
    REQUIRE( assertion.capturedExpression == "lhs == rhs" );
    REQUIRE( assertion.resultType == ResultWas::ExpressionFailed );
    REQUIRE( assertion.message == "values differ" );
    REQUIRE( assertion.hasExpression );
    REQUIRE( assertion.expanded == "lhs == 42" );
    REQUIRE( assertion.infoMessages.size() == 2 );
    REQUIRE( assertion.infoMessages[0].macroName == "CAPTURE" );
    REQUIRE( assertion.infoMessages[0].message == "x = 1" );
    REQUIRE( assertion.infoMessages[0].file == "msg.cpp" );
    REQUIRE( assertion.infoMessages[0].line == 3 );
    REQUIRE( assertion.infoMessages[0].type ==
             static_cast<int>( ResultWas::Info ) );
    REQUIRE( assertion.infoMessages[0].sequence == 55 );
    REQUIRE( assertion.infoMessages[1].macroName == "WARN" );
    REQUIRE( assertion.infoMessages[1].message == "warn message" );
    REQUIRE( assertion.infoMessages[1].file == "msg.cpp" );
    REQUIRE( assertion.infoMessages[1].line == 4 );
    REQUIRE( assertion.infoMessages[1].type ==
             static_cast<int>( ResultWas::Warning ) );
    REQUIRE( assertion.infoMessages[1].sequence == 999 );
    prCheckTotals( assertion.totals, withinTotals );

    REQUIRE( log.benchmarkPreparings.size() == 1 );
    REQUIRE( log.benchmarkPreparings[0] == "bench-name" );
    REQUIRE( log.benchmarkStarts.size() == 1 );
    REQUIRE( log.benchmarkStarts[0].name == benchmarkInfo.name );
    REQUIRE( log.benchmarkStarts[0].estimatedDuration ==
             Catch::Approx( benchmarkInfo.estimatedDuration ) );
    REQUIRE( log.benchmarkStarts[0].iterations == benchmarkInfo.iterations );
    REQUIRE( log.benchmarkStarts[0].samples == benchmarkInfo.samples );
    REQUIRE( log.benchmarkStarts[0].resamples == benchmarkInfo.resamples );
    REQUIRE( log.benchmarkStarts[0].clockResolution ==
             Catch::Approx( benchmarkInfo.clockResolution ) );
    REQUIRE( log.benchmarkStarts[0].clockCost ==
             Catch::Approx( benchmarkInfo.clockCost ) );

    REQUIRE( log.benchmarkEnds.size() == 1 );
    PrBenchmarkEndedCapture const& ended = log.benchmarkEnds[0];
    REQUIRE( ended.info.name == "bench-name" );
    REQUIRE( ended.info.iterations == 7 );
    REQUIRE( ended.samplesNs.size() == 3 );
    REQUIRE( ended.samplesNs[0] == Catch::Approx( 1.0 ) );
    REQUIRE( ended.samplesNs[1] == Catch::Approx( 2.5 ) );
    REQUIRE( ended.samplesNs[2] == Catch::Approx( 3.75 ) );
    REQUIRE( ended.meanPoint == Catch::Approx( 11.0 ) );
    REQUIRE( ended.meanLower == Catch::Approx( 10.0 ) );
    REQUIRE( ended.meanUpper == Catch::Approx( 12.0 ) );
    REQUIRE( ended.meanCI == Catch::Approx( 0.9 ) );
    REQUIRE( ended.stdPoint == Catch::Approx( 1.5 ) );
    REQUIRE( ended.stdLower == Catch::Approx( 1.0 ) );
    REQUIRE( ended.stdUpper == Catch::Approx( 2.0 ) );
    REQUIRE( ended.stdCI == Catch::Approx( 0.8 ) );
    REQUIRE( ended.outliers[0] == 5 );
    REQUIRE( ended.outliers[1] == 1 );
    REQUIRE( ended.outliers[2] == 2 );
    REQUIRE( ended.outliers[3] == 3 );
    REQUIRE( ended.outliers[4] == 4 );
    REQUIRE( ended.outlierVariance == Catch::Approx( 0.125 ) );

    REQUIRE( log.benchmarkFailures.size() == 1 );
    REQUIRE( log.benchmarkFailures[0] == "bench failed text" );
    REQUIRE( log.fatalErrors.size() == 1 );
    REQUIRE( log.fatalErrors[0] == "fatal text" );

    REQUIRE( log.sectionEnds.size() == 1 );
    REQUIRE( log.sectionEnds[0].name == "outer" );
    REQUIRE( log.sectionEnds[0].file == "section.cpp" );
    REQUIRE( log.sectionEnds[0].line == 5 );
    prCheckCounts( log.sectionEnds[0].assertions, prCounts( 2, 1, 0, 0 ) );
    REQUIRE( log.sectionEnds[0].durationInSeconds == Catch::Approx( 0.75 ) );
    REQUIRE( log.sectionEnds[0].missingAssertions );

    REQUIRE( log.partialEnds.size() == 1 );
    REQUIRE( log.partialEnds[0].partNumber == 0 );
    REQUIRE( log.partialEnds[0].stats.testInfo == &caseInfo );
    REQUIRE( log.partialEnds[0].stats.name == "alpha-case" );
    prCheckTotals( log.partialEnds[0].stats.totals, partTotals );
    REQUIRE( log.partialEnds[0].stats.stdOut == "part out" );
    REQUIRE( log.partialEnds[0].stats.stdErr == "part err" );
    REQUIRE( log.partialEnds[0].stats.aborting );

    REQUIRE( log.testCaseEnds.size() == 1 );
    REQUIRE( log.testCaseEnds[0].testInfo == &caseInfo );
    REQUIRE( log.testCaseEnds[0].name == "alpha-case" );
    prCheckTotals( log.testCaseEnds[0].totals, endTotals );
    REQUIRE( log.testCaseEnds[0].stdOut == "case out" );
    REQUIRE( log.testCaseEnds[0].stdErr == "case err" );
    REQUIRE_FALSE( log.testCaseEnds[0].aborting );

    REQUIRE( log.runEnds.size() == 1 );
    REQUIRE( log.runEnds[0].name == "replay-run" );
    prCheckTotals( log.runEnds[0].totals,
                   prTotals( runTotals.assertions, endTotals.testCases ) );
    REQUIRE_FALSE( log.runEnds[0].aborting );
    prCheckTotals( engine.exitCodeTotals(), endTotals );
}

TEST_CASE(
    "ReplayEngine rebases assertion totals and separates run and exit totals",
    "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    TestCaseInfo& first = fixture.add( "first-case", "", "first.cpp", 10 );
    TestCaseInfo& second =
        fixture.add( "second-case", "[!shouldfail]", "second.cpp", 20 );
    TestCaseInfo& third = fixture.add( "third-case", "", "third.cpp", 30 );

    ConfigData data;
    data.name = "totals-run";
    Config config( data );

    PrCaptureLog log;
    ReporterPreferences prefs;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    ReplayEngine engine( CATCH_MOVE( reporter ), config );
    engine.runStarting();
    engine.setRunList( fixture.runList() );

    Totals const withinPassed =
        prTotals( prCounts( 1, 0, 0, 0 ), prCounts( 0, 0, 0, 0 ) );
    Totals const partialPassed =
        prTotals( prCounts( 1, 0, 0, 0 ), prCounts( 1, 0, 0, 0 ) );
    Totals const casePassed = partialPassed;
    Totals const caseShouldFail =
        prTotals( prCounts( 1, 1, 0, 0 ), prCounts( 0, 1, 0, 0 ) );
    Totals const runShouldFail =
        prTotals( prCounts( 1, 0, 0, 0 ), prCounts( 0, 1, 0, 0 ) );
    Totals const caseMissing =
        prTotals( prCounts( 0, 1, 0, 0 ), prCounts( 0, 1, 0, 0 ) );

    AssertionInfo checkInfo{ StringRef( "CHECK" ),
                             SourceLineInfo( "first.cpp", 11 ),
                             StringRef( "1 == 1" ),
                             ResultDisposition::Normal };

    TestCaseRecord record0;
    record0.runIndex = 0;
    record0.runTotals = casePassed;
    record0.events.push_back(
        prMsg( MessageType::TestCaseStarting, encodeTestCaseStarting() ) );
    record0.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                     encodeTestCasePartialStarting( 0 ) ) );
    record0.events.push_back(
        prMsg( MessageType::SectionStarting,
               prEncodeSectionStarting( "first-case", "first.cpp", 10 ) ) );
    record0.events.push_back( prMsg( MessageType::AssertionStarting,
                                     encodeAssertionStarting( checkInfo ) ) );
    record0.events.push_back(
        prMsg( MessageType::AssertionEnded,
               prEncodeAssertionEnded(
                   checkInfo, ResultWas::Ok, "", "", {}, withinPassed ) ) );
    record0.events.push_back(
        prMsg( MessageType::SectionEnded,
               prEncodeSectionEnded( "first-case",
                                     "first.cpp",
                                     10,
                                     prCounts( 1, 0, 0, 0 ),
                                     0.1,
                                     false ) ) );
    record0.events.push_back( prMsg(
        MessageType::TestCasePartialEnded,
        prEncodePartialEnded( first, partialPassed, "", "", false, 0 ) ) );
    record0.events.push_back(
        prMsg( MessageType::TestCaseEnded,
               prEncodeTestCaseEnded( first, casePassed, "", "", false ) ) );

    engine.replay( CATCH_MOVE( record0 ) );

    TestCaseRecord record1;
    record1.runIndex = 1;
    record1.runTotals = runShouldFail;
    record1.events.push_back(
        prMsg( MessageType::TestCaseStarting, encodeTestCaseStarting() ) );
    record1.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                     encodeTestCasePartialStarting( 0 ) ) );
    record1.events.push_back(
        prMsg( MessageType::SectionStarting,
               prEncodeSectionStarting( "second-case", "second.cpp", 20 ) ) );
    record1.events.push_back( prMsg( MessageType::AssertionStarting,
                                     encodeAssertionStarting( checkInfo ) ) );
    record1.events.push_back(
        prMsg( MessageType::AssertionEnded,
               prEncodeAssertionEnded(
                   checkInfo, ResultWas::Ok, "", "", {}, withinPassed ) ) );
    record1.events.push_back(
        prMsg( MessageType::SectionEnded,
               prEncodeSectionEnded( "second-case",
                                     "second.cpp",
                                     20,
                                     prCounts( 1, 0, 0, 0 ),
                                     0.2,
                                     false ) ) );
    record1.events.push_back( prMsg(
        MessageType::TestCasePartialEnded,
        prEncodePartialEnded( second, partialPassed, "", "", false, 0 ) ) );
    record1.events.push_back( prMsg(
        MessageType::TestCaseEnded,
        prEncodeTestCaseEnded( second, caseShouldFail, "", "", false ) ) );

    engine.replay( CATCH_MOVE( record1 ) );

    TestCaseRecord record2;
    record2.runIndex = 2;
    record2.runTotals = caseMissing;
    record2.events.push_back(
        prMsg( MessageType::TestCaseStarting, encodeTestCaseStarting() ) );
    record2.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                     encodeTestCasePartialStarting( 0 ) ) );
    record2.events.push_back(
        prMsg( MessageType::SectionStarting,
               prEncodeSectionStarting( "third-case", "third.cpp", 30 ) ) );
    record2.events.push_back(
        prMsg( MessageType::SectionEnded,
               prEncodeSectionEnded( "third-case",
                                     "third.cpp",
                                     30,
                                     prCounts( 0, 1, 0, 0 ),
                                     0.3,
                                     true ) ) );
    record2.events.push_back(
        prMsg( MessageType::TestCasePartialEnded,
               prEncodePartialEnded( third, caseMissing, "", "", false, 0 ) ) );
    record2.events.push_back(
        prMsg( MessageType::TestCaseEnded,
               prEncodeTestCaseEnded( third, caseMissing, "", "", false ) ) );

    engine.replay( CATCH_MOVE( record2 ) );
    engine.runEnded();

    REQUIRE( log.assertionEnds.size() == 2 );
    prCheckTotals( log.assertionEnds[0].totals,
                   prTotals( prCounts( 1, 0, 0, 0 ), prCounts( 0, 0, 0, 0 ) ) );
    prCheckTotals( log.assertionEnds[1].totals,
                   prTotals( prCounts( 2, 0, 0, 0 ), prCounts( 1, 0, 0, 0 ) ) );

    REQUIRE( log.partialEnds.size() == 3 );
    prCheckTotals( log.partialEnds[0].stats.totals, partialPassed );
    prCheckTotals( log.partialEnds[1].stats.totals, partialPassed );
    prCheckTotals( log.partialEnds[2].stats.totals, caseMissing );

    REQUIRE( log.sectionEnds.size() == 3 );
    REQUIRE_FALSE( log.sectionEnds[0].missingAssertions );
    prCheckCounts( log.sectionEnds[0].assertions, prCounts( 1, 0, 0, 0 ) );
    REQUIRE_FALSE( log.sectionEnds[1].missingAssertions );
    prCheckCounts( log.sectionEnds[1].assertions, prCounts( 1, 0, 0, 0 ) );
    REQUIRE( log.sectionEnds[2].missingAssertions );
    prCheckCounts( log.sectionEnds[2].assertions, prCounts( 0, 1, 0, 0 ) );

    REQUIRE( log.testCaseEnds.size() == 3 );
    prCheckTotals( log.testCaseEnds[0].totals, casePassed );
    prCheckTotals( log.testCaseEnds[1].totals, caseShouldFail );
    prCheckTotals( log.testCaseEnds[2].totals, caseMissing );

    REQUIRE( log.runEnds.size() == 1 );
    prCheckTotals( log.runEnds[0].totals,
                   prTotals( prCounts( 2, 1, 0, 0 ), prCounts( 1, 2, 0, 0 ) ) );
    prCheckTotals( engine.exitCodeTotals(),
                   prTotals( prCounts( 2, 2, 0, 0 ), prCounts( 1, 2, 0, 0 ) ) );
}

TEST_CASE(
    "StringInterner keeps interned addresses stable across 10000 inserts",
    "[parallel][replay][approvals]" ) {
    StringInterner interner;
    constexpr std::size_t count = 10000;
    std::vector<StringRef> refs;
    std::vector<std::string> expected;
    refs.reserve( count );
    expected.reserve( count );

    std::vector<char const*> cstrRefs;
    std::vector<std::string> cstrExpected;
    for ( std::size_t i = 0; i < count; ++i ) {
        std::string value =
            "replay-intern-" + std::to_string( i ) + "-long-value-padding";
        refs.push_back( interner.intern( StringRef( value ) ) );
        expected.push_back( CATCH_MOVE( value ) );
        if ( i == 0 || i == 1234 || i == 9999 ) {
            std::string cvalue = "replay-cstring-" + std::to_string( i );
            cstrRefs.push_back( interner.internCString( StringRef( cvalue ) ) );
            cstrExpected.push_back( cvalue );
        }
    }

    StringRef const emptyRef = interner.intern( StringRef() );
    char const* const emptyCstr = interner.internCString( StringRef() );
    REQUIRE( interner.size() == count + cstrExpected.size() + 1 );
    REQUIRE( emptyRef.empty() );
    REQUIRE( emptyCstr != nullptr );
    REQUIRE( std::string( emptyCstr ).empty() );

    for ( std::size_t i = 0; i < count; ++i ) {
        REQUIRE( refs[i].size() == expected[i].size() );
        REQUIRE( prStr( refs[i] ) == expected[i] );
    }
    for ( std::size_t i = 0; i < cstrExpected.size(); ++i ) {
        REQUIRE( std::string( cstrRefs[i] ) == cstrExpected[i] );
    }
}

TEST_CASE( "StringInterner deduplicates equal strings",
           "[parallel][replay][approvals]" ) {
    StringInterner interner;

    StringRef const first = interner.intern( StringRef( "shared-value" ) );
    std::string const copy = "shared-value";
    StringRef const second = interner.intern( StringRef( copy ) );
    REQUIRE( first.data() == second.data() );
    REQUIRE( first.size() == second.size() );
    REQUIRE( prStr( first ) == "shared-value" );
    REQUIRE( interner.size() == 1 );

    char const* const cstrFirst =
        interner.internCString( StringRef( "shared-value" ) );
    char const* const cstrSecond = interner.internCString( StringRef( copy ) );
    REQUIRE( cstrFirst == cstrSecond );
    REQUIRE( std::string( cstrFirst ) == "shared-value" );
    REQUIRE( interner.size() == 1 );

    StringRef const emptyOne = interner.intern( StringRef() );
    StringRef const emptyTwo = interner.intern( StringRef() );
    REQUIRE( emptyOne.data() == emptyTwo.data() );
    REQUIRE( interner.size() == 2 );
}

TEST_CASE( "ReorderBuffer returns records in run order and tracks bytes",
           "[parallel][replay][approvals]" ) {
    ReorderBuffer buffer( 4 );

    auto putRecord = [&buffer]( std::uint64_t index, std::uint64_t bytes ) {
        TestCaseRecord record;
        record.runIndex = index;
        record.byteSize = bytes;
        record.rawStdOut = "out-" + std::to_string( index );
        buffer.put( CATCH_MOVE( record ) );
    };

    putRecord( 3, 30 );
    REQUIRE( buffer.bufferedBytes() == 30 );
    REQUIRE_FALSE( buffer.hasNext() );
    REQUIRE( buffer.nextIndex() == 0 );

    putRecord( 1, 10 );
    REQUIRE( buffer.bufferedBytes() == 40 );
    REQUIRE_FALSE( buffer.hasNext() );

    putRecord( 2, 20 );
    REQUIRE( buffer.bufferedBytes() == 60 );
    REQUIRE_FALSE( buffer.hasNext() );

    putRecord( 0, 40 );
    REQUIRE( buffer.bufferedBytes() == 100 );
    REQUIRE( buffer.hasNext() );

    TestCaseRecord first = buffer.takeNext();
    REQUIRE( first.runIndex == 0 );
    REQUIRE( first.rawStdOut == "out-0" );
    REQUIRE( buffer.nextIndex() == 1 );
    REQUIRE( buffer.bufferedBytes() == 60 );
    REQUIRE( buffer.hasNext() );

    TestCaseRecord second = buffer.takeNext();
    REQUIRE( second.runIndex == 1 );
    REQUIRE( second.rawStdOut == "out-1" );
    REQUIRE( buffer.nextIndex() == 2 );
    REQUIRE( buffer.bufferedBytes() == 50 );
    REQUIRE( buffer.hasNext() );

    TestCaseRecord third = buffer.takeNext();
    REQUIRE( third.runIndex == 2 );
    REQUIRE( third.rawStdOut == "out-2" );
    REQUIRE( buffer.nextIndex() == 3 );
    REQUIRE( buffer.bufferedBytes() == 30 );
    REQUIRE( buffer.hasNext() );

    TestCaseRecord fourth = buffer.takeNext();
    REQUIRE( fourth.runIndex == 3 );
    REQUIRE( fourth.rawStdOut == "out-3" );
    REQUIRE( buffer.nextIndex() == 4 );
    REQUIRE( buffer.bufferedBytes() == 0 );
    REQUIRE_FALSE( buffer.hasNext() );
}

TEST_CASE( "ReplayEngine inserts a synthetic partial ended for fatal records",
           "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    TestCaseInfo& caseInfo = fixture.add( "fatal-case", "", "fatal.cpp", 9 );

    ConfigData data;
    data.name = "fatal-run";
    Config config( data );

    PrCaptureLog log;
    ReporterPreferences prefs;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    ReplayEngine engine( CATCH_MOVE( reporter ), config );
    engine.runStarting();
    engine.setRunList( fixture.runList() );

    Totals const partialPassed =
        prTotals( prCounts( 1, 0, 0, 0 ), prCounts( 1, 0, 0, 0 ) );
    Totals const failedOne =
        prTotals( prCounts( 0, 1, 0, 0 ), prCounts( 0, 1, 0, 0 ) );

    MessageInfo fatalMessage( StringRef(),
                              SourceLineInfo( "fatal.cpp", 9 ),
                              ResultWas::FatalErrorCondition );
    fatalMessage.message = "boom";
    fatalMessage.sequence = 7;

    AssertionInfo fatalInfo{ StringRef(),
                             SourceLineInfo( "fatal.cpp", 9 ),
                             StringRef(),
                             ResultDisposition::Normal };

    TestCaseRecord record;
    record.runIndex = 0;
    record.runTotals = failedOne;
    record.needsSyntheticPartialEnd = true;
    record.sawFatalError = true;
    record.events.push_back(
        prMsg( MessageType::TestCaseStarting, encodeTestCaseStarting() ) );
    record.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                    encodeTestCasePartialStarting( 0 ) ) );
    record.events.push_back(
        prMsg( MessageType::SectionStarting,
               prEncodeSectionStarting( "fatal-case", "fatal.cpp", 9 ) ) );
    record.events.push_back(
        prMsg( MessageType::SectionEnded,
               prEncodeSectionEnded( "fatal-case",
                                     "fatal.cpp",
                                     9,
                                     prCounts( 1, 0, 0, 0 ),
                                     0.1,
                                     false ) ) );
    record.events.push_back( prMsg(
        MessageType::TestCasePartialEnded,
        prEncodePartialEnded( caseInfo, partialPassed, "", "", false, 0 ) ) );
    record.events.push_back( prMsg( MessageType::TestCasePartialStarting,
                                    encodeTestCasePartialStarting( 1 ) ) );
    record.events.push_back(
        prMsg( MessageType::SectionStarting,
               prEncodeSectionStarting( "fatal-case", "fatal.cpp", 9 ) ) );
    record.events.push_back(
        prMsg( MessageType::FatalErrorEncountered,
               encodeFatalErrorEncountered( StringRef( "boom" ) ) ) );
    record.events.push_back(
        prMsg( MessageType::AssertionEnded,
               prEncodeAssertionEnded( fatalInfo,
                                       ResultWas::FatalErrorCondition,
                                       "boom",
                                       "",
                                       { fatalMessage },
                                       prTotals( prCounts( 0, 1, 0, 0 ),
                                                 prCounts( 0, 0, 0, 0 ) ) ) ) );
    record.events.push_back(
        prMsg( MessageType::SectionEnded,
               prEncodeSectionEnded( "fatal-case",
                                     "fatal.cpp",
                                     9,
                                     prCounts( 0, 1, 0, 0 ),
                                     0.0,
                                     false ) ) );
    record.events.push_back(
        prMsg( MessageType::TestCaseEnded,
               prEncodeTestCaseEnded(
                   caseInfo, failedOne, "case out", "case err", false ) ) );

    engine.replay( CATCH_MOVE( record ) );
    engine.runEnded();

    std::vector<std::string> const expectedSequence = {
        "testRunStarting",
        "testCaseStarting",
        "testCasePartialStarting",
        "sectionStarting",
        "sectionEnded",
        "testCasePartialEnded",
        "testCasePartialStarting",
        "sectionStarting",
        "fatalErrorEncountered",
        "assertionEnded",
        "sectionEnded",
        "testCasePartialEnded",
        "testCaseEnded",
        "testRunEnded" };
    REQUIRE( log.sequence == expectedSequence );

    REQUIRE( log.partialEnds.size() == 2 );
    REQUIRE( log.partialEnds[0].partNumber == 0 );
    prCheckTotals( log.partialEnds[0].stats.totals, partialPassed );
    REQUIRE( log.partialEnds[1].partNumber == 1 );
    REQUIRE( log.partialEnds[1].stats.testInfo == &caseInfo );
    REQUIRE( log.partialEnds[1].stats.name == "fatal-case" );
    prCheckTotals( log.partialEnds[1].stats.totals, failedOne );
    REQUIRE( log.partialEnds[1].stats.stdOut == "case out" );
    REQUIRE( log.partialEnds[1].stats.stdErr == "case err" );
    REQUIRE_FALSE( log.partialEnds[1].stats.aborting );

    REQUIRE( log.assertionEnds.size() == 1 );
    REQUIRE( log.assertionEnds[0].resultType ==
             ResultWas::FatalErrorCondition );
    REQUIRE( log.assertionEnds[0].message == "boom" );
    REQUIRE_FALSE( log.assertionEnds[0].hasExpression );
    REQUIRE( log.assertionEnds[0].infoMessages.size() == 1 );
    REQUIRE( log.assertionEnds[0].infoMessages[0].sequence == 7 );
}

TEST_CASE( "ReplayEngine writes raw output before replaying events",
           "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    TestCaseInfo& caseInfo = fixture.add( "raw-case", "", "raw.cpp", 1 );

    ConfigData data;
    data.name = "raw-run";
    Config config( data );

    PrCaptureLog log;
    ReporterPreferences prefs;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    ReplayEngine engine( CATCH_MOVE( reporter ), config );
    engine.runStarting();
    engine.setRunList( fixture.runList() );

    TestCaseRecord record = prMakeMinimalRecord( caseInfo, 0 );
    record.rawStdOut = "RAW-STDOUT\n";
    record.rawStdErr = "RAW-STDERR\n";

    std::string captured;
    {
        PrStreamCapture capture;
        mock->mirror = &Catch::cout();
        engine.replay( CATCH_MOVE( record ) );
        mock->mirror = nullptr;
        captured = capture.str();
    }

    REQUIRE( captured == "RAW-STDOUT\nRAW-STDERR\n"
                         "testCaseStarting;testCasePartialStarting;"
                         "sectionStarting;sectionEnded;"
                         "testCasePartialEnded;testCaseEnded;" );
}

TEST_CASE( "ReplayEngine forwards noMatchingTestCases and emits runEnded once",
           "[parallel][replay][approvals]" ) {
    SECTION( "noMatchingTestCases comes after records and before runEnded" ) {
        PrCaseFixture fixture;
        TestCaseInfo& caseInfo = fixture.add( "nm-case", "", "nm.cpp", 3 );

        ConfigData data;
        data.name = "nm-run";
        Config config( data );

        PrCaptureLog log;
        ReporterPreferences prefs;
        PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
        IEventListenerPtr reporter( mock );
        ReplayEngine engine( CATCH_MOVE( reporter ), config );
        engine.runStarting();
        engine.setRunList( fixture.runList() );
        engine.replay( prMakeMinimalRecord( caseInfo, 0 ) );
        engine.noMatchingTestCases( StringRef( "unmatched-spec" ) );
        engine.runEnded();

        REQUIRE( log.noMatching.size() == 1 );
        REQUIRE( log.noMatching[0] == "unmatched-spec" );
        REQUIRE( log.sequence.size() >= 3 );
        std::size_t const size = log.sequence.size();
        REQUIRE( log.sequence[size - 3] == "testCaseEnded" );
        REQUIRE( log.sequence[size - 2] == "noMatchingTestCases" );
        REQUIRE( log.sequence[size - 1] == "testRunEnded" );
    }

    SECTION( "explicit runEnded is emitted once" ) {
        PrCaseFixture fixture;
        TestCaseInfo& caseInfo = fixture.add( "once-case", "", "once.cpp", 4 );

        ConfigData data;
        data.name = "once-run";
        Config config( data );

        PrCaptureLog log;
        ReporterPreferences prefs;
        PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
        IEventListenerPtr reporter( mock );
        {
            ReplayEngine engine( CATCH_MOVE( reporter ), config );
            engine.runStarting();
            engine.setRunList( fixture.runList() );
            engine.replay( prMakeMinimalRecord( caseInfo, 0 ) );
            engine.runEnded();
            engine.runEnded();
        }

        REQUIRE( log.runEnds.size() == 1 );
        REQUIRE( log.runEnds[0].name == "once-run" );
        REQUIRE( std::count( log.sequence.begin(),
                             log.sequence.end(),
                             "testRunEnded" ) == 1 );
    }

    SECTION( "destructor emits runEnded when runStarting happened" ) {
        PrCaseFixture fixture;
        TestCaseInfo& caseInfo = fixture.add( "dtor-case", "", "dtor.cpp", 5 );

        ConfigData data;
        data.name = "dtor-run";
        Config config( data );

        PrCaptureLog log;
        ReporterPreferences prefs;
        PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
        IEventListenerPtr reporter( mock );
        {
            ReplayEngine engine( CATCH_MOVE( reporter ), config );
            engine.runStarting();
            engine.setRunList( fixture.runList() );
            engine.replay( prMakeMinimalRecord( caseInfo, 0 ) );
        }

        REQUIRE( log.runEnds.size() == 1 );
        REQUIRE( log.runEnds[0].name == "dtor-run" );
        REQUIRE( log.sequence.back() == "testRunEnded" );
    }

    SECTION( "destructor does not emit runEnded without runStarting" ) {
        PrCaseFixture fixture;
        fixture.add( "noder-case", "", "noder.cpp", 6 );

        ConfigData data;
        data.name = "noder-run";
        Config config( data );

        PrCaptureLog log;
        ReporterPreferences prefs;
        PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
        IEventListenerPtr reporter( mock );
        {
            ReplayEngine engine( CATCH_MOVE( reporter ), config );
            engine.setRunList( fixture.runList() );
        }

        REQUIRE( log.runEnds.empty() );
        REQUIRE( log.sequence.empty() );
    }
}

TEST_CASE( "ReplayEngine reports dropped records and enforces run order",
           "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    TestCaseInfo& firstInfo = fixture.add( "first", "", "first.cpp", 1 );
    fixture.add( "second", "", "second.cpp", 2 );

    ConfigData data;
    data.name = "drop-run";
    Config config( data );

    PrCaptureLog log;
    ReporterPreferences prefs;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    ReplayEngine engine( CATCH_MOVE( reporter ), config );
    engine.runStarting();
    engine.setRunList( fixture.runList() );

    TestCaseRecord outOfOrder = prMakeMinimalRecord( firstInfo, 1 );
    REQUIRE_FALSE( engine.replay( CATCH_MOVE( outOfOrder ) ) );

    TestCaseRecord outOfRange = prMakeMinimalRecord( firstInfo, 9 );
    REQUIRE_FALSE( engine.replay( CATCH_MOVE( outOfRange ) ) );

    TestCaseRecord badEvent;
    badEvent.runIndex = 0;
    badEvent.byteSize = 1;
    badEvent.events.push_back(
        prMsg( MessageType::TestCaseStarting, std::string( "\xff", 1 ) ) );
    REQUIRE_FALSE( engine.replay( CATCH_MOVE( badEvent ) ) );

    TestCaseInfo const& secondInfo = fixture.handles[1].getTestCaseInfo();
    TestCaseRecord validSecond = prMakeMinimalRecord( secondInfo, 1 );
    bool const replayedSecond = engine.replay( CATCH_MOVE( validSecond ) );
    REQUIRE( replayedSecond );
    engine.runEnded();

    REQUIRE( log.testCaseEnds.size() == 1 );
    REQUIRE( log.testCaseEnds[0].name == "second" );
}

TEST_CASE( "ReplayEngine clamps source line numbers that do not fit size_t",
           "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    TestCaseInfo& caseInfo = fixture.add( "line-case", "", "line.cpp", 1 );

    ConfigData data;
    data.name = "line-run";
    Config config( data );

    PrCaptureLog log;
    ReporterPreferences prefs;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    ReplayEngine engine( CATCH_MOVE( reporter ), config );
    engine.runStarting();
    engine.setRunList( fixture.runList() );

    std::uint64_t const maxLine = std::numeric_limits<std::uint64_t>::max();
    TestCaseRecord record = prMakeMinimalRecord( caseInfo, 0 );
    record.events[2].payload =
        prEncodeSectionStarting( "line-case", "line.cpp", maxLine );
    bool const replayed = engine.replay( CATCH_MOVE( record ) );
    REQUIRE( replayed );
    engine.runEnded();

    std::size_t const expectedLine =
        maxLine > static_cast<std::uint64_t>(
                      std::numeric_limits<std::size_t>::max() )
            ? std::numeric_limits<std::size_t>::max()
            : static_cast<std::size_t>( maxLine );
    REQUIRE( log.sectionStarts.size() == 1 );
    REQUIRE( log.sectionStarts[0].line == expectedLine );
}

#if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
TEST_CASE( "ReplayEngine destructor swallows reporter exceptions",
           "[parallel][replay][approvals]" ) {
    PrCaseFixture fixture;
    fixture.add( "throw-case", "", "throw.cpp", 1 );

    ConfigData data;
    data.name = "throw-run";
    Config config( data );

    PrCaptureLog log;
    ReporterPreferences prefs;
    PrMockReporter* mock = new PrMockReporter( &config, log, prefs );
    IEventListenerPtr reporter( mock );
    {
        ReplayEngine engine( CATCH_MOVE( reporter ), config );
        engine.runStarting();
        engine.setRunList( fixture.runList() );
        mock->throwOnTestRunEnded = true;
    }

    REQUIRE( log.runEnds.empty() );
}
#endif
