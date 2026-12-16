
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_test_macros.hpp>
#include <catch2/internal/catch_parallel_scheduler.hpp>

#include <cstdint>
#include <vector>

namespace {
    using Catch::Detail::Parallel::Scheduler;

    std::vector<std::size_t> psDrain( Scheduler& scheduler ) {
        std::vector<std::size_t> order;
        while ( scheduler.hasUndispatched() ) {
            order.push_back( scheduler.takeNext() );
        }
        return order;
    }
} // namespace

TEST_CASE( "Scheduler dispatches tests in run order and exhausts",
           "[parallel][scheduler][approvals]" ) {

    SECTION( "Dynamic pull returns run-list indices in order" ) {
        Scheduler scheduler( 5, 2 );

        REQUIRE( scheduler.hasUndispatched() );
        std::vector<std::size_t> const expected{ 0, 1, 2, 3, 4 };
        REQUIRE( psDrain( scheduler ) == expected );
        REQUIRE_FALSE( scheduler.hasUndispatched() );
    }

    SECTION( "Exhausted scheduler keeps returning the test count" ) {
        Scheduler scheduler( 3, 4 );
        REQUIRE( psDrain( scheduler ) == std::vector<std::size_t>{ 0, 1, 2 } );
        REQUIRE_FALSE( scheduler.hasUndispatched() );
        REQUIRE( scheduler.takeNext() == 3 );
        REQUIRE( scheduler.takeNext() == 3 );
    }

    SECTION( "Empty scheduler has nothing to dispatch" ) {
        Scheduler scheduler( 0, 4 );
        REQUIRE_FALSE( scheduler.hasUndispatched() );
        REQUIRE( scheduler.takeNext() == 0 );
        REQUIRE_FALSE( scheduler.hasUndispatched() );
    }

    SECTION( "Order does not depend on the number of worker slots" ) {
        Scheduler single( 4, 1 );
        Scheduler many( 4, 16 );
        REQUIRE( psDrain( single ) == psDrain( many ) );
    }
}

TEST_CASE( "Scheduler applies backpressure on buffered bytes",
           "[parallel][scheduler][approvals]" ) {

    SECTION( "Default limit is the protocol buffered-byte cap" ) {
        Scheduler scheduler( 4, 2 );
        REQUIRE( scheduler.mayDispatch( 0 ) );
        REQUIRE( scheduler.mayDispatch(
            Catch::Detail::Parallel::kMaxBufferedBytes ) );
        REQUIRE_FALSE( scheduler.mayDispatch(
            Catch::Detail::Parallel::kMaxBufferedBytes + 1 ) );
    }

    SECTION( "Custom limit allows exactly up to the threshold" ) {
        Scheduler scheduler( 4, 2, 100 );
        REQUIRE( scheduler.mayDispatch( 0 ) );
        REQUIRE( scheduler.mayDispatch( 99 ) );
        REQUIRE( scheduler.mayDispatch( 100 ) );
        REQUIRE_FALSE( scheduler.mayDispatch( 101 ) );
        REQUIRE_FALSE( scheduler.mayDispatch( 1ull << 40 ) );
    }

    SECTION( "Zero limit only permits an empty buffer" ) {
        Scheduler scheduler( 4, 2, 0 );
        REQUIRE( scheduler.mayDispatch( 0 ) );
        REQUIRE_FALSE( scheduler.mayDispatch( 1 ) );
    }

    SECTION( "Backpressure does not change dispatch state" ) {
        Scheduler scheduler( 3, 2, 10 );
        REQUIRE_FALSE( scheduler.mayDispatch( 11 ) );
        REQUIRE( scheduler.hasUndispatched() );
        REQUIRE( scheduler.takeNext() == 0 );
        REQUIRE( scheduler.hasUndispatched() );
        REQUIRE( scheduler.mayDispatch( 10 ) );
    }
}

TEST_CASE( "Scheduler idle death budget equals worker slots",
           "[parallel][scheduler][approvals]" ) {

    SECTION( "Budget of two allows two idle deaths" ) {
        Scheduler scheduler( 10, 2 );
        REQUIRE_FALSE( scheduler.idleDeathBudgetExhausted() );
        scheduler.noteIdleDeath();
        REQUIRE_FALSE( scheduler.idleDeathBudgetExhausted() );
        scheduler.noteIdleDeath();
        REQUIRE( scheduler.idleDeathBudgetExhausted() );
        scheduler.noteIdleDeath();
        REQUIRE( scheduler.idleDeathBudgetExhausted() );
    }

    SECTION( "Budget of one allows a single idle death" ) {
        Scheduler scheduler( 3, 1 );
        REQUIRE_FALSE( scheduler.idleDeathBudgetExhausted() );
        scheduler.noteIdleDeath();
        REQUIRE( scheduler.idleDeathBudgetExhausted() );
    }

    SECTION( "Budget scales with worker slots" ) {
        Scheduler scheduler( 100, 4 );
        for ( int i = 0; i < 3; ++i ) {
            REQUIRE_FALSE( scheduler.idleDeathBudgetExhausted() );
            scheduler.noteIdleDeath();
        }
        REQUIRE_FALSE( scheduler.idleDeathBudgetExhausted() );
        scheduler.noteIdleDeath();
        REQUIRE( scheduler.idleDeathBudgetExhausted() );
    }

    SECTION( "Zero worker slots exhaust the budget immediately" ) {
        Scheduler scheduler( 3, 0 );
        REQUIRE( scheduler.idleDeathBudgetExhausted() );
    }
}

TEST_CASE( "Scheduler computes the poll timeout from deadlines",
           "[parallel][scheduler][approvals]" ) {

    SECTION( "No deadlines sleeps for the full one second cap" ) {
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, {} ) == 1000 );
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { -1, -1 } ) == 1000 );
    }

    SECTION( "Single future deadline returns the remaining time" ) {
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { 1500 } ) == 500 );
        REQUIRE( Scheduler::computePollTimeoutMs( 0, { 1 } ) == 1 );
        REQUIRE( Scheduler::computePollTimeoutMs( 0, { 1000 } ) == 1000 );
    }

    SECTION( "Deadlines in the past and exactly now return zero" ) {
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { 1000 } ) == 0 );
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { 999 } ) == 0 );
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { 0 } ) == 0 );
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { -1, 900, 2000 } ) ==
                 0 );
    }

    SECTION( "Earliest valid deadline wins and -1 entries are ignored" ) {
        std::vector<std::int64_t> const deadlines{ -1, 1800, 1300, 1900 };
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, deadlines ) == 300 );
        REQUIRE( Scheduler::computePollTimeoutMs( 0, { -1, 1005, 2000 } ) ==
                 1000 );
    }

    SECTION( "Far future deadlines are clamped to the one second cap" ) {
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { 5000 } ) == 1000 );
        REQUIRE( Scheduler::computePollTimeoutMs( 1000, { 2001, 3000 } ) ==
                 1000 );
    }

    SECTION( "Negative now values are handled" ) {
        REQUIRE( Scheduler::computePollTimeoutMs( -500, { -100 } ) == 400 );
        REQUIRE( Scheduler::computePollTimeoutMs( -500, { 0 } ) == 500 );
    }
}

TEST_CASE( "effectiveWorkerCount is capped by the fd soft limit",
           "[parallel][scheduler][approvals]" ) {

    SECTION( "Unknown or unlimited fd soft limit uses requested and tests" ) {
        REQUIRE( Scheduler::effectiveWorkerCount( 8, 20, 0 ) == 8 );
        REQUIRE( Scheduler::effectiveWorkerCount( 1024, 5000, 0 ) == 1024 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 1024, 0 ) == 64 );
        REQUIRE( Scheduler::effectiveWorkerCount(
                     64, 1024, static_cast<std::uint64_t>( -1 ) ) == 64 );
    }

    SECTION( "Test count smaller than requested and cap" ) {
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 3, 1024 ) == 3 );
        REQUIRE( Scheduler::effectiveWorkerCount( 5, 5, 0 ) == 5 );
        REQUIRE( Scheduler::effectiveWorkerCount( 1024, 7, 64 ) == 7 );
        REQUIRE( Scheduler::effectiveWorkerCount( 1024, 12, 64 ) == 10 );
    }

    SECTION( "Large fd limit caps workers at (limit - 32) / 3" ) {
        REQUIRE( Scheduler::effectiveWorkerCount( 1024, 1024, 1024 ) == 330 );
        REQUIRE( Scheduler::effectiveWorkerCount( 330, 1000, 1024 ) == 330 );
        REQUIRE( Scheduler::effectiveWorkerCount( 331, 1000, 1024 ) == 330 );
    }

    SECTION( "Mid range fd limit caps workers" ) {
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 64 ) == 10 );
        REQUIRE( Scheduler::effectiveWorkerCount( 10, 100, 64 ) == 10 );
        REQUIRE( Scheduler::effectiveWorkerCount( 11, 100, 64 ) == 10 );
    }

    SECTION( "Small fd limits clamp to a single worker" ) {
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 20 ) == 1 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 32 ) == 1 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 34 ) == 1 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 35 ) == 1 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 37 ) == 1 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 36 ) == 1 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 38 ) == 2 );
        REQUIRE( Scheduler::effectiveWorkerCount( 64, 100, 41 ) == 3 );
    }

    SECTION( "Zero requested workers or zero tests yields zero" ) {
        REQUIRE( Scheduler::effectiveWorkerCount( 0, 10, 0 ) == 0 );
        REQUIRE( Scheduler::effectiveWorkerCount( 0, 10, 1024 ) == 0 );
        REQUIRE( Scheduler::effectiveWorkerCount( 8, 0, 0 ) == 0 );
        REQUIRE( Scheduler::effectiveWorkerCount( 8, 0, 1024 ) == 0 );
    }
}
