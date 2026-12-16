
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_worker.hpp>

#include <csignal>
#include <cstdint>
#include <string>
#include <vector>

TEST_CASE( "ExitStatus describes synthetic process statuses",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::ExitStatus;

    SECTION( "Unknown status" ) {
        ExitStatus const status;
        REQUIRE( status.describe() == "exit status unavailable" );
    }

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
    SECTION( "Exited status includes the exit code" ) {
        ExitStatus status;
        status.known = true;
        status.code = 3;
        REQUIRE( status.describe() == "exited with code 3" );
    }

    SECTION( "Signaled status includes number and name" ) {
        ExitStatus status;
        status.known = true;
        status.signaled = true;
        status.signal = SIGSEGV;
        REQUIRE( status.describe() ==
                 "killed by signal " +
                     std::to_string( static_cast<int>( SIGSEGV ) ) +
                     " (SIGSEGV)" );
    }

    SECTION( "Killed status uses the SIGKILL name" ) {
        ExitStatus status;
        status.known = true;
        status.signaled = true;
        status.signal = SIGKILL;
        REQUIRE( status.describe() ==
                 "killed by signal " +
                     std::to_string( static_cast<int>( SIGKILL ) ) +
                     " (SIGKILL)" );
    }
#else
    SECTION( "Non-process builds report no process status" ) {
        ExitStatus status;
        status.known = true;
        status.code = 3;
        REQUIRE( status.describe() == "exit status unavailable" );
    }
#endif
}

TEST_CASE( "workerArgv falls back and uses the remembered command line",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::rememberCommandLine;
    using Catch::Detail::Parallel::workerArgv;

    SECTION( "Falls back to the provided argv0 when nothing was remembered" ) {
        // Session::applyCommandLine remembers argv during a normal run, so
        // reset that state to exercise the fallback branch.
        Catch::Detail::Parallel::clearRememberedCommandLine();
        std::vector<std::string> const expected{ "/opt/bin/selftest" };
        REQUIRE( workerArgv( "/opt/bin/selftest" ) == expected );
    }

    SECTION( "Returns the remembered command line verbatim" ) {
        struct RememberedCommandLineReset {
            ~RememberedCommandLineReset() {
                Catch::Detail::Parallel::clearRememberedCommandLine();
            }
        } const resetRememberedCommandLine;
        (void)resetRememberedCommandLine;
        std::vector<std::string> const expected{
            "prog", "--parallel", "2", "some test" };
        std::vector<char const*> raw;
        raw.reserve( expected.size() );
        for ( auto const& argument : expected ) {
            raw.push_back( argument.c_str() );
        }
        rememberCommandLine( static_cast<int>( raw.size() ), raw.data() );

        std::vector<std::string> const actual = workerArgv( "/fallback" );
        REQUIRE( actual == expected );
        REQUIRE( actual.size() == 4 );
        REQUIRE( actual[0] == "prog" );
        REQUIRE( actual[3] == "some test" );
    }
}

TEST_CASE( "workerEnvironmentEntry matches the worker handshake format",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::kWorkerEnvVar;
    using Catch::Detail::Parallel::parseWorkerHandshake;
    using Catch::Detail::Parallel::workerEnvironmentEntry;

    std::string const entry = workerEnvironmentEntry();
    std::string const prefix = std::string( kWorkerEnvVar ) + "=1:";
    REQUIRE( entry.compare( 0, prefix.size(), prefix ) == 0 );
    REQUIRE( entry.size() > prefix.size() );

    std::string const value = entry.substr( entry.find( '=' ) + 1 );
    std::uint64_t pid = 0;
    for ( std::size_t i = 2; i < value.size(); ++i ) {
        char const c = value[i];
        REQUIRE( c >= '0' );
        REQUIRE( c <= '9' );
        pid = pid * 10 + static_cast<std::uint64_t>( c - '0' );
    }
    auto const handshake = parseWorkerHandshake( value.c_str(), pid );
    REQUIRE( handshake.valid );
    REQUIRE( handshake.parentPid == pid );
}

TEST_CASE( "processBackendAvailable matches the platform macro",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::processBackendAvailable;
#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
    REQUIRE( processBackendAvailable() );
#else
    REQUIRE_FALSE( processBackendAvailable() );
#endif
}

TEST_CASE( "fileDescriptorSoftLimit reports a plausible soft limit",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::fileDescriptorSoftLimit;

    std::uint64_t const limit = fileDescriptorSoftLimit();
    REQUIRE( ( limit == 0 || limit >= 3 ) );
}

TEST_CASE( "interrupt signal descriptions match serial Catch2",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::interruptSignalDescription;

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
    REQUIRE( std::string( interruptSignalDescription( SIGINT ) ) ==
             "SIGINT - Terminal interrupt signal" );
    REQUIRE( std::string( interruptSignalDescription( SIGTERM ) ) ==
             "SIGTERM - Termination request signal" );
    REQUIRE( std::string( interruptSignalDescription( SIGHUP ) ) ==
             "SIGHUP - Hangup signal" );
    REQUIRE( std::string( interruptSignalDescription( SIGQUIT ) ) ==
             "SIGQUIT - Quit signal" );
    REQUIRE( std::string( interruptSignalDescription( SIGPIPE ) ) ==
             "SIGPIPE - Broken pipe signal" );
    REQUIRE( interruptSignalDescription( SIGSEGV ) == nullptr );
#else
    REQUIRE( interruptSignalDescription( SIGINT ) == nullptr );
#endif
}

TEST_CASE( "worker group registry tracks slots",
           "[parallel][process][approvals]" ) {
    using Catch::Detail::Parallel::clearWorkerGroup;
    using Catch::Detail::Parallel::isWorkerGroupRegistered;
    using Catch::Detail::Parallel::registerWorkerGroup;
    using Catch::Detail::Parallel::workerGroupRegistryCapacity;

#if defined( CATCH_INTERNAL_CONFIG_PARALLEL_PROCESSES )
    std::size_t const capacity = workerGroupRegistryCapacity();
    REQUIRE( capacity >= 1024 );

    REQUIRE_FALSE( registerWorkerGroup( 0 ) );
    REQUIRE_FALSE( registerWorkerGroup( -1 ) );
    REQUIRE_FALSE( isWorkerGroupRegistered( 999991 ) );
    REQUIRE( registerWorkerGroup( 999991 ) );
    REQUIRE( registerWorkerGroup( 999992 ) );
    REQUIRE( isWorkerGroupRegistered( 999991 ) );
    REQUIRE( isWorkerGroupRegistered( 999992 ) );
    // Registering the same group again is idempotent.
    REQUIRE( registerWorkerGroup( 999991 ) );
    clearWorkerGroup( 999991 );
    REQUIRE_FALSE( isWorkerGroupRegistered( 999991 ) );
    REQUIRE( isWorkerGroupRegistered( 999992 ) );
    clearWorkerGroup( 999992 );
    REQUIRE_FALSE( isWorkerGroupRegistered( 999992 ) );
#else
    REQUIRE( workerGroupRegistryCapacity() == 0 );
    REQUIRE_FALSE( registerWorkerGroup( 999991 ) );
    REQUIRE_FALSE( isWorkerGroupRegistered( 999991 ) );
    clearWorkerGroup( 999991 );
#endif
}
