
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_record.hpp>
#include <catch2/internal/catch_stdstreams.hpp>

#include <cstdio>
#include <ostream>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            IMessageSink::~IMessageSink() = default;

            RecordingReporter::RecordingReporter(
                IConfig const* config,
                ReporterPreferences const& prefs,
                IMessageSink& sink,
                std::uint64_t registryIndex ):
                IEventListener( config ),
                m_sink( sink ),
                m_registryIndex( registryIndex ) {
                m_preferences = prefs;
            }

            void RecordingReporter::noMatchingTestCases( StringRef ) {}
            void RecordingReporter::reportInvalidTestSpec( StringRef ) {}
            void RecordingReporter::testRunStarting( TestRunInfo const& ) {}
            void RecordingReporter::testCaseStarting( TestCaseInfo const& ) {
                m_sink.send( MessageType::TestCaseStarting,
                             encodeTestCaseStarting() );
            }
            void RecordingReporter::testCasePartialStarting(
                TestCaseInfo const&, std::uint64_t partNumber ) {
                m_sink.send( MessageType::TestCasePartialStarting,
                             encodeTestCasePartialStarting( partNumber ) );
            }
            void RecordingReporter::sectionStarting(
                SectionInfo const& sectionInfo ) {
                m_sink.send( MessageType::SectionStarting,
                             encodeSectionStarting( sectionInfo ) );
            }
            void
            RecordingReporter::benchmarkPreparing( StringRef benchmarkName ) {
                m_sink.send( MessageType::BenchmarkPreparing,
                             encodeBenchmarkPreparing( benchmarkName ) );
            }
            void RecordingReporter::benchmarkStarting(
                BenchmarkInfo const& benchmarkInfo ) {
                m_sink.send( MessageType::BenchmarkStarting,
                             encodeBenchmarkStarting( benchmarkInfo ) );
            }
            void RecordingReporter::benchmarkEnded(
                BenchmarkStats<> const& benchmarkStats ) {
                m_sink.send( MessageType::BenchmarkEnded,
                             encodeBenchmarkEnded( benchmarkStats ) );
            }
            void RecordingReporter::benchmarkFailed( StringRef benchmarkName ) {
                m_sink.send( MessageType::BenchmarkFailed,
                             encodeBenchmarkFailed( benchmarkName ) );
            }
            void RecordingReporter::assertionStarting(
                AssertionInfo const& assertionInfo ) {
                m_sink.send( MessageType::AssertionStarting,
                             encodeAssertionStarting( assertionInfo ) );
            }
            void RecordingReporter::assertionEnded(
                AssertionStats const& assertionStats ) {
                m_sink.send( MessageType::AssertionEnded,
                             encodeAssertionEnded( assertionStats ) );
            }
            void RecordingReporter::sectionEnded(
                SectionStats const& sectionStats ) {
                m_sink.send( MessageType::SectionEnded,
                             encodeSectionEnded( sectionStats ) );
            }
            void RecordingReporter::testCasePartialEnded(
                TestCaseStats const& testCaseStats, std::uint64_t partNumber ) {
                m_sink.send(
                    MessageType::TestCasePartialEnded,
                    encodeTestCasePartialEnded( testCaseStats, partNumber ) );
            }
            void RecordingReporter::testCaseEnded(
                TestCaseStats const& testCaseStats ) {
                m_sink.send( MessageType::TestCaseEnded,
                             encodeTestCaseEnded( testCaseStats ) );
            }
            void RecordingReporter::testRunEnded(
                TestRunStats const& testRunStats ) {
                Catch::cout() << std::flush;
                Catch::cerr() << std::flush;
                Catch::clog() << std::flush;
                std::fflush( nullptr );
                TestEndMessage testEnd;
                testEnd.registryIndex = m_registryIndex;
                testEnd.runTotals = testRunStats.totals;
                m_sink.send( MessageType::TestEnd, encode( testEnd ) );
            }
            void RecordingReporter::skipTest( TestCaseInfo const& ) {}
            void RecordingReporter::fatalErrorEncountered( StringRef error ) {
                m_sink.send( MessageType::FatalErrorEncountered,
                             encodeFatalErrorEncountered( error ) );
            }
            void RecordingReporter::listReporters(
                std::vector<ReporterDescription> const& ) {}
            void RecordingReporter::listListeners(
                std::vector<ListenerDescription> const& ) {}
            void
            RecordingReporter::listTests( std::vector<TestCaseHandle> const& ) {
            }
            void RecordingReporter::listTags( std::vector<TagInfo> const& ) {}

            RecordAssembler::RecordAssembler( std::uint64_t runIndex,
                                              std::uint64_t registryIndex,
                                              std::uint64_t maxBytes ):
                m_runIndex( runIndex ),
                m_registryIndex( registryIndex ),
                m_maxBytes( maxBytes ) {
                m_record.runIndex = runIndex;
            }

            RecordAssembler::Status RecordAssembler::add( Message&& msg ) {
                if ( m_stage == Stage::Failed ) { return Status::Error; }
                if ( m_stage == Stage::Complete ) {
                    m_stage = Stage::Failed;
                    m_error = "message received after TestEnd";
                    return Status::Error;
                }

                MessageType const type = msg.type;
                if ( !isKnownMessageType(
                         static_cast<std::uint8_t>( type ) ) ) {
                    m_stage = Stage::Failed;
                    m_error = "unknown message type";
                    return Status::Error;
                }

                if ( type == MessageType::TestEnd ) {
                    if ( m_stage != Stage::ExpectTestEnd ) {
                        m_stage = Stage::Failed;
                        m_error = "TestEnd before TestCaseEnded";
                        return Status::Error;
                    }
                    TestEndMessage testEnd;
                    std::string decodeError;
                    if ( !decode( StringRef( msg.payload ),
                                  testEnd,
                                  decodeError ) ) {
                        m_stage = Stage::Failed;
                        m_error = "invalid TestEnd payload: " + decodeError;
                        return Status::Error;
                    }
                    if ( testEnd.registryIndex != m_registryIndex ) {
                        m_stage = Stage::Failed;
                        m_error = "TestEnd registry index mismatch";
                        return Status::Error;
                    }
                    m_record.runTotals = testEnd.runTotals;
                    m_stage = Stage::Complete;
                    return Status::Complete;
                }

                if ( !isEventType( type ) ) {
                    m_stage = Stage::Failed;
                    m_error = "unexpected control message during test";
                    return Status::Error;
                }

                auto const payloadSize =
                    static_cast<std::uint64_t>( msg.payload.size() );
                if ( payloadSize > m_maxBytes ||
                     m_byteSize > m_maxBytes - payloadSize ) {
                    m_stage = Stage::Failed;
                    m_limitExceeded = true;
                    m_error = "test record exceeds maximum byte limit";
                    return Status::Error;
                }

                RecordedEvent decoded;
                std::string decodeError;
                if ( !decodeEvent( msg, decoded, decodeError ) ) {
                    m_stage = Stage::Failed;
                    m_error = "invalid event payload: " + decodeError;
                    return Status::Error;
                }

                auto failGrammar = [this]( char const* message ) {
                    m_stage = Stage::Failed;
                    m_error = message;
                    return Status::Error;
                };

                switch ( type ) {
                case MessageType::TestCaseStarting:
                    if ( m_stage != Stage::ExpectTestCaseStarting ) {
                        return failGrammar( "unexpected TestCaseStarting" );
                    }
                    m_stage = Stage::ExpectFirstPartial;
                    break;
                case MessageType::TestCasePartialStarting:
                    if ( ( m_stage != Stage::ExpectFirstPartial &&
                           m_stage != Stage::ExpectTestCaseEnded ) ||
                         decoded.partNumber != m_nextPart ||
                         m_sectionDepth != 0 ) {
                        return failGrammar(
                            "unexpected TestCasePartialStarting" );
                    }
                    m_stage = Stage::InPartial;
                    break;
                case MessageType::SectionStarting:
                    if ( m_stage != Stage::InPartial ) {
                        return failGrammar(
                            "SectionStarting outside a test case partial" );
                    }
                    ++m_sectionDepth;
                    break;
                case MessageType::SectionEnded:
                    if ( m_stage != Stage::InPartial || m_sectionDepth == 0 ) {
                        return failGrammar( "unbalanced SectionEnded" );
                    }
                    --m_sectionDepth;
                    break;
                case MessageType::AssertionStarting:
                case MessageType::AssertionEnded:
                case MessageType::BenchmarkPreparing:
                case MessageType::BenchmarkStarting:
                case MessageType::BenchmarkEnded:
                case MessageType::BenchmarkFailed:
                    if ( m_stage != Stage::InPartial || m_sectionDepth == 0 ) {
                        return failGrammar( "event outside a section" );
                    }
                    break;
                case MessageType::FatalErrorEncountered:
                    if ( m_stage != Stage::InPartial || m_sectionDepth == 0 ) {
                        return failGrammar(
                            "FatalErrorEncountered outside a section" );
                    }
                    m_sawFatalError = true;
                    m_record.sawFatalError = true;
                    break;
                case MessageType::TestCasePartialEnded:
                    if ( m_stage != Stage::InPartial ||
                         decoded.partNumber != m_nextPart ||
                         m_sectionDepth != 0 ) {
                        return failGrammar( "unexpected TestCasePartialEnded" );
                    }
                    ++m_nextPart;
                    m_stage = Stage::ExpectTestCaseEnded;
                    break;
                case MessageType::TestCaseEnded:
                    if ( m_stage == Stage::ExpectTestCaseEnded &&
                         m_sectionDepth == 0 ) {
                        m_stage = Stage::ExpectTestEnd;
                    } else if ( m_stage == Stage::InPartial &&
                                m_sectionDepth == 0 && m_sawFatalError ) {
                        m_record.needsSyntheticPartialEnd = true;
                        m_stage = Stage::ExpectTestEnd;
                    } else {
                        return failGrammar( "unexpected TestCaseEnded" );
                    }
                    break;
                case MessageType::TestEnd:
                default:
                    return failGrammar( "unexpected event type" );
                }

                m_byteSize += payloadSize;
                m_record.byteSize = m_byteSize;
                m_record.events.push_back( CATCH_MOVE( msg ) );
                return Status::InProgress;
            }

            RecordAssembler::Status
            RecordAssembler::addRawStdOut( char const* data,
                                           std::size_t size ) {
                return addRawOutput( m_record.rawStdOut, data, size );
            }

            RecordAssembler::Status
            RecordAssembler::addRawStdErr( char const* data,
                                           std::size_t size ) {
                return addRawOutput( m_record.rawStdErr, data, size );
            }

            RecordAssembler::Status RecordAssembler::addRawOutput(
                std::string& destination, char const* data, std::size_t size ) {
                if ( m_stage == Stage::Failed ) { return Status::Error; }
                auto const bytes = static_cast<std::uint64_t>( size );
                if ( bytes > m_maxBytes || m_byteSize > m_maxBytes - bytes ) {
                    m_stage = Stage::Failed;
                    m_limitExceeded = true;
                    m_error = "test record exceeds maximum byte limit";
                    return Status::Error;
                }
                if ( size > 0 ) { destination.append( data, size ); }
                m_byteSize += bytes;
                m_record.byteSize = m_byteSize;
                return m_stage == Stage::Complete ? Status::Complete
                                                  : Status::InProgress;
            }

            std::size_t RecordAssembler::eventCount() const {
                return m_record.events.size();
            }

            TestCaseRecord RecordAssembler::release() {
                return CATCH_MOVE( m_record );
            }

            TestCaseRecord RecordAssembler::releaseRawOutputOnly() {
                TestCaseRecord out;
                out.runIndex = m_runIndex;
                out.rawStdOut = CATCH_MOVE( m_record.rawStdOut );
                out.rawStdErr = CATCH_MOVE( m_record.rawStdErr );
                out.byteSize =
                    static_cast<std::uint64_t>( out.rawStdOut.size() ) +
                    static_cast<std::uint64_t>( out.rawStdErr.size() );
                return out;
            }

            std::string const& RecordAssembler::error() const {
                return m_error;
            }

            bool RecordAssembler::limitExceeded() const {
                return m_limitExceeded;
            }

            TestCaseRecord
            makeSyntheticFailureRecord( std::uint64_t runIndex,
                                        TestCaseInfo const& info,
                                        SyntheticReason reason,
                                        std::string const& detail,
                                        std::string rawStdOut,
                                        std::string rawStdErr ) {
                std::string text;
                switch ( reason ) {
                case SyntheticReason::Crashed:
                    text = "Worker process crashed while running this test "
                           "case: " +
                           detail;
                    break;
                case SyntheticReason::TimedOut:
                    text = "Test case timed out after " + detail +
                           " s (worker process killed)";
                    break;
                case SyntheticReason::ProtocolError:
                    text = "Worker process sent invalid data while running "
                           "this test case: " +
                           detail;
                    break;
                case SyntheticReason::OutputLimitExceeded:
                    text = "Test case output exceeded the --parallel per-test "
                           "limit of " +
                           std::to_string( kMaxTestBytes >> 20 ) +
                           " MiB (worker process killed)";
                    break;
                case SyntheticReason::Interrupted:
                    text = detail;
                    break;
                }

                TestCaseRecord record;
                record.runIndex = runIndex;
                record.rawStdOut = CATCH_MOVE( rawStdOut );
                record.rawStdErr = CATCH_MOVE( rawStdErr );

                auto addEvent = [&record]( MessageType type,
                                           std::string payload ) {
                    record.events.push_back(
                        Message{ type, CATCH_MOVE( payload ) } );
                };

                addEvent( MessageType::TestCaseStarting,
                          encodeTestCaseStarting() );
                addEvent( MessageType::TestCasePartialStarting,
                          encodeTestCasePartialStarting( 0 ) );

                SectionInfo sectionInfo( info.lineInfo, info.name );
                addEvent( MessageType::SectionStarting,
                          encodeSectionStarting( sectionInfo ) );
                addEvent( MessageType::FatalErrorEncountered,
                          encodeFatalErrorEncountered( StringRef( text ) ) );

                AssertionInfo assertionInfo{
                    StringRef(),
                    info.lineInfo,
                    StringRef( "{Unknown expression after the reported line}" ),
                    ResultDisposition::Normal };
                AssertionResultData resultData( ResultWas::FatalErrorCondition,
                                                LazyExpression( false ) );
                resultData.message = text;
                AssertionResult assertionResult( assertionInfo,
                                                 CATCH_MOVE( resultData ) );
                Totals assertionTotals;
                if ( info.okToFail() ) {
                    assertionTotals.assertions.failedButOk = 1;
                } else {
                    assertionTotals.assertions.failed = 1;
                }
                AssertionStats assertionStats(
                    assertionResult, {}, assertionTotals );
                addEvent( MessageType::AssertionEnded,
                          encodeAssertionEnded( assertionStats ) );

                Counts sectionAssertions;
                sectionAssertions.failed = 1;
                SectionInfo endSectionInfo( info.lineInfo, info.name );
                SectionStats sectionStats( CATCH_MOVE( endSectionInfo ),
                                           sectionAssertions,
                                           0.0,
                                           false );
                addEvent( MessageType::SectionEnded,
                          encodeSectionEnded( sectionStats ) );

                Totals failureTotals;
                failureTotals.assertions.failed = 1;
                failureTotals.testCases.failed = 1;
                TestCaseStats partialStats(
                    info, failureTotals, std::string(), std::string(), false );
                addEvent( MessageType::TestCasePartialEnded,
                          encodeTestCasePartialEnded( partialStats, 0 ) );
                TestCaseStats testCaseStats(
                    info, failureTotals, std::string(), std::string(), false );
                addEvent( MessageType::TestCaseEnded,
                          encodeTestCaseEnded( testCaseStats ) );

                record.runTotals = assertionTotals;
                record.runTotals.testCases.failed = 1;

                std::uint64_t bytes =
                    static_cast<std::uint64_t>( record.rawStdOut.size() ) +
                    static_cast<std::uint64_t>( record.rawStdErr.size() );
                for ( Message const& event : record.events ) {
                    bytes += static_cast<std::uint64_t>( event.payload.size() );
                }
                record.byteSize = bytes;
                return record;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
