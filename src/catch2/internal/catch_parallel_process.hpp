
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_PROCESS_HPP_INCLUDED
#define CATCH_PARALLEL_PROCESS_HPP_INCLUDED

#include <catch2/internal/catch_platform.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if !defined( CATCH_INTERNAL_CONFIG_PARALLEL_FORCE_NO_PROCESSES ) && \
    ( defined( CATCH_PLATFORM_LINUX ) || defined( CATCH_PLATFORM_MAC ) )
#    define CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES
#endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

            bool processBackendAvailable();

            struct SpawnedWorker {
                long pid = -1;
                int controlFd = -1;
                int stdoutFd = -1;
                int stderrFd = -1;
            };

            struct SpawnResult {
                SpawnedWorker worker;
                std::string error;
                bool ok() const { return error.empty(); }
            };

            std::string currentExecutablePath( std::string& error );
            SpawnResult spawnWorker( std::string const& executablePath,
                                     std::vector<std::string> const& argv );

            enum class IoResult {
                Ok,
                WouldBlock,
                Closed,
                Error
            };
            IoResult
            readSome( int fd, std::string& appendTo, std::size_t maxBytes );
            IoResult sendSome( int fd,
                               char const* data,
                               std::size_t size,
                               std::size_t& written );

            struct PollEntry {
                int fd = -1;
                bool wantRead = false;
                bool wantWrite = false;
                bool readable = false;
                bool writable = false;
                bool hangup = false;
            };
            int pollFds( std::vector<PollEntry>& entries, int timeoutMs );
            void killWorkerGroup( long pid );

            struct ExitStatus {
                bool known = false;
                bool signaled = false;
                int code = 0;
                int signal = 0;
                std::string describe() const;
            };
            ExitStatus reapWorker( long pid, bool block );
            void closeFd( int& fd );

            // Guards SIGINT, SIGTERM, SIGHUP, SIGQUIT and SIGPIPE for the
            // duration of a parallel run. The async-signal-safe handler kills
            // every registered worker process group, restores the previous
            // dispositions, records the first pending signal and wakes the
            // coordinator through a self-pipe. Signals that are SIG_IGN when
            // the guard is constructed stay ignored and are not guarded.
            // reraise() restores the previous dispositions and re-raises the
            // pending signal, falling back to _Exit(128 + signal) if the
            // previous handler returns.
            class InterruptGuard {
            public:
                InterruptGuard();
                ~InterruptGuard();
                InterruptGuard( InterruptGuard const& ) = delete;
                InterruptGuard& operator=( InterruptGuard const& ) = delete;
                InterruptGuard( InterruptGuard&& ) = delete;
                InterruptGuard& operator=( InterruptGuard&& ) = delete;
                int fd() const;
                int pendingSignal() const;
                void reraise();
            };

            // Serial Catch2's fatal description for SIGINT and SIGTERM,
            // extended with descriptions for the other guarded signals.
            // Returns nullptr for signals without a description.
            char const* interruptSignalDescription( int signalNumber );

            // Registry of worker process groups signalled by the interrupt
            // handler. Exposed for slot bookkeeping tests.
            std::size_t workerGroupRegistryCapacity();
            bool registerWorkerGroup( long pid );
            void clearWorkerGroup( long pid );
            bool isWorkerGroupRegistered( long pid );

            std::uint64_t fileDescriptorSoftLimit();

            void rememberCommandLine( int argc, char const* const* argv );
            void clearRememberedCommandLine();
            std::vector<std::string>
            workerArgv( std::string const& fallbackArgv0 );
            std::string workerEnvironmentEntry();

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_PROCESS_HPP_INCLUDED
