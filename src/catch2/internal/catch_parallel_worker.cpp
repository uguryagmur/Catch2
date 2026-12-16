
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>
#include <catch2/internal/catch_context.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_record.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_parallel_worker.hpp>
#include <catch2/internal/catch_run_context.hpp>

#include <cstdint>
#include <limits>

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
#    include <cerrno>
#    include <csignal>
#    include <cstdlib>
#    include <cstring>
#    include <fcntl.h>
#    include <sys/socket.h>
#    include <unistd.h>
#    if defined( CATCH_PLATFORM_LINUX )
#        include <sys/prctl.h>
#    endif
#endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
                bool parallelParseHandshakePid( char const* value,
                                                std::uint64_t& pidOut ) {
                    if ( value == nullptr ) { return false; }
                    std::size_t length = 0;
                    while ( value[length] != '\0' ) {
                        ++length;
                    }
                    if ( length < 3 || length > 32 ) { return false; }
                    if ( value[0] != '1' || value[1] != ':' ) { return false; }
                    std::uint64_t pid = 0;
                    for ( std::size_t i = 2; i < length; ++i ) {
                        char const c = value[i];
                        if ( c < '0' || c > '9' ) { return false; }
                        auto const digit =
                            static_cast<std::uint64_t>( c - '0' );
                        if ( pid > ( std::numeric_limits<std::uint64_t>::max() -
                                     digit ) /
                                       10 ) {
                            return false;
                        }
                        pid = pid * 10 + digit;
                    }
                    pidOut = pid;
                    return true;
                }
            } // namespace

            std::string formatWorkerHandshakeValue( std::uint64_t parentPid ) {
                return std::string( "1:" ) + std::to_string( parentPid );
            }

            WorkerHandshake
            parseWorkerHandshake( char const* value,
                                  std::uint64_t actualParentPid ) {
                std::uint64_t pid = 0;
                if ( !parallelParseHandshakePid( value, pid ) ) { return {}; }
                WorkerHandshake handshake;
                handshake.parentPid = pid;
                handshake.valid = ( pid == actualParentPid );
                return handshake;
            }

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
            namespace {
                enum class ParallelWorkerReadResult : std::uint8_t {
                    Message,
                    Eof,
                    Error
                };

                bool parallelWorkerWriteAll( int fd,
                                             char const* data,
                                             std::size_t size ) {
                    std::size_t written = 0;
                    while ( written < size ) {
                        std::size_t const remaining = size - written;
                        ssize_t count = 0;
                        do {
#    if defined( MSG_NOSIGNAL )
                            count = ::send(
                                fd, data + written, remaining, MSG_NOSIGNAL );
#    else
                            count = ::write( fd, data + written, remaining );
#    endif
                        } while ( count < 0 && errno == EINTR );
                        if ( count <= 0 ) { return false; }
                        written += static_cast<std::size_t>( count );
                    }
                    return true;
                }

                bool parallelWorkerSendFramed( int fd,
                                               MessageType type,
                                               StringRef payload ) {
                    std::string framed;
                    appendFrames( type, payload, framed );
                    return parallelWorkerWriteAll(
                        fd, framed.data(), framed.size() );
                }

                void parallelWorkerSendError( int fd, std::string text ) {
                    WorkerErrorMessage message;
                    message.text = CATCH_MOVE( text );
                    std::string const payload = encode( message );
                    (void)parallelWorkerSendFramed(
                        fd, MessageType::WorkerError, StringRef( payload ) );
                }

                class ParallelWorkerControlSink final : public IMessageSink {
                public:
                    explicit ParallelWorkerControlSink( int fd ): m_fd( fd ) {}

                    void send( MessageType type,
                               std::string&& payload ) override {
                        if ( m_failed ) { return; }
                        if ( !parallelWorkerSendFramed(
                                 m_fd, type, StringRef( payload ) ) ) {
                            m_failed = true;
                        }
                    }

                    bool failed() const { return m_failed; }

                private:
                    int m_fd;
                    bool m_failed = false;
                };

                ParallelWorkerReadResult
                parallelWorkerReadMessage( int fd,
                                           FrameReader& reader,
                                           Message& out,
                                           std::string& error ) {
                    for ( ;; ) {
                        FrameReader::Status const status = reader.next( out );
                        if ( status == FrameReader::Status::MessageReady ) {
                            return ParallelWorkerReadResult::Message;
                        }
                        if ( status == FrameReader::Status::Error ) {
                            error = reader.errorMessage();
                            return ParallelWorkerReadResult::Error;
                        }
                        char buffer[16 * 1024];
                        ssize_t count = 0;
                        do {
                            count = ::read( fd, buffer, sizeof( buffer ) );
                        } while ( count < 0 && errno == EINTR );
                        if ( count == 0 ) {
                            return ParallelWorkerReadResult::Eof;
                        }
                        if ( count < 0 ) {
                            error = std::strerror( errno );
                            return ParallelWorkerReadResult::Error;
                        }
                        reader.feed( buffer,
                                     static_cast<std::size_t>( count ) );
                    }
                }

                WorkerProcessStatus parallelWorkerDetectProcess() {
                    char const* const value = std::getenv( kWorkerEnvVar );
                    if ( value == nullptr ) {
                        return WorkerProcessStatus::NotWorker;
                    }
                    std::uint64_t handshakePid = 0;
                    bool const wellFormed =
                        parallelParseHandshakePid( value, handshakePid );
                    (void)::unsetenv( kWorkerEnvVar );
                    if ( !wellFormed || handshakePid == 0 ) {
                        return WorkerProcessStatus::NotWorker;
                    }
                    auto clearParentDeathSignal = [] {
#    if defined( CATCH_PLATFORM_LINUX )
                        static_cast<void>( ::prctl( PR_SET_PDEATHSIG, 0 ) );
#    endif
                    };
#    if defined( CATCH_PLATFORM_LINUX )
                    static_cast<void>( ::prctl( PR_SET_PDEATHSIG, SIGKILL ) );
#    endif
                    std::uint64_t const parentPid =
                        static_cast<std::uint64_t>( ::getppid() );
                    if ( handshakePid != parentPid ) {
                        bool pidGone = false;
                        if ( handshakePid >
                             static_cast<std::uint64_t>(
                                 std::numeric_limits<pid_t>::max() ) ) {
                            pidGone = true;
                        } else {
                            int const killResult =
                                ::kill( static_cast<pid_t>( handshakePid ), 0 );
                            if ( killResult != 0 && errno == ESRCH ) {
                                pidGone = true;
                            }
                        }
                        clearParentDeathSignal();
                        if ( parentPid == 1 || pidGone ) {
                            return WorkerProcessStatus::Orphaned;
                        }
                        return WorkerProcessStatus::NotWorker;
                    }
                    int const flags = ::fcntl( kWorkerControlFd, F_GETFD );
                    if ( flags == -1 ) {
                        clearParentDeathSignal();
                        return WorkerProcessStatus::NotWorker;
                    }
                    if ( ::fcntl( kWorkerControlFd,
                                  F_SETFD,
                                  flags | FD_CLOEXEC ) == -1 ) {
                        clearParentDeathSignal();
                        return WorkerProcessStatus::NotWorker;
                    }
#    if defined( CATCH_PLATFORM_MAC )
                    int const one = 1;
                    if ( ::setsockopt( kWorkerControlFd,
                                       SOL_SOCKET,
                                       SO_NOSIGPIPE,
                                       &one,
                                       sizeof( one ) ) != 0 ) {
                        clearParentDeathSignal();
                        return WorkerProcessStatus::NotWorker;
                    }
#    endif
                    return WorkerProcessStatus::Worker;
                }
            } // namespace
#endif // defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )

            namespace {
                WorkerProcessStatus parallelCachedWorkerDetection() {
#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                    static WorkerProcessStatus const status =
                        parallelWorkerDetectProcess();
                    return status;
#else
                    return WorkerProcessStatus::NotWorker;
#endif
                }
            } // namespace

            bool isWorkerProcess() {
                return parallelCachedWorkerDetection() ==
                       WorkerProcessStatus::Worker;
            }

            WorkerProcessStatus detectWorkerProcess() {
                return parallelCachedWorkerDetection();
            }

            int runWorker( ConfigData& configData,
                           Detail::unique_ptr<Config>& config ) {
#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
                int const fd = kWorkerControlFd;
                auto const& tests =
                    getRegistryHub().getTestCaseRegistry().getAllTests();

                HelloMessage hello;
                hello.pid = static_cast<std::uint64_t>( ::getpid() );
                hello.registryFingerprint = registryFingerprint( tests );
                hello.testCount = static_cast<std::uint64_t>( tests.size() );
                {
                    std::string const payload = encode( hello );
                    if ( !parallelWorkerSendFramed(
                             fd, MessageType::Hello, StringRef( payload ) ) ) {
                        return 1;
                    }
                }

                FrameReader reader;
                Message message;
                std::string readError;
                ParallelWorkerReadResult const welcomeStatus =
                    parallelWorkerReadMessage( fd, reader, message, readError );
                if ( welcomeStatus == ParallelWorkerReadResult::Eof ) {
                    return 1;
                }
                if ( welcomeStatus == ParallelWorkerReadResult::Error ) {
                    parallelWorkerSendError(
                        fd,
                        "invalid control message from parent: " + readError );
                    return 1;
                }
                if ( message.type != MessageType::Welcome ) {
                    parallelWorkerSendError( fd, "expected Welcome message" );
                    return 1;
                }
                WelcomeMessage welcome;
                std::string decodeError;
                if ( !decode( StringRef( message.payload ),
                              welcome,
                              decodeError ) ) {
                    parallelWorkerSendError(
                        fd, "invalid Welcome message: " + decodeError );
                    return 1;
                }

                applyWelcome( welcome, configData );
                config.reset();
                config = Detail::make_unique<Config>( configData );
                getCurrentMutableContext().setConfig( config.get() );

                ParallelWorkerControlSink sink( fd );
                for ( ;; ) {
                    ParallelWorkerReadResult const status =
                        parallelWorkerReadMessage(
                            fd, reader, message, readError );
                    if ( status == ParallelWorkerReadResult::Eof ) { return 0; }
                    if ( status == ParallelWorkerReadResult::Error ) {
                        parallelWorkerSendError(
                            fd,
                            "invalid control message from parent: " +
                                readError );
                        return 1;
                    }
                    if ( message.type == MessageType::Shutdown ) {
                        if ( !message.payload.empty() ) {
                            parallelWorkerSendError(
                                fd,
                                "Shutdown message must have an empty "
                                "payload" );
                            return 1;
                        }
                        return 0;
                    }
                    if ( message.type != MessageType::Run ) {
                        parallelWorkerSendError(
                            fd, "unexpected message from parent" );
                        return 1;
                    }

                    RunMessage run;
                    if ( !decode( StringRef( message.payload ),
                                  run,
                                  decodeError ) ) {
                        parallelWorkerSendError(
                            fd, "invalid Run message: " + decodeError );
                        return 1;
                    }
                    if ( run.registryIndex >=
                         static_cast<std::uint64_t>( tests.size() ) ) {
                        parallelWorkerSendError(
                            fd,
                            "test case '" + run.testName +
                                "' is not in the test registry" );
                        return 1;
                    }
                    TestCaseHandle const& handle =
                        tests[static_cast<std::size_t>( run.registryIndex )];
                    if ( handle.getTestCaseInfo().name != run.testName ) {
                        parallelWorkerSendError(
                            fd,
                            "test case '" + run.testName +
                                "' is not in the test registry" );
                        return 1;
                    }

                    {
                        RunContext rc( config.get(),
                                       Detail::make_unique<RecordingReporter>(
                                           config.get(),
                                           welcome.prefs,
                                           sink,
                                           run.registryIndex ) );
                        CATCH_TRY { rc.runTest( handle ); }
                        CATCH_CATCH_ALL {
                            parallelWorkerSendError(
                                fd,
                                "Unhandled exception escaped test case '" +
                                    run.testName +
                                    "': " + translateActiveException() );
                            return 1;
                        }
                    }
                    if ( sink.failed() ) { return 1; }
                }
#else
                static_cast<void>( configData );
                static_cast<void>( config );
                return 1;
#endif
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
