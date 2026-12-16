
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_parallel_threads.hpp>
#include <catch2/internal/catch_stdstreams.hpp>

#include <ostream>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            ParallelRunResult
            runThreadCoordinator( ReplayEngine&,
                                  Config const&,
                                  std::vector<TestCaseHandle const*> const& ) {
                Catch::cerr()
                    << "Catch2 --parallel: thread backend not available\n"
                    << std::flush;
                ParallelRunResult result;
                result.fatalError = true;
                return result;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
