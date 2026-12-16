
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_worker.hpp>

#if defined( CATCH_PLATFORM_WINDOWS )
#    include <process.h>
#else
#    include <unistd.h>
#endif

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
#    include <algorithm>
#    include <cerrno>
#    include <csignal>
#    include <cstdlib>
#    include <cstring>
#    include <fcntl.h>
#    include <poll.h>
#    include <spawn.h>
#    include <sys/resource.h>
#    include <sys/socket.h>
#    include <sys/types.h>
#    include <sys/wait.h>
#    if defined( CATCH_PLATFORM_MAC )
#        include <crt_externs.h>
#        include <mach-o/dyld.h>
#    else
// Not declared by <unistd.h> on every libc without _GNU_SOURCE.
extern char** environ; // NOLINT(readability-redundant-declaration)
#    endif
#endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
                struct ParallelRememberedArgvState {
                    bool present = false;
                    std::vector<std::string> argv;
                };

                ParallelRememberedArgvState& parallelRememberedArgvState() {
                    static ParallelRememberedArgvState* state =
                        new ParallelRememberedArgvState();
                    return *state;
                }

                std::uint64_t parallelCurrentProcessId() {
#if defined( CATCH_PLATFORM_WINDOWS )
                    return static_cast<std::uint64_t>( _getpid() );
#else
                    return static_cast<std::uint64_t>( ::getpid() );
#endif
                }

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )

                struct ParallelProcessFd {
                    int value;

                    explicit ParallelProcessFd( int fd ): value( fd ) {}
                    ParallelProcessFd( ParallelProcessFd const& ) = delete;
                    ParallelProcessFd&
                    operator=( ParallelProcessFd const& ) = delete;
                    ~ParallelProcessFd() {
                        if ( value >= 0 ) { ::close( value ); }
                    }

                    int release() {
                        int const fd = value;
                        value = -1;
                        return fd;
                    }

                    void reset() {
                        if ( value >= 0 ) { ::close( value ); }
                        value = -1;
                    }
                };

                struct ParallelProcessFileActions {
                    posix_spawn_file_actions_t actions{};
                    bool initialized = false;
                    int error = 0;

                    ParallelProcessFileActions() {
                        error = ::posix_spawn_file_actions_init( &actions );
                        initialized = ( error == 0 );
                    }
                    ParallelProcessFileActions(
                        ParallelProcessFileActions const& ) = delete;
                    ParallelProcessFileActions&
                    operator=( ParallelProcessFileActions const& ) = delete;
                    ~ParallelProcessFileActions() {
                        if ( initialized ) {
                            ::posix_spawn_file_actions_destroy( &actions );
                        }
                    }
                };

                struct ParallelProcessSpawnAttr {
                    posix_spawnattr_t attr{};
                    bool initialized = false;
                    int error = 0;

                    ParallelProcessSpawnAttr() {
                        error = ::posix_spawnattr_init( &attr );
                        initialized = ( error == 0 );
                    }
                    ParallelProcessSpawnAttr(
                        ParallelProcessSpawnAttr const& ) = delete;
                    ParallelProcessSpawnAttr&
                    operator=( ParallelProcessSpawnAttr const& ) = delete;
                    ~ParallelProcessSpawnAttr() {
                        if ( initialized ) {
                            ::posix_spawnattr_destroy( &attr );
                        }
                    }
                };

                int parallelProcessSetCloexec( int fd ) {
                    int const flags = ::fcntl( fd, F_GETFD );
                    if ( flags < 0 ) { return -1; }
                    return ::fcntl( fd, F_SETFD, flags | FD_CLOEXEC );
                }

                int parallelProcessSetNonblocking( int fd ) {
                    int const flags = ::fcntl( fd, F_GETFL );
                    if ( flags < 0 ) { return -1; }
                    return ::fcntl( fd, F_SETFL, flags | O_NONBLOCK );
                }

                int parallelProcessDupAtLeast10( int fd ) {
#    if defined( F_DUPFD_CLOEXEC )
                    int const cloexecDup = ::fcntl( fd, F_DUPFD_CLOEXEC, 10 );
                    if ( cloexecDup >= 0 ) { return cloexecDup; }
                    if ( errno != EINVAL ) { return -1; }
#    endif
                    int const newFd = ::fcntl( fd, F_DUPFD, 10 );
                    if ( newFd < 0 ) { return -1; }
                    if ( parallelProcessSetCloexec( newFd ) != 0 ) {
                        int const savedErrno = errno;
                        ::close( newFd );
                        errno = savedErrno;
                        return -1;
                    }
                    return newFd;
                }

                SpawnResult parallelProcessSpawnError( int errorNumber ) {
                    SpawnResult result;
                    result.error = std::strerror( errorNumber );
                    return result;
                }

                char** parallelProcessEnvironment() {
#    if defined( CATCH_PLATFORM_MAC )
                    return *_NSGetEnviron();
#    else
                    return environ;
#    endif
                }

                char const* parallelProcessSignalName( int signalNumber ) {
                    switch ( signalNumber ) {
#    if defined( SIGHUP )
                    case SIGHUP:
                        return "SIGHUP";
#    endif
#    if defined( SIGINT )
                    case SIGINT:
                        return "SIGINT";
#    endif
#    if defined( SIGQUIT )
                    case SIGQUIT:
                        return "SIGQUIT";
#    endif
#    if defined( SIGILL )
                    case SIGILL:
                        return "SIGILL";
#    endif
#    if defined( SIGTRAP )
                    case SIGTRAP:
                        return "SIGTRAP";
#    endif
#    if defined( SIGABRT )
                    case SIGABRT:
                        return "SIGABRT";
#    endif
#    if defined( SIGBUS )
                    case SIGBUS:
                        return "SIGBUS";
#    endif
#    if defined( SIGFPE )
                    case SIGFPE:
                        return "SIGFPE";
#    endif
#    if defined( SIGKILL )
                    case SIGKILL:
                        return "SIGKILL";
#    endif
#    if defined( SIGSEGV )
                    case SIGSEGV:
                        return "SIGSEGV";
#    endif
#    if defined( SIGPIPE )
                    case SIGPIPE:
                        return "SIGPIPE";
#    endif
#    if defined( SIGALRM )
                    case SIGALRM:
                        return "SIGALRM";
#    endif
#    if defined( SIGTERM )
                    case SIGTERM:
                        return "SIGTERM";
#    endif
#    if defined( SIGUSR1 )
                    case SIGUSR1:
                        return "SIGUSR1";
#    endif
#    if defined( SIGUSR2 )
                    case SIGUSR2:
                        return "SIGUSR2";
#    endif
#    if defined( SIGCHLD )
                    case SIGCHLD:
                        return "SIGCHLD";
#    endif
#    if defined( SIGCONT )
                    case SIGCONT:
                        return "SIGCONT";
#    endif
#    if defined( SIGSTOP )
                    case SIGSTOP:
                        return "SIGSTOP";
#    endif
#    if defined( SIGTSTP )
                    case SIGTSTP:
                        return "SIGTSTP";
#    endif
#    if defined( SIGTTIN )
                    case SIGTTIN:
                        return "SIGTTIN";
#    endif
#    if defined( SIGTTOU )
                    case SIGTTOU:
                        return "SIGTTOU";
#    endif
#    if defined( SIGURG )
                    case SIGURG:
                        return "SIGURG";
#    endif
#    if defined( SIGXCPU )
                    case SIGXCPU:
                        return "SIGXCPU";
#    endif
#    if defined( SIGXFSZ )
                    case SIGXFSZ:
                        return "SIGXFSZ";
#    endif
#    if defined( SIGVTALRM )
                    case SIGVTALRM:
                        return "SIGVTALRM";
#    endif
#    if defined( SIGPROF )
                    case SIGPROF:
                        return "SIGPROF";
#    endif
#    if defined( SIGWINCH )
                    case SIGWINCH:
                        return "SIGWINCH";
#    endif
#    if defined( SIGSYS )
                    case SIGSYS:
                        return "SIGSYS";
#    endif
                    default:
                        return nullptr;
                    }
                }

                constexpr std::size_t kParallelWorkerGroupRegistryCapacity =
                    1024;
                constexpr int kParallelProcessInterruptSignalCount = 5;

                int const kParallelProcessInterruptSignals
                    [kParallelProcessInterruptSignalCount] = {
                        SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGPIPE };

                volatile std::sig_atomic_t parallelInterruptPendingSignal = 0;
                volatile std::sig_atomic_t parallelInterruptPipeWriteFd = -1;
                volatile std::sig_atomic_t parallelInterruptInstalledMask = 0;
                volatile std::sig_atomic_t parallelInterruptWorkerGroups
                    [kParallelWorkerGroupRegistryCapacity] = {};
                struct sigaction parallelInterruptPreviousActions
                    [kParallelProcessInterruptSignalCount];

                struct ParallelInterruptState {
                    int pipeRead = -1;
                    int pipeWrite = -1;
                    int activeGuards = 0;
                };

                ParallelInterruptState& parallelInterruptState() {
                    static ParallelInterruptState* state =
                        new ParallelInterruptState();
                    return *state;
                }

                bool parallelWorkerGroupRegister( long pid ) {
                    if ( pid <= 0 ) { return false; }
                    auto const value = static_cast<std::sig_atomic_t>( pid );
                    for ( auto const& group : parallelInterruptWorkerGroups ) {
                        if ( group == value ) { return true; }
                    }
                    for ( auto& group : parallelInterruptWorkerGroups ) {
                        if ( group == 0 ) {
                            group = value;
                            return true;
                        }
                    }
                    return false;
                }

                void parallelWorkerGroupClear( long pid ) {
                    if ( pid <= 0 ) { return; }
                    auto const value = static_cast<std::sig_atomic_t>( pid );
                    for ( auto& group : parallelInterruptWorkerGroups ) {
                        if ( group == value ) { group = 0; }
                    }
                }

                bool parallelWorkerGroupIsRegistered( long pid ) {
                    if ( pid <= 0 ) { return false; }
                    auto const value = static_cast<std::sig_atomic_t>( pid );
                    for ( auto const& group : parallelInterruptWorkerGroups ) {
                        if ( group == value ) { return true; }
                    }
                    return false;
                }

                void parallelInterruptSignalHandler( int signalNumber ) {
                    int const savedErrno = errno;
                    for ( auto const& group : parallelInterruptWorkerGroups ) {
                        int const pid = static_cast<int>( group );
                        if ( pid > 0 ) {
                            static_cast<void>(
                                ::kill( -static_cast<pid_t>( pid ), SIGKILL ) );
                        }
                    }
                    std::sig_atomic_t const installedMask =
                        parallelInterruptInstalledMask;
                    for ( int i = 0; i < kParallelProcessInterruptSignalCount;
                          ++i ) {
                        if ( installedMask &
                             ( static_cast<std::sig_atomic_t>( 1 ) << i ) ) {
                            static_cast<void>( ::sigaction(
                                kParallelProcessInterruptSignals[i],
                                &parallelInterruptPreviousActions[i],
                                nullptr ) );
                        }
                    }
                    parallelInterruptInstalledMask = 0;
                    if ( parallelInterruptPendingSignal == 0 ) {
                        parallelInterruptPendingSignal = signalNumber;
                    }
                    int const writeFd =
                        static_cast<int>( parallelInterruptPipeWriteFd );
                    parallelInterruptPipeWriteFd = -1;
                    if ( writeFd >= 0 ) {
                        char const byte = 1;
                        ssize_t const ignored = ::write( writeFd, &byte, 1 );
                        static_cast<void>( ignored );
                    }
                    errno = savedErrno;
                }

                void parallelInterruptRestoreActions() {
                    std::sig_atomic_t const installedMask =
                        parallelInterruptInstalledMask;
                    for ( int i = 0; i < kParallelProcessInterruptSignalCount;
                          ++i ) {
                        if ( installedMask &
                             ( static_cast<std::sig_atomic_t>( 1 ) << i ) ) {
                            static_cast<void>( ::sigaction(
                                kParallelProcessInterruptSignals[i],
                                &parallelInterruptPreviousActions[i],
                                nullptr ) );
                        }
                    }
                    parallelInterruptInstalledMask = 0;
                    parallelInterruptPipeWriteFd = -1;
                }

#endif // CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES

            } // namespace

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )

            bool processBackendAvailable() { return true; }

            std::string currentExecutablePath( std::string& error ) {
                error.clear();
                constexpr std::size_t kMaxPathLength = 64 * 1024;
#    if defined( CATCH_PLATFORM_MAC )
                std::uint32_t bufferSize = 256;
                for ( ;; ) {
                    std::vector<char> buffer( bufferSize );
                    std::uint32_t requiredSize = bufferSize;
                    if ( _NSGetExecutablePath( buffer.data(), &requiredSize ) ==
                         0 ) {
                        char* resolved = ::realpath( buffer.data(), nullptr );
                        if ( resolved == nullptr ) {
                            error = std::strerror( errno );
                            return {};
                        }
                        std::string const result( resolved );
                        std::free( resolved );
                        return result;
                    }
                    if ( requiredSize <= bufferSize ||
                         bufferSize >= kMaxPathLength ) {
                        error = "executable path is too long";
                        return {};
                    }
                    bufferSize = requiredSize;
                    if ( bufferSize > kMaxPathLength ) {
                        bufferSize =
                            static_cast<std::uint32_t>( kMaxPathLength );
                    }
                }
#    else
                std::size_t bufferSize = 256;
                for ( ;; ) {
                    std::vector<char> buffer( bufferSize );
                    ssize_t length;
                    do {
                        length = ::readlink(
                            "/proc/self/exe", buffer.data(), bufferSize );
                    } while ( length < 0 && errno == EINTR );
                    if ( length < 0 ) {
                        error = std::strerror( errno );
                        return {};
                    }
                    if ( static_cast<std::size_t>( length ) < bufferSize ) {
                        return std::string(
                            buffer.data(), static_cast<std::size_t>( length ) );
                    }
                    if ( bufferSize >= kMaxPathLength ) {
                        error = "executable path is too long";
                        return {};
                    }
                    bufferSize *= 2;
                    bufferSize = std::min( bufferSize, kMaxPathLength );
                }
#    endif
            }

            SpawnResult spawnWorker( std::string const& executablePath,
                                     std::vector<std::string> const& argv ) {
                int rawSockets[2] = { -1, -1 };
                if ( ::socketpair( AF_UNIX, SOCK_STREAM, 0, rawSockets ) !=
                     0 ) {
                    return parallelProcessSpawnError( errno );
                }
                ParallelProcessFd parentSocket( rawSockets[0] );
                ParallelProcessFd childSocketRaw( rawSockets[1] );

                int rawStdoutPipe[2] = { -1, -1 };
                if ( ::pipe( rawStdoutPipe ) != 0 ) {
                    return parallelProcessSpawnError( errno );
                }
                ParallelProcessFd parentStdout( rawStdoutPipe[0] );
                ParallelProcessFd childStdoutRaw( rawStdoutPipe[1] );

                int rawStderrPipe[2] = { -1, -1 };
                if ( ::pipe( rawStderrPipe ) != 0 ) {
                    return parallelProcessSpawnError( errno );
                }
                ParallelProcessFd parentStderr( rawStderrPipe[0] );
                ParallelProcessFd childStderrRaw( rawStderrPipe[1] );

                int const allFds[] = { parentSocket.value,
                                       childSocketRaw.value,
                                       parentStdout.value,
                                       childStdoutRaw.value,
                                       parentStderr.value,
                                       childStderrRaw.value };
                for ( int fd : allFds ) {
                    if ( parallelProcessSetCloexec( fd ) != 0 ) {
                        return parallelProcessSpawnError( errno );
                    }
                }

                int const movedChildSocket =
                    parallelProcessDupAtLeast10( childSocketRaw.value );
                if ( movedChildSocket < 0 ) {
                    return parallelProcessSpawnError( errno );
                }
                ParallelProcessFd childSocket( movedChildSocket );
                childSocketRaw.reset();

                int const movedChildStdout =
                    parallelProcessDupAtLeast10( childStdoutRaw.value );
                if ( movedChildStdout < 0 ) {
                    return parallelProcessSpawnError( errno );
                }
                ParallelProcessFd childStdout( movedChildStdout );
                childStdoutRaw.reset();

                int const movedChildStderr =
                    parallelProcessDupAtLeast10( childStderrRaw.value );
                if ( movedChildStderr < 0 ) {
                    return parallelProcessSpawnError( errno );
                }
                ParallelProcessFd childStderr( movedChildStderr );
                childStderrRaw.reset();

                for ( int fd : { parentSocket.value,
                                 parentStdout.value,
                                 parentStderr.value } ) {
                    if ( parallelProcessSetNonblocking( fd ) != 0 ) {
                        return parallelProcessSpawnError( errno );
                    }
                }

#    if defined( CATCH_PLATFORM_MAC )
                int const one = 1;
                if ( ::setsockopt( parentSocket.value,
                                   SOL_SOCKET,
                                   SO_NOSIGPIPE,
                                   &one,
                                   sizeof( one ) ) != 0 ) {
                    return parallelProcessSpawnError( errno );
                }
#    endif

                ParallelProcessFileActions fileActions;
                if ( !fileActions.initialized ) {
                    return parallelProcessSpawnError( fileActions.error );
                }

                int actionError = ::posix_spawn_file_actions_adddup2(
                    &fileActions.actions, childSocket.value, 3 );
                if ( actionError == 0 ) {
                    actionError = ::posix_spawn_file_actions_adddup2(
                        &fileActions.actions, childStdout.value, 1 );
                }
                if ( actionError == 0 ) {
                    actionError = ::posix_spawn_file_actions_adddup2(
                        &fileActions.actions, childStderr.value, 2 );
                }
                if ( actionError == 0 ) {
                    actionError = ::posix_spawn_file_actions_addopen(
                        &fileActions.actions, 0, "/dev/null", O_RDONLY, 0 );
                }
                if ( actionError != 0 ) {
                    return parallelProcessSpawnError( actionError );
                }

                ParallelProcessSpawnAttr spawnAttr;
                if ( !spawnAttr.initialized ) {
                    return parallelProcessSpawnError( spawnAttr.error );
                }

                short const spawnFlags = static_cast<short>(
                    POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK );
                int spawnError =
                    ::posix_spawnattr_setflags( &spawnAttr.attr, spawnFlags );
                if ( spawnError == 0 ) {
                    spawnError =
                        ::posix_spawnattr_setpgroup( &spawnAttr.attr, 0 );
                }
                if ( spawnError == 0 ) {
                    sigset_t emptyMask;
                    // sigemptyset and sigaddset cannot fail with a valid set
                    // and valid signal numbers. Apple's <signal.h> defines
                    // them as macros that always yield 0, so they are neither
                    // ::-qualified nor checked (checking would be flagged as
                    // unreachable code there).
                    static_cast<void>( sigemptyset( &emptyMask ) );
                    spawnError = ::posix_spawnattr_setsigmask( &spawnAttr.attr,
                                                               &emptyMask );
                }
                if ( spawnError != 0 ) {
                    return parallelProcessSpawnError( spawnError );
                }

                std::string const envPrefix =
                    std::string( kWorkerEnvVar ) + "=";
                std::vector<std::string> environmentStorage;
                char** const existingEnvironment = parallelProcessEnvironment();
                if ( existingEnvironment != nullptr ) {
                    for ( char** entry = existingEnvironment; *entry != nullptr;
                          ++entry ) {
                        std::string const value( *entry );
                        if ( value.compare( 0, envPrefix.size(), envPrefix ) ==
                             0 ) {
                            continue;
                        }
                        environmentStorage.push_back( value );
                    }
                }
                environmentStorage.push_back( workerEnvironmentEntry() );

                std::vector<char*> environmentPointers;
                environmentPointers.reserve( environmentStorage.size() + 1 );
                for ( auto& entry : environmentStorage ) {
                    environmentPointers.push_back(
                        const_cast<char*>( entry.c_str() ) );
                }
                environmentPointers.push_back( nullptr );

                std::vector<char*> argvPointers;
                argvPointers.reserve( argv.size() + 2 );
                for ( auto const& argument : argv ) {
                    argvPointers.push_back(
                        const_cast<char*>( argument.c_str() ) );
                }
                if ( argvPointers.empty() ) {
                    argvPointers.push_back(
                        const_cast<char*>( executablePath.c_str() ) );
                }
                argvPointers.push_back( nullptr );

                pid_t childPid = -1;
                int const spawnResult =
                    ::posix_spawn( &childPid,
                                   executablePath.c_str(),
                                   &fileActions.actions,
                                   &spawnAttr.attr,
                                   argvPointers.data(),
                                   environmentPointers.data() );
                if ( spawnResult != 0 ) {
                    return parallelProcessSpawnError( spawnResult );
                }

                long const childPidLong = static_cast<long>( childPid );
                if ( !parallelWorkerGroupRegister( childPidLong ) ) {
                    killWorkerGroup( childPidLong );
                    reapWorker( childPidLong, true );
                    SpawnResult fail;
                    fail.error = "worker process group registry is full";
                    return fail;
                }

                SpawnResult result;
                result.worker.pid = childPidLong;
                result.worker.controlFd = parentSocket.release();
                result.worker.stdoutFd = parentStdout.release();
                result.worker.stderrFd = parentStderr.release();
                return result;
            }

            IoResult
            readSome( int fd, std::string& appendTo, std::size_t maxBytes ) {
                if ( maxBytes == 0 ) { return IoResult::Ok; }
                constexpr std::size_t kReadChunkSize = 64 * 1024;
                char buffer[kReadChunkSize];
                std::size_t const toRead =
                    maxBytes < kReadChunkSize ? maxBytes : kReadChunkSize;
                for ( ;; ) {
                    ssize_t const readResult = ::read( fd, buffer, toRead );
                    if ( readResult > 0 ) {
                        appendTo.append(
                            buffer, static_cast<std::size_t>( readResult ) );
                        return IoResult::Ok;
                    }
                    if ( readResult == 0 ) { return IoResult::Closed; }
                    if ( errno == EINTR ) { continue; }
                    if ( errno == EAGAIN || errno == EWOULDBLOCK ) {
                        return IoResult::WouldBlock;
                    }
                    return IoResult::Error;
                }
            }

            IoResult sendSome( int fd,
                               char const* data,
                               std::size_t size,
                               std::size_t& written ) {
                written = 0;
                if ( size == 0 ) { return IoResult::Ok; }
                for ( ;; ) {
#    if defined( MSG_NOSIGNAL )
                    ssize_t const sendResult =
                        ::send( fd, data, size, MSG_NOSIGNAL );
#    else
                    ssize_t const sendResult = ::write( fd, data, size );
#    endif
                    if ( sendResult > 0 ) {
                        written = static_cast<std::size_t>( sendResult );
                        return IoResult::Ok;
                    }
                    if ( sendResult == 0 ) { return IoResult::WouldBlock; }
                    if ( errno == EINTR ) { continue; }
                    if ( errno == EAGAIN || errno == EWOULDBLOCK ) {
                        return IoResult::WouldBlock;
                    }
                    if ( errno == EPIPE || errno == ECONNRESET ) {
                        return IoResult::Closed;
                    }
                    return IoResult::Error;
                }
            }

            int pollFds( std::vector<PollEntry>& entries, int timeoutMs ) {
                std::vector<pollfd> pollEntries;
                pollEntries.reserve( entries.size() );
                for ( auto& entry : entries ) {
                    entry.readable = false;
                    entry.writable = false;
                    entry.hangup = false;
                    struct pollfd pollEntry = {};
                    pollEntry.fd = entry.fd;
                    pollEntry.events = 0;
                    if ( entry.wantRead ) { pollEntry.events |= POLLIN; }
                    if ( entry.wantWrite ) { pollEntry.events |= POLLOUT; }
                    pollEntry.revents = 0;
                    pollEntries.push_back( pollEntry );
                }

                int pollResult;
                for ( ;; ) {
                    pollResult = ::poll(
                        pollEntries.empty() ? nullptr : pollEntries.data(),
                        static_cast<nfds_t>( pollEntries.size() ),
                        timeoutMs );
                    if ( pollResult < 0 && errno == EINTR ) { return 0; }
                    if ( pollResult < 0 ) { return -1; }
                    break;
                }

                int readyCount = 0;
                for ( std::size_t i = 0; i < entries.size(); ++i ) {
                    short const revents = pollEntries[i].revents;
                    if ( revents == 0 ) { continue; }
                    ++readyCount;
                    entries[i].readable =
                        ( revents & static_cast<short>( POLLIN | POLLPRI |
                                                        POLLHUP | POLLERR ) ) !=
                        0;
                    entries[i].writable =
                        ( revents & static_cast<short>( POLLOUT ) ) != 0;
                    entries[i].hangup =
                        ( revents & static_cast<short>( POLLHUP | POLLERR |
                                                        POLLNVAL ) ) != 0;
                }
                return readyCount;
            }

            void killWorkerGroup( long pid ) {
                if ( pid <= 0 ) { return; }
                pid_t const target = static_cast<pid_t>( pid );
                // The worker is its own process group leader. Only fall back
                // to signalling the pid itself if the group kill failed
                // (e.g. the group does not exist yet), to limit PID-reuse
                // exposure.
                if ( ::kill( -target, SIGKILL ) != 0 ) {
                    static_cast<void>( ::kill( target, SIGKILL ) );
                }
            }

            std::string ExitStatus::describe() const {
                if ( !known ) { return "exit status unavailable"; }
                if ( signaled ) {
                    std::string result =
                        "killed by signal " + std::to_string( signal );
                    char const* const name =
                        parallelProcessSignalName( signal );
                    if ( name != nullptr ) {
                        result += " (";
                        result += name;
                        result += ')';
                    }
                    return result;
                }
                return "exited with code " + std::to_string( code );
            }

            ExitStatus reapWorker( long pid, bool block ) {
                ExitStatus status;
                if ( pid <= 0 ) { return status; }
                // Clear the interrupt handler's registry entry before reaping
                // so the handler can never signal a reaped pid.
                parallelWorkerGroupClear( pid );
                int waitStatus = 0;
                pid_t waitResult;
                do {
                    waitResult = ::waitpid( static_cast<pid_t>( pid ),
                                            &waitStatus,
                                            block ? 0 : WNOHANG );
                } while ( waitResult < 0 && errno == EINTR );

                if ( waitResult == 0 ) {
                    // Non-blocking reap found the child still running.
                    static_cast<void>( parallelWorkerGroupRegister( pid ) );
                    return status;
                }
                if ( waitResult != static_cast<pid_t>( pid ) ) {
                    return status;
                }
                if ( WIFEXITED( waitStatus ) ) {
                    status.known = true;
                    status.signaled = false;
                    status.code = WEXITSTATUS( waitStatus );
                } else if ( WIFSIGNALED( waitStatus ) ) {
                    status.known = true;
                    status.signaled = true;
                    status.signal = WTERMSIG( waitStatus );
                }
                return status;
            }

            void closeFd( int& fd ) {
                if ( fd >= 0 ) { ::close( fd ); }
                fd = -1;
            }

            char const* interruptSignalDescription( int signalNumber ) {
                switch ( signalNumber ) {
                case SIGINT:
                    return "SIGINT - Terminal interrupt signal";
                case SIGTERM:
                    return "SIGTERM - Termination request signal";
                case SIGHUP:
                    return "SIGHUP - Hangup signal";
                case SIGQUIT:
                    return "SIGQUIT - Quit signal";
                case SIGPIPE:
                    return "SIGPIPE - Broken pipe signal";
                default:
                    return nullptr;
                }
            }

            std::size_t workerGroupRegistryCapacity() {
                return kParallelWorkerGroupRegistryCapacity;
            }

            bool registerWorkerGroup( long pid ) {
                return parallelWorkerGroupRegister( pid );
            }

            void clearWorkerGroup( long pid ) {
                parallelWorkerGroupClear( pid );
            }

            bool isWorkerGroupRegistered( long pid ) {
                return parallelWorkerGroupIsRegistered( pid );
            }

            InterruptGuard::InterruptGuard() {
                auto& state = parallelInterruptState();
                if ( state.activeGuards > 0 ) {
                    ++state.activeGuards;
                    return;
                }

                int pipeFds[2] = { -1, -1 };
                if ( ::pipe( pipeFds ) == 0 ) {
                    bool pipeOk = true;
                    for ( int fd : pipeFds ) {
                        if ( parallelProcessSetCloexec( fd ) != 0 ||
                             parallelProcessSetNonblocking( fd ) != 0 ) {
                            pipeOk = false;
                        }
                    }
                    if ( pipeOk ) {
                        state.pipeRead = pipeFds[0];
                        state.pipeWrite = pipeFds[1];
                    } else {
                        ::close( pipeFds[0] );
                        ::close( pipeFds[1] );
                    }
                }

                parallelInterruptPendingSignal = 0;
                parallelInterruptInstalledMask = 0;
                parallelInterruptPipeWriteFd =
                    static_cast<std::sig_atomic_t>( state.pipeWrite );
                state.activeGuards = 1;

                sigset_t handlerMask;
                static_cast<void>( sigemptyset( &handlerMask ) );
                for ( int signalNumber : kParallelProcessInterruptSignals ) {
                    static_cast<void>(
                        sigaddset( &handlerMask, signalNumber ) );
                }

                for ( int i = 0; i < kParallelProcessInterruptSignalCount;
                      ++i ) {
                    int const signalNumber =
                        kParallelProcessInterruptSignals[i];
                    struct sigaction currentAction;
                    std::memset( &currentAction, 0, sizeof( currentAction ) );
                    if ( ::sigaction( signalNumber, nullptr, &currentAction ) !=
                         0 ) {
                        continue;
                    }
                    if ( currentAction.sa_handler == SIG_IGN ) { continue; }

                    struct sigaction action;
                    std::memset( &action, 0, sizeof( action ) );
                    action.sa_handler = &parallelInterruptSignalHandler;
                    action.sa_mask = handlerMask;
                    action.sa_flags = 0;
                    if ( ::sigaction( signalNumber,
                                      &action,
                                      &parallelInterruptPreviousActions[i] ) ==
                         0 ) {
                        // Plain read and write: compound assignment to a
                        // volatile object is deprecated in C++20.
                        std::sig_atomic_t const installed =
                            parallelInterruptInstalledMask;
                        parallelInterruptInstalledMask =
                            installed |
                            ( static_cast<std::sig_atomic_t>( 1 ) << i );
                    }
                }
            }

            InterruptGuard::~InterruptGuard() {
                auto& state = parallelInterruptState();
                if ( state.activeGuards <= 0 ) { return; }
                --state.activeGuards;
                if ( state.activeGuards > 0 ) { return; }

                // Never silently discard a pending signal the coordinator did
                // not handle. reraise() terminates the process.
                if ( pendingSignal() != 0 ) { reraise(); }
                parallelInterruptRestoreActions();
                if ( pendingSignal() != 0 ) { reraise(); }
                parallelInterruptPendingSignal = 0;
                if ( state.pipeRead >= 0 ) {
                    ::close( state.pipeRead );
                    state.pipeRead = -1;
                }
                if ( state.pipeWrite >= 0 ) {
                    ::close( state.pipeWrite );
                    state.pipeWrite = -1;
                }
            }

            int InterruptGuard::fd() const {
                auto const& state = parallelInterruptState();
                if ( state.activeGuards <= 0 ) { return -1; }
                return state.pipeRead;
            }

            int InterruptGuard::pendingSignal() const {
                return static_cast<int>( parallelInterruptPendingSignal );
            }

            // reraise has side effects on the process-wide signal state.
            // NOLINTNEXTLINE(readability-make-member-function-const)
            void InterruptGuard::reraise() {
                int const signalNumber = pendingSignal();
                parallelInterruptRestoreActions();
                if ( signalNumber <= 0 ) { return; }
                static_cast<void>( ::raise( signalNumber ) );
                std::_Exit( 128 + signalNumber );
            }

            std::uint64_t fileDescriptorSoftLimit() {
                struct rlimit limit;
                if ( ::getrlimit( RLIMIT_NOFILE, &limit ) != 0 ) { return 0; }
                if ( limit.rlim_cur == RLIM_INFINITY ) { return 0; }
                return static_cast<std::uint64_t>( limit.rlim_cur );
            }

#else // CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES

            bool processBackendAvailable() { return false; }

            std::string currentExecutablePath( std::string& error ) {
                error = "process backend not available";
                return {};
            }

            SpawnResult spawnWorker( std::string const&,
                                     std::vector<std::string> const& ) {
                SpawnResult result;
                result.error = "process backend not available";
                return result;
            }

            IoResult readSome( int, std::string&, std::size_t ) {
                return IoResult::Error;
            }

            IoResult
            sendSome( int, char const*, std::size_t, std::size_t& written ) {
                written = 0;
                return IoResult::Error;
            }

            int pollFds( std::vector<PollEntry>&, int ) { return 0; }

            void killWorkerGroup( long ) {}

            std::string ExitStatus::describe() const {
                return "exit status unavailable";
            }

            ExitStatus reapWorker( long, bool ) { return {}; }

            void closeFd( int& fd ) { fd = -1; }

            InterruptGuard::InterruptGuard() = default;
            InterruptGuard::~InterruptGuard() = default;
            int InterruptGuard::fd() const { return -1; }
            int InterruptGuard::pendingSignal() const { return 0; }
            void InterruptGuard::reraise() {}

            char const* interruptSignalDescription( int signalNumber ) {
                static_cast<void>( signalNumber );
                return nullptr;
            }

            std::size_t workerGroupRegistryCapacity() { return 0; }
            bool registerWorkerGroup( long ) { return false; }
            void clearWorkerGroup( long ) {}
            bool isWorkerGroupRegistered( long ) { return false; }

            std::uint64_t fileDescriptorSoftLimit() { return 0; }

#endif // CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES

            void rememberCommandLine( int argc, char const* const* argv ) {
                auto& state = parallelRememberedArgvState();
                state.present = true;
                state.argv.clear();
                if ( argc > 0 && argv != nullptr ) {
                    state.argv.reserve( static_cast<std::size_t>( argc ) );
                    for ( int i = 0; i < argc; ++i ) {
                        state.argv.emplace_back( argv[i] != nullptr ? argv[i]
                                                                    : "" );
                    }
                }
            }

            void clearRememberedCommandLine() {
                auto& state = parallelRememberedArgvState();
                state.present = false;
                state.argv.clear();
            }

            std::vector<std::string>
            workerArgv( std::string const& fallbackArgv0 ) {
                auto const& state = parallelRememberedArgvState();
                if ( state.present ) { return state.argv; }
                return { fallbackArgv0 };
            }

            std::string workerEnvironmentEntry() {
                return std::string( kWorkerEnvVar ) + "=" +
                       formatWorkerHandshakeValue( parallelCurrentProcessId() );
            }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
