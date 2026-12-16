
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/benchmark/detail/catch_benchmark_stats.hpp>
#include <catch2/catch_assertion_result.hpp>
#include <catch2/catch_section_info.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_run_info.hpp>
#include <catch2/internal/catch_compiler_capabilities.hpp>
#include <catch2/internal/catch_lazy_expr.hpp>
#include <catch2/internal/catch_message_info.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_replay.hpp>
#include <catch2/internal/catch_stdstreams.hpp>

#include <limits>
#include <ostream>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
                std::string parallelInternerKey( StringRef s ) {
                    if ( s.empty() ) { return std::string(); }
                    return std::string( s.data(), s.size() );
                }

                SourceLineInfo
                parallelReplaySourceLine( StringInterner& interner,
                                          RecordedSourceLine const& line ) {
                    // Wire line numbers are u64; clamp values that do not fit
                    // size_t instead of truncating them.
                    std::size_t const lineNumber =
                        line.line >
                                static_cast<std::uint64_t>(
                                    std::numeric_limits<std::size_t>::max() )
                            ? std::numeric_limits<std::size_t>::max()
                            : static_cast<std::size_t>( line.line );
                    return SourceLineInfo(
                        interner.internCString( StringRef( line.file ) ),
                        lineNumber );
                }

                AssertionInfo parallelReplayAssertionInfo(
                    StringInterner& interner,
                    RecordedAssertionInfo const& info ) {
                    return AssertionInfo{
                        interner.intern( StringRef( info.macroName ) ),
                        parallelReplaySourceLine( interner, info.lineInfo ),
                        interner.intern( StringRef( info.capturedExpression ) ),
                        static_cast<ResultDisposition::Flags>(
                            info.resultDisposition ) };
                }

                BenchmarkInfo parallelReplayBenchmarkInfo(
                    RecordedBenchmarkInfo const& recorded ) {
                    BenchmarkInfo info{};
                    info.name = recorded.name;
                    info.estimatedDuration = recorded.estimatedDuration;
                    info.iterations = static_cast<int>( recorded.iterations );
                    info.samples =
                        static_cast<unsigned int>( recorded.samples );
                    info.resamples =
                        static_cast<unsigned int>( recorded.resamples );
                    info.clockResolution = recorded.clockResolution;
                    info.clockCost = recorded.clockCost;
                    return info;
                }
            } // namespace

            StringRef StringInterner::intern( StringRef s ) {
                std::string const& stored =
                    *m_storage.insert( parallelInternerKey( s ) ).first;
                return StringRef( stored.data(), stored.size() );
            }

            char const* StringInterner::internCString( StringRef s ) {
                return m_storage.insert( parallelInternerKey( s ) )
                    .first->c_str();
            }

            std::size_t StringInterner::size() const {
                return m_storage.size();
            }

            ReplayEngine::ReplayEngine( IEventListenerPtr&& reporter,
                                        IConfig const& config ):
                m_reporter( CATCH_MOVE( reporter ) ), m_config( &config ) {}

            ReplayEngine::~ReplayEngine() {
                CATCH_TRY { runEnded(); }
                CATCH_CATCH_ALL {}
            }

            ReporterPreferences const&
            ReplayEngine::reporterPreferences() const {
                return m_reporter->getPreferences();
            }

            IEventListener& ReplayEngine::reporter() { return *m_reporter; }

            void ReplayEngine::setRunList(
                std::vector<TestCaseHandle const*> const& runList ) {
                m_runList = runList;
            }

            void ReplayEngine::runStarting() {
                if ( m_runStartingEmitted ) { return; }
                m_runStartingEmitted = true;
                m_reporter->testRunStarting( TestRunInfo( m_config->name() ) );
            }

            bool ReplayEngine::replay( TestCaseRecord&& record ) {
                if ( record.runIndex != m_nextRunIndex ||
                     record.runIndex >= m_runList.size() ||
                     !m_runList[record.runIndex] ) {
                    return false;
                }
                TestCaseInfo const& testInfo =
                    m_runList[record.runIndex]->getTestCaseInfo();

                if ( !record.rawStdOut.empty() ) {
                    Catch::cout() << record.rawStdOut << std::flush;
                }
                if ( !record.rawStdErr.empty() ) {
                    Catch::cerr() << record.rawStdErr << std::flush;
                }

                std::uint64_t currentPartNumber = 0;
                Totals testCaseEndedTotals;
                bool allEventsDecoded = true;

                for ( Message const& msg : record.events ) {
                    RecordedEvent event;
                    std::string decodeError;
                    if ( !decodeEvent( msg, event, decodeError ) ) {
                        allEventsDecoded = false;
                        continue;
                    }

                    switch ( event.type ) {
                    case MessageType::TestCaseStarting:
                        m_reporter->testCaseStarting( testInfo );
                        break;
                    case MessageType::TestCasePartialStarting:
                        currentPartNumber = event.partNumber;
                        m_reporter->testCasePartialStarting( testInfo,
                                                             event.partNumber );
                        break;
                    case MessageType::SectionStarting: {
                        SectionInfo sectionInfo(
                            parallelReplaySourceLine( m_interner,
                                                      event.lineInfo ),
                            event.text );
                        m_reporter->sectionStarting( sectionInfo );
                        break;
                    }
                    case MessageType::AssertionStarting:
                        m_reporter->assertionStarting(
                            parallelReplayAssertionInfo(
                                m_interner, event.assertionInfo ) );
                        break;
                    case MessageType::AssertionEnded: {
                        AssertionInfo info = parallelReplayAssertionInfo(
                            m_interner, event.assertionInfo );
                        AssertionResultData resultData(
                            static_cast<ResultWas::OfType>( event.resultType ),
                            LazyExpression( false ) );
                        resultData.message = CATCH_MOVE( event.message );
                        if ( event.hasExpandedExpression ) {
                            resultData.reconstructedExpression =
                                CATCH_MOVE( event.expandedExpression );
                        }
                        AssertionResult result( info,
                                                CATCH_MOVE( resultData ) );

                        std::vector<MessageInfo> infoMessages;
                        infoMessages.reserve( event.infoMessages.size() );
                        for ( RecordedMessageInfo& recordedMessage :
                              event.infoMessages ) {
                            MessageInfo messageInfo(
                                m_interner.intern(
                                    StringRef( recordedMessage.macroName ) ),
                                parallelReplaySourceLine(
                                    m_interner, recordedMessage.lineInfo ),
                                static_cast<ResultWas::OfType>(
                                    recordedMessage.type ) );
                            messageInfo.message =
                                CATCH_MOVE( recordedMessage.message );
                            messageInfo.sequence = recordedMessage.sequence;
                            infoMessages.push_back( CATCH_MOVE( messageInfo ) );
                        }

                        Totals rebased;
                        rebased.assertions = m_runningTotals.assertions;
                        rebased.assertions += event.totals.assertions;
                        rebased.testCases = m_runningTotals.testCases;
                        rebased.testCases += event.totals.testCases;

                        AssertionStats stats( result, {}, rebased );
                        stats.infoMessages = CATCH_MOVE( infoMessages );
                        m_reporter->assertionEnded( stats );
                        break;
                    }
                    case MessageType::SectionEnded: {
                        SectionStats stats(
                            SectionInfo( parallelReplaySourceLine(
                                             m_interner, event.lineInfo ),
                                         event.text ),
                            event.sectionAssertions,
                            event.durationInSeconds,
                            event.missingAssertions );
                        m_reporter->sectionEnded( stats );
                        break;
                    }
                    case MessageType::TestCasePartialEnded: {
                        TestCaseStats stats( testInfo,
                                             event.totals,
                                             CATCH_MOVE( event.stdOut ),
                                             CATCH_MOVE( event.stdErr ),
                                             event.aborting );
                        m_reporter->testCasePartialEnded( stats,
                                                          event.partNumber );
                        break;
                    }
                    case MessageType::TestCaseEnded: {
                        testCaseEndedTotals = event.totals;
                        if ( record.needsSyntheticPartialEnd ) {
                            TestCaseStats partialStats(
                                testInfo,
                                event.totals,
                                std::string( event.stdOut ),
                                std::string( event.stdErr ),
                                event.aborting );
                            m_reporter->testCasePartialEnded(
                                partialStats, currentPartNumber );
                        }
                        TestCaseStats stats( testInfo,
                                             event.totals,
                                             CATCH_MOVE( event.stdOut ),
                                             CATCH_MOVE( event.stdErr ),
                                             event.aborting );
                        m_reporter->testCaseEnded( stats );
                        break;
                    }
                    case MessageType::BenchmarkPreparing:
                        m_reporter->benchmarkPreparing(
                            m_interner.intern( StringRef( event.text ) ) );
                        break;
                    case MessageType::BenchmarkStarting: {
                        BenchmarkInfo info =
                            parallelReplayBenchmarkInfo( event.benchmarkInfo );
                        m_reporter->benchmarkStarting( info );
                        break;
                    }
                    case MessageType::BenchmarkEnded: {
                        BenchmarkStats<> stats;
                        stats.info = parallelReplayBenchmarkInfo(
                            event.benchmarkStats.info );
                        stats.samples.reserve(
                            event.benchmarkStats.samplesNs.size() );
                        for ( double sampleNs :
                              event.benchmarkStats.samplesNs ) {
                            stats.samples.emplace_back( sampleNs );
                        }
                        stats.mean.point = Benchmark::FDuration(
                            event.benchmarkStats.mean.point );
                        stats.mean.lower_bound = Benchmark::FDuration(
                            event.benchmarkStats.mean.lowerBound );
                        stats.mean.upper_bound = Benchmark::FDuration(
                            event.benchmarkStats.mean.upperBound );
                        stats.mean.confidence_interval =
                            event.benchmarkStats.mean.confidenceInterval;
                        stats.standardDeviation.point = Benchmark::FDuration(
                            event.benchmarkStats.standardDeviation.point );
                        stats.standardDeviation
                            .lower_bound = Benchmark::FDuration(
                            event.benchmarkStats.standardDeviation.lowerBound );
                        stats.standardDeviation
                            .upper_bound = Benchmark::FDuration(
                            event.benchmarkStats.standardDeviation.upperBound );
                        stats.standardDeviation.confidence_interval =
                            event.benchmarkStats.standardDeviation
                                .confidenceInterval;
                        stats.outliers.samples_seen = static_cast<int>(
                            event.benchmarkStats.outliers[0] );
                        stats.outliers.low_severe = static_cast<int>(
                            event.benchmarkStats.outliers[1] );
                        stats.outliers.low_mild = static_cast<int>(
                            event.benchmarkStats.outliers[2] );
                        stats.outliers.high_mild = static_cast<int>(
                            event.benchmarkStats.outliers[3] );
                        stats.outliers.high_severe = static_cast<int>(
                            event.benchmarkStats.outliers[4] );
                        stats.outlierVariance =
                            event.benchmarkStats.outlierVariance;
                        m_reporter->benchmarkEnded( stats );
                        break;
                    }
                    case MessageType::BenchmarkFailed:
                        m_reporter->benchmarkFailed(
                            m_interner.intern( StringRef( event.text ) ) );
                        break;
                    case MessageType::FatalErrorEncountered:
                        m_reporter->fatalErrorEncountered(
                            m_interner.intern( StringRef( event.text ) ) );
                        break;
                    default:
                        break;
                    }
                }

                m_runningTotals.assertions += record.runTotals.assertions;
                m_runningTotals.testCases += testCaseEndedTotals.testCases;
                m_exitTotals += testCaseEndedTotals;
                m_nextRunIndex = record.runIndex + 1;
                return allEventsDecoded;
            }

            void ReplayEngine::noMatchingTestCases( StringRef spec ) {
                m_reporter->noMatchingTestCases( spec );
            }

            void ReplayEngine::runEnded() {
                if ( !m_runStartingEmitted || m_runEndedEmitted ) { return; }
                m_runEndedEmitted = true;
                m_reporter->testRunEnded( TestRunStats(
                    TestRunInfo( m_config->name() ), m_runningTotals, false ) );
            }

            Totals const& ReplayEngine::exitCodeTotals() const {
                return m_exitTotals;
            }

            ReorderBuffer::ReorderBuffer( std::size_t size ):
                m_size( size ), m_records( size ), m_present( size, false ) {}

            void ReorderBuffer::put( TestCaseRecord&& record ) {
                if ( record.runIndex >= m_size || m_present[record.runIndex] ) {
                    return;
                }
                m_bufferedBytes += record.byteSize;
                m_records[record.runIndex] = CATCH_MOVE( record );
                m_present[record.runIndex] = true;
            }

            bool ReorderBuffer::hasNext() const {
                return m_nextIndex < m_present.size() && m_present[m_nextIndex];
            }

            TestCaseRecord ReorderBuffer::takeNext() {
                if ( !hasNext() ) { return {}; }
                TestCaseRecord result = CATCH_MOVE( m_records[m_nextIndex] );
                m_present[m_nextIndex] = false;
                if ( m_bufferedBytes >= result.byteSize ) {
                    m_bufferedBytes -= result.byteSize;
                } else {
                    m_bufferedBytes = 0;
                }
                ++m_nextIndex;
                return result;
            }

            std::size_t ReorderBuffer::nextIndex() const { return m_nextIndex; }

            std::uint64_t ReorderBuffer::bufferedBytes() const {
                return m_bufferedBytes;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
