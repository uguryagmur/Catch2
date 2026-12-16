
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_RUNNER_HPP_INCLUDED
#define CATCH_PARALLEL_RUNNER_HPP_INCLUDED

#include <catch2/catch_config.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_spec.hpp>
#include <catch2/interfaces/catch_interfaces_reporter.hpp>
#include <catch2/internal/catch_parallel_coordinator.hpp>

#include <string>
#include <vector>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            using TestListBuilder =
                void ( * )( Config const&,
                            std::vector<TestCaseHandle const*>&,
                            TestSpec::Matches& );
            // Returns an empty string when the parallel options and reporter
            // preferences are valid, otherwise the error to print verbatim
            // (including a "Catch2 --parallel: " prefix for reporter-dependent
            // rejections).
            std::string validateParallelOptions( Config const& config,
                                                 bool reporterCapturesStdOut );
            ParallelRunResult runParallelTests( IEventListenerPtr&& reporter,
                                                Config const& config,
                                                TestListBuilder buildList );

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_RUNNER_HPP_INCLUDED
