
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_all.hpp>
#include <catch2/interfaces/catch_interfaces_registry_hub.hpp>
#include <catch2/interfaces/catch_interfaces_testcase.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>
#include <catch2/reporters/catch_reporter_streaming_base.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined( __unix__ ) || defined( __APPLE__ )
#    include <dirent.h>
#    include <fcntl.h>
#    include <sys/types.h>
#    include <unistd.h>
#    define CATCH_PARALLEL_FIXTURE_POSIX 1
#else
#    define CATCH_PARALLEL_FIXTURE_POSIX 0
#endif

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {

                void sleepInSteps( int totalMilliseconds ) {
                    constexpr int stepMilliseconds = 50;
                    for ( int elapsed = 0; elapsed < totalMilliseconds;
                          elapsed += stepMilliseconds ) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds( stepMilliseconds ) );
                    }
                }

#if CATCH_PARALLEL_FIXTURE_POSIX
                void writePidFile( char const* prefix, pid_t pid ) {
                    char const* dir =
                        std::getenv( "CATCH_PARALLEL_FIXTURE_PIDDIR" );
                    if ( dir == nullptr || dir[0] == '\0' ) { return; }
                    char path[4096];
                    std::snprintf( path,
                                   sizeof( path ),
                                   "%s/%s-%ld",
                                   dir,
                                   prefix,
                                   static_cast<long>( pid ) );
                    int fd = ::open( path, O_WRONLY | O_CREAT | O_TRUNC, 0644 );
                    if ( fd < 0 ) { return; }
                    char buffer[64];
                    int len = std::snprintf( buffer,
                                             sizeof( buffer ),
                                             "%ld\n",
                                             static_cast<long>( pid ) );
                    if ( len > 0 ) {
                        ssize_t written = ::write(
                            fd, buffer, static_cast<std::size_t>( len ) );
                        static_cast<void>( written );
                    }
                    ::close( fd );
                }
#endif

            } // namespace

            struct ParallelFixtureBase {
                int value = 7;
            };

            struct ParallelThrowingFixture {
                ParallelThrowingFixture() {
                    throw std::runtime_error( "fixture boom" );
                }
            };

            TEST_CASE( "000 slow head", "[fixture][passing]" ) {
                sleepInSteps( 200 );
                CHECK( 1 == 1 );
            }

            TEST_CASE( "passing CHECK and REQUIRE", "[fixture][passing]" ) {
                CHECK( 1 == 1 );
                REQUIRE( 2 == 2 );
            }

            TEST_CASE( "failing CHECK", "[fixture]" ) { CHECK( 1 == 2 ); }

            TEST_CASE( "failing REQUIRE", "[fixture]" ) { REQUIRE( 1 == 2 ); }

            TEST_CASE( "failure messages", "[fixture][passing]" ) {
                int x = 42;
                INFO( "info message" );
                CAPTURE( x );
                UNSCOPED_INFO( "unscoped info message" );
                WARN( "warning message" );
                CHECK( x == 42 );
                SUCCEED( "success message" );
            }

            TEST_CASE( "skipped 1", "[fixture][skipping]" ) {
                SKIP( "skipped by fixture" );
            }

            TEST_CASE( "skipped 2", "[fixture][skipping]" ) {
                SKIP( "skipped by fixture with reason" );
            }

            TEST_CASE( "FAIL macro", "[fixture]" ) {
                FAIL( "explicit failure" );
            }

            TEST_CASE( "nested and multi-partial sections",
                       "[fixture][passing]" ) {
                SECTION( "outer one" ) {
                    CHECK( 1 == 1 );
                    SECTION( "inner a" ) { CHECK( 2 == 2 ); }
                    SECTION( "inner b" ) { CHECK( 3 == 3 ); }
                }
                SECTION( "outer two" ) { CHECK( 4 == 4 ); }
            }

            TEST_CASE( "generators values", "[fixture][passing]" ) {
                int value = GENERATE( 1, 2, 3 );
                CHECK( value > 0 );
            }

            TEST_CASE( "generators random failing", "[fixture]" ) {
                int value = GENERATE( take( 5, random( 0, 1000 ) ) );
                INFO( "generated value = " << value );
                CHECK( value == -1 );
            }

            TEST_CASE( "CHECK_THROWS and CHECK_NOTHROW",
                       "[fixture][passing]" ) {
                CHECK_THROWS( throw std::runtime_error( "expected" ) );
                CHECK_NOTHROW( static_cast<void>( 0 ) );
            }

            TEST_CASE( "unexpected exception", "[fixture]" ) {
                throw std::runtime_error( "unexpected boom" );
            }

            TEST_CASE( "matchers", "[fixture][passing]" ) {
                using Catch::Matchers::ContainsSubstring;
                using Catch::Matchers::StartsWith;
                std::string const text = "hello world";
                CHECK_THAT( text, ContainsSubstring( "world" ) );
                CHECK_THAT( text, StartsWith( "hello" ) );
            }

            TEST_CASE( "shouldfail test", "[fixture][!shouldfail]" ) {
                CHECK( 1 == 1 );
            }

            TEST_CASE( "mayfail test", "[fixture][!mayfail]" ) {
                CHECK( 1 == 2 );
            }

            TEST_CASE( "no assertions", "[fixture]" ) {}

            TEST_CASE_METHOD( ParallelFixtureBase,
                              "TEST_CASE_METHOD fixture",
                              "[fixture][passing]" ) {
                CHECK( value == 7 );
            }

            TEMPLATE_TEST_CASE( "template test case",
                                "[fixture][passing]",
                                int,
                                double ) {
                TestType value = static_cast<TestType>( 1 );
                CHECK( value > static_cast<TestType>( 0 ) );
            }

            TEST_CASE( "special \\, chars \"quoted\" [not a tag]",
                       "[fixture][passing]" ) {
                CHECK( true );
            }

            TEST_CASE( "duplicate name", "[fixture][dup-a][passing]" ) {
                CHECK( 1 == 1 );
            }

            TEST_CASE( "duplicate name", "[fixture][dup-b][passing]" ) {
                CHECK( 2 == 2 );
            }

            TEST_CASE( "order a 1", "[fixture][order-a][passing]" ) {
                CHECK( 1 == 1 );
            }
            TEST_CASE( "order a 2", "[fixture][order-a][passing]" ) {
                CHECK( 2 == 2 );
            }
            TEST_CASE( "order a 3", "[fixture][order-a][passing]" ) {
                CHECK( 3 == 3 );
            }
            TEST_CASE( "order b 1", "[fixture][order-b][passing]" ) {
                CHECK( 1 == 1 );
            }
            TEST_CASE( "order b 2", "[fixture][order-b][passing]" ) {
                CHECK( 2 == 2 );
            }
            TEST_CASE( "order b 3", "[fixture][order-b][passing]" ) {
                CHECK( 3 == 3 );
            }

            TEST_CASE( "crash: raise SIGSEGV in section", "[.crash][segv]" ) {
                SECTION( "crash section" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                    static_cast<void>( std::raise( SIGSEGV ) );
#else
                    SKIP( "POSIX only" );
#endif
                }
            }

            TEST_CASE( "crash: std::abort", "[.crash][abort]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                std::abort();
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "crash: _Exit(3)", "[.crash][exit]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                std::_Exit( 3 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "crash: SIGKILL self", "[.crash][kill]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                static_cast<void>( std::raise( SIGKILL ) );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "crash: std::terminate", "[.crash][terminate]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                std::terminate();
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "crash: forked child holds channel",
                       "[.crash][forkhold]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                int ready[2] = { -1, -1 };
                REQUIRE( ::pipe( ready ) == 0 );
                pid_t child = ::fork();
                if ( child == 0 ) {
                    ::close( ready[0] );
                    writePidFile( "forkchild", ::getpid() );
                    // Tell the parent the pid file is on disk before we
                    // exit, so the test harness always observes the child.
                    char const done = 'x';
                    // GCC's warn_unused_result is not silenced by a void
                    // cast, so keep the result in a variable.
                    auto const written =
                        ::write( ready[1], &done, sizeof( done ) );
                    static_cast<void>( written );
                    // Bound the child so a coordinator failure cannot leak
                    // a process for longer than about two minutes.
                    for ( int elapsed = 0; elapsed < 120; elapsed += 60 ) {
                        ::sleep( 60 );
                    }
                }
                ::close( ready[1] );
                if ( child >= 0 ) {
                    char done = 0;
                    auto const readCount =
                        ::read( ready[0], &done, sizeof( done ) );
                    static_cast<void>( readCount );
                }
                ::close( ready[0] );
                REQUIRE( child >= 0 );
                std::_Exit( 4 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "hang: sleep 60s", "[.hang]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                sleepInSteps( 60 * 1000 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "hang: with grandchild", "[.hang][grandchild]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                pid_t child = ::fork();
                if ( child == 0 ) {
                    writePidFile( "grandchild", ::getpid() );
                    ::execl( "/bin/sleep",
                             "sleep",
                             "60",
                             static_cast<char*>( nullptr ) );
                    std::_Exit( 127 );
                }
                REQUIRE( child >= 0 );
                sleepInSteps( 60 * 1000 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "pidfile: write pid and sleep", "[.pidfile]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                writePidFile( "worker", ::getpid() );
                sleepInSteps( 60 * 1000 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "ready: write marker and sleep", "[.ready]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                writePidFile( "ready", ::getpid() );
                sleepInSteps( 3000 );
                CHECK( 1 == 1 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "slow 01", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 02", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 03", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 04", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 05", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 06", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 07", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 08", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 09", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 10", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 11", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 12", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 13", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 14", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 15", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }
            TEST_CASE( "slow 16", "[.slow]" ) {
                sleepInSteps( 250 );
                CHECK( 1 == 1 );
            }

            TEST_CASE( "stdout: two sections", "[.stdout]" ) {
                SECTION( "out" ) {
                    std::cout << "stdout line one\n";
                    CHECK( 1 == 1 );
                }
                SECTION( "err" ) {
                    std::cerr << "stderr line one\n";
                    CHECK( 2 == 2 );
                }
            }

            TEST_CASE( "stdout: printf partial", "[.stdout]" ) {
                static_cast<void>( std::printf( "printf full line\n" ) );
                static_cast<void>( std::printf( "printf partial " ) );
                static_cast<void>(
                    std::fprintf( stderr, "fprintf full line\n" ) );
                static_cast<void>( std::fprintf( stderr, "fprintf partial " ) );
                CHECK( 1 == 1 );
            }

            TEST_CASE( "stdout: failing check between prints", "[.stdout]" ) {
                std::cout << "before failing check\n";
                CHECK( 1 == 2 );
                std::cout << "after failing check\n";
            }

            TEST_CASE( "huge: captured", "[.huge][captured]" ) {
                std::string const chunk( 64 * 1024, 'x' );
                constexpr std::size_t chunkCount =
                    ( 20u * 1024u * 1024u ) / ( 64u * 1024u );
                for ( std::size_t i = 0; i < chunkCount; ++i ) {
                    std::cout.write(
                        chunk.data(),
                        static_cast<std::streamsize>( chunk.size() ) );
                }
                std::cout.flush();
                CHECK( 1 == 1 );
            }

            TEST_CASE( "huge: raw", "[.huge][raw]" ) {
                std::string const chunk( 64 * 1024, 'y' );
                constexpr std::size_t chunkCount =
                    ( 4u * 1024u * 1024u ) / ( 64u * 1024u );
                for ( std::size_t i = 0; i < chunkCount; ++i ) {
                    std::size_t written =
                        std::fwrite( chunk.data(), 1, chunk.size(), stdout );
                    static_cast<void>( written );
                }
                std::fflush( stdout );
                CHECK( 1 == 1 );
            }

            TEST_CASE( "huge: message", "[.huge][message]" ) {
                std::string const lhs( 3 * 1024 * 1024, 'a' );
                std::string const rhs( 3 * 1024 * 1024, 'b' );
                REQUIRE( lhs == rhs );
            }

            TEST_CASE( "huge: limit", "[.huge][limit]" ) {
                std::string const chunk( 64 * 1024, 'z' );
                constexpr std::size_t totalBytes = 300u * 1024u * 1024u;
                for ( std::size_t written = 0; written < totalBytes;
                      written += chunk.size() ) {
                    std::cout.write(
                        chunk.data(),
                        static_cast<std::streamsize>( chunk.size() ) );
                }
                std::cout.flush();
                CHECK( 1 == 1 );
            }

            TEST_CASE( "envcheck: worker environment hygiene", "[.envcheck]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                CHECK( std::getenv( "CATCH2_INTERNAL_PARALLEL_WORKER" ) ==
                       nullptr );
                int flags = ::fcntl( 3, F_GETFD );
                if ( flags != -1 ) { CHECK( ( flags & FD_CLOEXEC ) != 0 ); }
#    if defined( __linux__ )
                std::vector<std::string> extraFds;
                DIR* dir = ::opendir( "/proc/self/fd" );
                REQUIRE( dir != nullptr );
                int dirFd = ::dirfd( dir );
                while ( dirent* entry = ::readdir( dir ) ) {
                    char const* name = entry->d_name;
                    if ( name[0] == '.' ) { continue; }
                    char* end = nullptr;
                    long const parsedFd = std::strtol( name, &end, 10 );
                    if ( end == name || *end != '\0' ) { continue; }
                    int const fd = static_cast<int>( parsedFd );
                    if ( fd == 0 || fd == 1 || fd == 2 || fd == 3 ||
                         fd == dirFd ) {
                        continue;
                    }
                    extraFds.push_back( name );
                }
                ::closedir( dir );
                std::sort( extraFds.begin(), extraFds.end() );
                CHECK( extraFds.empty() );
#    endif
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE_PERSISTENT_FIXTURE(
                ParallelThrowingFixture,
                "exception: persistent fixture ctor throws",
                "[.exception]" ) {
                SUCCEED( "unreachable" );
            }

            TEST_CASE( "benchmark: tiny", "[!benchmark]" ) {
                CHECK( 1 == 1 );
                BENCHMARK( "tiny" ) { return 1; };
            }

            TEST_CASE( "benchmarkzero: identical samples",
                       "[.benchmarkzero]" ) {
                CHECK( 1 == 1 );
                BENCHMARK( "zero variance" ) { return 1; };
            }

            TEST_CASE( "pipehuge: marker then raw output", "[.pipehuge]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                writePidFile( "pipehuge", ::getpid() );
                sleepInSteps( 500 );
                std::string const chunk( 64 * 1024, 'p' );
                constexpr std::size_t chunkCount =
                    ( 4u * 1024u * 1024u ) / ( 64u * 1024u );
                for ( std::size_t i = 0; i < chunkCount; ++i ) {
                    std::size_t written =
                        std::fwrite( chunk.data(), 1, chunk.size(), stdout );
                    static_cast<void>( written );
                }
                std::fflush( stdout );
                CHECK( 1 == 1 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "pipehugesleep: raw output then sleep",
                       "[.pipehugesleep]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                writePidFile( "pipehugeout", ::getpid() );
                std::string const chunk( 64 * 1024, 'q' );
                constexpr std::size_t chunkCount =
                    ( 4u * 1024u * 1024u ) / ( 64u * 1024u );
                for ( std::size_t i = 0; i < chunkCount; ++i ) {
                    std::size_t written =
                        std::fwrite( chunk.data(), 1, chunk.size(), stdout );
                    static_cast<void>( written );
                }
                std::fflush( stdout );
                writePidFile( "pipehugedone", ::getpid() );
                sleepInSteps( 60 * 1000 );
                CHECK( 1 == 1 );
#else
                SKIP( "POSIX only" );
#endif
            }

            TEST_CASE( "filenametag: worker sees filename tag",
                       "[.filenametagcheck]" ) {
#if CATCH_PARALLEL_FIXTURE_POSIX
                bool found = false;
                auto const& tests =
                    Catch::getRegistryHub().getTestCaseRegistry().getAllTests();
                for ( auto const& handle : tests ) {
                    Catch::TestCaseInfo const& info = handle.getTestCaseInfo();
                    if ( info.name ==
                         "filenametag: worker sees filename tag" ) {
                        for ( auto const& tag : info.tags ) {
                            if ( tag.original == "#ParallelFixtureTests" ) {
                                found = true;
                            }
                        }
                    }
                }
                CHECK( found );
#else
                SKIP( "POSIX only" );
#endif
            }

            class ParallelThrowingReporter final
                : public StreamingReporterBase {
            public:
                explicit ParallelThrowingReporter( ReporterConfig&& config ):
                    StreamingReporterBase( CATCH_MOVE( config ) ) {
                    throw std::runtime_error( "throwing reporter ctor" );
                }
                ~ParallelThrowingReporter() override;

                static std::string getDescription() {
                    return "Reporter that throws during construction";
                }
            };

            ParallelThrowingReporter::~ParallelThrowingReporter() = default;

            CATCH_REGISTER_REPORTER( "throwing", ParallelThrowingReporter )

            class ParallelThrowingListenerReporter final
                : public StreamingReporterBase {
            public:
                using StreamingReporterBase::StreamingReporterBase;
                ~ParallelThrowingListenerReporter() override;

                static std::string getDescription() {
                    return "Reporter that throws while handling assertions";
                }

                void assertionEnded( AssertionStats const& ) override {
                    throw std::runtime_error( "listener boom" );
                }
            };

            ParallelThrowingListenerReporter::
                ~ParallelThrowingListenerReporter() = default;

            CATCH_REGISTER_REPORTER( "throw-on-assertion",
                                     ParallelThrowingListenerReporter )

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
