
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_user_config.hpp>
#include <catch2/internal/catch_parallel_threads.hpp>
#include <catch2/internal/catch_stdstreams.hpp>

#include <ostream>

#if defined( CATCH_CONFIG_PARALLEL_THREADS ) && \
    defined( CATCH_CONFIG_THREAD_SAFE_ASSERTIONS )

#    include <catch2/catch_config.hpp>
#    include <catch2/catch_test_case_info.hpp>
#    include <catch2/interfaces/catch_interfaces_config.hpp>
#    include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#    include <catch2/interfaces/catch_interfaces_reporter.hpp>
#    include <catch2/interfaces/catch_interfaces_testcase.hpp>
#    include <catch2/internal/catch_context.hpp>
#    include <catch2/internal/catch_fatal_condition_handler.hpp>
#    include <catch2/internal/catch_move_and_forward.hpp>
#    include <catch2/internal/catch_parallel_coordinator.hpp>
#    include <catch2/internal/catch_parallel_messages.hpp>
#    include <catch2/internal/catch_parallel_process.hpp>
#    include <catch2/internal/catch_parallel_record.hpp>
#    include <catch2/internal/catch_parallel_replay.hpp>
#    include <catch2/internal/catch_parallel_scheduler.hpp>
#    include <catch2/internal/catch_reusable_string_stream.hpp>
#    include <catch2/internal/catch_run_context.hpp>
#    include <catch2/internal/catch_unique_ptr.hpp>

#    include <chrono>
#    include <condition_variable>
#    include <cstddef>
#    include <cstdint>
#    include <deque>
#    if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
#        include <exception>
#    endif
#    include <mutex>
#    include <string>
#    include <thread>
#    include <vector>

#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
#        include <cstdlib>
#    endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {

                constexpr int kParallelThreadPopTimeoutMs = 100;

                struct ParallelThreadQueuedMessage {
                    std::size_t runIndex = 0;
                    Message message;
                };

                class ParallelThreadCoordinatorState {
                public:
                    enum class PopStatus {
                        Message,
                        Idle,
                        Timeout
                    };

                    explicit ParallelThreadCoordinatorState(
                        std::uint64_t maxBufferedBytes = kMaxBufferedBytes ):
                        m_maxBufferedBytes( maxBufferedBytes ) {}

                    bool acquireIndex( std::size_t count,
                                       std::size_t& outRunIndex ) {
                        std::unique_lock<std::mutex> lock( m_mutex );
                        for ( ;; ) {
                            if ( m_stopped || m_nextIndex >= count ) {
                                return false;
                            }
                            // Backpressure invariant: when buffered bytes are
                            // over budget, a worker may only take the next
                            // index if it is the head-of-line test the reorder
                            // buffer is waiting for. If the head-of-line index
                            // was already handed out, its worker is either
                            // still in flight or its messages/record are
                            // already queued or buffered, and the main thread
                            // drains them without dispatching new tests. That
                            // releases buffered bytes, so refusing to hand out
                            // the head-of-line test would deadlock, while
                            // refusing all other tests bounds buffering.
                            bool const overBudget =
                                m_bufferedBytes > m_maxBufferedBytes;
                            if ( !overBudget ||
                                 m_nextIndex == m_headOfLineIndex ) {
                                outRunIndex = m_nextIndex++;
                                ++m_inFlight;
                                return true;
                            }
                            m_budgetCondition.wait( lock );
                        }
                    }

                    void push( std::size_t runIndex,
                               MessageType type,
                               std::string&& payload ) {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        m_bufferedBytes +=
                            static_cast<std::uint64_t>( payload.size() );
                        ParallelThreadQueuedMessage queued;
                        queued.runIndex = runIndex;
                        queued.message.type = type;
                        queued.message.payload = CATCH_MOVE( payload );
                        m_queue.push_back( CATCH_MOVE( queued ) );
                        m_condition.notify_all();
                    }

                    PopStatus pop( ParallelThreadQueuedMessage& out,
                                   int timeoutMs ) {
                        std::unique_lock<std::mutex> lock( m_mutex );
                        if ( !m_condition.wait_for(
                                 lock,
                                 std::chrono::milliseconds( timeoutMs ),
                                 [this] {
                                     return !m_queue.empty() ||
                                            m_activeWorkers == 0;
                                 } ) ) {
                            return PopStatus::Timeout;
                        }
                        if ( m_queue.empty() ) { return PopStatus::Idle; }
                        out = CATCH_MOVE( m_queue.front() );
                        m_queue.pop_front();
                        return PopStatus::Message;
                    }

                    bool waitForWorkers( int timeoutMs ) {
                        std::unique_lock<std::mutex> lock( m_mutex );
                        if ( m_activeWorkers == 0 ) { return true; }
                        return m_condition.wait_for(
                            lock,
                            std::chrono::milliseconds( timeoutMs ),
                            [this] { return m_activeWorkers == 0; } );
                    }

                    void releaseBufferedBytes( std::uint64_t bytes ) {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        if ( m_bufferedBytes >= bytes ) {
                            m_bufferedBytes -= bytes;
                        } else {
                            m_bufferedBytes = 0;
                        }
                        m_budgetCondition.notify_all();
                    }

                    void recordReplayed( std::uint64_t bytes,
                                         std::size_t nextHeadOfLine ) {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        if ( m_bufferedBytes >= bytes ) {
                            m_bufferedBytes -= bytes;
                        } else {
                            m_bufferedBytes = 0;
                        }
                        m_headOfLineIndex = nextHeadOfLine;
                        m_budgetCondition.notify_all();
                    }

                    void testFinished() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        if ( m_inFlight > 0 ) { --m_inFlight; }
                        m_budgetCondition.notify_all();
                    }

                    // Requests that no further test indices be handed out.
                    // Tests that are already running cannot be cancelled and
                    // are allowed to finish.
                    void requestStop() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        m_stopped = true;
                        m_condition.notify_all();
                        m_budgetCondition.notify_all();
                    }

                    void discardQueuedMessages() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        m_queue.clear();
                        m_bufferedBytes = 0;
                        m_budgetCondition.notify_all();
                    }

                    std::size_t handedOutCount() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        return m_nextIndex;
                    }

                    void recordFailure() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        if ( !m_failed ) {
                            m_failed = true;
#    if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
                            m_exception = std::current_exception();
#    endif
                        }
                        m_stopped = true;
                        m_condition.notify_all();
                        m_budgetCondition.notify_all();
                    }

#    if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
                    std::exception_ptr exception() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        return m_exception;
                    }
#    else
                    bool failed() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        return m_failed;
                    }
#    endif

                    void workerStarted() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        ++m_activeWorkers;
                    }

                    void workerFinished() {
                        std::lock_guard<std::mutex> lock( m_mutex );
                        --m_activeWorkers;
                        m_condition.notify_all();
                    }

                private:
                    std::mutex m_mutex;
                    std::condition_variable m_condition;
                    std::condition_variable m_budgetCondition;
                    std::deque<ParallelThreadQueuedMessage> m_queue;
                    std::uint64_t const m_maxBufferedBytes;
                    std::uint64_t m_bufferedBytes = 0;
                    std::size_t m_activeWorkers = 0;
                    std::size_t m_inFlight = 0;
                    std::size_t m_nextIndex = 0;
                    std::size_t m_headOfLineIndex = 0;
                    bool m_stopped = false;
                    bool m_failed = false;
#    if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
                    std::exception_ptr m_exception;
#    endif
                };

                class ParallelThreadSink final : public IMessageSink {
                public:
                    ParallelThreadSink( ParallelThreadCoordinatorState& state,
                                        std::size_t runIndex ):
                        m_state( state ), m_runIndex( runIndex ) {}

                    void send( MessageType type,
                               std::string&& payload ) override {
                        m_state.push( m_runIndex, type, CATCH_MOVE( payload ) );
                    }

                private:
                    ParallelThreadCoordinatorState& m_state;
                    std::size_t m_runIndex;
                };

                class ParallelThreadInFlightGuard {
                public:
                    explicit ParallelThreadInFlightGuard(
                        ParallelThreadCoordinatorState& state ):
                        m_state( state ) {}
                    ~ParallelThreadInFlightGuard() { m_state.testFinished(); }
                    ParallelThreadInFlightGuard(
                        ParallelThreadInFlightGuard const& ) = delete;
                    ParallelThreadInFlightGuard&
                    operator=( ParallelThreadInFlightGuard const& ) = delete;

                private:
                    ParallelThreadCoordinatorState& m_state;
                };

                class ParallelThreadJoinGuard {
                public:
                    explicit ParallelThreadJoinGuard(
                        std::vector<std::thread>& threads ):
                        m_threads( threads ) {}
                    ~ParallelThreadJoinGuard() { joinAll(); }
                    ParallelThreadJoinGuard( ParallelThreadJoinGuard const& ) =
                        delete;
                    ParallelThreadJoinGuard&
                    operator=( ParallelThreadJoinGuard const& ) = delete;

                    void joinAll() {
                        for ( auto& thread : m_threads ) {
                            if ( thread.joinable() ) { thread.join(); }
                        }
                    }

                private:
                    std::vector<std::thread>& m_threads;
                };

                class ParallelThreadFatalSuppression {
                public:
                    ParallelThreadFatalSuppression() {
                        Catch::Detail::setFatalConditionHandlingSuppressed(
                            true );
                    }
                    ~ParallelThreadFatalSuppression() {
                        Catch::Detail::setFatalConditionHandlingSuppressed(
                            false );
                    }

                    ParallelThreadFatalSuppression(
                        ParallelThreadFatalSuppression const& ) = delete;
                    ParallelThreadFatalSuppression&
                    operator=( ParallelThreadFatalSuppression const& ) = delete;
                };

                class ParallelThreadResultCaptureReset {
                public:
                    ~ParallelThreadResultCaptureReset() {
                        getCurrentMutableContext().setResultCapture( nullptr );
                    }
                };

                // Mirrors the cache priming in RunContext::RunContext
                // (src/catch2/internal/catch_run_context.cpp): the reusable
                // string stream cache must be initialized while guaranteed to
                // be running on a single thread, because the initialization
                // is not thread-safe.
                void parallelThreadPrimeSingletons() {
                    (void)getRegistryHub();
                    ReusableStringStream rss;
                    (void)rss;
                }

                void parallelThreadWorker(
                    ParallelThreadCoordinatorState& state,
                    Config const& config,
                    std::vector<TestCaseHandle const*> const& runList,
                    std::vector<std::uint64_t> const& registryIndices,
                    ReporterPreferences const& prefs ) {
                    CATCH_TRY {
                        Catch::Detail::ScopedThreadContext threadContext(
                            &config );
                        for ( ;; ) {
                            std::size_t runIndex = 0;
                            if ( !state.acquireIndex( runList.size(),
                                                      runIndex ) ) {
                                break;
                            }
                            ParallelThreadInFlightGuard inFlight( state );
                            ParallelThreadSink sink( state, runIndex );
                            ParallelThreadResultCaptureReset resetCapture;
                            RunContext rc(
                                &config,
                                Catch::Detail::make_unique<RecordingReporter>(
                                    &config,
                                    prefs,
                                    sink,
                                    registryIndices[runIndex] ) );
                            rc.runTest( *runList[runIndex] );
                        }
                    }
                    CATCH_CATCH_ALL { state.recordFailure(); }
                    state.workerFinished();
                }

                ParallelRunResult
                parallelThreadCoordinatorFail( ReplayEngine& engine,
                                               std::string const& message ) {
                    engine.runEnded();
                    Catch::cerr() << "Catch2 --parallel: " << message << '\n'
                                  << std::flush;
                    ParallelRunResult result;
                    result.totals = engine.exitCodeTotals();
                    result.fatalError = true;
                    return result;
                }

            } // namespace

            ParallelRunResult runThreadCoordinator(
                ReplayEngine& engine,
                Config const& config,
                std::vector<TestCaseHandle const*> const& runList ) {
                parallelThreadPrimeSingletons();

                auto const& registrationOrder =
                    getRegistryHub().getTestCaseRegistry().getAllTests();

                std::vector<std::uint64_t> registryIndices;
                std::string indexError;
                if ( !toRegistryIndices( runList,
                                         registrationOrder,
                                         registryIndices,
                                         indexError ) ) {
                    return parallelThreadCoordinatorFail( engine, indexError );
                }

                std::size_t const workerCount = Scheduler::effectiveWorkerCount(
                    static_cast<std::size_t>( config.parallelWorkers() ),
                    runList.size(),
                    0 );
                if ( workerCount == 0 || runList.empty() ) {
                    ParallelRunResult result;
                    result.totals = engine.exitCodeTotals();
                    return result;
                }

                ReporterPreferences prefs = engine.reporterPreferences();
                prefs.shouldRedirectStdOut = false;

                ParallelThreadFatalSuppression fatalSuppression;

#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                InterruptGuard interruptGuard;
#    endif

                ParallelThreadCoordinatorState state;
                std::vector<std::thread> threads;
                // Joins every launched worker on every exit path (including
                // exceptions thrown while assembling or replaying on the main
                // thread), before the fatal suppression guard is restored.
                ParallelThreadJoinGuard joinGuard( threads );
                threads.reserve( workerCount );

                std::size_t lastHeadOfLineIndex = 0;

#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                auto handleInterrupt = [&]( std::size_t headOfLineIndex ) {
                    int const signalNumber = interruptGuard.pendingSignal();
                    if ( signalNumber == 0 ) { return; }
                    // Stop handing out tests before touching the reporter.
                    // Running tests may keep producing messages in the
                    // background, but those are discarded and worker threads
                    // never touch the reporter.
                    state.requestStop();
                    state.discardQueuedMessages();
                    std::size_t const handedOut = state.handedOutCount();
                    bool haveSynthetic = false;
                    TestCaseRecord synthetic;
                    if ( headOfLineIndex < handedOut &&
                         headOfLineIndex < runList.size() ) {
                        TestCaseInfo const& info =
                            runList[headOfLineIndex]->getTestCaseInfo();
                        char const* const description =
                            interruptSignalDescription( signalNumber );
                        std::string const message =
                            description != nullptr
                                ? std::string( description )
                                : "Interrupted by signal " +
                                      std::to_string( signalNumber );
                        synthetic = makeSyntheticFailureRecord(
                            static_cast<std::uint64_t>( headOfLineIndex ),
                            info,
                            SyntheticReason::Interrupted,
                            message,
                            std::string(),
                            std::string() );
                        haveSynthetic = true;
                    }
                    CATCH_TRY {
                        if ( haveSynthetic ) {
                            static_cast<void>(
                                engine.replay( CATCH_MOVE( synthetic ) ) );
                        }
                    }
                    CATCH_CATCH_ALL {}
                    CATCH_TRY { engine.runEnded(); }
                    CATCH_CATCH_ALL {}
                    // reraise() restores the previous signal dispositions and
                    // re-raises; it only returns after _Exit if a previous
                    // handler returns. Never join worker threads on this path
                    // (user code may not terminate on its own), and make sure
                    // no std::thread destructor runs before the process ends.
                    interruptGuard.reraise();
                    std::_Exit( 128 + signalNumber );
                };
#    endif

                // Waits for workers in bounded steps so a pending interrupt
                // can be handled while workers may still be running user
                // code. Only then is joining them safe.
                auto waitForWorkersWithInterrupt = [&]() {
#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                    while (
                        !state.waitForWorkers( kParallelThreadPopTimeoutMs ) ) {
                        if ( interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt( lastHeadOfLineIndex );
                        }
                    }
                    if ( interruptGuard.pendingSignal() != 0 ) {
                        handleInterrupt( lastHeadOfLineIndex );
                    }
#    else
                    while (
                        !state.waitForWorkers( kParallelThreadPopTimeoutMs ) ) {
                    }
#    endif
                };

                std::string assemblyError;
                CATCH_TRY {
                    std::vector<Catch::Detail::unique_ptr<RecordAssembler>>
                        assemblers;
                    assemblers.reserve( runList.size() );
                    std::vector<std::uint64_t> recordAccountedBytes(
                        runList.size(), 0 );
                    for ( std::size_t i = 0; i < runList.size(); ++i ) {
                        assemblers.push_back(
                            Catch::Detail::make_unique<RecordAssembler>(
                                static_cast<std::uint64_t>( i ),
                                registryIndices[i],
                                kMaxTestBytes ) );
                    }
                    ReorderBuffer reorderBuffer( runList.size() );

#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                    if ( interruptGuard.pendingSignal() != 0 ) {
                        handleInterrupt( 0 );
                    }
#    endif

                    for ( std::size_t i = 0; i < workerCount; ++i ) {
#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                        if ( interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt( lastHeadOfLineIndex );
                        }
#    endif
                        state.workerStarted();
                        CATCH_TRY {
                            threads.emplace_back( [&state,
                                                   &config,
                                                   &runList,
                                                   &registryIndices,
                                                   &prefs]() {
                                parallelThreadWorker( state,
                                                      config,
                                                      runList,
                                                      registryIndices,
                                                      prefs );
                            } );
                        }
                        CATCH_CATCH_ALL {
                            state.workerFinished();
                            state.recordFailure();
                            break;
                        }
                    }

                    ParallelThreadQueuedMessage queued;
                    for ( ;; ) {
#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                        if ( interruptGuard.pendingSignal() != 0 ) {
                            handleInterrupt( lastHeadOfLineIndex );
                        }
#    endif
                        ParallelThreadCoordinatorState::PopStatus const
                            popStatus = state.pop(
                                queued, kParallelThreadPopTimeoutMs );
                        if ( popStatus ==
                             ParallelThreadCoordinatorState::PopStatus::Idle ) {
                            break;
                        }
                        if ( popStatus == ParallelThreadCoordinatorState::
                                              PopStatus::Timeout ) {
                            continue;
                        }
                        if ( queued.runIndex >= assemblers.size() ) {
                            state.releaseBufferedBytes(
                                static_cast<std::uint64_t>(
                                    queued.message.payload.size() ) );
                            continue;
                        }
                        std::uint64_t const messageBytes =
                            static_cast<std::uint64_t>(
                                queued.message.payload.size() );
                        std::size_t const runIndex =
                            static_cast<std::size_t>( queued.runIndex );
                        RecordAssembler& assembler = *assemblers[runIndex];
                        RecordAssembler::Status const status =
                            assembler.add( CATCH_MOVE( queued.message ) );
                        if ( status == RecordAssembler::Status::Complete ) {
                            // TestEnd is consumed by the assembler and not
                            // stored in the record, so its bytes are released
                            // here; event payload bytes stay accounted until
                            // the record is replayed.
                            state.releaseBufferedBytes( messageBytes );
                            recordAccountedBytes[runIndex] = 0;
                            TestCaseRecord record = assembler.release();
                            reorderBuffer.put( CATCH_MOVE( record ) );
                            bool replayFailed = false;
                            while ( reorderBuffer.hasNext() ) {
                                TestCaseRecord replayRecord =
                                    reorderBuffer.takeNext();
                                lastHeadOfLineIndex = reorderBuffer.nextIndex();
                                std::uint64_t const replayedBytes =
                                    replayRecord.byteSize;
                                std::size_t const replayedRunIndex =
                                    static_cast<std::size_t>(
                                        replayRecord.runIndex );
                                bool const replayed =
                                    engine.replay( CATCH_MOVE( replayRecord ) );
                                state.recordReplayed( replayedBytes,
                                                      lastHeadOfLineIndex );
                                if ( !replayed ) {
                                    if ( assemblyError.empty() ) {
                                        assemblyError =
                                            "internal error: failed to "
                                            "replay test case '" +
                                            runList[replayedRunIndex]
                                                ->getTestCaseInfo()
                                                .name +
                                            "'";
                                    }
                                    state.requestStop();
                                    replayFailed = true;
                                    break;
                                }
                            }
                            if ( replayFailed ) { break; }
                        } else if ( status == RecordAssembler::Status::Error ) {
                            // Release the triggering message and every earlier
                            // event payload already accounted for this record,
                            // so failed assemblers do not strand bytes.
                            std::uint64_t const accounted =
                                recordAccountedBytes[runIndex];
                            recordAccountedBytes[runIndex] = 0;
                            state.releaseBufferedBytes( accounted +
                                                        messageBytes );
                            if ( assemblyError.empty() ) {
                                assemblyError =
                                    "test case '" +
                                    runList[runIndex]->getTestCaseInfo().name +
                                    "': " + assembler.error();
                                // Stop handing out further tests; tests that
                                // already started finish before joining.
                                state.requestStop();
                            }
                        } else {
                            recordAccountedBytes[runIndex] += messageBytes;
                        }
                    }

#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                    if ( interruptGuard.pendingSignal() != 0 ) {
                        handleInterrupt( lastHeadOfLineIndex );
                    }
#    endif
                }
                CATCH_CATCH_ALL {
                    // Stop handing out tests before waiting for workers.
                    // Tests already running cannot be cancelled and are
                    // allowed to finish.
                    state.requestStop();
                    waitForWorkersWithInterrupt();
                    joinGuard.joinAll();
                    engine.runEnded();
#    if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
                    std::rethrow_exception( std::current_exception() );
#    else
                    return parallelThreadCoordinatorFail(
                        engine, "internal error while replaying test records" );
#    endif
                }

                waitForWorkersWithInterrupt();
                joinGuard.joinAll();

#    if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                if ( interruptGuard.pendingSignal() != 0 ) {
                    handleInterrupt( lastHeadOfLineIndex );
                }
#    endif

#    if !defined( CATCH_CONFIG_DISABLE_EXCEPTIONS )
                std::exception_ptr const exception = state.exception();
                if ( exception ) {
                    engine.runEnded();
                    std::rethrow_exception( exception );
                }
#    else
                if ( state.failed() ) {
                    return parallelThreadCoordinatorFail(
                        engine, "parallel worker thread failed" );
                }
#    endif
                if ( !assemblyError.empty() ) {
                    return parallelThreadCoordinatorFail( engine,
                                                          assemblyError );
                }

                ParallelRunResult result;
                result.totals = engine.exitCodeTotals();
                return result;
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#else // thread backend not built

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

#endif
