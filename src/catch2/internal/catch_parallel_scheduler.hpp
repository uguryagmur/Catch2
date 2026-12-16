
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_SCHEDULER_HPP_INCLUDED
#define CATCH_PARALLEL_SCHEDULER_HPP_INCLUDED

#include <catch2/internal/catch_parallel_wire.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            class Scheduler {
            public:
                Scheduler( std::size_t testCount,
                           std::size_t workerSlots,
                           std::uint64_t maxBufferedBytes = kMaxBufferedBytes );
                bool hasUndispatched() const;
                bool mayDispatch( std::uint64_t bufferedBytes ) const;
                std::size_t takeNext();
                void noteIdleDeath();
                bool idleDeathBudgetExhausted() const;
                static int computePollTimeoutMs(
                    std::int64_t nowMs,
                    std::vector<std::int64_t> const&
                        deadlinesMs ); // -1 entries ignored; clamp [0,1000]
                static std::size_t
                effectiveWorkerCount( std::size_t requested,
                                      std::size_t testCount,
                                      std::uint64_t fdSoftLimit );
                // min(requested, testCount), capped to max(1, (fdSoftLimit -
                // 32) / 3) when fdSoftLimit != 0 (1 if fdSoftLimit < 35).

            private:
                std::size_t m_testCount;
                std::size_t m_workerSlots;
                std::uint64_t m_maxBufferedBytes;
                std::size_t m_nextIndex = 0;
                std::size_t m_idleDeaths = 0;
            };

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_SCHEDULER_HPP_INCLUDED
