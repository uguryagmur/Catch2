
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_approx.hpp>
#include <catch2/catch_assertion_result.hpp>
#include <catch2/catch_config.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_random_number_generator.hpp>
#include <catch2/internal/catch_test_registry.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace {

    using namespace Catch;
    using namespace Catch::Detail::Parallel;

    void pmCheckCounts( Counts const& actual, Counts const& expected ) {
        REQUIRE( actual.passed == expected.passed );
        REQUIRE( actual.failed == expected.failed );
        REQUIRE( actual.failedButOk == expected.failedButOk );
        REQUIRE( actual.skipped == expected.skipped );
    }

    void pmCheckTotals( Totals const& actual, Totals const& expected ) {
        pmCheckCounts( actual.assertions, expected.assertions );
        pmCheckCounts( actual.testCases, expected.testCases );
    }

    Counts pmMaxCounts( std::uint64_t base ) {
        Counts counts;
        counts.passed = base;
        counts.failed = base - 1;
        counts.failedButOk = base - 2;
        counts.skipped = base - 3;
        return counts;
    }

    Totals pmMaxTotals( std::uint64_t assertionsBase,
                        std::uint64_t testCasesBase ) {
        Totals totals;
        totals.assertions = pmMaxCounts( assertionsBase );
        totals.testCases = pmMaxCounts( testCasesBase );
        return totals;
    }

    std::string pmEmbeddedString() {
        std::string value = "héllo ✓ 世界";
        value.push_back( '\0' );
        value += "tail";
        return value;
    }

    std::string pmUtf8String() { return "héllo ✓ 世界"; }

    RecordedEvent pmDecodeEvent( MessageType type,
                                 std::string const& payload ) {
        RecordedEvent decoded;
        std::string error;
        REQUIRE( decodeEvent( Message{ type, payload }, decoded, error ) );
        REQUIRE( error.empty() );
        REQUIRE( decoded.type == type );
        return decoded;
    }

    void pmWriteSourceLine( PayloadWriter& writer,
                            char const* file,
                            std::uint64_t line ) {
        writer.string( StringRef( file ) );
        writer.u64( line );
    }

    void pmWriteAssertionInfo( PayloadWriter& writer ) {
        writer.string( "CHECK" );
        pmWriteSourceLine( writer, "file.cpp", 1 );
        writer.string( "expr" );
        writer.u32( static_cast<std::uint32_t>( ResultDisposition::Normal ) );
    }

    void pmWriteWelcomePrefix( PayloadWriter& writer ) {
        writer.u32( 1 );
        writer.boolean( false );
        writer.boolean( false );
        writer.boolean( false );
        writer.boolean( false );
        writer.u32( 0 );
        writer.boolean( false );
        writer.boolean( false );
        writer.u32( 1 );
        writer.u32( 1 );
        writer.f64( 0.5 );
        writer.i64( 0 );
    }

    void pmWriteBenchmarkInfo( PayloadWriter& writer ) {
        writer.string( "bench" );
        writer.f64( 1.0 );
        writer.i32( 1 );
        writer.u32( 1 );
        writer.u32( 1 );
        writer.f64( 1.0 );
        writer.f64( 1.0 );
    }

    struct PmFuzzSample {
        bool isEvent;
        MessageType type;
        std::string payload;
    };

    bool pmDecodeAny( PmFuzzSample const& sample,
                      std::string const& payload,
                      std::string& error ) {
        if ( sample.isEvent ) {
            RecordedEvent decoded;
            return decodeEvent(
                Message{ sample.type, payload }, decoded, error );
        }
        switch ( sample.type ) {
        case MessageType::Hello: {
            HelloMessage decoded;
            return decode( StringRef( payload ), decoded, error );
        }
        case MessageType::Welcome: {
            WelcomeMessage decoded;
            return decode( StringRef( payload ), decoded, error );
        }
        case MessageType::Run: {
            RunMessage decoded;
            return decode( StringRef( payload ), decoded, error );
        }
        case MessageType::TestEnd: {
            TestEndMessage decoded;
            return decode( StringRef( payload ), decoded, error );
        }
        case MessageType::WorkerError: {
            WorkerErrorMessage decoded;
            return decode( StringRef( payload ), decoded, error );
        }
        default:
            error = "unknown fuzz sample type";
            return false;
        }
    }

    AssertionInfo pmMakeAssertionInfo( std::string const& macroName,
                                       char const* file,
                                       std::uint64_t line,
                                       std::string const& expression,
                                       ResultDisposition::Flags disposition ) {
        AssertionInfo info{
            StringRef( macroName ),
            SourceLineInfo( file, static_cast<std::size_t>( line ) ),
            StringRef( expression ),
            disposition };
        return info;
    }

} // namespace

TEST_CASE( "Event codec round-trips every event type",
           "[parallel][messages][approvals]" ) {
    std::uint64_t const maxU64 = std::numeric_limits<std::uint64_t>::max();
    std::string const embedded = pmEmbeddedString();
    std::string const utf8 = pmUtf8String();

    SECTION( "TestCaseStarting" ) {
        RecordedEvent decoded = pmDecodeEvent( MessageType::TestCaseStarting,
                                               encodeTestCaseStarting() );
        REQUIRE( decoded.partNumber == 0 );
        REQUIRE( decoded.text.empty() );
    }

    SECTION( "TestCasePartialStarting" ) {
        RecordedEvent decoded =
            pmDecodeEvent( MessageType::TestCasePartialStarting,
                           encodeTestCasePartialStarting( maxU64 ) );
        REQUIRE( decoded.partNumber == maxU64 );
    }

    SECTION( "SectionStarting" ) {
        std::string const& name = embedded;
        SectionInfo info( SourceLineInfo( "dir/файл.cpp", 4242 ), name );
        RecordedEvent decoded = pmDecodeEvent( MessageType::SectionStarting,
                                               encodeSectionStarting( info ) );
        REQUIRE( decoded.text == name );
        REQUIRE( decoded.lineInfo.file == "dir/файл.cpp" );
        REQUIRE( decoded.lineInfo.line == 4242 );
    }

    SECTION( "AssertionStarting" ) {
        std::string const macro = "REQUIRE ✓";
        std::string const expression = "lhs == rhs";
        std::string const file = "expr_file.cpp";
        AssertionInfo info = pmMakeAssertionInfo(
            macro,
            file.c_str(),
            31415,
            expression,
            ResultDisposition::Normal | ResultDisposition::ContinueOnFailure |
                ResultDisposition::FalseTest |
                ResultDisposition::SuppressFail );
        RecordedEvent decoded = pmDecodeEvent(
            MessageType::AssertionStarting, encodeAssertionStarting( info ) );
        REQUIRE( decoded.assertionInfo.macroName == macro );
        REQUIRE( decoded.assertionInfo.lineInfo.file == file );
        REQUIRE( decoded.assertionInfo.lineInfo.line == 31415 );
        REQUIRE( decoded.assertionInfo.capturedExpression == expression );
        REQUIRE(
            decoded.assertionInfo.resultDisposition ==
            static_cast<std::uint32_t>( ResultDisposition::Normal |
                                        ResultDisposition::ContinueOnFailure |
                                        ResultDisposition::FalseTest |
                                        ResultDisposition::SuppressFail ) );
    }

    SECTION( "AssertionEnded with expression and messages" ) {
        std::string const macro = "REQUIRE ✓";
        std::string const expression = "a == b";
        std::string const file = "assert_file.cpp";
        AssertionInfo info = pmMakeAssertionInfo(
            macro,
            file.c_str(),
            42,
            expression,
            ResultDisposition::Normal | ResultDisposition::FalseTest );
        AssertionResultData data( ResultWas::ExpressionFailed,
                                  LazyExpression( false ) );
        data.message = embedded;
        data.reconstructedExpression = "expanded ✓";
        AssertionResult result( info, CATCH_MOVE( data ) );

        std::vector<MessageInfo> messages;
        MessageInfo first( StringRef( "CAPTURE ✓" ),
                           SourceLineInfo( "msg_file.cpp", 99 ),
                           ResultWas::Info );
        first.message = embedded;
        first.sequence = 77;
        messages.push_back( first );
        MessageInfo second(
            StringRef(), SourceLineInfo( "empty.cpp", 0 ), ResultWas::Warning );
        second.message.clear();
        second.sequence = std::numeric_limits<std::uint32_t>::max();
        messages.push_back( second );

        Totals const totals = pmMaxTotals( maxU64, maxU64 - 10 );
        AssertionStats stats( result, {}, totals );
        stats.infoMessages = messages;

        RecordedEvent decoded = pmDecodeEvent( MessageType::AssertionEnded,
                                               encodeAssertionEnded( stats ) );
        REQUIRE( decoded.assertionInfo.macroName == macro );
        REQUIRE( decoded.assertionInfo.lineInfo.file == file );
        REQUIRE( decoded.assertionInfo.lineInfo.line == 42 );
        REQUIRE( decoded.assertionInfo.capturedExpression == expression );
        REQUIRE( decoded.assertionInfo.resultDisposition ==
                 static_cast<std::uint32_t>( ResultDisposition::Normal |
                                             ResultDisposition::FalseTest ) );
        REQUIRE( decoded.resultType ==
                 static_cast<std::int32_t>( ResultWas::ExpressionFailed ) );
        REQUIRE( decoded.message == embedded );
        REQUIRE( decoded.hasExpandedExpression );
        REQUIRE( decoded.expandedExpression == "expanded ✓" );
        REQUIRE( decoded.infoMessages.size() == 2 );
        REQUIRE( decoded.infoMessages[0].macroName == "CAPTURE ✓" );
        REQUIRE( decoded.infoMessages[0].message == embedded );
        REQUIRE( decoded.infoMessages[0].lineInfo.file == "msg_file.cpp" );
        REQUIRE( decoded.infoMessages[0].lineInfo.line == 99 );
        REQUIRE( decoded.infoMessages[0].type ==
                 static_cast<std::int32_t>( ResultWas::Info ) );
        REQUIRE( decoded.infoMessages[0].sequence == 77 );
        REQUIRE( decoded.infoMessages[1].macroName.empty() );
        REQUIRE( decoded.infoMessages[1].message.empty() );
        REQUIRE( decoded.infoMessages[1].lineInfo.file == "empty.cpp" );
        REQUIRE( decoded.infoMessages[1].lineInfo.line == 0 );
        REQUIRE( decoded.infoMessages[1].type ==
                 static_cast<std::int32_t>( ResultWas::Warning ) );
        REQUIRE( decoded.infoMessages[1].sequence ==
                 std::numeric_limits<std::uint32_t>::max() );
        pmCheckTotals( decoded.totals, totals );
    }

    SECTION( "AssertionEnded without expression" ) {
        AssertionInfo info{ StringRef(),
                            SourceLineInfo( "plain.cpp", 7 ),
                            StringRef(),
                            ResultDisposition::Normal };
        AssertionResultData data( ResultWas::Ok, LazyExpression( false ) );
        data.reconstructedExpression = "must not be encoded";
        AssertionResult result( info, CATCH_MOVE( data ) );
        AssertionStats stats( result, {}, Totals{} );
        stats.infoMessages.clear();
        RecordedEvent decoded = pmDecodeEvent( MessageType::AssertionEnded,
                                               encodeAssertionEnded( stats ) );
        REQUIRE( decoded.resultType ==
                 static_cast<std::int32_t>( ResultWas::Ok ) );
        REQUIRE_FALSE( decoded.hasExpandedExpression );
        REQUIRE( decoded.expandedExpression.empty() );
        REQUIRE( decoded.infoMessages.empty() );
    }

    SECTION( "SectionEnded" ) {
        std::string const& name = embedded;
        SectionInfo sectionInfo( SourceLineInfo( "section.cpp", 123 ), name );
        Counts const counts = pmMaxCounts( maxU64 );
        SectionStats stats( CATCH_MOVE( sectionInfo ), counts, 1.25, true );
        RecordedEvent decoded = pmDecodeEvent( MessageType::SectionEnded,
                                               encodeSectionEnded( stats ) );
        REQUIRE( decoded.text == name );
        REQUIRE( decoded.lineInfo.file == "section.cpp" );
        REQUIRE( decoded.lineInfo.line == 123 );
        pmCheckCounts( decoded.sectionAssertions, counts );
        REQUIRE( decoded.durationInSeconds == Catch::Approx( 1.25 ) );
        REQUIRE( decoded.missingAssertions );
    }

    SECTION( "TestCasePartialEnded" ) {
        TestCaseInfo testInfo(
            StringRef( "Class ✓" ),
            NameAndTags{ StringRef( "name ✓" ), StringRef( "[tag]" ) },
            SourceLineInfo( "tc.cpp", 12 ) );
        Totals const totals = pmMaxTotals( maxU64, maxU64 - 20 );
        std::string out = embedded;
        std::string err = utf8;
        TestCaseStats stats(
            testInfo, totals, CATCH_MOVE( out ), CATCH_MOVE( err ), true );
        std::uint64_t const part = maxU64 - 1;
        RecordedEvent decoded =
            pmDecodeEvent( MessageType::TestCasePartialEnded,
                           encodeTestCasePartialEnded( stats, part ) );
        REQUIRE( decoded.partNumber == part );
        pmCheckTotals( decoded.totals, totals );
        REQUIRE( decoded.stdOut == embedded );
        REQUIRE( decoded.stdErr == utf8 );
        REQUIRE( decoded.aborting );
    }

    SECTION( "TestCaseEnded" ) {
        TestCaseInfo testInfo(
            StringRef( "Class ✓" ),
            NameAndTags{ StringRef( "name ✓" ), StringRef( "[tag]" ) },
            SourceLineInfo( "tc.cpp", 12 ) );
        Totals const totals = pmMaxTotals( maxU64, maxU64 - 30 );
        std::string out;
        std::string err = embedded;
        TestCaseStats stats(
            testInfo, totals, CATCH_MOVE( out ), CATCH_MOVE( err ), false );
        RecordedEvent decoded = pmDecodeEvent( MessageType::TestCaseEnded,
                                               encodeTestCaseEnded( stats ) );
        pmCheckTotals( decoded.totals, totals );
        REQUIRE( decoded.stdOut.empty() );
        REQUIRE( decoded.stdErr == embedded );
        REQUIRE_FALSE( decoded.aborting );
    }

    SECTION( "BenchmarkPreparing" ) {
        RecordedEvent decoded =
            pmDecodeEvent( MessageType::BenchmarkPreparing,
                           encodeBenchmarkPreparing( StringRef( embedded ) ) );
        REQUIRE( decoded.text == embedded );
    }

    SECTION( "BenchmarkStarting" ) {
        BenchmarkInfo info;
        info.name = embedded;
        info.estimatedDuration = 123.5;
        info.iterations = 17;
        info.samples = 23;
        info.resamples = 29;
        info.clockResolution = 0.03125;
        info.clockCost = 0.0625;
        RecordedEvent decoded = pmDecodeEvent(
            MessageType::BenchmarkStarting, encodeBenchmarkStarting( info ) );
        REQUIRE( decoded.benchmarkInfo.name == embedded );
        REQUIRE( decoded.benchmarkInfo.estimatedDuration ==
                 Catch::Approx( 123.5 ) );
        REQUIRE( decoded.benchmarkInfo.iterations == 17 );
        REQUIRE( decoded.benchmarkInfo.samples == 23 );
        REQUIRE( decoded.benchmarkInfo.resamples == 29 );
        REQUIRE( decoded.benchmarkInfo.clockResolution ==
                 Catch::Approx( 0.03125 ) );
        REQUIRE( decoded.benchmarkInfo.clockCost == Catch::Approx( 0.0625 ) );
    }

    SECTION( "BenchmarkEnded with 1000 samples" ) {
        BenchmarkStats<> stats;
        stats.info.name = utf8;
        stats.info.estimatedDuration = 55.5;
        stats.info.iterations = 31;
        stats.info.samples = 1000;
        stats.info.resamples = 37;
        stats.info.clockResolution = 0.125;
        stats.info.clockCost = 0.25;
        for ( int i = 0; i < 1000; ++i ) {
            stats.samples.push_back(
                Benchmark::FDuration( static_cast<double>( i + 1 ) * 0.25 ) );
        }
        stats.mean.point = Benchmark::FDuration( 12.5 );
        stats.mean.lower_bound = Benchmark::FDuration( 11.5 );
        stats.mean.upper_bound = Benchmark::FDuration( 13.5 );
        stats.mean.confidence_interval = 0.95;
        stats.standardDeviation.point = Benchmark::FDuration( 1.5 );
        stats.standardDeviation.lower_bound = Benchmark::FDuration( 1.25 );
        stats.standardDeviation.upper_bound = Benchmark::FDuration( 1.75 );
        stats.standardDeviation.confidence_interval = 0.9;
        stats.outliers.samples_seen = 1000;
        stats.outliers.low_severe = 1;
        stats.outliers.low_mild = 2;
        stats.outliers.high_mild = 3;
        stats.outliers.high_severe = 4;
        stats.outlierVariance = 0.125;

        RecordedEvent decoded = pmDecodeEvent( MessageType::BenchmarkEnded,
                                               encodeBenchmarkEnded( stats ) );
        REQUIRE( decoded.benchmarkStats.info.name == utf8 );
        REQUIRE( decoded.benchmarkStats.info.estimatedDuration ==
                 Catch::Approx( 55.5 ) );
        REQUIRE( decoded.benchmarkStats.info.iterations == 31 );
        REQUIRE( decoded.benchmarkStats.info.samples == 1000 );
        REQUIRE( decoded.benchmarkStats.info.resamples == 37 );
        REQUIRE( decoded.benchmarkStats.info.clockResolution ==
                 Catch::Approx( 0.125 ) );
        REQUIRE( decoded.benchmarkStats.info.clockCost ==
                 Catch::Approx( 0.25 ) );
        REQUIRE( decoded.benchmarkStats.samplesNs.size() == 1000 );
        REQUIRE( decoded.benchmarkStats.samplesNs[0] == Catch::Approx( 0.25 ) );
        REQUIRE( decoded.benchmarkStats.samplesNs[500] ==
                 Catch::Approx( 501 * 0.25 ) );
        REQUIRE( decoded.benchmarkStats.samplesNs[999] ==
                 Catch::Approx( 1000 * 0.25 ) );
        REQUIRE( decoded.benchmarkStats.mean.point == Catch::Approx( 12.5 ) );
        REQUIRE( decoded.benchmarkStats.mean.lowerBound ==
                 Catch::Approx( 11.5 ) );
        REQUIRE( decoded.benchmarkStats.mean.upperBound ==
                 Catch::Approx( 13.5 ) );
        REQUIRE( decoded.benchmarkStats.mean.confidenceInterval ==
                 Catch::Approx( 0.95 ) );
        REQUIRE( decoded.benchmarkStats.standardDeviation.point ==
                 Catch::Approx( 1.5 ) );
        REQUIRE( decoded.benchmarkStats.standardDeviation.lowerBound ==
                 Catch::Approx( 1.25 ) );
        REQUIRE( decoded.benchmarkStats.standardDeviation.upperBound ==
                 Catch::Approx( 1.75 ) );
        REQUIRE( decoded.benchmarkStats.standardDeviation.confidenceInterval ==
                 Catch::Approx( 0.9 ) );
        REQUIRE( decoded.benchmarkStats.outliers[0] == 1000 );
        REQUIRE( decoded.benchmarkStats.outliers[1] == 1 );
        REQUIRE( decoded.benchmarkStats.outliers[2] == 2 );
        REQUIRE( decoded.benchmarkStats.outliers[3] == 3 );
        REQUIRE( decoded.benchmarkStats.outliers[4] == 4 );
        REQUIRE( decoded.benchmarkStats.outlierVariance ==
                 Catch::Approx( 0.125 ) );
    }

    SECTION( "BenchmarkFailed" ) {
        RecordedEvent decoded =
            pmDecodeEvent( MessageType::BenchmarkFailed,
                           encodeBenchmarkFailed( StringRef( embedded ) ) );
        REQUIRE( decoded.text == embedded );
    }

    SECTION( "FatalErrorEncountered" ) {
        RecordedEvent decoded = pmDecodeEvent(
            MessageType::FatalErrorEncountered,
            encodeFatalErrorEncountered( StringRef( embedded ) ) );
        REQUIRE( decoded.text == embedded );
    }
}

TEST_CASE( "Control message codec round-trips every message type",
           "[parallel][messages][approvals]" ) {
    std::uint64_t const maxU64 = std::numeric_limits<std::uint64_t>::max();
    std::string const embedded = pmEmbeddedString();
    std::string const utf8 = pmUtf8String();

    SECTION( "Hello" ) {
        HelloMessage hello;
        hello.pid = maxU64;
        hello.registryFingerprint = 0x123456789abcdef0ull;
        hello.testCount = maxU64 - 1;
        HelloMessage decoded;
        std::string error;
        REQUIRE( decode( encode( hello ), decoded, error ) );
        REQUIRE( error.empty() );
        REQUIRE( decoded.pid == hello.pid );
        REQUIRE( decoded.registryFingerprint == hello.registryFingerprint );
        REQUIRE( decoded.testCount == hello.testCount );
    }

    SECTION( "Welcome" ) {
        WelcomeMessage welcome;
        welcome.rngSeed = 0xdeadbeefu;
        welcome.noThrow = true;
        welcome.showSuccessfulTests = true;
        welcome.shouldDebugBreak = true;
        welcome.showInvisibles = true;
        welcome.warnings = 0x7u;
        welcome.skipBenchmarks = true;
        welcome.benchmarkNoAnalysis = true;
        welcome.benchmarkSamples = 123;
        welcome.benchmarkResamples = 456;
        welcome.benchmarkConfidenceInterval = 0.87;
        welcome.benchmarkWarmupTime = -789;
        welcome.pathFilters.emplace_back( PathFilter::For::Section, utf8 );
        welcome.pathFilters.emplace_back( PathFilter::For::Generator,
                                          embedded );
        welcome.useNewPathFilteringBehaviour = true;
        welcome.prefs.shouldRedirectStdOut = true;
        welcome.prefs.shouldReportAllAssertions = true;
        welcome.prefs.shouldReportAllAssertionStarts = true;

        WelcomeMessage decoded;
        std::string error;
        REQUIRE( decode( encode( welcome ), decoded, error ) );
        REQUIRE( error.empty() );
        REQUIRE( decoded.rngSeed == welcome.rngSeed );
        REQUIRE( decoded.noThrow == welcome.noThrow );
        REQUIRE( decoded.showSuccessfulTests == welcome.showSuccessfulTests );
        REQUIRE( decoded.shouldDebugBreak == welcome.shouldDebugBreak );
        REQUIRE( decoded.showInvisibles == welcome.showInvisibles );
        REQUIRE( decoded.warnings == welcome.warnings );
        REQUIRE( decoded.skipBenchmarks == welcome.skipBenchmarks );
        REQUIRE( decoded.benchmarkNoAnalysis == welcome.benchmarkNoAnalysis );
        REQUIRE( decoded.benchmarkSamples == welcome.benchmarkSamples );
        REQUIRE( decoded.benchmarkResamples == welcome.benchmarkResamples );
        REQUIRE( decoded.benchmarkConfidenceInterval ==
                 Catch::Approx( welcome.benchmarkConfidenceInterval ) );
        REQUIRE( decoded.benchmarkWarmupTime == welcome.benchmarkWarmupTime );
        REQUIRE( decoded.pathFilters.size() == 2 );
        REQUIRE( decoded.pathFilters[0].type == PathFilter::For::Section );
        REQUIRE( decoded.pathFilters[0].filter == utf8 );
        REQUIRE( decoded.pathFilters[1].type == PathFilter::For::Generator );
        REQUIRE( decoded.pathFilters[1].filter == embedded );
        REQUIRE( decoded.useNewPathFilteringBehaviour ==
                 welcome.useNewPathFilteringBehaviour );
        REQUIRE( decoded.prefs.shouldRedirectStdOut ==
                 welcome.prefs.shouldRedirectStdOut );
        REQUIRE( decoded.prefs.shouldReportAllAssertions ==
                 welcome.prefs.shouldReportAllAssertions );
        REQUIRE( decoded.prefs.shouldReportAllAssertionStarts ==
                 welcome.prefs.shouldReportAllAssertionStarts );
    }

    SECTION( "Run" ) {
        RunMessage run;
        run.registryIndex = maxU64;
        run.testName = embedded;
        RunMessage decoded;
        std::string error;
        REQUIRE( decode( encode( run ), decoded, error ) );
        REQUIRE( error.empty() );
        REQUIRE( decoded.registryIndex == run.registryIndex );
        REQUIRE( decoded.testName == embedded );
    }

    SECTION( "TestEnd" ) {
        TestEndMessage testEnd;
        testEnd.registryIndex = maxU64;
        testEnd.runTotals = pmMaxTotals( maxU64, maxU64 - 40 );
        TestEndMessage decoded;
        std::string error;
        REQUIRE( decode( encode( testEnd ), decoded, error ) );
        REQUIRE( error.empty() );
        REQUIRE( decoded.registryIndex == testEnd.registryIndex );
        pmCheckTotals( decoded.runTotals, testEnd.runTotals );
    }

    SECTION( "WorkerError" ) {
        WorkerErrorMessage workerError;
        workerError.text = embedded;
        WorkerErrorMessage decoded;
        std::string error;
        REQUIRE( decode( encode( workerError ), decoded, error ) );
        REQUIRE( error.empty() );
        REQUIRE( decoded.text == embedded );

        WorkerErrorMessage emptyError;
        REQUIRE( decode( encode( emptyError ), decoded, error ) );
        REQUIRE( decoded.text.empty() );
    }
}

TEST_CASE( "Welcome make and apply round-trip every field",
           "[parallel][messages][approvals]" ) {
    std::string const embedded = pmEmbeddedString();
    ConfigData data;
    data.abortAfter = 7;
    data.rngSeed = 987654321u;
    data.noThrow = true;
    data.showSuccessfulTests = true;
    data.shouldDebugBreak = true;
    data.showInvisibles = true;
    data.warnings = static_cast<WarnAbout::What>(
        static_cast<unsigned int>( WarnAbout::NoAssertions ) |
        static_cast<unsigned int>( WarnAbout::UnmatchedTestSpec ) |
        static_cast<unsigned int>( WarnAbout::InfiniteGenerator ) );
    data.skipBenchmarks = true;
    data.benchmarkNoAnalysis = true;
    data.benchmarkSamples = 123;
    data.benchmarkResamples = 456;
    data.benchmarkConfidenceInterval = 0.87;
    data.benchmarkWarmupTime = 789;
    data.pathFilters.emplace_back( PathFilter::For::Section, "sec/*" );
    data.pathFilters.emplace_back( PathFilter::For::Generator, embedded );
    data.useNewPathFilteringBehaviour = true;

    Config config( data );
    ReporterPreferences prefs;
    prefs.shouldRedirectStdOut = true;
    prefs.shouldReportAllAssertions = true;
    prefs.shouldReportAllAssertionStarts = true;

    WelcomeMessage const welcome = makeWelcome( config, prefs );
    REQUIRE( welcome.rngSeed == data.rngSeed );
    REQUIRE( welcome.noThrow == data.noThrow );
    REQUIRE( welcome.showSuccessfulTests == data.showSuccessfulTests );
    REQUIRE( welcome.shouldDebugBreak == data.shouldDebugBreak );
    REQUIRE( welcome.showInvisibles == data.showInvisibles );
    REQUIRE( welcome.warnings == static_cast<std::uint32_t>( data.warnings ) );
    REQUIRE( welcome.skipBenchmarks == data.skipBenchmarks );
    REQUIRE( welcome.benchmarkNoAnalysis == data.benchmarkNoAnalysis );
    REQUIRE( welcome.benchmarkSamples == data.benchmarkSamples );
    REQUIRE( welcome.benchmarkResamples == data.benchmarkResamples );
    REQUIRE( welcome.benchmarkConfidenceInterval ==
             Catch::Approx( data.benchmarkConfidenceInterval ) );
    REQUIRE( welcome.benchmarkWarmupTime == data.benchmarkWarmupTime );
    REQUIRE( welcome.pathFilters.size() == 2 );
    REQUIRE( welcome.pathFilters[0].type == PathFilter::For::Section );
    REQUIRE( welcome.pathFilters[0].filter == "sec/*" );
    REQUIRE( welcome.pathFilters[1].type == PathFilter::For::Generator );
    REQUIRE( welcome.pathFilters[1].filter == embedded );
    REQUIRE( welcome.useNewPathFilteringBehaviour ==
             data.useNewPathFilteringBehaviour );
    REQUIRE( welcome.prefs.shouldRedirectStdOut == prefs.shouldRedirectStdOut );
    REQUIRE( welcome.prefs.shouldReportAllAssertions ==
             prefs.shouldReportAllAssertions );
    REQUIRE( welcome.prefs.shouldReportAllAssertionStarts ==
             prefs.shouldReportAllAssertionStarts );

    WelcomeMessage decoded;
    std::string error;
    REQUIRE( decode( encode( welcome ), decoded, error ) );
    REQUIRE( error.empty() );

    ConfigData target;
    target.abortAfter = 9;
    target.rngSeed = 1;
    target.noThrow = false;
    target.showSuccessfulTests = false;
    target.shouldDebugBreak = false;
    target.showInvisibles = false;
    target.warnings = WarnAbout::Nothing;
    target.skipBenchmarks = false;
    target.benchmarkNoAnalysis = false;
    target.benchmarkSamples = 1;
    target.benchmarkResamples = 1;
    target.benchmarkConfidenceInterval = 0.5;
    target.benchmarkWarmupTime = 1;
    target.useNewPathFilteringBehaviour = false;

    applyWelcome( decoded, target );
    REQUIRE( target.abortAfter == -1 );
    REQUIRE( target.rngSeed == data.rngSeed );
    REQUIRE( target.noThrow == data.noThrow );
    REQUIRE( target.showSuccessfulTests == data.showSuccessfulTests );
    REQUIRE( target.shouldDebugBreak == data.shouldDebugBreak );
    REQUIRE( target.showInvisibles == data.showInvisibles );
    REQUIRE( target.warnings == data.warnings );
    REQUIRE( target.skipBenchmarks == data.skipBenchmarks );
    REQUIRE( target.benchmarkNoAnalysis == data.benchmarkNoAnalysis );
    REQUIRE( target.benchmarkSamples == data.benchmarkSamples );
    REQUIRE( target.benchmarkResamples == data.benchmarkResamples );
    REQUIRE( target.benchmarkConfidenceInterval ==
             Catch::Approx( data.benchmarkConfidenceInterval ) );
    REQUIRE( target.benchmarkWarmupTime == data.benchmarkWarmupTime );
    REQUIRE( target.pathFilters.size() == 2 );
    REQUIRE( target.pathFilters[0].type == PathFilter::For::Section );
    REQUIRE( target.pathFilters[0].filter == "sec/*" );
    REQUIRE( target.pathFilters[1].type == PathFilter::For::Generator );
    REQUIRE( target.pathFilters[1].filter == embedded );
    REQUIRE( target.useNewPathFilteringBehaviour ==
             data.useNewPathFilteringBehaviour );
}

TEST_CASE( "Message decoders reject invalid input",
           "[parallel][messages][approvals]" ) {
    SECTION( "Non-event message type" ) {
        RecordedEvent decoded;
        std::string error;
        Message const msg{ MessageType::Hello, encode( HelloMessage{} ) };
        REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Invalid result disposition flags" ) {
        PayloadWriter writer;
        writer.string( "CHECK" );
        pmWriteSourceLine( writer, "file.cpp", 1 );
        writer.string( "expr" );
        writer.u32( 0x10u );
        Message const msg{ MessageType::AssertionStarting, writer.release() };
        RecordedEvent decoded;
        std::string error;
        REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Invalid ResultWas::OfType value" ) {
        PayloadWriter writer;
        pmWriteAssertionInfo( writer );
        writer.i32( 3 );
        Message const msg{ MessageType::AssertionEnded, writer.release() };
        RecordedEvent decoded;
        std::string error;
        REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Invalid MessageInfo result type" ) {
        PayloadWriter writer;
        pmWriteAssertionInfo( writer );
        writer.i32( ResultWas::Ok );
        writer.string( "" );
        writer.boolean( false );
        writer.string( "" );
        writer.u32( 1 );
        writer.string( "CAPTURE" );
        writer.string( "msg" );
        pmWriteSourceLine( writer, "file.cpp", 2 );
        writer.i32( 999 );
        writer.u32( 0 );
        Message const msg{ MessageType::AssertionEnded, writer.release() };
        RecordedEvent decoded;
        std::string error;
        REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Invalid PathFilter::For value" ) {
        PayloadWriter writer;
        pmWriteWelcomePrefix( writer );
        writer.u32( 1 );
        writer.u8( 2 );
        writer.string( "" );
        writer.boolean( false );
        writer.boolean( false );
        writer.boolean( false );
        writer.boolean( false );
        WelcomeMessage decoded;
        std::string error;
        REQUIRE_FALSE( decode( writer.release(), decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Invalid boolean value" ) {
        WelcomeMessage welcome;
        std::string payload = encode( welcome );
        REQUIRE( payload.size() > 4 );
        payload[4] = '\x02';
        WelcomeMessage decoded;
        std::string error;
        REQUIRE_FALSE( decode( payload, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Trailing bytes are rejected" ) {
        HelloMessage hello;
        std::string payload = encode( hello );
        payload.push_back( '\0' );
        HelloMessage decoded;
        std::string error;
        REQUIRE_FALSE( decode( payload, decoded, error ) );
        REQUIRE( error.find( "trailing" ) != std::string::npos );

        RecordedEvent decodedEvent;
        std::string const eventPayload = encodeTestCasePartialStarting( 3 );
        Message message{ MessageType::TestCasePartialStarting,
                         eventPayload + std::string( 1, '\0' ) };
        REQUIRE_FALSE( decodeEvent( message, decodedEvent, error ) );
        REQUIRE( error.find( "trailing" ) != std::string::npos );
    }

    SECTION( "Vector counts are bounded before allocation" ) {
        {
            PayloadWriter writer;
            pmWriteAssertionInfo( writer );
            writer.i32( ResultWas::Ok );
            writer.string( "" );
            writer.boolean( false );
            writer.string( "" );
            writer.u32( 0xFFFFFFFFu );
            Message const msg{ MessageType::AssertionEnded, writer.release() };
            RecordedEvent decoded;
            std::string error;
            REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
            REQUIRE_FALSE( error.empty() );
        }
        {
            PayloadWriter writer;
            pmWriteWelcomePrefix( writer );
            writer.u32( 0xFFFFFFFFu );
            WelcomeMessage decoded;
            std::string error;
            REQUIRE_FALSE( decode( writer.release(), decoded, error ) );
            REQUIRE_FALSE( error.empty() );
        }
        {
            PayloadWriter writer;
            pmWriteBenchmarkInfo( writer );
            writer.u32( 0xFFFFFFFFu );
            Message const msg{ MessageType::BenchmarkEnded, writer.release() };
            RecordedEvent decoded;
            std::string error;
            REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
            REQUIRE_FALSE( error.empty() );
        }
    }

    SECTION( "Vector counts are bounded against remaining bytes" ) {
        {
            PayloadWriter writer;
            pmWriteAssertionInfo( writer );
            writer.i32( ResultWas::Ok );
            writer.string( "" );
            writer.boolean( false );
            writer.string( "" );
            writer.u32( 2 );
            Message const msg{ MessageType::AssertionEnded, writer.release() };
            RecordedEvent decoded;
            std::string error;
            REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
            REQUIRE( error.find( "info count exceeds payload" ) !=
                     std::string::npos );
        }
        {
            PayloadWriter writer;
            pmWriteWelcomePrefix( writer );
            writer.u32( 8 );
            WelcomeMessage decoded;
            std::string error;
            REQUIRE_FALSE( decode( writer.release(), decoded, error ) );
            REQUIRE( error.find( "path filter count exceeds payload" ) !=
                     std::string::npos );
        }
        {
            PayloadWriter writer;
            pmWriteBenchmarkInfo( writer );
            writer.u32( 6 );
            Message const msg{ MessageType::BenchmarkEnded, writer.release() };
            RecordedEvent decoded;
            std::string error;
            REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
            REQUIRE( error.find( "benchmark sample count exceeds payload" ) !=
                     std::string::npos );
        }
    }

    SECTION( "Truncation is rejected at every byte offset" ) {
        WelcomeMessage welcome;
        welcome.rngSeed = 42;
        welcome.noThrow = true;
        welcome.benchmarkSamples = 7;
        welcome.pathFilters.emplace_back( PathFilter::For::Section, "a/*" );
        welcome.pathFilters.emplace_back( PathFilter::For::Generator,
                                          pmUtf8String() );
        welcome.prefs.shouldRedirectStdOut = true;
        std::string const payload = encode( welcome );
        for ( std::size_t length = 0; length < payload.size(); ++length ) {
            WelcomeMessage decoded;
            std::string error;
            REQUIRE_FALSE(
                decode( StringRef( payload.data(), length ), decoded, error ) );
            REQUIRE_FALSE( error.empty() );
        }
        {
            WelcomeMessage decoded;
            std::string error;
            REQUIRE( decode( payload, decoded, error ) );
        }

        std::string const macro = "REQUIRE";
        std::string const expression = "a == b";
        std::string const file = "trunc.cpp";
        AssertionInfo info = pmMakeAssertionInfo(
            macro, file.c_str(), 11, expression, ResultDisposition::Normal );
        AssertionResultData data( ResultWas::Info, LazyExpression( false ) );
        data.message = "msg";
        AssertionResult result( info, CATCH_MOVE( data ) );
        MessageInfo messageInfo( StringRef( "CAPTURE" ),
                                 SourceLineInfo( "trunc.cpp", 12 ),
                                 ResultWas::Info );
        messageInfo.message = "captured";
        messageInfo.sequence = 5;
        Totals const totals = pmMaxTotals( 3, 4 );
        AssertionStats stats( result, { messageInfo }, totals );
        std::string const eventPayload = encodeAssertionEnded( stats );
        for ( std::size_t length = 0; length < eventPayload.size(); ++length ) {
            RecordedEvent decoded;
            std::string error;
            Message const msg{ MessageType::AssertionEnded,
                               std::string( eventPayload.data(), length ) };
            REQUIRE_FALSE( decodeEvent( msg, decoded, error ) );
            REQUIRE_FALSE( error.empty() );
        }
        {
            RecordedEvent decoded;
            std::string error;
            Message const msg{ MessageType::AssertionEnded, eventPayload };
            REQUIRE( decodeEvent( msg, decoded, error ) );
        }
    }
}

TEST_CASE( "Message decoders survive mutated valid payloads",
           "[parallel][messages][approvals]" ) {
    using Catch::SimplePcg32;

    std::vector<PmFuzzSample> samples;
    auto addEvent = [&samples]( MessageType type, std::string payload ) {
        samples.push_back( PmFuzzSample{ true, type, CATCH_MOVE( payload ) } );
    };
    auto addControl = [&samples]( MessageType type, std::string payload ) {
        samples.push_back( PmFuzzSample{ false, type, CATCH_MOVE( payload ) } );
    };

    addEvent( MessageType::TestCaseStarting, encodeTestCaseStarting() );
    addEvent( MessageType::TestCasePartialStarting,
              encodeTestCasePartialStarting( 7 ) );
    addEvent( MessageType::SectionStarting,
              encodeSectionStarting( SectionInfo(
                  SourceLineInfo( "fuzz.cpp", 12 ), "section" ) ) );

    std::string const macro = "REQUIRE";
    std::string const expression = "lhs == rhs";
    std::string const file = "fuzz.cpp";
    AssertionInfo assertionInfo = pmMakeAssertionInfo(
        macro, file.c_str(), 13, expression, ResultDisposition::Normal );
    addEvent( MessageType::AssertionStarting,
              encodeAssertionStarting( assertionInfo ) );

    {
        AssertionResultData data( ResultWas::ExpressionFailed,
                                  LazyExpression( false ) );
        data.message = "message";
        data.reconstructedExpression = "expanded";
        AssertionResult result( assertionInfo, CATCH_MOVE( data ) );
        std::vector<MessageInfo> messages;
        MessageInfo messageInfo( StringRef( "CAPTURE" ),
                                 SourceLineInfo( "fuzz.cpp", 14 ),
                                 ResultWas::Info );
        messageInfo.message = "captured";
        messageInfo.sequence = 9;
        messages.push_back( messageInfo );
        AssertionStats stats( result, messages, pmMaxTotals( 2, 1 ) );
        addEvent( MessageType::AssertionEnded, encodeAssertionEnded( stats ) );
    }

    {
        SectionStats stats(
            SectionInfo( SourceLineInfo( "fuzz.cpp", 12 ), "section" ),
            pmMaxCounts( 3 ),
            0.5,
            false );
        addEvent( MessageType::SectionEnded, encodeSectionEnded( stats ) );
    }

    TestCaseInfo testInfo(
        StringRef(),
        NameAndTags{ StringRef( "fuzz-case" ), StringRef( "[fuzz]" ) },
        SourceLineInfo( "fuzz.cpp", 1 ) );
    {
        TestCaseStats stats( testInfo,
                             pmMaxTotals( 2, 1 ),
                             std::string( "out" ),
                             std::string( "err" ),
                             false );
        addEvent( MessageType::TestCasePartialEnded,
                  encodeTestCasePartialEnded( stats, 2 ) );
        addEvent( MessageType::TestCaseEnded, encodeTestCaseEnded( stats ) );
    }

    addEvent( MessageType::BenchmarkPreparing,
              encodeBenchmarkPreparing( StringRef( "bench" ) ) );
    {
        BenchmarkInfo info;
        info.name = "bench";
        info.estimatedDuration = 1.5;
        info.iterations = 3;
        info.samples = 4;
        info.resamples = 5;
        info.clockResolution = 0.25;
        info.clockCost = 0.125;
        addEvent( MessageType::BenchmarkStarting,
                  encodeBenchmarkStarting( info ) );
    }
    {
        BenchmarkStats<> stats;
        stats.info.name = "bench";
        stats.info.estimatedDuration = 1.5;
        stats.info.iterations = 3;
        stats.info.samples = 2;
        stats.info.resamples = 4;
        stats.info.clockResolution = 0.25;
        stats.info.clockCost = 0.125;
        stats.samples.emplace_back( 1.0 );
        stats.samples.emplace_back( 2.0 );
        stats.mean = { Benchmark::FDuration( 1.5 ),
                       Benchmark::FDuration( 1.0 ),
                       Benchmark::FDuration( 2.0 ),
                       0.95 };
        stats.standardDeviation = { Benchmark::FDuration( 0.5 ),
                                    Benchmark::FDuration( 0.25 ),
                                    Benchmark::FDuration( 0.75 ),
                                    0.9 };
        stats.outliers.samples_seen = 2;
        stats.outlierVariance = 0.1;
        addEvent( MessageType::BenchmarkEnded, encodeBenchmarkEnded( stats ) );
    }
    addEvent( MessageType::BenchmarkFailed,
              encodeBenchmarkFailed( StringRef( "bench failed" ) ) );
    addEvent( MessageType::FatalErrorEncountered,
              encodeFatalErrorEncountered( StringRef( "fatal" ) ) );

    {
        HelloMessage hello;
        hello.pid = 11;
        hello.registryFingerprint = 22;
        hello.testCount = 33;
        addControl( MessageType::Hello, encode( hello ) );
    }
    {
        WelcomeMessage welcome;
        welcome.rngSeed = 7;
        welcome.noThrow = true;
        welcome.benchmarkSamples = 11;
        welcome.benchmarkResamples = 13;
        welcome.benchmarkConfidenceInterval = 0.95;
        welcome.benchmarkWarmupTime = 100;
        welcome.pathFilters.emplace_back( PathFilter::For::Section, "a/*" );
        welcome.prefs.shouldRedirectStdOut = true;
        addControl( MessageType::Welcome, encode( welcome ) );
    }
    {
        RunMessage run;
        run.registryIndex = 3;
        run.testName = "fuzz-case";
        addControl( MessageType::Run, encode( run ) );
    }
    {
        TestEndMessage testEnd;
        testEnd.registryIndex = 3;
        testEnd.runTotals = pmMaxTotals( 2, 1 );
        addControl( MessageType::TestEnd, encode( testEnd ) );
    }
    {
        WorkerErrorMessage workerError;
        workerError.text = "worker failure";
        addControl( MessageType::WorkerError, encode( workerError ) );
    }

    SimplePcg32 rng( 0xF022u );
    auto nextRandom = [&rng]( std::uint32_t bound ) -> std::uint32_t {
        return bound == 0 ? 0 : rng() % bound;
    };

    constexpr int iterations = 4000;
    for ( int iteration = 0; iteration < iterations; ++iteration ) {
        PmFuzzSample const& sample =
            samples[nextRandom( static_cast<std::uint32_t>( samples.size() ) )];
        std::string mutated = sample.payload;
        std::uint32_t const mutation = nextRandom( 3 );
        if ( mutation == 0 ) {
            std::uint32_t const newSize =
                nextRandom( static_cast<std::uint32_t>( mutated.size() + 1 ) );
            mutated.resize( newSize );
        } else if ( mutation == 1 ) {
            if ( !mutated.empty() ) {
                std::uint32_t const flips = 1 + nextRandom( 4 );
                for ( std::uint32_t f = 0; f < flips; ++f ) {
                    std::uint32_t const pos = nextRandom(
                        static_cast<std::uint32_t>( mutated.size() ) );
                    auto const bit =
                        static_cast<std::uint8_t>( 1u << nextRandom( 8 ) );
                    mutated[pos] = static_cast<char>(
                        static_cast<std::uint8_t>( mutated[pos] ) ^ bit );
                }
            }
        } else {
            std::uint32_t const extra = 1 + nextRandom( 8 );
            for ( std::uint32_t i = 0; i < extra; ++i ) {
                mutated.push_back( static_cast<char>( nextRandom( 256 ) ) );
            }
        }

        std::string error;
        bool const ok = pmDecodeAny( sample, mutated, error );
        if ( ok ) {
            REQUIRE( error.empty() );
            std::string extended = mutated;
            extended.push_back( '\0' );
            std::string trailingError;
            REQUIRE_FALSE( pmDecodeAny( sample, extended, trailingError ) );
            REQUIRE_FALSE( trailingError.empty() );
        } else {
            REQUIRE_FALSE( error.empty() );
        }
    }
}

TEST_CASE( "Message decoders handle non-finite doubles",
           "[parallel][messages][approvals]" ) {
    double const nan = std::numeric_limits<double>::quiet_NaN();
    double const inf = std::numeric_limits<double>::infinity();

    SECTION( "SectionEnded duration is still rejected" ) {
        SectionStats stats(
            SectionInfo( SourceLineInfo( "section.cpp", 1 ), "section" ),
            Counts{},
            nan,
            false );
        RecordedEvent decoded;
        std::string error;
        REQUIRE_FALSE( decodeEvent(
            Message{ MessageType::SectionEnded, encodeSectionEnded( stats ) },
            decoded,
            error ) );
        REQUIRE( error.find( "non-finite" ) != std::string::npos );
    }

    SECTION( "Welcome benchmark confidence interval is still rejected" ) {
        WelcomeMessage welcome;
        welcome.benchmarkConfidenceInterval = inf;
        WelcomeMessage decoded;
        std::string error;
        REQUIRE_FALSE( decode( encode( welcome ), decoded, error ) );
        REQUIRE( error.find( "non-finite" ) != std::string::npos );
    }

    SECTION( "Strict f64 rejects non-finite while permissive reader accepts" ) {
        PayloadWriter writer;
        writer.f64( nan );
        writer.f64( inf );
        writer.f64( -inf );
        std::string const payload = writer.release();

        PayloadReader strictReader( payload );
        double value = 0;
        REQUIRE_FALSE( strictReader.f64( value ) );
        REQUIRE_FALSE( strictReader.ok() );
        REQUIRE( strictReader.error().find( "non-finite" ) !=
                 std::string::npos );

        PayloadReader permissiveReader( payload );
        double first = 0;
        double second = 0;
        double third = 0;
        REQUIRE( permissiveReader.f64AllowNonFinite( first ) );
        REQUIRE( std::isnan( first ) );
        REQUIRE( permissiveReader.f64AllowNonFinite( second ) );
        REQUIRE( std::isinf( second ) );
        REQUIRE( second > 0 );
        REQUIRE( permissiveReader.f64AllowNonFinite( third ) );
        REQUIRE( std::isinf( third ) );
        REQUIRE( third < 0 );
        REQUIRE( permissiveReader.ok() );
        REQUIRE( permissiveReader.atEnd() );
    }

    SECTION( "BenchmarkStarting settings allow non-finite values" ) {
        BenchmarkInfo info;
        info.name = "bench";
        info.estimatedDuration = nan;
        info.clockResolution = inf;
        info.clockCost = -inf;
        RecordedEvent decoded;
        std::string error;
        REQUIRE( decodeEvent( Message{ MessageType::BenchmarkStarting,
                                       encodeBenchmarkStarting( info ) },
                              decoded,
                              error ) );
        REQUIRE( error.empty() );
        REQUIRE( std::isnan( decoded.benchmarkInfo.estimatedDuration ) );
        REQUIRE( std::isinf( decoded.benchmarkInfo.clockResolution ) );
        REQUIRE( decoded.benchmarkInfo.clockResolution > 0 );
        REQUIRE( std::isinf( decoded.benchmarkInfo.clockCost ) );
        REQUIRE( decoded.benchmarkInfo.clockCost < 0 );
    }

    SECTION( "BenchmarkEnded sample and statistics allow non-finite values" ) {
        BenchmarkStats<> stats;
        stats.info.name = "bench";
        stats.info.estimatedDuration = nan;
        stats.info.clockResolution = inf;
        stats.info.clockCost = 0.1;
        stats.samples.emplace_back( nan );
        stats.samples.emplace_back( inf );
        stats.mean.point = Benchmark::FDuration( nan );
        stats.mean.lower_bound = Benchmark::FDuration( -inf );
        stats.mean.upper_bound = Benchmark::FDuration( inf );
        stats.mean.confidence_interval = nan;
        stats.standardDeviation.point = Benchmark::FDuration( nan );
        stats.standardDeviation.lower_bound = Benchmark::FDuration( nan );
        stats.standardDeviation.upper_bound = Benchmark::FDuration( inf );
        stats.standardDeviation.confidence_interval = nan;
        stats.outlierVariance = nan;

        RecordedEvent decoded;
        std::string error;
        REQUIRE( decodeEvent( Message{ MessageType::BenchmarkEnded,
                                       encodeBenchmarkEnded( stats ) },
                              decoded,
                              error ) );
        REQUIRE( error.empty() );
        REQUIRE( std::isnan( decoded.benchmarkStats.info.estimatedDuration ) );
        REQUIRE( std::isinf( decoded.benchmarkStats.info.clockResolution ) );
        REQUIRE( decoded.benchmarkStats.samplesNs.size() == 2 );
        REQUIRE( std::isnan( decoded.benchmarkStats.samplesNs[0] ) );
        REQUIRE( std::isinf( decoded.benchmarkStats.samplesNs[1] ) );
        REQUIRE( std::isnan( decoded.benchmarkStats.mean.point ) );
        REQUIRE( std::isinf( decoded.benchmarkStats.mean.lowerBound ) );
        REQUIRE( decoded.benchmarkStats.mean.lowerBound < 0 );
        REQUIRE( std::isinf( decoded.benchmarkStats.mean.upperBound ) );
        REQUIRE( std::isnan( decoded.benchmarkStats.mean.confidenceInterval ) );
        REQUIRE( std::isnan( decoded.benchmarkStats.standardDeviation.point ) );
        REQUIRE(
            std::isnan( decoded.benchmarkStats.standardDeviation.lowerBound ) );
        REQUIRE(
            std::isinf( decoded.benchmarkStats.standardDeviation.upperBound ) );
        REQUIRE( std::isnan(
            decoded.benchmarkStats.standardDeviation.confidenceInterval ) );
        REQUIRE( std::isnan( decoded.benchmarkStats.outlierVariance ) );
    }
}

TEST_CASE( "Message decoders bound reserves for huge counts",
           "[parallel][messages][approvals]" ) {
    SECTION( "AssertionEnded info message count" ) {
        PayloadWriter writer;
        pmWriteAssertionInfo( writer );
        writer.i32( ResultWas::Ok );
        writer.string( "" );
        writer.boolean( false );
        writer.string( "" );
        constexpr std::uint32_t infoCount = 100000;
        writer.u32( infoCount );
        writer.u32( 0xFFFFFFFFu );
        Message message{ MessageType::AssertionEnded, writer.release() };
        message.payload.append( static_cast<std::size_t>( infoCount ) * 28 - 4,
                                '\0' );
        RecordedEvent decoded;
        std::string error;
        REQUIRE_FALSE( decodeEvent( message, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "Welcome path filter count" ) {
        PayloadWriter writer;
        pmWriteWelcomePrefix( writer );
        constexpr std::uint32_t filterCount = 65536;
        writer.u32( filterCount );
        writer.u8( 2 );
        std::string payload = writer.release();
        payload.append( static_cast<std::size_t>( filterCount ) * 5 - 1, '\0' );
        WelcomeMessage decoded;
        std::string error;
        REQUIRE_FALSE( decode( payload, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }

    SECTION( "BenchmarkEnded sample count" ) {
        PayloadWriter writer;
        pmWriteBenchmarkInfo( writer );
        constexpr std::uint32_t sampleCount = 100000;
        writer.u32( sampleCount );
        writer.f64( std::numeric_limits<double>::quiet_NaN() );
        Message message{ MessageType::BenchmarkEnded, writer.release() };
        message.payload.append( static_cast<std::size_t>( sampleCount ) * 8 - 8,
                                '\0' );
        RecordedEvent decoded;
        std::string error;
        REQUIRE_FALSE( decodeEvent( message, decoded, error ) );
        REQUIRE_FALSE( error.empty() );
    }
}

#if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS ) && defined( UINTPTR_MAX ) && \
    UINTPTR_MAX > 0xffffffffu
TEST_CASE( "PayloadWriter rejects strings larger than u32",
           "[parallel][messages][approvals]" ) {
    PayloadWriter writer;
    StringRef const huge(
        "x",
        static_cast<std::size_t>( std::numeric_limits<std::uint32_t>::max() ) +
            1 );
    REQUIRE_THROWS( writer.string( huge ) );
}
#endif
