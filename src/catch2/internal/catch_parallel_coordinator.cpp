
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_config.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/interfaces/catch_interfaces_config.hpp>
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>
#include <catch2/internal/catch_compiler_capabilities.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_coordinator.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_record.hpp>
#include <catch2/internal/catch_parallel_replay.hpp>
#include <catch2/internal/catch_parallel_scheduler.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_stdstreams.hpp>
#include <catch2/internal/catch_stringref.hpp>
#include <catch2/internal/catch_unique_ptr.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
#    include <chrono>
#    include <csignal>
#endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )

            namespace {

                constexpr std::int64_t kParallelCoordinatorHelloTimeoutMs =
                    10 * 1000;
                constexpr std::int64_t kParallelCoordinatorShutdownGraceMs =
                    5 * 1000;
                constexpr std::size_t kParallelCoordinatorStartupOutputLimit =
                    64 * 1024;
                constexpr std::size_t kParallelCoordinatorReadChunkSize =
                    64 * 1024;
                constexpr int kParallelCoordinatorControlReadChunkLimit = 64;
                constexpr int kParallelCoordinatorNonBusyReadChunkLimit = 64;
                constexpr std::size_t kParallelCoordinatorNonBusyByteLimit =
                    4 * 1024 * 1024;
                constexpr std::size_t kParallelCoordinatorWorkerErrorLimit =
                    16 * 1024;

                enum class ParallelCoordinatorWorkerState : std::uint8_t {
                    Starting,
                    Ready,
                    Busy,
                    Retiring,
                    Dead
                };

                struct ParallelCoordinatorWorker {
                    SpawnedWorker spawn;
                    ParallelCoordinatorWorkerState state =
                        ParallelCoordinatorWorkerState::Dead;
                    FrameReader frameReader;
                    std::string outgoing;
                    std::size_t outgoingOffset = 0;
                    std::int64_t helloDeadlineMs = -1;
                    std::int64_t busyDeadlineMs = -1;
                    std::int64_t retireDeadlineMs = -1;
                    std::uint64_t runIndex = 0;
                    Catch::Detail::unique_ptr<RecordAssembler> assembler;
                    std::string startupOutput;
                    bool reaped = false;
                    bool needsRespawn = false;
                };

                // For a worker that was already reaped, clean up its process
                // group only when a channel is still held open, because that
                // means a surviving descendant still exists in the group.
                // Never signal the bare reaped leader pid, which may have been
                // reused.
                void parallelCoordinatorKillReapedGroupIfChannelHeld(
                    ParallelCoordinatorWorker const& w, long pid ) {
                    if ( pid <= 0 ) { return; }
                    if ( w.spawn.controlFd < 0 && w.spawn.stdoutFd < 0 &&
                         w.spawn.stderrFd < 0 ) {
                        return;
                    }
                    static_cast<void>(
                        ::kill( -static_cast<pid_t>( pid ), SIGKILL ) );
                }

                enum class ParallelCoordinatorPollKind : std::uint8_t {
                    Interrupt,
                    Control,
                    Stdout,
                    Stderr
                };

                struct ParallelCoordinatorPollTarget {
                    ParallelCoordinatorPollKind kind;
                    std::size_t workerIndex;
                };

                std::int64_t parallelCoordinatorNowMs() {
                    return std::chrono::duration_cast<
                               std::chrono::milliseconds>(
                               std::chrono::steady_clock::now()
                                   .time_since_epoch() )
                        .count();
                }

                std::string
                parallelCoordinatorBasename( std::string const& path ) {
                    std::size_t const slash = path.find_last_of( '/' );
                    if ( slash == std::string::npos ) { return path; }
                    return path.substr( slash + 1 );
                }

                void
                parallelCoordinatorCloseAllFds( ParallelCoordinatorWorker& w ) {
                    closeFd( w.spawn.controlFd );
                    closeFd( w.spawn.stdoutFd );
                    closeFd( w.spawn.stderrFd );
                }

                void
                parallelCoordinatorMarkDead( ParallelCoordinatorWorker& w ) {
                    parallelCoordinatorCloseAllFds( w );
                    w.state = ParallelCoordinatorWorkerState::Dead;
                    w.reaped = true;
                    w.spawn.pid = -1;
                    w.outgoing.clear();
                    w.outgoingOffset = 0;
                    w.assembler.reset();
                    w.helloDeadlineMs = -1;
                    w.busyDeadlineMs = -1;
                    w.retireDeadlineMs = -1;
                    w.runIndex = 0;
                    w.needsRespawn = false;
                }

                ExitStatus
                parallelCoordinatorKillAndReap( ParallelCoordinatorWorker& w ) {
                    ExitStatus status;
                    if ( w.reaped || w.spawn.pid <= 0 ) { return status; }
                    long const pid = w.spawn.pid;
                    killWorkerGroup( pid );
                    status = reapWorker( pid, true );
                    w.reaped = true;
                    return status;
                }

                class ParallelCoordinatorWorkerSet {
                public:
                    explicit ParallelCoordinatorWorkerSet( std::size_t count ):
                        m_workers( count ) {}
                    ParallelCoordinatorWorkerSet(
                        ParallelCoordinatorWorkerSet const& ) = delete;
                    ParallelCoordinatorWorkerSet&
                    operator=( ParallelCoordinatorWorkerSet const& ) = delete;

                    ~ParallelCoordinatorWorkerSet() { cleanupAll(); }

                    std::size_t size() const { return m_workers.size(); }
                    ParallelCoordinatorWorker& operator[]( std::size_t index ) {
                        return m_workers[index];
                    }
                    std::vector<ParallelCoordinatorWorker> const&
                    workers() const {
                        return m_workers;
                    }

                    void killAndReapAll() {
                        for ( auto& w : m_workers ) {
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                continue;
                            }
                            if ( !w.reaped && w.spawn.pid > 0 ) {
                                long const pid = w.spawn.pid;
                                killWorkerGroup( pid );
                                reapWorker( pid, true );
                                w.reaped = true;
                            }
                            if ( w.reaped ) {
                                parallelCoordinatorKillReapedGroupIfChannelHeld(
                                    w, w.spawn.pid );
                            }
                        }
                    }

                    void cleanupAll() {
                        killAndReapAll();
                        for ( auto& w : m_workers ) {
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                continue;
                            }
                            parallelCoordinatorMarkDead( w );
                        }
                    }

                private:
                    std::vector<ParallelCoordinatorWorker> m_workers;
                };

                ParallelRunResult
                parallelCoordinatorFail( ReplayEngine& engine,
                                         std::string const& message ) {
                    engine.runEnded();
                    Catch::cerr() << "Catch2 --parallel: " << message << '\n'
                                  << std::flush;
                    ParallelRunResult result;
                    result.totals = engine.exitCodeTotals();
                    result.fatalError = true;
                    return result;
                }

                class ParallelCoordinator {
                public:
                    ParallelCoordinator(
                        ReplayEngine& engine,
                        Config const& config,
                        std::vector<TestCaseHandle const*> const& runList,
                        std::vector<std::uint64_t> registryIndices,
                        std::size_t workerCount,
                        std::uint64_t expectedFingerprint,
                        std::uint64_t expectedTestCount,
                        std::string welcomePayload,
                        std::string executablePath,
                        std::vector<std::string> argv,
                        std::int64_t timeoutMs ):
                        m_engine( engine ),
                        m_config( config ),
                        m_runList( runList ),
                        m_registryIndices( CATCH_MOVE( registryIndices ) ),
                        m_scheduler(
                            runList.size(), workerCount, kMaxBufferedBytes ),
                        m_reorderBuffer( runList.size() ),
                        m_workerCount( workerCount ),
                        m_workers( workerCount ),
                        m_expectedFingerprint( expectedFingerprint ),
                        m_expectedTestCount( expectedTestCount ),
                        m_welcomePayload( CATCH_MOVE( welcomePayload ) ),
                        m_executablePath( CATCH_MOVE( executablePath ) ),
                        m_argv( CATCH_MOVE( argv ) ),
                        m_timeoutMs( timeoutMs ) {}

                    ParallelRunResult run() {
                        if ( m_config.verbosity() >= Verbosity::High ) {
                            Catch::cerr() << "Running " << m_runList.size()
                                          << " test cases on " << m_workerCount
                                          << " worker processes\n"
                                          << std::flush;
                        }
                        if ( m_workerCount == 0 || m_runList.empty() ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                            }
                            ParallelRunResult result;
                            result.totals = m_engine.exitCodeTotals();
                            return result;
                        }

                        std::int64_t const spawnNow =
                            parallelCoordinatorNowMs();
                        for ( std::size_t i = 0; i < m_workerCount; ++i ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return ParallelRunResult{};
                            }
                            std::string spawnError;
                            if ( !spawnSlot( i, spawnNow, spawnError ) ) {
                                if ( m_interruptGuard.pendingSignal() != 0 ) {
                                    handleInterrupt();
                                    return ParallelRunResult{};
                                }
                                return fail(
                                    "worker process failed to start: spawn "
                                    "failed: " +
                                    spawnError );
                            }
                        }

                        while ( !m_fatal ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                break;
                            }

                            std::int64_t const loopNow =
                                parallelCoordinatorNowMs();
                            std::vector<std::int64_t> deadlines;
                            std::vector<PollEntry> entries;
                            std::vector<ParallelCoordinatorPollTarget> targets;
                            collectPoll( deadlines, entries, targets );
                            int timeoutMs = Scheduler::computePollTimeoutMs(
                                loopNow, deadlines );
                            timeoutMs = std::max( timeoutMs, 0 );
                            timeoutMs = std::min( timeoutMs, 1000 );

                            int const ready = pollFds( entries, timeoutMs );
                            if ( ready < 0 ) {
                                setFatal(
                                    "failed to wait for worker processes" );
                                break;
                            }
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                break;
                            }

                            std::int64_t const eventNow =
                                parallelCoordinatorNowMs();
                            processPollEntries( entries, targets, eventNow );
                            if ( m_fatal ) { break; }

                            livenessSweep( parallelCoordinatorNowMs() );
                            if ( m_fatal ) { break; }

                            std::int64_t const deadlineNow =
                                parallelCoordinatorNowMs();
                            processDeadlines( deadlineNow );
                            if ( m_fatal ) { break; }

                            dispatchAvailable( deadlineNow );
                            if ( m_fatal ) { break; }

                            respawnNeeded( deadlineNow );
                            if ( m_fatal ) { break; }

                            if ( !m_shuttingDown && completionReady() ) {
                                beginShutdown( parallelCoordinatorNowMs() );
                            }
                            if ( m_shuttingDown && allWorkersDead() ) { break; }
                            if ( m_scheduler.hasUndispatched() &&
                                 !hasRunnableWorker() ) {
                                setFatal( "no worker processes can run the "
                                          "remaining test cases" );
                                break;
                            }
                        }

                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return ParallelRunResult{};
                        }
                        if ( m_fatal ) { return fail( m_fatalMessage ); }
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return ParallelRunResult{};
                        }
                        ParallelRunResult result;
                        result.totals = m_engine.exitCodeTotals();
                        return result;
                    }

                private:
                    void setFatal( std::string const& message ) {
                        if ( !m_fatal ) {
                            m_fatal = true;
                            m_fatalMessage = message;
                        }
                    }

                    ParallelRunResult fail( std::string const& message ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return ParallelRunResult{};
                        }
                        m_workers.cleanupAll();
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return ParallelRunResult{};
                        }
                        ParallelRunResult result =
                            parallelCoordinatorFail( m_engine, message );
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return ParallelRunResult{};
                        }
                        return result;
                    }

                    void handleInterrupt() {
                        int const signalNumber =
                            m_interruptGuard.pendingSignal();
                        std::uint64_t const nextIndex =
                            static_cast<std::uint64_t>(
                                m_reorderBuffer.nextIndex() );
                        std::size_t target = m_workers.size();
                        for ( std::size_t i = 0; i < m_workers.size(); ++i ) {
                            ParallelCoordinatorWorker const& w = m_workers[i];
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Busy &&
                                 w.assembler && w.runIndex == nextIndex ) {
                                target = i;
                                break;
                            }
                        }
                        m_workers.killAndReapAll();
                        bool haveSynthetic = false;
                        TestCaseRecord synthetic;
                        if ( target < m_workers.size() &&
                             nextIndex < m_runList.size() ) {
                            ParallelCoordinatorWorker& w = m_workers[target];
                            TestCaseRecord raw =
                                w.assembler
                                    ? w.assembler->releaseRawOutputOnly()
                                    : TestCaseRecord();
                            bool ignoredLimitExceeded = false;
                            drainRawAfterKill( w,
                                               raw.rawStdOut,
                                               raw.rawStdErr,
                                               ignoredLimitExceeded );
                            TestCaseInfo const& info =
                                m_runList[static_cast<std::size_t>( nextIndex )]
                                    ->getTestCaseInfo();
                            char const* const description =
                                interruptSignalDescription( signalNumber );
                            std::string const message =
                                description != nullptr
                                    ? std::string( description )
                                    : "Interrupted by signal " +
                                          std::to_string( signalNumber );
                            synthetic = makeSyntheticFailureRecord(
                                nextIndex,
                                info,
                                SyntheticReason::Interrupted,
                                message,
                                CATCH_MOVE( raw.rawStdOut ),
                                CATCH_MOVE( raw.rawStdErr ) );
                            haveSynthetic = true;
                        }
                        m_workers.cleanupAll();
                        m_reorderBuffer = ReorderBuffer( m_runList.size() );
                        if ( haveSynthetic ) {
                            CATCH_TRY {
                                m_engine.replay( CATCH_MOVE( synthetic ) );
                            }
                            CATCH_CATCH_ALL {}
                        }
                        CATCH_TRY { m_engine.runEnded(); }
                        CATCH_CATCH_ALL {}
                        m_interruptGuard.reraise();
                        setFatal( "test run interrupted" );
                    }

                    bool spawnSlot( std::size_t index,
                                    std::int64_t now,
                                    std::string& error ) {
                        ParallelCoordinatorWorker fresh;
                        SpawnResult const spawnResult =
                            spawnWorker( m_executablePath, m_argv );
                        if ( !spawnResult.ok() ) {
                            error = spawnResult.error;
                            return false;
                        }
                        fresh.spawn = spawnResult.worker;
                        fresh.state = ParallelCoordinatorWorkerState::Starting;
                        fresh.helloDeadlineMs =
                            now + kParallelCoordinatorHelloTimeoutMs;
                        fresh.reaped = false;
                        fresh.needsRespawn = false;
                        m_workers[index] = CATCH_MOVE( fresh );
                        return true;
                    }

                    void
                    collectPoll( std::vector<std::int64_t>& deadlines,
                                 std::vector<PollEntry>& entries,
                                 std::vector<ParallelCoordinatorPollTarget>&
                                     targets ) const {
                        int const interruptFd = m_interruptGuard.fd();
                        if ( interruptFd >= 0 ) {
                            PollEntry pollEntry;
                            pollEntry.fd = interruptFd;
                            pollEntry.wantRead = true;
                            entries.push_back( pollEntry );
                            targets.push_back( ParallelCoordinatorPollTarget{
                                ParallelCoordinatorPollKind::Interrupt, 0 } );
                        }

                        auto const& workers = m_workers.workers();
                        for ( std::size_t i = 0; i < workers.size(); ++i ) {
                            ParallelCoordinatorWorker const& w = workers[i];
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                continue;
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Starting &&
                                 w.helloDeadlineMs >= 0 ) {
                                deadlines.push_back( w.helloDeadlineMs );
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Busy &&
                                 w.busyDeadlineMs >= 0 ) {
                                deadlines.push_back( w.busyDeadlineMs );
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Retiring &&
                                 w.retireDeadlineMs >= 0 ) {
                                deadlines.push_back( w.retireDeadlineMs );
                            }
                            if ( w.spawn.controlFd >= 0 ) {
                                PollEntry pollEntry;
                                pollEntry.fd = w.spawn.controlFd;
                                pollEntry.wantRead = true;
                                pollEntry.wantWrite =
                                    w.outgoingOffset < w.outgoing.size();
                                entries.push_back( pollEntry );
                                targets.push_back(
                                    ParallelCoordinatorPollTarget{
                                        ParallelCoordinatorPollKind::Control,
                                        i } );
                            }
                            if ( w.spawn.stdoutFd >= 0 ) {
                                PollEntry pollEntry;
                                pollEntry.fd = w.spawn.stdoutFd;
                                pollEntry.wantRead = true;
                                entries.push_back( pollEntry );
                                targets.push_back(
                                    ParallelCoordinatorPollTarget{
                                        ParallelCoordinatorPollKind::Stdout,
                                        i } );
                            }
                            if ( w.spawn.stderrFd >= 0 ) {
                                PollEntry pollEntry;
                                pollEntry.fd = w.spawn.stderrFd;
                                pollEntry.wantRead = true;
                                entries.push_back( pollEntry );
                                targets.push_back(
                                    ParallelCoordinatorPollTarget{
                                        ParallelCoordinatorPollKind::Stderr,
                                        i } );
                            }
                        }
                    }

                    void flushWorkerOutgoing( std::size_t index ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.state == ParallelCoordinatorWorkerState::Dead ||
                             w.spawn.controlFd < 0 ) {
                            return;
                        }
                        while ( w.outgoingOffset < w.outgoing.size() ) {
                            std::size_t written = 0;
                            IoResult const result =
                                sendSome( w.spawn.controlFd,
                                          w.outgoing.data() + w.outgoingOffset,
                                          w.outgoing.size() - w.outgoingOffset,
                                          written );
                            if ( result == IoResult::Ok ) {
                                w.outgoingOffset += written;
                                continue;
                            }
                            if ( result == IoResult::WouldBlock ) { return; }
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Retiring ) {
                                w.outgoing.clear();
                                w.outgoingOffset = 0;
                                return;
                            }
                            handleControlChannelClosed( index );
                            return;
                        }
                        w.outgoing.clear();
                        w.outgoingOffset = 0;
                    }

                    void processPollEntries(
                        std::vector<PollEntry> const& entries,
                        std::vector<ParallelCoordinatorPollTarget> const&
                            targets,
                        std::int64_t now ) {
                        for ( std::size_t e = 0; e < entries.size(); ++e ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            if ( m_fatal ) { return; }
                            PollEntry const& pollEntry = entries[e];
                            if ( !pollEntry.readable && !pollEntry.writable ) {
                                continue;
                            }
                            ParallelCoordinatorPollTarget const target =
                                targets[e];
                            if ( target.kind ==
                                 ParallelCoordinatorPollKind::Interrupt ) {
                                if ( m_interruptGuard.pendingSignal() != 0 ) {
                                    handleInterrupt();
                                    return;
                                }
                                continue;
                            }
                            std::size_t const index = target.workerIndex;
                            if ( index >= m_workers.size() ) { continue; }
                            ParallelCoordinatorWorker& w = m_workers[index];
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                continue;
                            }
                            if ( target.kind ==
                                 ParallelCoordinatorPollKind::Control ) {
                                if ( pollEntry.fd != w.spawn.controlFd ) {
                                    continue;
                                }
                                if ( pollEntry.readable ) {
                                    processControlReadable( index, now );
                                    if ( m_fatal ) { return; }
                                    if ( m_workers[index].state ==
                                         ParallelCoordinatorWorkerState::
                                             Dead ) {
                                        continue;
                                    }
                                }
                                if ( pollEntry.writable ) {
                                    ParallelCoordinatorWorker& current =
                                        m_workers[index];
                                    if ( current.state !=
                                             ParallelCoordinatorWorkerState::
                                                 Dead &&
                                         current.spawn.controlFd ==
                                             pollEntry.fd ) {
                                        flushWorkerOutgoing( index );
                                    }
                                }
                            } else {
                                bool const isStdout =
                                    target.kind ==
                                    ParallelCoordinatorPollKind::Stdout;
                                int const fd = isStdout ? w.spawn.stdoutFd
                                                        : w.spawn.stderrFd;
                                if ( pollEntry.readable && fd >= 0 &&
                                     pollEntry.fd == fd ) {
                                    drainRawFd( index, isStdout );
                                }
                            }
                        }
                    }

                    void processControlReadable( std::size_t index,
                                                 std::int64_t now ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.spawn.controlFd < 0 ) { return; }
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Retiring ) {
                            drainRetiringControl( index );
                            return;
                        }

                        std::string chunk;
                        for ( int readChunk = 0;
                              readChunk <
                              kParallelCoordinatorControlReadChunkLimit;
                              ++readChunk ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            if ( m_fatal ) { return; }
                            ParallelCoordinatorWorker& current =
                                m_workers[index];
                            if ( current.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                return;
                            }
                            chunk.clear();
                            IoResult const result =
                                readSome( current.spawn.controlFd,
                                          chunk,
                                          kParallelCoordinatorReadChunkSize );
                            if ( result == IoResult::Ok ) {
                                current.frameReader.feed( chunk.data(),
                                                          chunk.size() );
                                processFrames( index, now );
                                if ( m_fatal ) { return; }
                                if ( m_workers[index].state ==
                                     ParallelCoordinatorWorkerState::Dead ) {
                                    return;
                                }
                                if ( m_workers[index].state ==
                                     ParallelCoordinatorWorkerState::
                                         Retiring ) {
                                    return;
                                }
                                continue;
                            }
                            if ( result == IoResult::WouldBlock ) { return; }
                            handleControlChannelClosed( index );
                            return;
                        }
                    }

                    void processFrames( std::size_t index, std::int64_t now ) {
                        for ( ;; ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            if ( m_fatal ) { return; }
                            ParallelCoordinatorWorker& w = m_workers[index];
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                return;
                            }
                            Message message;
                            FrameReader::Status const status =
                                w.frameReader.next( message );
                            if ( status == FrameReader::Status::NeedMore ) {
                                return;
                            }
                            if ( status == FrameReader::Status::Error ) {
                                handleFrameError( index );
                                return;
                            }
                            handleControlMessage(
                                index, CATCH_MOVE( message ), now );
                            if ( m_fatal ) { return; }
                            if ( m_workers[index].state ==
                                     ParallelCoordinatorWorkerState::Dead ||
                                 m_workers[index].state ==
                                     ParallelCoordinatorWorkerState::
                                         Retiring ) {
                                return;
                            }
                        }
                    }

                    void handleFrameError( std::size_t index ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        std::string const detail = w.frameReader.errorMessage();
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Starting ) {
                            failStartup(
                                index, "sent an invalid handshake: " + detail );
                            return;
                        }
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Ready ) {
                            setFatal( "worker process sent invalid data while "
                                      "idle: " +
                                      detail );
                            return;
                        }
                        if ( w.state != ParallelCoordinatorWorkerState::Busy ) {
                            return;
                        }
                        SyntheticReason const reason =
                            w.frameReader.limitExceeded()
                                ? SyntheticReason::OutputLimitExceeded
                                : SyntheticReason::ProtocolError;
                        ExitStatus status;
                        if ( !w.reaped ) {
                            status = parallelCoordinatorKillAndReap( w );
                        }
                        finishBusyWorkerFailure(
                            index, reason, detail, status, -1 );
                    }

                    void handleControlMessage( std::size_t index,
                                               Message&& message,
                                               std::int64_t now ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( message.type == MessageType::WorkerError ) {
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Retiring ) {
                                return;
                            }
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            WorkerErrorMessage workerError;
                            std::string decodeError;
                            if ( !decode( StringRef( message.payload ),
                                          workerError,
                                          decodeError ) ) {
                                handleMalformedControl(
                                    index,
                                    "invalid WorkerError payload: " +
                                        decodeError );
                                return;
                            }
                            if ( workerError.text.size() >
                                 kParallelCoordinatorWorkerErrorLimit ) {
                                workerError.text.resize(
                                    kParallelCoordinatorWorkerErrorLimit );
                                workerError.text += "\n...[truncated]";
                            }
                            setFatal( workerError.text );
                            return;
                        }
                        switch ( w.state ) {
                        case ParallelCoordinatorWorkerState::Starting:
                            handleHello( index, CATCH_MOVE( message ) );
                            return;
                        case ParallelCoordinatorWorkerState::Ready:
                            setFatal( "worker process sent unexpected data "
                                      "while idle" );
                            return;
                        case ParallelCoordinatorWorkerState::Busy:
                            handleBusyMessage(
                                index, CATCH_MOVE( message ), now );
                            return;
                        case ParallelCoordinatorWorkerState::Retiring:
                        case ParallelCoordinatorWorkerState::Dead:
                            return;
                        }
                    }

                    void handleMalformedControl( std::size_t index,
                                                 std::string const& detail ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Starting ) {
                            failStartup(
                                index, "sent an invalid handshake: " + detail );
                            return;
                        }
                        if ( w.state == ParallelCoordinatorWorkerState::Busy ) {
                            ExitStatus status;
                            if ( !w.reaped ) {
                                status = parallelCoordinatorKillAndReap( w );
                            }
                            finishBusyWorkerFailure(
                                index,
                                SyntheticReason::ProtocolError,
                                detail,
                                status,
                                -1 );
                            return;
                        }
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Ready ) {
                            setFatal( "worker process sent invalid data while "
                                      "idle: " +
                                      detail );
                        }
                    }

                    void handleHello( std::size_t index, Message&& message ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( message.type != MessageType::Hello ) {
                            failStartup(
                                index,
                                "sent an invalid handshake: expected Hello "
                                "message" );
                            return;
                        }
                        HelloMessage hello;
                        std::string decodeError;
                        if ( !decode( StringRef( message.payload ),
                                      hello,
                                      decodeError ) ) {
                            failStartup(
                                index,
                                "sent an invalid handshake: invalid Hello "
                                "message: " +
                                    decodeError );
                            return;
                        }
                        if ( hello.pid !=
                             static_cast<std::uint64_t>( w.spawn.pid ) ) {
                            failStartup(
                                index,
                                "sent an invalid handshake: reported pid " +
                                    std::to_string( hello.pid ) +
                                    " does not match spawned pid " +
                                    std::to_string( w.spawn.pid ) );
                            return;
                        }
                        if ( hello.registryFingerprint !=
                                 m_expectedFingerprint ||
                             hello.testCount != m_expectedTestCount ) {
                            setFatal(
                                "worker test registry differs from the parent "
                                "process (registry fingerprint mismatch); "
                                "--parallel requires every worker to register "
                                "exactly the same tests" );
                            return;
                        }
                        w.state = ParallelCoordinatorWorkerState::Ready;
                        w.helloDeadlineMs = -1;
                        w.startupOutput.clear();
                        appendFrames( MessageType::Welcome,
                                      StringRef( m_welcomePayload ),
                                      w.outgoing );
                        flushWorkerOutgoing( index );
                    }

                    void handleBusyMessage( std::size_t index,
                                            Message&& message,
                                            std::int64_t now ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        RecordAssembler::Status const status =
                            w.assembler->add( CATCH_MOVE( message ) );
                        if ( status == RecordAssembler::Status::InProgress ) {
                            return;
                        }
                        if ( status == RecordAssembler::Status::Error ) {
                            SyntheticReason const reason =
                                w.assembler->limitExceeded()
                                    ? SyntheticReason::OutputLimitExceeded
                                    : SyntheticReason::ProtocolError;
                            std::string const detail = w.assembler->error();
                            ExitStatus exitStatus;
                            if ( !w.reaped ) {
                                exitStatus =
                                    parallelCoordinatorKillAndReap( w );
                            }
                            finishBusyWorkerFailure(
                                index, reason, detail, exitStatus, -1 );
                            return;
                        }

                        drainRawFd( index, true );
                        if ( m_fatal ) { return; }
                        if ( m_workers[index].state ==
                             ParallelCoordinatorWorkerState::Dead ) {
                            return;
                        }
                        drainRawFd( index, false );
                        if ( m_fatal ) { return; }
                        ParallelCoordinatorWorker& finished = m_workers[index];
                        if ( finished.state ==
                             ParallelCoordinatorWorkerState::Dead ) {
                            return;
                        }
                        TestCaseRecord record = finished.assembler->release();
                        bool const sawFatalError = record.sawFatalError;
                        finished.assembler.reset();
                        finished.busyDeadlineMs = -1;
                        if ( sawFatalError ) {
                            finished.state =
                                ParallelCoordinatorWorkerState::Retiring;
                            finished.retireDeadlineMs =
                                now + kParallelCoordinatorShutdownGraceMs;
                        } else {
                            finished.state =
                                ParallelCoordinatorWorkerState::Ready;
                        }
                        m_reorderBuffer.put( CATCH_MOVE( record ) );
                        drainReplay();
                    }

                    void drainReplay() {
                        while ( m_reorderBuffer.hasNext() ) {
                            TestCaseRecord next = m_reorderBuffer.takeNext();
                            m_engine.replay( CATCH_MOVE( next ) );
                        }
                    }

                    void handleControlChannelClosed( std::size_t index ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.state == ParallelCoordinatorWorkerState::Dead ) {
                            return;
                        }
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Starting ) {
                            ExitStatus status;
                            if ( !w.reaped ) {
                                status = parallelCoordinatorKillAndReap( w );
                            }
                            failStartup( index,
                                         "exited before the handshake (" +
                                             status.describe() + ")" );
                            return;
                        }
                        if ( w.state ==
                             ParallelCoordinatorWorkerState::Ready ) {
                            if ( !w.reaped ) {
                                parallelCoordinatorKillAndReap( w );
                            }
                            parallelCoordinatorMarkDead( w );
                            handleIdleDeath( index );
                            return;
                        }
                        if ( w.state == ParallelCoordinatorWorkerState::Busy ) {
                            ExitStatus status;
                            long killGroupPid = -1;
                            if ( !w.reaped ) {
                                status = parallelCoordinatorKillAndReap( w );
                            } else {
                                // The control channel is known to be closed,
                                // even if the descriptor has not been closed
                                // yet. Let finishBusyWorkerFailure drain the
                                // raw channels and only signal the process
                                // group if a surviving descendant still holds
                                // one open.
                                closeFd( w.spawn.controlFd );
                                killGroupPid = w.spawn.pid;
                            }
                            finishBusyWorkerFailure( index,
                                                     SyntheticReason::Crashed,
                                                     std::string(),
                                                     status,
                                                     killGroupPid );
                            return;
                        }
                        if ( w.state ==
                                 ParallelCoordinatorWorkerState::Retiring &&
                             !w.reaped ) {
                            ExitStatus const status =
                                reapWorker( w.spawn.pid, false );
                            if ( status.known ) {
                                w.reaped = true;
                                parallelCoordinatorMarkDead( w );
                                if ( !m_shuttingDown &&
                                     m_scheduler.hasUndispatched() ) {
                                    m_workers[index].needsRespawn = true;
                                }
                            }
                        }
                    }

                    void
                    finishBusyWorkerFailure( std::size_t index,
                                             SyntheticReason reason,
                                             std::string detail,
                                             ExitStatus const& status,
                                             long killGroupIfChannelHeldPid ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( reason == SyntheticReason::Crashed &&
                             detail.empty() ) {
                            detail = status.describe();
                        }
                        TestCaseRecord raw =
                            w.assembler ? w.assembler->releaseRawOutputOnly()
                                        : TestCaseRecord();
                        bool rawLimitExceeded = false;
                        drainRawAfterKill(
                            w, raw.rawStdOut, raw.rawStdErr, rawLimitExceeded );
                        if ( rawLimitExceeded ) {
                            reason = SyntheticReason::OutputLimitExceeded;
                        }
                        parallelCoordinatorKillReapedGroupIfChannelHeld(
                            w, killGroupIfChannelHeldPid );
                        std::uint64_t const runIndex = w.runIndex;
                        TestCaseInfo const& testInfo =
                            m_runList[static_cast<std::size_t>( runIndex )]
                                ->getTestCaseInfo();
                        TestCaseRecord record = makeSyntheticFailureRecord(
                            runIndex,
                            testInfo,
                            reason,
                            detail,
                            CATCH_MOVE( raw.rawStdOut ),
                            CATCH_MOVE( raw.rawStdErr ) );
                        bool const wantRespawn =
                            !m_shuttingDown && m_scheduler.hasUndispatched();
                        parallelCoordinatorMarkDead( w );
                        m_workers[index].needsRespawn = wantRespawn;
                        m_reorderBuffer.put( CATCH_MOVE( record ) );
                        drainReplay();
                    }

                    void drainRawAfterKill( ParallelCoordinatorWorker& w,
                                            std::string& rawOut,
                                            std::string& rawErr,
                                            bool& limitExceeded ) {
                        drainRawAfterKillPipe(
                            w.spawn.stdoutFd, rawOut, rawErr, limitExceeded );
                        drainRawAfterKillPipe(
                            w.spawn.stderrFd, rawErr, rawOut, limitExceeded );
                    }

                    void drainRawAfterKillPipe( int& fd,
                                                std::string& destination,
                                                std::string const& other,
                                                bool& limitExceeded ) {
                        if ( fd < 0 ) { return; }
                        std::string chunk;
                        for ( ;; ) {
                            chunk.clear();
                            IoResult const result = readSome(
                                fd, chunk, kParallelCoordinatorReadChunkSize );
                            if ( result == IoResult::Ok ) {
                                if ( chunk.empty() ) { continue; }
                                std::uint64_t const used =
                                    static_cast<std::uint64_t>(
                                        destination.size() ) +
                                    static_cast<std::uint64_t>( other.size() );
                                if ( used >= kMaxTestBytes ) {
                                    // Stop reading once the cap is reached so
                                    // a still-writing descendant cannot spin
                                    // this loop.
                                    limitExceeded = true;
                                    closeFd( fd );
                                    return;
                                }
                                std::uint64_t remaining = kMaxTestBytes - used;
                                std::size_t toAppend = chunk.size();
                                if ( static_cast<std::uint64_t>( toAppend ) >
                                     remaining ) {
                                    toAppend =
                                        static_cast<std::size_t>( remaining );
                                    limitExceeded = true;
                                }
                                destination.append( chunk.data(), toAppend );
                                continue;
                            }
                            if ( result == IoResult::WouldBlock ) { return; }
                            closeFd( fd );
                            return;
                        }
                    }

                    void failStartup( std::size_t index,
                                      std::string const& reason ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        drainStartupOutputPipes( index );
                        std::string message =
                            "worker process failed to start: " + reason;
                        std::string const& captured =
                            m_workers[index].startupOutput;
                        if ( !captured.empty() ) {
                            message += '\n';
                            message += captured;
                        }
                        setFatal( message );
                    }

                    void drainStartupOutputPipes( std::size_t index ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        drainNonBusyPipe( w.spawn.stdoutFd, w.startupOutput );
                        drainNonBusyPipe( w.spawn.stderrFd, w.startupOutput );
                    }

                    void drainNonBusyPipe( int& fd, std::string& destination ) {
                        if ( fd < 0 ) { return; }
                        std::string chunk;
                        std::size_t totalRead = 0;
                        for ( int readChunk = 0;
                              readChunk <
                                  kParallelCoordinatorNonBusyReadChunkLimit &&
                              totalRead < kParallelCoordinatorNonBusyByteLimit;
                              ++readChunk ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            chunk.clear();
                            std::size_t const remaining =
                                kParallelCoordinatorNonBusyByteLimit -
                                totalRead;
                            std::size_t const maxBytes =
                                remaining < kParallelCoordinatorReadChunkSize
                                    ? remaining
                                    : kParallelCoordinatorReadChunkSize;
                            IoResult const result =
                                readSome( fd, chunk, maxBytes );
                            if ( result == IoResult::Ok ) {
                                if ( chunk.empty() ) { continue; }
                                totalRead += chunk.size();
                                appendStartupOutput(
                                    destination, chunk.data(), chunk.size() );
                                continue;
                            }
                            if ( result == IoResult::WouldBlock ) { return; }
                            closeFd( fd );
                            return;
                        }
                    }

                    void appendStartupOutput( std::string& destination,
                                              char const* data,
                                              std::size_t size ) {
                        if ( destination.size() >=
                             kParallelCoordinatorStartupOutputLimit ) {
                            return;
                        }
                        std::size_t const remaining =
                            kParallelCoordinatorStartupOutputLimit -
                            destination.size();
                        std::size_t const toAppend =
                            size < remaining ? size : remaining;
                        destination.append( data, toAppend );
                    }

                    void drainRawFd( std::size_t index, bool isStdout ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        int& fd =
                            isStdout ? w.spawn.stdoutFd : w.spawn.stderrFd;
                        if ( fd < 0 ) { return; }
                        if ( w.state == ParallelCoordinatorWorkerState::Busy &&
                             w.assembler ) {
                            std::string chunk;
                            for ( int readChunk = 0;
                                  readChunk <
                                  kParallelCoordinatorControlReadChunkLimit;
                                  ++readChunk ) {
                                if ( m_interruptGuard.pendingSignal() != 0 ) {
                                    handleInterrupt();
                                    return;
                                }
                                chunk.clear();
                                IoResult const result = readSome(
                                    fd,
                                    chunk,
                                    kParallelCoordinatorReadChunkSize );
                                if ( result == IoResult::Ok ) {
                                    if ( chunk.empty() ) { continue; }
                                    RecordAssembler::Status const status =
                                        isStdout
                                            ? w.assembler->addRawStdOut(
                                                  chunk.data(), chunk.size() )
                                            : w.assembler->addRawStdErr(
                                                  chunk.data(), chunk.size() );
                                    if ( status ==
                                         RecordAssembler::Status::Error ) {
                                        SyntheticReason const reason =
                                            w.assembler->limitExceeded()
                                                ? SyntheticReason::
                                                      OutputLimitExceeded
                                                : SyntheticReason::
                                                      ProtocolError;
                                        std::string const detail =
                                            w.assembler->error();
                                        ExitStatus exitStatus;
                                        if ( !w.reaped ) {
                                            exitStatus =
                                                parallelCoordinatorKillAndReap(
                                                    w );
                                        }
                                        finishBusyWorkerFailure( index,
                                                                 reason,
                                                                 detail,
                                                                 exitStatus,
                                                                 -1 );
                                        return;
                                    }
                                    continue;
                                }
                                if ( result == IoResult::WouldBlock ) {
                                    return;
                                }
                                closeFd( fd );
                                return;
                            }
                            return;
                        }
                        drainNonBusyPipe( fd, w.startupOutput );
                    }

                    void drainRetiringControl( std::size_t index ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.spawn.controlFd < 0 ) { return; }
                        std::string discard;
                        for ( int readChunk = 0;
                              readChunk <
                              kParallelCoordinatorControlReadChunkLimit;
                              ++readChunk ) {
                            discard.clear();
                            IoResult const result =
                                readSome( w.spawn.controlFd,
                                          discard,
                                          kParallelCoordinatorReadChunkSize );
                            if ( result == IoResult::Ok ) { continue; }
                            if ( result == IoResult::WouldBlock ) { return; }
                            closeFd( w.spawn.controlFd );
                            reapRetiringNonBlocking( index );
                            return;
                        }
                    }

                    void reapRetiringNonBlocking( std::size_t index ) {
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.state !=
                                 ParallelCoordinatorWorkerState::Retiring ||
                             w.reaped || w.spawn.pid <= 0 ) {
                            return;
                        }
                        ExitStatus const status =
                            reapWorker( w.spawn.pid, false );
                        if ( !status.known ) { return; }
                        w.reaped = true;
                        parallelCoordinatorMarkDead( w );
                        if ( !m_shuttingDown &&
                             m_scheduler.hasUndispatched() ) {
                            m_workers[index].needsRespawn = true;
                        }
                    }

                    void livenessSweep( std::int64_t now ) {
                        for ( std::size_t i = 0; i < m_workers.size(); ++i ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            if ( m_fatal ) { return; }
                            ParallelCoordinatorWorker& w = m_workers[i];
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Dead ||
                                 w.reaped || w.spawn.pid <= 0 ) {
                                continue;
                            }
                            ExitStatus const status =
                                reapWorker( w.spawn.pid, false );
                            if ( !status.known ) {
                                // Still running, or ECHILD: treat as alive and
                                // rely on EOF/deadlines to finish it.
                                continue;
                            }
                            w.reaped = true;
                            switch ( w.state ) {
                            case ParallelCoordinatorWorkerState::Starting:
                                failStartup( i,
                                             "exited before the handshake (" +
                                                 status.describe() + ")" );
                                break;
                            case ParallelCoordinatorWorkerState::Ready:
                                parallelCoordinatorMarkDead( w );
                                handleIdleDeath( i );
                                break;
                            case ParallelCoordinatorWorkerState::Busy: {
                                long const reapedPid = w.spawn.pid;
                                if ( tryCompleteReapedBusyWorker( i, now ) ) {
                                    break;
                                }
                                if ( m_fatal ) { return; }
                                finishBusyWorkerFailure(
                                    i,
                                    SyntheticReason::Crashed,
                                    std::string(),
                                    status,
                                    reapedPid );
                                break;
                            }
                            case ParallelCoordinatorWorkerState::Retiring:
                                parallelCoordinatorMarkDead( w );
                                if ( !m_shuttingDown &&
                                     m_scheduler.hasUndispatched() ) {
                                    m_workers[i].needsRespawn = true;
                                }
                                break;
                            case ParallelCoordinatorWorkerState::Dead:
                                break;
                            }
                        }
                    }

                    void drainControlDiscard( ParallelCoordinatorWorker& w ) {
                        int& fd = w.spawn.controlFd;
                        if ( fd < 0 ) { return; }
                        std::string discard;
                        for ( int readChunk = 0;
                              readChunk <
                              kParallelCoordinatorControlReadChunkLimit;
                              ++readChunk ) {
                            discard.clear();
                            IoResult const result =
                                readSome( fd,
                                          discard,
                                          kParallelCoordinatorReadChunkSize );
                            if ( result == IoResult::Ok ) { continue; }
                            if ( result == IoResult::WouldBlock ) { return; }
                            closeFd( fd );
                            return;
                        }
                    }

                    // Feeds any control data still buffered for a reaped
                    // Busy worker through the normal FrameReader path. Returns
                    // true when a complete record was handled (or the worker
                    // was otherwise transitioned); false when the worker must
                    // be failed synthetically.
                    bool tryCompleteReapedBusyWorker( std::size_t index,
                                                      std::int64_t now ) {
                        if ( m_workers[index].spawn.controlFd >= 0 ) {
                            std::string chunk;
                            for ( int readChunk = 0;
                                  readChunk <
                                  kParallelCoordinatorControlReadChunkLimit;
                                  ++readChunk ) {
                                if ( m_interruptGuard.pendingSignal() != 0 ) {
                                    handleInterrupt();
                                    return true;
                                }
                                if ( m_fatal ) { return true; }
                                ParallelCoordinatorWorker& current =
                                    m_workers[index];
                                if ( current.state !=
                                     ParallelCoordinatorWorkerState::Busy ) {
                                    break;
                                }
                                chunk.clear();
                                IoResult const result = readSome(
                                    current.spawn.controlFd,
                                    chunk,
                                    kParallelCoordinatorReadChunkSize );
                                if ( result == IoResult::Ok ) {
                                    if ( chunk.empty() ) { continue; }
                                    current.frameReader.feed( chunk.data(),
                                                              chunk.size() );
                                    processFrames( index, now );
                                    if ( m_fatal ) { return true; }
                                    continue;
                                }
                                if ( result == IoResult::WouldBlock ) { break; }
                                closeFd( current.spawn.controlFd );
                                break;
                            }
                        }
                        ParallelCoordinatorWorker& done = m_workers[index];
                        if ( done.state ==
                             ParallelCoordinatorWorkerState::Busy ) {
                            return false;
                        }
                        if ( done.state ==
                             ParallelCoordinatorWorkerState::Dead ) {
                            return true;
                        }
                        // The complete record was replayed, but the worker
                        // process is gone. Drain any remaining control bytes
                        // and clean up its process group only if a surviving
                        // descendant still holds a channel open.
                        drainControlDiscard( done );
                        parallelCoordinatorKillReapedGroupIfChannelHeld(
                            done, done.spawn.pid );
                        bool const wantRespawn =
                            !m_shuttingDown && m_scheduler.hasUndispatched();
                        parallelCoordinatorMarkDead( done );
                        m_workers[index].needsRespawn = wantRespawn;
                        return true;
                    }

                    void handleIdleDeath( std::size_t index ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        if ( m_shuttingDown ) { return; }
                        if ( !m_scheduler.hasUndispatched() ) { return; }
                        m_scheduler.noteIdleDeath();
                        if ( m_scheduler.idleDeathBudgetExhausted() ) {
                            setFatal( "worker process idle death budget "
                                      "exhausted" );
                            return;
                        }
                        m_workers[index].needsRespawn = true;
                    }

                    void processDeadlines( std::int64_t now ) {
                        for ( std::size_t i = 0; i < m_workers.size(); ++i ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            if ( m_fatal ) { return; }
                            ParallelCoordinatorWorker& w = m_workers[i];
                            if ( w.state ==
                                 ParallelCoordinatorWorkerState::Dead ) {
                                continue;
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Starting &&
                                 w.helloDeadlineMs >= 0 &&
                                 now >= w.helloDeadlineMs ) {
                                failStartup(
                                    i,
                                    "did not complete the handshake within "
                                    "10 s" );
                                return;
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Busy &&
                                 m_timeoutMs > 0 && w.busyDeadlineMs >= 0 &&
                                 now >= w.busyDeadlineMs ) {
                                handleTimeout( i );
                                continue;
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Retiring &&
                                 w.retireDeadlineMs >= 0 &&
                                 now >= w.retireDeadlineMs ) {
                                handleRetireDeadline( i );
                            }
                        }
                    }

                    void handleTimeout( std::size_t index ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        ExitStatus status;
                        if ( !w.reaped ) {
                            status = parallelCoordinatorKillAndReap( w );
                        }
                        std::string const detail =
                            std::to_string( m_config.parallelTimeoutSeconds() );
                        finishBusyWorkerFailure( index,
                                                 SyntheticReason::TimedOut,
                                                 detail,
                                                 status,
                                                 -1 );
                    }

                    void handleRetireDeadline( std::size_t index ) {
                        if ( m_interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt();
                            return;
                        }
                        ParallelCoordinatorWorker& w = m_workers[index];
                        if ( w.state !=
                             ParallelCoordinatorWorkerState::Retiring ) {
                            return;
                        }
                        if ( !w.reaped && w.spawn.pid > 0 ) {
                            parallelCoordinatorKillAndReap( w );
                        }
                        parallelCoordinatorMarkDead( w );
                        if ( !m_shuttingDown &&
                             m_scheduler.hasUndispatched() ) {
                            m_workers[index].needsRespawn = true;
                        }
                    }

                    void dispatchAvailable( std::int64_t now ) {
                        while ( !m_fatal && !m_shuttingDown &&
                                m_scheduler.hasUndispatched() &&
                                m_scheduler.mayDispatch(
                                    m_reorderBuffer.bufferedBytes() ) ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            std::size_t readyIndex = m_workers.size();
                            for ( std::size_t i = 0; i < m_workers.size();
                                  ++i ) {
                                if ( m_workers[i].state ==
                                     ParallelCoordinatorWorkerState::Ready ) {
                                    readyIndex = i;
                                    break;
                                }
                            }
                            if ( readyIndex >= m_workers.size() ) { return; }
                            std::size_t const runIndex = m_scheduler.takeNext();
                            if ( runIndex >= m_runList.size() ) { return; }
                            ParallelCoordinatorWorker& w =
                                m_workers[readyIndex];
                            std::uint64_t const registryIndex =
                                m_registryIndices[runIndex];
                            RunMessage run;
                            run.registryIndex = registryIndex;
                            run.testName =
                                m_runList[runIndex]->getTestCaseInfo().name;
                            std::string const payload = encode( run );
                            appendFrames( MessageType::Run,
                                          StringRef( payload ),
                                          w.outgoing );
                            w.runIndex = static_cast<std::uint64_t>( runIndex );
                            w.assembler =
                                Catch::Detail::make_unique<RecordAssembler>(
                                    w.runIndex, registryIndex, kMaxTestBytes );
                            w.state = ParallelCoordinatorWorkerState::Busy;
                            w.busyDeadlineMs =
                                m_timeoutMs > 0 ? now + m_timeoutMs : -1;
                            w.retireDeadlineMs = -1;
                            flushWorkerOutgoing( readyIndex );
                        }
                    }

                    void respawnNeeded( std::int64_t now ) {
                        if ( m_shuttingDown ) { return; }
                        for ( std::size_t i = 0; i < m_workers.size(); ++i ) {
                            if ( m_interruptGuard.pendingSignal() != 0 ) {
                                handleInterrupt();
                                return;
                            }
                            if ( m_fatal ) { return; }
                            ParallelCoordinatorWorker& w = m_workers[i];
                            if ( w.state !=
                                     ParallelCoordinatorWorkerState::Dead ||
                                 !w.needsRespawn ) {
                                continue;
                            }
                            w.needsRespawn = false;
                            if ( !m_scheduler.hasUndispatched() ) { continue; }
                            std::string spawnError;
                            if ( !spawnSlot( i, now, spawnError ) ) {
                                setFatal(
                                    "worker process failed to start: spawn "
                                    "failed: " +
                                    spawnError );
                                return;
                            }
                        }
                    }

                    bool completionReady() const {
                        if ( m_scheduler.hasUndispatched() ) { return false; }
                        auto const& workers = m_workers.workers();
                        for ( auto const& w : workers ) {
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Starting ||
                                 w.state ==
                                     ParallelCoordinatorWorkerState::Busy ) {
                                return false;
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Dead &&
                                 w.needsRespawn ) {
                                return false;
                            }
                        }
                        return true;
                    }

                    bool hasRunnableWorker() const {
                        auto const& workers = m_workers.workers();
                        for ( auto const& w : workers ) {
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Starting ||
                                 w.state ==
                                     ParallelCoordinatorWorkerState::Ready ||
                                 w.state ==
                                     ParallelCoordinatorWorkerState::Busy ||
                                 w.state == ParallelCoordinatorWorkerState::
                                                Retiring ) {
                                return true;
                            }
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Dead &&
                                 w.needsRespawn ) {
                                return true;
                            }
                        }
                        return false;
                    }

                    void beginShutdown( std::int64_t now ) {
                        m_shuttingDown = true;
                        for ( std::size_t i = 0; i < m_workers.size(); ++i ) {
                            ParallelCoordinatorWorker& w = m_workers[i];
                            if ( w.state ==
                                     ParallelCoordinatorWorkerState::Dead ||
                                 w.state == ParallelCoordinatorWorkerState::
                                                Retiring ) {
                                continue;
                            }
                            appendFrames( MessageType::Shutdown,
                                          StringRef(),
                                          w.outgoing );
                            w.state = ParallelCoordinatorWorkerState::Retiring;
                            w.retireDeadlineMs =
                                now + kParallelCoordinatorShutdownGraceMs;
                            w.helloDeadlineMs = -1;
                            w.busyDeadlineMs = -1;
                            flushWorkerOutgoing( i );
                        }
                    }

                    bool allWorkersDead() const {
                        auto const& workers = m_workers.workers();
                        for ( auto const& w : workers ) {
                            if ( w.state !=
                                 ParallelCoordinatorWorkerState::Dead ) {
                                return false;
                            }
                        }
                        return true;
                    }

                    ReplayEngine& m_engine;
                    Config const& m_config;
                    std::vector<TestCaseHandle const*> const& m_runList;
                    std::vector<std::uint64_t> m_registryIndices;
                    Scheduler m_scheduler;
                    ReorderBuffer m_reorderBuffer;
                    std::size_t m_workerCount;
                    InterruptGuard m_interruptGuard;
                    ParallelCoordinatorWorkerSet m_workers;
                    std::uint64_t m_expectedFingerprint;
                    std::uint64_t m_expectedTestCount;
                    std::string m_welcomePayload;
                    std::string m_executablePath;
                    std::vector<std::string> m_argv;
                    std::int64_t m_timeoutMs;
                    bool m_shuttingDown = false;
                    bool m_fatal = false;
                    std::string m_fatalMessage;
                };

            } // namespace

            ParallelRunResult runProcessCoordinator(
                ReplayEngine& engine,
                Config const& config,
                std::vector<TestCaseHandle const*> const& runList ) {
                auto const& registrationOrder =
                    getRegistryHub().getTestCaseRegistry().getAllTests();
                std::vector<std::uint64_t> registryIndices;
                std::string indexError;
                if ( !toRegistryIndices( runList,
                                         registrationOrder,
                                         registryIndices,
                                         indexError ) ) {
                    return parallelCoordinatorFail( engine, indexError );
                }

                std::size_t const workerCount = Scheduler::effectiveWorkerCount(
                    static_cast<std::size_t>( config.parallelWorkers() ),
                    runList.size(),
                    fileDescriptorSoftLimit() );
                if ( workerCount == 0 || runList.empty() ) {
                    if ( config.verbosity() >= Verbosity::High ) {
                        Catch::cerr() << "Running " << runList.size()
                                      << " test cases on 0 worker processes\n"
                                      << std::flush;
                    }
                    ParallelRunResult result;
                    result.totals = engine.exitCodeTotals();
                    return result;
                }

                std::string pathError;
                std::string executablePath = currentExecutablePath( pathError );
                if ( !pathError.empty() ) {
                    return parallelCoordinatorFail(
                        engine,
                        "worker process failed to start: spawn failed: " +
                            pathError );
                }

                StringRef const configName = config.name();
                std::string fallbackArgv0( configName.data(),
                                           configName.size() );
                if ( fallbackArgv0.empty() ) {
                    fallbackArgv0 =
                        parallelCoordinatorBasename( executablePath );
                }
                std::vector<std::string> argv = workerArgv( fallbackArgv0 );

                std::uint64_t const expectedFingerprint =
                    registryFingerprint( registrationOrder );
                std::uint64_t const expectedTestCount =
                    static_cast<std::uint64_t>( registrationOrder.size() );
                WelcomeMessage const welcome =
                    makeWelcome( config, engine.reporterPreferences() );
                std::string const welcomePayload = encode( welcome );
                std::int64_t const timeoutMs =
                    config.parallelTimeoutSeconds() > 0
                        ? static_cast<std::int64_t>(
                              config.parallelTimeoutSeconds() ) *
                              1000
                        : 0;

                ParallelCoordinator coordinator( engine,
                                                 config,
                                                 runList,
                                                 CATCH_MOVE( registryIndices ),
                                                 workerCount,
                                                 expectedFingerprint,
                                                 expectedTestCount,
                                                 welcomePayload,
                                                 CATCH_MOVE( executablePath ),
                                                 CATCH_MOVE( argv ),
                                                 timeoutMs );
                return coordinator.run();
            }

#else // CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES

            ParallelRunResult
            runProcessCoordinator( ReplayEngine&,
                                   Config const&,
                                   std::vector<TestCaseHandle const*> const& ) {
                Catch::cerr()
                    << "Catch2 --parallel: process backend not available\n"
                    << std::flush;
                ParallelRunResult result;
                result.fatalError = true;
                return result;
            }

#endif // CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
