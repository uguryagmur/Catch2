
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_MESSAGES_HPP_INCLUDED
#define CATCH_PARALLEL_MESSAGES_HPP_INCLUDED

#include <catch2/benchmark/detail/catch_benchmark_stats.hpp>
#include <catch2/catch_assertion_info.hpp>
#include <catch2/catch_config.hpp>
#include <catch2/catch_section_info.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_path_filter.hpp>
#include <catch2/internal/catch_stringref.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            struct RecordedSourceLine {
                std::string file;
                std::uint64_t line = 0;
            };

            struct RecordedAssertionInfo {
                std::string macroName;
                RecordedSourceLine lineInfo;
                std::string capturedExpression;
                std::uint32_t resultDisposition = 0;
            };

            struct RecordedMessageInfo {
                std::string macroName;
                std::string message;
                RecordedSourceLine lineInfo;
                std::int32_t type = 0;
                std::uint32_t sequence = 0;
            };

            struct RecordedBenchmarkInfo {
                std::string name;
                double estimatedDuration = 0;
                std::int32_t iterations = 0;
                std::uint32_t samples = 0, resamples = 0;
                double clockResolution = 0, clockCost = 0;
            };

            struct RecordedEstimate {
                double point = 0, lowerBound = 0, upperBound = 0,
                       confidenceInterval = 0;
            };

            struct RecordedBenchmarkStats {
                RecordedBenchmarkInfo info;
                std::vector<double> samplesNs;
                RecordedEstimate mean, standardDeviation;
                std::int32_t outliers[5] = {};
                double outlierVariance = 0;
            };

            // One decoded event; only the fields belonging to its message type
            // are populated.
            struct RecordedEvent {
                MessageType type = MessageType::TestCaseStarting;
                std::uint64_t partNumber = 0;
                std::string text; // section name | benchmark name | error text
                RecordedSourceLine lineInfo; // section
                RecordedAssertionInfo assertionInfo;
                std::int32_t resultType = 0;
                std::string message;
                bool hasExpandedExpression = false;
                std::string expandedExpression;
                std::vector<RecordedMessageInfo> infoMessages;
                Totals totals;
                Counts sectionAssertions;
                double durationInSeconds = 0;
                bool missingAssertions = false;
                std::string stdOut, stdErr;
                bool aborting = false;
                RecordedBenchmarkInfo benchmarkInfo;
                RecordedBenchmarkStats benchmarkStats;
            };

            std::string encodeTestCaseStarting();
            std::string encodeTestCasePartialStarting( std::uint64_t part );
            std::string encodeSectionStarting( SectionInfo const& );
            std::string encodeAssertionStarting( AssertionInfo const& );
            std::string encodeAssertionEnded(
                AssertionStats const& ); // forces getExpandedExpression()
            std::string encodeSectionEnded( SectionStats const& );
            std::string encodeTestCasePartialEnded( TestCaseStats const&,
                                                    std::uint64_t part );
            std::string encodeTestCaseEnded( TestCaseStats const& );
            std::string encodeBenchmarkPreparing( StringRef name );
            std::string encodeBenchmarkStarting( BenchmarkInfo const& );
            std::string encodeBenchmarkEnded( BenchmarkStats<> const& );
            std::string encodeBenchmarkFailed( StringRef error );
            std::string encodeFatalErrorEncountered( StringRef error );
            // Structural errors, unknown enum values and non-finite section
            // durations or settings are reported as decode errors. Benchmark
            // statistics may legitimately be non-finite (for example a NaN
            // outlierVariance when all samples are identical).
            bool decodeEvent( Message const& msg,
                              RecordedEvent& out,
                              std::string& error );

            struct HelloMessage {
                std::uint64_t pid = 0;
                std::uint64_t registryFingerprint = 0;
                std::uint64_t testCount = 0;
            };

            struct WelcomeMessage {
                std::uint32_t rngSeed = 0;
                bool noThrow = false, showSuccessfulTests = false,
                     shouldDebugBreak = false, showInvisibles = false;
                std::uint32_t warnings = 0;
                bool skipBenchmarks = false, benchmarkNoAnalysis = false;
                std::uint32_t benchmarkSamples = 0, benchmarkResamples = 0;
                double benchmarkConfidenceInterval = 0;
                std::int64_t benchmarkWarmupTime = 0;
                std::vector<PathFilter> pathFilters;
                bool useNewPathFilteringBehaviour = false;
                ReporterPreferences prefs;
            };

            struct RunMessage {
                std::uint64_t registryIndex = 0;
                std::string testName;
            };

            struct TestEndMessage {
                std::uint64_t registryIndex = 0;
                Totals runTotals;
            };

            struct WorkerErrorMessage {
                std::string text;
            };

            std::string encode( HelloMessage const& );
            bool decode( StringRef, HelloMessage&, std::string& error );
            std::string encode( WelcomeMessage const& );
            bool decode( StringRef, WelcomeMessage&, std::string& error );
            std::string encode( RunMessage const& );
            bool decode( StringRef, RunMessage&, std::string& error );
            std::string encode( TestEndMessage const& );
            bool decode( StringRef, TestEndMessage&, std::string& error );
            std::string encode( WorkerErrorMessage const& );
            bool decode( StringRef, WorkerErrorMessage&, std::string& error );
            WelcomeMessage makeWelcome( Config const& config,
                                        ReporterPreferences const& prefs );
            void applyWelcome( WelcomeMessage const& welcome,
                               ConfigData& data ); // also sets abortAfter = -1
            // FNV-1a hash over the registry order and test case identity.
            std::uint64_t registryFingerprint(
                std::vector<TestCaseHandle> const& registrationOrder );
            // out[i] = index in registrationOrder (= getAllTests()) of
            // runList[i], matched by &handle.getTestCaseInfo() because
            // run-list handles are copies from getAllTestCasesSorted (never
            // use pointer arithmetic). Returns false with error ("test case
            // '<name>' is not in the test registry") if any entry is unknown.
            bool toRegistryIndices(
                std::vector<TestCaseHandle const*> const& runList,
                std::vector<TestCaseHandle> const& registrationOrder,
                std::vector<std::uint64_t>& out,
                std::string& error );

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_MESSAGES_HPP_INCLUDED
