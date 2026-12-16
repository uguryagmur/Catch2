
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_parallel_scheduler.hpp>

#include <algorithm>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            Scheduler::Scheduler( std::size_t testCount,
                                  std::size_t workerSlots,
                                  std::uint64_t maxBufferedBytes ):
                m_testCount( testCount ),
                m_workerSlots( workerSlots ),
                m_maxBufferedBytes( maxBufferedBytes ) {}

            bool Scheduler::hasUndispatched() const {
                return m_nextIndex < m_testCount;
            }

            bool Scheduler::mayDispatch( std::uint64_t bufferedBytes ) const {
                return bufferedBytes <= m_maxBufferedBytes;
            }

            std::size_t Scheduler::takeNext() {
                if ( m_nextIndex < m_testCount ) { return m_nextIndex++; }
                return m_testCount;
            }

            void Scheduler::noteIdleDeath() { ++m_idleDeaths; }

            bool Scheduler::idleDeathBudgetExhausted() const {
                return m_idleDeaths >= m_workerSlots;
            }

            int Scheduler::computePollTimeoutMs(
                std::int64_t nowMs,
                std::vector<std::int64_t> const& deadlinesMs ) {
                std::uint64_t minDelta = 1000;
                bool haveDeadline = false;
                for ( std::int64_t deadline : deadlinesMs ) {
                    if ( deadline == -1 ) { continue; }
                    if ( deadline <= nowMs ) { return 0; }
                    std::uint64_t const delta =
                        static_cast<std::uint64_t>( deadline ) -
                        static_cast<std::uint64_t>( nowMs );
                    if ( !haveDeadline || delta < minDelta ) {
                        minDelta = delta;
                        haveDeadline = true;
                    }
                }
                if ( !haveDeadline || minDelta > 1000 ) { return 1000; }
                return static_cast<int>( minDelta );
            }

            std::size_t
            Scheduler::effectiveWorkerCount( std::size_t requested,
                                             std::size_t testCount,
                                             std::uint64_t fdSoftLimit ) {
                std::size_t count = std::min( requested, testCount );
                if ( fdSoftLimit != 0 ) {
                    // Each worker costs 3 parent fds (control, stdout, stderr)
                    // and 32 fds are reserved for the parent itself.
                    std::size_t cap = 1;
                    if ( fdSoftLimit >= 35 ) {
                        std::uint64_t const computed = ( fdSoftLimit - 32 ) / 3;
                        cap = computed >= count
                                  ? count
                                  : static_cast<std::size_t>( computed );
                    }
                    count = std::min( count, cap );
                }
                return count;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
