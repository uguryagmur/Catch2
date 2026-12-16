
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_WORKER_HPP_INCLUDED
#define CATCH_PARALLEL_WORKER_HPP_INCLUDED

#include <catch2/catch_config.hpp>
#include <catch2/internal/catch_unique_ptr.hpp>

#include <cstdint>
#include <string>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            constexpr char const* kWorkerEnvVar =
                "CATCH2_INTERNAL_PARALLEL_WORKER";
            constexpr int kWorkerControlFd = 3;

            struct WorkerHandshake {
                bool valid = false;
                std::uint64_t parentPid = 0;
            };

            enum class WorkerProcessStatus {
                NotWorker,
                Worker,
                Orphaned
            };

            std::string formatWorkerHandshakeValue( std::uint64_t parentPid );
            WorkerHandshake
            parseWorkerHandshake( char const* value,
                                  std::uint64_t actualParentPid );
            // Detects whether this process was spawned as a parallel worker.
            // The result is computed once and cached for the process lifetime.
            WorkerProcessStatus detectWorkerProcess();
            bool isWorkerProcess();
            int runWorker( ConfigData& configData,
                           Detail::unique_ptr<Config>& config );

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_WORKER_HPP_INCLUDED
