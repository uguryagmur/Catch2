
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_approx.hpp>
#include <catch2/catch_assertion_result.hpp>
#include <catch2/catch_section_info.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_test_run_info.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/internal/catch_list.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_record.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_test_registry.hpp>

#include <cstdint>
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

    struct PrSink final : IMessageSink {
        std::vector<Message> messages;

        void send( MessageType type, std::string&& payload ) override {
            messages.push_back( Message{ type, CATCH_MOVE( payload ) } );
        }
    };

    Message prEvent( MessageType type, std::string payload ) {
        return Message{ type, CATCH_MOVE( payload ) };
    }

    Message prPartialStarting( std::uint64_t part ) {
        return prEvent( MessageType::TestCasePartialStarting,
                        encodeTestCasePartialStarting( part ) );
    }

    Message prSectionStarting( std::string const& name,
                               char const* file,
                               std::uint64_t line ) {
        SectionInfo info(
            SourceLineInfo( file, static_cast<std::size_t>( line ) ), name );
        return prEvent( MessageType::SectionStarting,
                        encodeSectionStarting( info ) );
    }

    Message prSectionEnded( std::string const& name,
                            char const* file,
                            std::uint64_t line ) {
        Counts counts;
        counts.failed = 1;
        SectionInfo info(
            SourceLineInfo( file, static_cast<std::size_t>( line ) ), name );
        SectionStats stats( CATCH_MOVE( info ), counts, 0.25, false );
        return prEvent( MessageType::SectionEnded,
                        encodeSectionEnded( stats ) );
    }

    Message prAssertionStarting() {
        AssertionInfo info{ StringRef( "REQUIRE" ),
                            SourceLineInfo( "recording_test.cpp", 30 ),
                            StringRef( "lhs == rhs" ),
                            ResultDisposition::Normal };
        return prEvent( MessageType::AssertionStarting,
                        encodeAssertionStarting( info ) );
    }

    Message prAssertionEnded() {
        AssertionInfo info{ StringRef( "REQUIRE" ),
                            SourceLineInfo( "recording_test.cpp", 30 ),
                            StringRef( "lhs == rhs" ),
                            ResultDisposition::Normal };
        AssertionResultData data( ResultWas::Ok, LazyExpression( false ) );
        AssertionResult result( info, CATCH_MOVE( data ) );
        Totals totals;
        totals.assertions.passed = 1;
        AssertionStats stats( result, {}, totals );
        return prEvent( MessageType::AssertionEnded,
                        encodeAssertionEnded( stats ) );
    }

    Message prPartialEnded( TestCaseInfo const& info, std::uint64_t part ) {
        Totals totals;
        totals.assertions.passed = 1;
        TestCaseStats stats(
            info, totals, std::string(), std::string(), false );
        return prEvent( MessageType::TestCasePartialEnded,
                        encodeTestCasePartialEnded( stats, part ) );
    }

    Message prTestCaseEnded( TestCaseInfo const& info ) {
        Totals totals;
        totals.testCases.passed = 1;
        TestCaseStats stats(
            info, totals, std::string(), std::string(), false );
        return prEvent( MessageType::TestCaseEnded,
                        encodeTestCaseEnded( stats ) );
    }

    Message prTestEnd( std::uint64_t registryIndex, Totals const& totals ) {
        TestEndMessage end;
        end.registryIndex = registryIndex;
        end.runTotals = totals;
        return prEvent( MessageType::TestEnd, encode( end ) );
    }

    BenchmarkInfo prBenchmarkInfo() {
        BenchmarkInfo info;
        info.name = "benchmark";
        info.estimatedDuration = 12.5;
        info.iterations = 3;
        info.samples = 5;
        info.resamples = 2;
        info.clockResolution = 0.25;
        info.clockCost = 0.125;
        return info;
    }

    BenchmarkStats<> prBenchmarkStats() {
        BenchmarkStats<> stats;
        stats.info = prBenchmarkInfo();
        stats.samples.push_back( Benchmark::FDuration( 1.0 ) );
        stats.samples.push_back( Benchmark::FDuration( 2.0 ) );
        stats.mean.point = Benchmark::FDuration( 1.5 );
        stats.mean.lower_bound = Benchmark::FDuration( 1.25 );
        stats.mean.upper_bound = Benchmark::FDuration( 1.75 );
        stats.mean.confidence_interval = 0.95;
        stats.standardDeviation.point = Benchmark::FDuration( 0.5 );
        stats.standardDeviation.lower_bound = Benchmark::FDuration( 0.4 );
        stats.standardDeviation.upper_bound = Benchmark::FDuration( 0.6 );
        stats.standardDeviation.confidence_interval = 0.9;
        stats.outliers.samples_seen = 2;
        stats.outliers.low_severe = 0;
        stats.outliers.low_mild = 0;
        stats.outliers.high_mild = 0;
        stats.outliers.high_severe = 0;
        stats.outlierVariance = 0.25;
        return stats;
    }

    RecordedEvent prDecodeRecordEvent( Message const& msg ) {
        RecordedEvent decoded;
        std::string error;
        REQUIRE( decodeEvent( msg, decoded, error ) );
        REQUIRE( error.empty() );
        return decoded;
    }

} // namespace

TEST_CASE( "RecordingReporter encodes reporter events and TestEnd",
           "[parallel][recording][approvals]" ) {
    PrSink sink;
    ReporterPreferences prefs;
    prefs.shouldRedirectStdOut = true;
    prefs.shouldReportAllAssertions = true;
    prefs.shouldReportAllAssertionStarts = false;
    RecordingReporter reporter( nullptr, prefs, sink, 42 );
    REQUIRE( reporter.getPreferences().shouldRedirectStdOut );
    REQUIRE( reporter.getPreferences().shouldReportAllAssertions );
    REQUIRE_FALSE( reporter.getPreferences().shouldReportAllAssertionStarts );

    TestCaseInfo info(
        StringRef( "Class" ),
        NameAndTags{ StringRef( "recorded test" ), StringRef( "[tag]" ) },
        SourceLineInfo( "recording_test.cpp", 10 ) );

    reporter.noMatchingTestCases( StringRef( "nomatch" ) );
    reporter.reportInvalidTestSpec( StringRef( "bad" ) );
    reporter.testRunStarting( TestRunInfo( StringRef( "run" ) ) );
    reporter.skipTest( info );
    std::vector<ReporterDescription> reporterDescriptions;
    reporter.listReporters( reporterDescriptions );
    std::vector<ListenerDescription> listenerDescriptions;
    reporter.listListeners( listenerDescriptions );
    std::vector<TestCaseHandle> tests;
    reporter.listTests( tests );
    std::vector<TagInfo> tags;
    reporter.listTags( tags );
    REQUIRE( sink.messages.empty() );

    AssertionInfo assertionInfo{ StringRef( "REQUIRE" ),
                                 SourceLineInfo( "recording_test.cpp", 20 ),
                                 StringRef( "a == b" ),
                                 ResultDisposition::Normal };
    AssertionResultData resultData( ResultWas::ExpressionFailed,
                                    LazyExpression( false ) );
    resultData.message = "boom";
    resultData.reconstructedExpression = "a == b";
    AssertionResult result( assertionInfo, CATCH_MOVE( resultData ) );
    Totals assertionTotals;
    assertionTotals.assertions.failed = 1;
    AssertionStats assertionStats( result, {}, assertionTotals );

    Counts sectionCounts;
    sectionCounts.failed = 1;
    SectionStats sectionStats(
        SectionInfo( SourceLineInfo( "recording_test.cpp", 18 ), "section" ),
        sectionCounts,
        0.5,
        false );

    Totals partialTotals;
    partialTotals.assertions.failed = 2;
    partialTotals.testCases.passed = 1;
    TestCaseStats partialStats( info,
                                partialTotals,
                                std::string( "partial out" ),
                                std::string( "partial err" ),
                                false );

    Totals caseTotals;
    caseTotals.assertions.failed = 2;
    caseTotals.testCases.failed = 1;
    TestCaseStats caseStats( info,
                             caseTotals,
                             std::string( "case out" ),
                             std::string( "case err" ),
                             true );

    Totals runTotals;
    runTotals.assertions.passed = 4;
    runTotals.assertions.failed = 2;
    runTotals.testCases.passed = 2;
    runTotals.testCases.failed = 1;

    reporter.testCaseStarting( info );
    reporter.testCasePartialStarting( info, 0 );
    reporter.sectionStarting(
        SectionInfo( SourceLineInfo( "recording_test.cpp", 18 ), "section" ) );
    reporter.benchmarkPreparing( StringRef( "benchmark" ) );
    reporter.benchmarkStarting( prBenchmarkInfo() );
    reporter.benchmarkEnded( prBenchmarkStats() );
    reporter.benchmarkFailed( StringRef( "benchmark failed" ) );
    reporter.assertionStarting( assertionInfo );
    reporter.assertionEnded( assertionStats );
    reporter.sectionEnded( sectionStats );
    reporter.testCasePartialEnded( partialStats, 0 );
    reporter.testCaseEnded( caseStats );
    reporter.fatalErrorEncountered( StringRef( "fatal text" ) );
    reporter.testRunEnded(
        TestRunStats( TestRunInfo( StringRef( "run" ) ), runTotals, false ) );

    REQUIRE( sink.messages.size() == 14 );
    REQUIRE( sink.messages[0].type == MessageType::TestCaseStarting );
    REQUIRE( sink.messages[1].type == MessageType::TestCasePartialStarting );
    REQUIRE( prDecodeRecordEvent( sink.messages[1] ).partNumber == 0 );
    REQUIRE( sink.messages[2].type == MessageType::SectionStarting );
    REQUIRE( prDecodeRecordEvent( sink.messages[2] ).text == "section" );

    REQUIRE( sink.messages[3].type == MessageType::BenchmarkPreparing );
    REQUIRE( prDecodeRecordEvent( sink.messages[3] ).text == "benchmark" );
    REQUIRE( sink.messages[4].type == MessageType::BenchmarkStarting );
    REQUIRE( prDecodeRecordEvent( sink.messages[4] ).benchmarkInfo.name ==
             "benchmark" );
    REQUIRE( sink.messages[5].type == MessageType::BenchmarkEnded );
    RecordedEvent benchEnded = prDecodeRecordEvent( sink.messages[5] );
    REQUIRE( benchEnded.benchmarkStats.info.name == "benchmark" );
    REQUIRE( benchEnded.benchmarkStats.samplesNs.size() == 2 );
    REQUIRE( benchEnded.benchmarkStats.samplesNs[0] == Catch::Approx( 1.0 ) );
    REQUIRE( benchEnded.benchmarkStats.samplesNs[1] == Catch::Approx( 2.0 ) );
    REQUIRE( benchEnded.benchmarkStats.mean.point == Catch::Approx( 1.5 ) );
    REQUIRE( benchEnded.benchmarkStats.mean.confidenceInterval ==
             Catch::Approx( 0.95 ) );
    REQUIRE( benchEnded.benchmarkStats.outliers[0] == 2 );
    REQUIRE( benchEnded.benchmarkStats.outlierVariance ==
             Catch::Approx( 0.25 ) );
    REQUIRE( sink.messages[6].type == MessageType::BenchmarkFailed );
    REQUIRE( prDecodeRecordEvent( sink.messages[6] ).text ==
             "benchmark failed" );

    REQUIRE( sink.messages[7].type == MessageType::AssertionStarting );
    RecordedEvent assertionStarted = prDecodeRecordEvent( sink.messages[7] );
    REQUIRE( assertionStarted.assertionInfo.macroName == "REQUIRE" );
    REQUIRE( assertionStarted.assertionInfo.lineInfo.line == 20 );
    REQUIRE( sink.messages[8].type == MessageType::AssertionEnded );
    RecordedEvent assertionEnded = prDecodeRecordEvent( sink.messages[8] );
    REQUIRE( assertionEnded.resultType ==
             static_cast<std::int32_t>( ResultWas::ExpressionFailed ) );
    REQUIRE( assertionEnded.message == "boom" );
    REQUIRE( assertionEnded.hasExpandedExpression );
    REQUIRE( assertionEnded.expandedExpression == "a == b" );
    prCheckTotals( assertionEnded.totals, assertionTotals );

    REQUIRE( sink.messages[9].type == MessageType::SectionEnded );
    RecordedEvent sectionEnded = prDecodeRecordEvent( sink.messages[9] );
    REQUIRE( sectionEnded.text == "section" );
    REQUIRE( sectionEnded.sectionAssertions.failed == 1 );
    REQUIRE( sectionEnded.durationInSeconds == Catch::Approx( 0.5 ) );
    REQUIRE_FALSE( sectionEnded.missingAssertions );

    REQUIRE( sink.messages[10].type == MessageType::TestCasePartialEnded );
    RecordedEvent partialEnded = prDecodeRecordEvent( sink.messages[10] );
    REQUIRE( partialEnded.partNumber == 0 );
    REQUIRE( partialEnded.stdOut == "partial out" );
    REQUIRE( partialEnded.stdErr == "partial err" );
    REQUIRE_FALSE( partialEnded.aborting );
    prCheckTotals( partialEnded.totals, partialTotals );

    REQUIRE( sink.messages[11].type == MessageType::TestCaseEnded );
    RecordedEvent testCaseEnded = prDecodeRecordEvent( sink.messages[11] );
    REQUIRE( testCaseEnded.stdOut == "case out" );
    REQUIRE( testCaseEnded.stdErr == "case err" );
    REQUIRE( testCaseEnded.aborting );
    prCheckTotals( testCaseEnded.totals, caseTotals );

    REQUIRE( sink.messages[12].type == MessageType::FatalErrorEncountered );
    REQUIRE( prDecodeRecordEvent( sink.messages[12] ).text == "fatal text" );

    REQUIRE( sink.messages[13].type == MessageType::TestEnd );
    TestEndMessage end;
    std::string error;
    REQUIRE( decode( StringRef( sink.messages[13].payload ), end, error ) );
    REQUIRE( error.empty() );
    REQUIRE( end.registryIndex == 42 );
    prCheckTotals( end.runTotals, runTotals );
}

TEST_CASE( "RecordAssembler accepts valid event sequences",
           "[parallel][recording][approvals]" ) {
    auto addEvents = []( RecordAssembler& assembler,
                         std::vector<Message> messages ) -> std::uint64_t {
        std::uint64_t bytes = 0;
        for ( Message& msg : messages ) {
            bytes += static_cast<std::uint64_t>( msg.payload.size() );
            REQUIRE( assembler.add( CATCH_MOVE( msg ) ) ==
                     RecordAssembler::Status::InProgress );
        }
        return bytes;
    };

    TestCaseInfo info(
        StringRef( "Class" ),
        NameAndTags{ StringRef( "assembled" ), StringRef( "[tag]" ) },
        SourceLineInfo( "recording_test.cpp", 10 ) );

    SECTION( "normal test with assertion" ) {
        RecordAssembler assembler( 3, 7 );
        Totals runTotals;
        runTotals.assertions.passed = 3;
        runTotals.testCases.passed = 1;
        std::uint64_t expectedBytes = addEvents(
            assembler,
            { prEvent( MessageType::TestCaseStarting,
                       encodeTestCaseStarting() ),
              prPartialStarting( 0 ),
              prSectionStarting( "normal", "recording_test.cpp", 12 ),
              prAssertionStarting(),
              prAssertionEnded(),
              prSectionEnded( "normal", "recording_test.cpp", 12 ),
              prPartialEnded( info, 0 ),
              prTestCaseEnded( info ) } );
        REQUIRE( assembler.add( prTestEnd( 7, runTotals ) ) ==
                 RecordAssembler::Status::Complete );
        REQUIRE( assembler.eventCount() == 8 );
        TestCaseRecord record = assembler.release();
        REQUIRE( record.runIndex == 3 );
        REQUIRE( record.events.size() == 8 );
        REQUIRE( record.byteSize == expectedBytes );
        REQUIRE_FALSE( record.needsSyntheticPartialEnd );
        REQUIRE_FALSE( record.sawFatalError );
        REQUIRE( record.rawStdOut.empty() );
        REQUIRE( record.rawStdErr.empty() );
        prCheckTotals( record.runTotals, runTotals );
    }

    SECTION( "multi-partial test" ) {
        RecordAssembler assembler( 4, 7 );
        Totals runTotals;
        runTotals.testCases.passed = 1;
        std::uint64_t expectedBytes =
            addEvents( assembler,
                       { prEvent( MessageType::TestCaseStarting,
                                  encodeTestCaseStarting() ),
                         prPartialStarting( 0 ),
                         prSectionStarting( "part0", "recording_test.cpp", 20 ),
                         prSectionEnded( "part0", "recording_test.cpp", 20 ),
                         prPartialEnded( info, 0 ),
                         prPartialStarting( 1 ),
                         prSectionStarting( "part1", "recording_test.cpp", 24 ),
                         prSectionEnded( "part1", "recording_test.cpp", 24 ),
                         prPartialEnded( info, 1 ),
                         prTestCaseEnded( info ) } );
        REQUIRE( assembler.add( prTestEnd( 7, runTotals ) ) ==
                 RecordAssembler::Status::Complete );
        REQUIRE( assembler.eventCount() == 10 );
        TestCaseRecord record = assembler.release();
        REQUIRE( record.runIndex == 4 );
        REQUIRE( record.events.size() == 10 );
        REQUIRE( record.byteSize == expectedBytes );
        REQUIRE_FALSE( record.needsSyntheticPartialEnd );
    }

    SECTION( "nested sections" ) {
        RecordAssembler assembler( 5, 7 );
        Totals runTotals;
        std::uint64_t expectedBytes =
            addEvents( assembler,
                       { prEvent( MessageType::TestCaseStarting,
                                  encodeTestCaseStarting() ),
                         prPartialStarting( 0 ),
                         prSectionStarting( "outer", "recording_test.cpp", 30 ),
                         prSectionStarting( "inner", "recording_test.cpp", 32 ),
                         prAssertionStarting(),
                         prAssertionEnded(),
                         prSectionEnded( "inner", "recording_test.cpp", 32 ),
                         prSectionEnded( "outer", "recording_test.cpp", 30 ),
                         prPartialEnded( info, 0 ),
                         prTestCaseEnded( info ) } );
        REQUIRE( assembler.add( prTestEnd( 7, runTotals ) ) ==
                 RecordAssembler::Status::Complete );
        REQUIRE( assembler.eventCount() == 10 );
        TestCaseRecord record = assembler.release();
        REQUIRE( record.byteSize == expectedBytes );
    }

    SECTION( "benchmark events" ) {
        RecordAssembler assembler( 6, 7 );
        Totals runTotals;
        BenchmarkInfo benchInfo = prBenchmarkInfo();
        BenchmarkStats<> benchStats = prBenchmarkStats();
        std::uint64_t expectedBytes = addEvents(
            assembler,
            { prEvent( MessageType::TestCaseStarting,
                       encodeTestCaseStarting() ),
              prPartialStarting( 0 ),
              prSectionStarting( "bench", "recording_test.cpp", 40 ),
              prEvent(
                  MessageType::BenchmarkPreparing,
                  encodeBenchmarkPreparing( StringRef( benchInfo.name ) ) ),
              prEvent( MessageType::BenchmarkStarting,
                       encodeBenchmarkStarting( benchInfo ) ),
              prEvent( MessageType::BenchmarkEnded,
                       encodeBenchmarkEnded( benchStats ) ),
              prEvent( MessageType::BenchmarkFailed,
                       encodeBenchmarkFailed( StringRef( "failed" ) ) ),
              prSectionEnded( "bench", "recording_test.cpp", 40 ),
              prPartialEnded( info, 0 ),
              prTestCaseEnded( info ) } );
        REQUIRE( assembler.add( prTestEnd( 7, runTotals ) ) ==
                 RecordAssembler::Status::Complete );
        REQUIRE( assembler.eventCount() == 10 );
        TestCaseRecord record = assembler.release();
        REQUIRE( record.byteSize == expectedBytes );
    }

    SECTION( "real fatal sequence without PartialEnded" ) {
        RecordAssembler assembler( 8, 7 );
        Totals runTotals;
        runTotals.assertions.failed = 1;
        runTotals.testCases.failed = 1;
        std::uint64_t expectedBytes =
            addEvents( assembler,
                       { prEvent( MessageType::TestCaseStarting,
                                  encodeTestCaseStarting() ),
                         prPartialStarting( 0 ),
                         prSectionStarting( "fatal", "recording_test.cpp", 50 ),
                         prEvent( MessageType::FatalErrorEncountered,
                                  encodeFatalErrorEncountered(
                                      StringRef( "fatal error" ) ) ),
                         prAssertionEnded(),
                         prSectionEnded( "fatal", "recording_test.cpp", 50 ),
                         prTestCaseEnded( info ) } );
        REQUIRE( assembler.add( prTestEnd( 7, runTotals ) ) ==
                 RecordAssembler::Status::Complete );
        REQUIRE( assembler.eventCount() == 7 );
        TestCaseRecord record = assembler.release();
        REQUIRE( record.events.size() == 7 );
        REQUIRE( record.byteSize == expectedBytes );
        REQUIRE( record.needsSyntheticPartialEnd );
        REQUIRE( record.sawFatalError );
        prCheckTotals( record.runTotals, runTotals );
    }
}

TEST_CASE( "RecordAssembler enforces grammar",
           "[parallel][recording][approvals]" ) {
    TestCaseInfo info(
        StringRef( "Class" ),
        NameAndTags{ StringRef( "rejected" ), StringRef( "[tag]" ) },
        SourceLineInfo( "recording_test.cpp", 10 ) );

    auto expectGrammarError = []( RecordAssembler& assembler, Message&& msg ) {
        REQUIRE( assembler.add( CATCH_MOVE( msg ) ) ==
                 RecordAssembler::Status::Error );
        REQUIRE_FALSE( assembler.limitExceeded() );
        REQUIRE_FALSE( assembler.error().empty() );
    };

    SECTION( "event before TestCaseStarting" ) {
        RecordAssembler assembler( 0, 7 );
        expectGrammarError(
            assembler, prSectionStarting( "early", "recording_test.cpp", 1 ) );
        REQUIRE( assembler.eventCount() == 0 );
    }

    SECTION( "wrong partial start number" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler, prPartialStarting( 1 ) );
    }

    SECTION( "wrong partial end number" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler, prPartialEnded( info, 1 ) );
    }

    SECTION( "unbalanced SectionEnded" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add(
                     prSectionStarting( "sec", "recording_test.cpp", 2 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE(
            assembler.add( prSectionEnded( "sec", "recording_test.cpp", 2 ) ) ==
            RecordAssembler::Status::InProgress );
        expectGrammarError( assembler,
                            prSectionEnded( "sec", "recording_test.cpp", 2 ) );
    }

    SECTION( "assertion outside a section" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler, prAssertionStarting() );
    }

    SECTION( "TestEnd registry index mismatch" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add(
                     prSectionStarting( "sec", "recording_test.cpp", 2 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE(
            assembler.add( prSectionEnded( "sec", "recording_test.cpp", 2 ) ) ==
            RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialEnded( info, 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prTestCaseEnded( info ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler, prTestEnd( 8, Totals{} ) );
        REQUIRE( assembler.eventCount() == 6 );
    }

    SECTION( "control message mid-test" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        WorkerErrorMessage workerError;
        workerError.text = "worker failed";
        expectGrammarError(
            assembler,
            prEvent( MessageType::WorkerError, encode( workerError ) ) );
    }

    SECTION( "parent to child message mid-test" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler,
                            prEvent( MessageType::Shutdown, std::string() ) );
    }

    SECTION( "unknown message type" ) {
        RecordAssembler assembler( 0, 7 );
        expectGrammarError(
            assembler,
            prEvent( static_cast<MessageType>( 99 ), std::string() ) );
    }

    SECTION( "malformed event payload" ) {
        RecordAssembler assembler( 0, 7 );
        expectGrammarError(
            assembler,
            prEvent( MessageType::TestCaseStarting, std::string( "x" ) ) );
    }

    SECTION( "TestEnd before TestCaseEnded" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler, prTestEnd( 7, Totals{} ) );
    }

    SECTION( "TestCaseEnded with open partial and no fatal error" ) {
        RecordAssembler assembler( 0, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        expectGrammarError( assembler, prTestCaseEnded( info ) );
    }
}

TEST_CASE( "RecordAssembler enforces byte cap",
           "[parallel][recording][approvals]" ) {
    SECTION( "event payload exceeds cap" ) {
        RecordAssembler assembler( 0, 0, 16 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        std::string longName( 16, 'x' );
        REQUIRE( assembler.add(
                     prSectionStarting( longName, "recording_test.cpp", 1 ) ) ==
                 RecordAssembler::Status::Error );
        REQUIRE( assembler.limitExceeded() );
        REQUIRE_FALSE( assembler.error().empty() );
        REQUIRE( assembler.eventCount() == 2 );
    }

    SECTION( "raw stdout exceeds cap at exact boundary" ) {
        RecordAssembler assembler( 0, 0, 16 );
        std::string exactly( 16, 'a' );
        REQUIRE( assembler.addRawStdOut( exactly.data(), exactly.size() ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.addRawStdOut( "b", 1 ) ==
                 RecordAssembler::Status::Error );
        REQUIRE( assembler.limitExceeded() );
        REQUIRE_FALSE( assembler.error().empty() );
    }

    SECTION( "raw stderr exceeds cap" ) {
        RecordAssembler assembler( 0, 0, 8 );
        std::string tooBig( 9, 'e' );
        REQUIRE( assembler.addRawStdErr( tooBig.data(), tooBig.size() ) ==
                 RecordAssembler::Status::Error );
        REQUIRE( assembler.limitExceeded() );
        REQUIRE_FALSE( assembler.error().empty() );
    }
}

TEST_CASE( "RecordAssembler exposes raw output for synthetic records",
           "[parallel][recording][approvals]" ) {
    TestCaseInfo info( StringRef( "Class" ),
                       NameAndTags{ StringRef( "raw" ), StringRef( "[tag]" ) },
                       SourceLineInfo( "recording_test.cpp", 10 ) );

    SECTION( "releaseRawOutputOnly keeps only raw output" ) {
        RecordAssembler assembler( 11, 0 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.addRawStdOut( "hello", 5 ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.addRawStdErr( "oops", 4 ) ==
                 RecordAssembler::Status::InProgress );
        TestCaseRecord raw = assembler.releaseRawOutputOnly();
        REQUIRE( raw.runIndex == 11 );
        REQUIRE( raw.rawStdOut == "hello" );
        REQUIRE( raw.rawStdErr == "oops" );
        REQUIRE( raw.events.empty() );
        REQUIRE( raw.byteSize == 9 );
    }

    SECTION( "raw output can arrive after TestEnd before release" ) {
        RecordAssembler assembler( 12, 7 );
        REQUIRE( assembler.add( prEvent( MessageType::TestCaseStarting,
                                         encodeTestCaseStarting() ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialStarting( 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add(
                     prSectionStarting( "sec", "recording_test.cpp", 2 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE(
            assembler.add( prSectionEnded( "sec", "recording_test.cpp", 2 ) ) ==
            RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prPartialEnded( info, 0 ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prTestCaseEnded( info ) ) ==
                 RecordAssembler::Status::InProgress );
        REQUIRE( assembler.add( prTestEnd( 7, Totals{} ) ) ==
                 RecordAssembler::Status::Complete );
        REQUIRE( assembler.addRawStdOut( "tail", 4 ) ==
                 RecordAssembler::Status::Complete );
        TestCaseRecord record = assembler.release();
        REQUIRE( record.rawStdOut == "tail" );
        std::uint64_t eventBytes = 0;
        for ( Message const& event : record.events ) {
            eventBytes += static_cast<std::uint64_t>( event.payload.size() );
        }
        REQUIRE( record.byteSize == eventBytes + 4 );
    }
}

TEST_CASE( "Synthetic failure records have required shape and totals",
           "[parallel][recording][approvals]" ) {
    TestCaseInfo info(
        StringRef( "Class" ),
        NameAndTags{ StringRef( "synthetic" ), StringRef( "[tag]" ) },
        SourceLineInfo( "recording_test.cpp", 77 ) );

    struct PrSyntheticCase {
        SyntheticReason reason;
        char const* detail;
        char const* text;
    };
    PrSyntheticCase const cases[] = {
        { SyntheticReason::Crashed,
          "exited with code 3",
          "Worker process crashed while running this test case: exited "
          "with code 3" },
        { SyntheticReason::TimedOut,
          "2",
          "Test case timed out after 2 s (worker process killed)" },
        { SyntheticReason::ProtocolError,
          "trailing bytes",
          "Worker process sent invalid data while running this test case: "
          "trailing bytes" },
        { SyntheticReason::OutputLimitExceeded,
          "ignored detail",
          "Test case output exceeded the --parallel per-test limit of 256 "
          "MiB (worker process killed)" },
        { SyntheticReason::Interrupted,
          "SIGTERM - Termination request signal",
          "SIGTERM - Termination request signal" },
    };

    MessageType const expectedTypes[] = {
        MessageType::TestCaseStarting,
        MessageType::TestCasePartialStarting,
        MessageType::SectionStarting,
        MessageType::FatalErrorEncountered,
        MessageType::AssertionEnded,
        MessageType::SectionEnded,
        MessageType::TestCasePartialEnded,
        MessageType::TestCaseEnded,
    };

    for ( PrSyntheticCase const& testCase : cases ) {
        TestCaseRecord record = makeSyntheticFailureRecord(
            9, info, testCase.reason, testCase.detail, "raw out", "raw err" );
        REQUIRE( record.runIndex == 9 );
        REQUIRE( record.rawStdOut == "raw out" );
        REQUIRE( record.rawStdErr == "raw err" );
        REQUIRE_FALSE( record.needsSyntheticPartialEnd );
        REQUIRE_FALSE( record.sawFatalError );
        REQUIRE( record.events.size() == 8 );
        for ( std::size_t i = 0; i < 8; ++i ) {
            REQUIRE( record.events[i].type == expectedTypes[i] );
        }

        RecordedEvent starting = prDecodeRecordEvent( record.events[0] );
        REQUIRE( starting.type == MessageType::TestCaseStarting );
        RecordedEvent partialStarted = prDecodeRecordEvent( record.events[1] );
        REQUIRE( partialStarted.partNumber == 0 );
        RecordedEvent sectionStarted = prDecodeRecordEvent( record.events[2] );
        REQUIRE( sectionStarted.text == "synthetic" );
        REQUIRE( sectionStarted.lineInfo.file == "recording_test.cpp" );
        REQUIRE( sectionStarted.lineInfo.line == 77 );
        RecordedEvent fatal = prDecodeRecordEvent( record.events[3] );
        REQUIRE( fatal.text == testCase.text );

        RecordedEvent assertion = prDecodeRecordEvent( record.events[4] );
        REQUIRE( assertion.assertionInfo.macroName.empty() );
        REQUIRE( assertion.assertionInfo.lineInfo.file ==
                 "recording_test.cpp" );
        REQUIRE( assertion.assertionInfo.lineInfo.line == 77 );
        REQUIRE( assertion.assertionInfo.capturedExpression ==
                 "{Unknown expression after the reported line}" );
        REQUIRE( assertion.assertionInfo.resultDisposition ==
                 static_cast<std::uint32_t>( ResultDisposition::Normal ) );
        REQUIRE( assertion.resultType ==
                 static_cast<std::int32_t>( ResultWas::FatalErrorCondition ) );
        REQUIRE( assertion.message == testCase.text );
        REQUIRE( assertion.totals.assertions.failed == 1 );
        REQUIRE( assertion.totals.assertions.failedButOk == 0 );

        RecordedEvent sectionEnded = prDecodeRecordEvent( record.events[5] );
        REQUIRE( sectionEnded.text == "synthetic" );
        REQUIRE( sectionEnded.lineInfo.file == "recording_test.cpp" );
        REQUIRE( sectionEnded.lineInfo.line == 77 );
        REQUIRE( sectionEnded.sectionAssertions.failed == 1 );
        REQUIRE( sectionEnded.durationInSeconds == Catch::Approx( 0.0 ) );
        REQUIRE_FALSE( sectionEnded.missingAssertions );

        RecordedEvent partialEnded = prDecodeRecordEvent( record.events[6] );
        REQUIRE( partialEnded.partNumber == 0 );
        REQUIRE( partialEnded.totals.assertions.failed == 1 );
        REQUIRE( partialEnded.totals.testCases.failed == 1 );
        REQUIRE( partialEnded.stdOut.empty() );
        REQUIRE( partialEnded.stdErr.empty() );
        REQUIRE_FALSE( partialEnded.aborting );

        RecordedEvent testCaseEnded = prDecodeRecordEvent( record.events[7] );
        REQUIRE( testCaseEnded.totals.assertions.failed == 1 );
        REQUIRE( testCaseEnded.totals.testCases.failed == 1 );
        REQUIRE( testCaseEnded.stdOut.empty() );
        REQUIRE( testCaseEnded.stdErr.empty() );
        REQUIRE_FALSE( testCaseEnded.aborting );

        REQUIRE( record.runTotals.assertions.failed == 1 );
        REQUIRE( record.runTotals.assertions.failedButOk == 0 );
        REQUIRE( record.runTotals.testCases.failed == 1 );

        std::uint64_t expectedBytes =
            static_cast<std::uint64_t>( record.rawStdOut.size() ) +
            static_cast<std::uint64_t>( record.rawStdErr.size() );
        for ( Message const& event : record.events ) {
            expectedBytes += static_cast<std::uint64_t>( event.payload.size() );
        }
        REQUIRE( record.byteSize == expectedBytes );
    }
}

TEST_CASE( "Synthetic failure record respects okToFail",
           "[parallel][recording][approvals]" ) {
    TestCaseInfo info(
        StringRef( "Class" ),
        NameAndTags{ StringRef( "mayfail" ), StringRef( "[!mayfail]" ) },
        SourceLineInfo( "recording_test.cpp", 88 ) );
    REQUIRE( info.okToFail() );

    TestCaseRecord record = makeSyntheticFailureRecord(
        2, info, SyntheticReason::TimedOut, "5", {}, {} );
    REQUIRE( record.events.size() == 8 );

    RecordedEvent assertion = prDecodeRecordEvent( record.events[4] );
    REQUIRE( assertion.totals.assertions.failed == 0 );
    REQUIRE( assertion.totals.assertions.failedButOk == 1 );
    REQUIRE( assertion.message ==
             "Test case timed out after 5 s (worker process killed)" );

    RecordedEvent partialEnded = prDecodeRecordEvent( record.events[6] );
    REQUIRE( partialEnded.totals.assertions.failed == 1 );
    REQUIRE( partialEnded.totals.assertions.failedButOk == 0 );
    REQUIRE( partialEnded.totals.testCases.failed == 1 );

    RecordedEvent testCaseEnded = prDecodeRecordEvent( record.events[7] );
    REQUIRE( testCaseEnded.totals.assertions.failed == 1 );
    REQUIRE( testCaseEnded.totals.assertions.failedButOk == 0 );
    REQUIRE( testCaseEnded.totals.testCases.failed == 1 );

    REQUIRE( record.runTotals.assertions.failed == 0 );
    REQUIRE( record.runTotals.assertions.failedButOk == 1 );
    REQUIRE( record.runTotals.testCases.failed == 1 );
}
