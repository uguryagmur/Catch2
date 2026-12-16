
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_THREADS_HPP_INCLUDED
#define CATCH_PARALLEL_THREADS_HPP_INCLUDED

#include <catch2/internal/catch_parallel_coordinator.hpp>

#include <vector>

namespace Catch {

    class Config;

    namespace Detail {
        namespace Parallel {

            ParallelRunResult runThreadCoordinator(
                ReplayEngine& engine,
                Config const& config,
                std::vector<TestCaseHandle const*> const& runList );

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_THREADS_HPP_INCLUDED
