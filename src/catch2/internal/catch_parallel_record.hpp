
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_RECORD_HPP_INCLUDED
#define CATCH_PARALLEL_RECORD_HPP_INCLUDED

#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            class IMessageSink {
            public:
                virtual ~IMessageSink();
                virtual void send( MessageType type,
                                   std::string&& payload ) = 0;
            };

            class RecordingReporter final : public IEventListener {
            public:
                RecordingReporter( IConfig const* config,
                                   ReporterPreferences const& prefs,
                                   IMessageSink& sink,
                                   std::uint64_t registryIndex );

                void noMatchingTestCases( StringRef unmatchedSpec ) override;
                void
                reportInvalidTestSpec( StringRef invalidArgument ) override;
                void testRunStarting( TestRunInfo const& testRunInfo ) override;
                void testCaseStarting( TestCaseInfo const& testInfo ) override;
                void
                testCasePartialStarting( TestCaseInfo const& testInfo,
                                         std::uint64_t partNumber ) override;
                void sectionStarting( SectionInfo const& sectionInfo ) override;
                void benchmarkPreparing( StringRef benchmarkName ) override;
                void benchmarkStarting(
                    BenchmarkInfo const& benchmarkInfo ) override;
                void benchmarkEnded(
                    BenchmarkStats<> const& benchmarkStats ) override;
                void benchmarkFailed( StringRef benchmarkName ) override;
                void assertionStarting(
                    AssertionInfo const& assertionInfo ) override;
                void
                assertionEnded( AssertionStats const& assertionStats ) override;
                void sectionEnded( SectionStats const& sectionStats ) override;
                void testCasePartialEnded( TestCaseStats const& testCaseStats,
                                           std::uint64_t partNumber ) override;
                void
                testCaseEnded( TestCaseStats const& testCaseStats ) override;
                void testRunEnded( TestRunStats const& testRunStats ) override;
                void skipTest( TestCaseInfo const& testInfo ) override;
                void fatalErrorEncountered( StringRef error ) override;
                void listReporters( std::vector<ReporterDescription> const&
                                        descriptions ) override;
                void listListeners( std::vector<ListenerDescription> const&
                                        descriptions ) override;
                void
                listTests( std::vector<TestCaseHandle> const& tests ) override;
                void listTags( std::vector<TagInfo> const& tags ) override;

            private:
                IMessageSink& m_sink;
                std::uint64_t m_registryIndex;
            };

            struct TestCaseRecord {
                std::uint64_t runIndex = 0; // position in the parent's run list
                std::vector<Message>
                    events;       // validated event messages, in order
                Totals runTotals; // from TestEnd
                std::string rawStdOut,
                    rawStdErr; // uncaptured worker output during this test
                std::uint64_t byteSize = 0; // events + raw output
                bool needsSyntheticPartialEnd =
                    false; // real fatal record without TestCasePartialEnded
                bool sawFatalError = false; // worker must be retired
            };

            class RecordAssembler {
            public:
                enum class Status {
                    InProgress,
                    Complete,
                    Error
                };
                RecordAssembler( std::uint64_t runIndex,
                                 std::uint64_t registryIndex,
                                 std::uint64_t maxBytes = kMaxTestBytes );
                Status add( Message&& msg ); // decode + grammar + cap
                Status addRawStdOut( char const* data, std::size_t size );
                Status addRawStdErr( char const* data, std::size_t size );
                std::size_t eventCount() const;
                TestCaseRecord release();              // only when Complete
                TestCaseRecord releaseRawOutputOnly(); // for synthetic records
                std::string const& error() const;
                bool limitExceeded() const; // true iff Error was caused by
                                            // the byte cap

            private:
                enum class Stage {
                    ExpectTestCaseStarting,
                    ExpectFirstPartial,
                    InPartial,
                    ExpectTestCaseEnded,
                    ExpectTestEnd,
                    Complete,
                    Failed
                };

                Status addRawOutput( std::string& destination,
                                     char const* data,
                                     std::size_t size );

                std::uint64_t m_runIndex;
                std::uint64_t m_registryIndex;
                std::uint64_t m_maxBytes;
                std::uint64_t m_byteSize = 0;
                Stage m_stage = Stage::ExpectTestCaseStarting;
                std::uint64_t m_nextPart = 0;
                std::size_t m_sectionDepth = 0;
                bool m_sawFatalError = false;
                bool m_limitExceeded = false;
                std::string m_error;
                TestCaseRecord m_record;
            };

            enum class SyntheticReason {
                Crashed,
                TimedOut,
                ProtocolError,
                OutputLimitExceeded,
                Interrupted
            };

            TestCaseRecord
            makeSyntheticFailureRecord( std::uint64_t runIndex,
                                        TestCaseInfo const& info,
                                        SyntheticReason reason,
                                        std::string const& detail,
                                        std::string rawStdOut,
                                        std::string rawStdErr );

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_RECORD_HPP_INCLUDED
