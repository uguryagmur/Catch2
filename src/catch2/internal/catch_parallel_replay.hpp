
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_REPLAY_HPP_INCLUDED
#define CATCH_PARALLEL_REPLAY_HPP_INCLUDED

#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/interfaces/catch_interfaces_config.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/internal/catch_parallel_record.hpp>
#include <catch2/internal/catch_stringref.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            class StringInterner {
            public:
                // Equal strings share one storage node. Returned references
                // stay valid until the interner is destroyed.
                StringRef intern( StringRef s );
                char const* internCString( StringRef s );
                std::size_t size() const; // number of distinct strings

            private:
                std::unordered_set<std::string> m_storage;
            };

            class ReplayEngine {
            public:
                ReplayEngine( IEventListenerPtr&& reporter,
                              IConfig const& config );
                ~ReplayEngine(); // emits runEnded() if runStarting() happened
                                 // and runEnded() did not; reporter exceptions
                                 // are swallowed
                ReporterPreferences const& reporterPreferences() const;
                IEventListener& reporter();
                void setRunList(
                    std::vector<TestCaseHandle const*> const&
                        runList ); // required before replay(); the runner
                                   // builds the list after runStarting()
                void runStarting();
                // Replays one record; record.runIndex must equal the next
                // expected index. Returns false and drops the record if the
                // index/order is invalid or any event payload fails to decode.
                bool replay( TestCaseRecord&& record );
                void noMatchingTestCases( StringRef spec );
                void runEnded();
                Totals const&
                exitCodeTotals() const; // sum of TestCaseEnded totals

            private:
                StringInterner m_interner; // declared BEFORE m_reporter:
                                           // reporter destroyed first
                IEventListenerPtr m_reporter;
                IConfig const* m_config;
                std::vector<TestCaseHandle const*> m_runList;
                Totals m_runningTotals;
                Totals m_exitTotals;
                bool m_runStartingEmitted = false;
                bool m_runEndedEmitted = false;
                std::uint64_t m_nextRunIndex = 0;
            };

            class ReorderBuffer {
            public:
                explicit ReorderBuffer( std::size_t size );
                void put( TestCaseRecord&& record ); // precondition: runIndex <
                                                     // size, slot empty
                bool hasNext() const;
                TestCaseRecord takeNext();
                std::size_t nextIndex() const;
                std::uint64_t bufferedBytes() const;

            private:
                std::size_t m_size;
                std::vector<TestCaseRecord> m_records;
                std::vector<bool> m_present;
                std::size_t m_nextIndex = 0;
                std::uint64_t m_bufferedBytes = 0;
            };

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_REPLAY_HPP_INCLUDED
