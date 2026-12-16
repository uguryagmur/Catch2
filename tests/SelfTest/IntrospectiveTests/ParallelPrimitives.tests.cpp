
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_case_info.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_totals.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_messages.hpp>
#include <catch2/internal/catch_parallel_process.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_parallel_worker.hpp>
#include <catch2/internal/catch_test_registry.hpp>
#include <catch2/internal/catch_unique_ptr.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

    void checkCountsEqual( Catch::Counts const& actual,
                           Catch::Counts const& expected ) {
        REQUIRE( actual.passed == expected.passed );
        REQUIRE( actual.failed == expected.failed );
        REQUIRE( actual.failedButOk == expected.failedButOk );
        REQUIRE( actual.skipped == expected.skipped );
    }

    Catch::Counts makeCounts( std::uint64_t base ) {
        Catch::Counts counts;
        counts.passed = base;
        counts.failed = base + 1;
        counts.failedButOk = base + 2;
        counts.skipped = base + 3;
        return counts;
    }

    struct ParallelRegistryFixture {
        std::vector<Catch::Detail::unique_ptr<Catch::TestCaseInfo>> infos;
        std::vector<Catch::TestCaseHandle> handles;

        void add( char const* className,
                  char const* name,
                  char const* tags,
                  char const* file,
                  std::size_t line ) {
            auto info = Catch::Detail::make_unique<Catch::TestCaseInfo>(
                Catch::StringRef( className ),
                Catch::NameAndTags{ Catch::StringRef( name ),
                                    Catch::StringRef( tags ) },
                Catch::SourceLineInfo( file, line ) );
            infos.push_back( CATCH_MOVE( info ) );
            handles.emplace_back( infos.back().get(), nullptr );
        }
    };

} // namespace

TEST_CASE( "PayloadWriter encodes fixed little-endian bytes",
           "[parallel][primitives][approvals]" ) {
    using Catch::Counts;
    using Catch::Totals;
    using Catch::Detail::Parallel::PayloadReader;
    using Catch::Detail::Parallel::PayloadWriter;

    SECTION( "Fixed-width integers and bools" ) {
        PayloadWriter writer;
        writer.u8( 0x12 );
        REQUIRE( writer.data() == std::string( "\x12", 1 ) );
        writer = PayloadWriter();
        writer.u32( 0x01020304u );
        REQUIRE( writer.data() == std::string( "\x04\x03\x02\x01", 4 ) );
        writer = PayloadWriter();
        writer.u64( 0x0102030405060708ull );
        REQUIRE( writer.data() ==
                 std::string( "\x08\x07\x06\x05\x04\x03\x02\x01", 8 ) );
        writer = PayloadWriter();
        writer.i32( -1 );
        REQUIRE( writer.data() == std::string( "\xff\xff\xff\xff", 4 ) );
        writer = PayloadWriter();
        writer.i64( -2 );
        REQUIRE( writer.data() ==
                 std::string( "\xfe\xff\xff\xff\xff\xff\xff\xff", 8 ) );
        writer = PayloadWriter();
        writer.boolean( true );
        REQUIRE( writer.data() == std::string( "\x01", 1 ) );
        writer = PayloadWriter();
        writer.boolean( false );
        REQUIRE( writer.data() == std::string( "\x00", 1 ) );
    }

    SECTION( "f64 uses IEEE-754 bits in little-endian order" ) {
        PayloadWriter writer;
        writer.f64( 1.0 );
        REQUIRE( writer.data() ==
                 std::string( "\x00\x00\x00\x00\x00\x00\xf0\x3f", 8 ) );
    }

    SECTION( "Strings have a u32 length and can contain NUL" ) {
        char const raw[] = { 'a', '\0', 'b' };
        PayloadWriter writer;
        writer.string( Catch::StringRef( raw, 3 ) );
        std::string expected( "\x03\x00\x00\x00", 4 );
        expected.append( raw, 3 );
        REQUIRE( writer.data() == expected );

        PayloadWriter emptyWriter;
        emptyWriter.string( Catch::StringRef() );
        REQUIRE( emptyWriter.data() == std::string( "\x00\x00\x00\x00", 4 ) );
    }

    SECTION( "Counts and totals are written in field order" ) {
        Counts counts = makeCounts( 1 );
        PayloadWriter writer;
        writer.counts( counts );
        REQUIRE( writer.data().size() == 32 );
        REQUIRE( static_cast<unsigned char>( writer.data()[0] ) == 1 );
        REQUIRE( static_cast<unsigned char>( writer.data()[8] ) == 2 );
        REQUIRE( static_cast<unsigned char>( writer.data()[16] ) == 3 );
        REQUIRE( static_cast<unsigned char>( writer.data()[24] ) == 4 );

        Totals totals;
        totals.assertions = makeCounts( 10 );
        totals.testCases = makeCounts( 20 );
        PayloadWriter totalsWriter;
        totalsWriter.totals( totals );
        REQUIRE( totalsWriter.data().size() == 64 );
        REQUIRE( static_cast<unsigned char>( totalsWriter.data()[0] ) == 10 );
        REQUIRE( static_cast<unsigned char>( totalsWriter.data()[32] ) == 20 );

        PayloadReader reader( totalsWriter.data() );
        Totals decoded;
        REQUIRE( reader.totals( decoded ) );
        REQUIRE( reader.atEnd() );
        checkCountsEqual( decoded.assertions, totals.assertions );
        checkCountsEqual( decoded.testCases, totals.testCases );
    }

    SECTION( "release transfers the data and empties the writer" ) {
        PayloadWriter writer;
        writer.u32( 7 );
        std::string const before = writer.data();
        std::string released = writer.release();
        REQUIRE( released == before );
        REQUIRE( writer.data().empty() );
    }
}

TEST_CASE( "PayloadReader round-trips all payload primitives",
           "[parallel][primitives][approvals]" ) {
    using Catch::Counts;
    using Catch::Totals;
    using Catch::Detail::Parallel::PayloadReader;
    using Catch::Detail::Parallel::PayloadWriter;

    SECTION( "Round-trip of every field type" ) {
        Counts counts = makeCounts( 7 );
        Totals totals;
        totals.assertions = makeCounts( 100 );
        totals.testCases = makeCounts( 200 );

        PayloadWriter writer;
        writer.u8( 200 );
        writer.u32( 0xdeadbeefu );
        writer.u64( 0xffffffffffffffffull );
        writer.i32( -123456 );
        writer.i64( -123456789012345ll );
        writer.f64( 1.25 );
        writer.f64( -2.5 );
        writer.boolean( true );
        writer.boolean( false );
        writer.string( Catch::StringRef() );
        char const raw[] = { 'a', '\0', 'b', '\xc3', '\xa9' };
        writer.string( Catch::StringRef( raw, 5 ) );
        writer.counts( counts );
        writer.totals( totals );
        std::string payload = writer.release();

        PayloadReader reader( payload );
        std::uint8_t u8 = 0;
        std::uint32_t u32 = 0;
        std::uint64_t u64 = 0;
        std::int32_t i32 = 0;
        std::int64_t i64 = 0;
        double firstDouble = 0;
        double secondDouble = 0;
        bool firstBool = false;
        bool secondBool = true;
        std::string firstString( "nonempty" );
        std::string secondString;
        Counts decodedCounts;
        Totals decodedTotals;

        REQUIRE( reader.u8( u8 ) );
        REQUIRE( u8 == 200 );
        REQUIRE( reader.u32( u32 ) );
        REQUIRE( u32 == 0xdeadbeefu );
        REQUIRE( reader.u64( u64 ) );
        REQUIRE( u64 == 0xffffffffffffffffull );
        REQUIRE( reader.i32( i32 ) );
        REQUIRE( i32 == -123456 );
        REQUIRE( reader.i64( i64 ) );
        REQUIRE( i64 == -123456789012345ll );
        REQUIRE( reader.f64( firstDouble ) );
        REQUIRE( firstDouble == Catch::Approx( 1.25 ) );
        REQUIRE( reader.f64( secondDouble ) );
        REQUIRE( secondDouble == Catch::Approx( -2.5 ) );
        REQUIRE( reader.boolean( firstBool ) );
        REQUIRE( firstBool );
        REQUIRE( reader.boolean( secondBool ) );
        REQUIRE_FALSE( secondBool );
        REQUIRE( reader.string( firstString ) );
        REQUIRE( firstString.empty() );
        REQUIRE( reader.string( secondString ) );
        REQUIRE( secondString.size() == 5 );
        REQUIRE( secondString == std::string( raw, 5 ) );
        REQUIRE( reader.counts( decodedCounts ) );
        checkCountsEqual( decodedCounts, counts );
        REQUIRE( reader.totals( decodedTotals ) );
        checkCountsEqual( decodedTotals.assertions, totals.assertions );
        checkCountsEqual( decodedTotals.testCases, totals.testCases );
        REQUIRE( reader.ok() );
        REQUIRE( reader.atEnd() );
        REQUIRE( reader.error().empty() );
    }

    SECTION( "Trailing bytes are detected via atEnd" ) {
        PayloadWriter writer;
        writer.u8( 1 );
        std::string payload = writer.release();
        payload.push_back( static_cast<char>( 2 ) );

        PayloadReader reader( payload );
        std::uint8_t value = 0;
        REQUIRE( reader.u8( value ) );
        REQUIRE( value == 1 );
        REQUIRE( reader.ok() );
        REQUIRE_FALSE( reader.atEnd() );
        REQUIRE( reader.u8( value ) );
        REQUIRE( value == 2 );
        REQUIRE( reader.atEnd() );
    }

    SECTION( "Empty payload is at end but unreadable" ) {
        PayloadReader reader{ Catch::StringRef() };
        REQUIRE( reader.ok() );
        REQUIRE( reader.atEnd() );
        std::uint8_t value = 0;
        REQUIRE_FALSE( reader.u8( value ) );
        REQUIRE_FALSE( reader.ok() );
        REQUIRE_FALSE( reader.atEnd() );
        REQUIRE_FALSE( reader.error().empty() );
    }
}

TEST_CASE( "PayloadReader rejects malformed input with sticky errors",
           "[parallel][primitives][approvals]" ) {
    using Catch::Detail::Parallel::PayloadReader;
    using Catch::Detail::Parallel::PayloadWriter;

    SECTION( "Truncated fixed-width values" ) {
        char const bytes[] = { 1, 2, 3 };
        PayloadReader reader( Catch::StringRef( bytes, 3 ) );
        std::uint32_t value = 0;
        REQUIRE_FALSE( reader.u32( value ) );
        REQUIRE_FALSE( reader.ok() );
        REQUIRE_FALSE( reader.atEnd() );
        std::string const firstError = reader.error();
        REQUIRE_FALSE( firstError.empty() );
        std::uint32_t secondValue = 0;
        REQUIRE_FALSE( reader.u32( secondValue ) );
        REQUIRE( reader.error() == firstError );

        PayloadReader shortU64( Catch::StringRef( bytes, 3 ) );
        std::uint64_t big = 0;
        REQUIRE_FALSE( shortU64.u64( big ) );
        REQUIRE_FALSE( shortU64.error().empty() );
    }

    SECTION( "Bools must be 0 or 1" ) {
        char const badBytes[] = { static_cast<char>( 2 ),
                                  static_cast<char>( 7 ) };
        PayloadReader reader( Catch::StringRef( badBytes, 2 ) );
        bool value = true;
        REQUIRE_FALSE( reader.boolean( value ) );
        REQUIRE( value );
        REQUIRE_FALSE( reader.ok() );
        std::string const firstError = reader.error();
        REQUIRE_FALSE( firstError.empty() );
        std::uint8_t next = 0;
        REQUIRE_FALSE( reader.u8( next ) );
        REQUIRE( reader.error() == firstError );
    }

    SECTION( "String length may not exceed the remaining payload" ) {
        PayloadWriter writer;
        writer.u32( 5 );
        std::string payload = writer.release();
        payload.append( "ab" );
        PayloadReader reader( payload );
        std::string result( "keep" );
        REQUIRE_FALSE( reader.string( result ) );
        REQUIRE( result == "keep" );
        REQUIRE_FALSE( reader.error().empty() );
    }

    SECTION( "Oversized string length is rejected" ) {
        PayloadWriter writer;
        writer.u32( 0xffffffffu );
        std::string payload = writer.release();
        PayloadReader reader( payload );
        std::string result;
        REQUIRE_FALSE( reader.string( result ) );
        REQUIRE_FALSE( reader.ok() );
    }
}

TEST_CASE( "Worker handshake format and parse",
           "[parallel][primitives][approvals]" ) {
    using Catch::Detail::Parallel::formatWorkerHandshakeValue;
    using Catch::Detail::Parallel::kWorkerEnvVar;
    using Catch::Detail::Parallel::parseWorkerHandshake;
    using Catch::Detail::Parallel::workerEnvironmentEntry;

    SECTION( "Formatting" ) {
        REQUIRE( formatWorkerHandshakeValue( 0 ) == "1:0" );
        REQUIRE( formatWorkerHandshakeValue( 42 ) == "1:42" );
        REQUIRE( formatWorkerHandshakeValue( 18446744073709551615ull ) ==
                 "1:18446744073709551615" );
    }

    SECTION( "Valid parsing" ) {
        std::string value = formatWorkerHandshakeValue( 1234 );
        auto const handshake = parseWorkerHandshake( value.c_str(), 1234 );
        REQUIRE( handshake.valid );
        REQUIRE( handshake.parentPid == 1234 );

        std::string maxValue =
            formatWorkerHandshakeValue( static_cast<std::uint64_t>( -1 ) );
        auto const maxHandshake = parseWorkerHandshake(
            maxValue.c_str(), static_cast<std::uint64_t>( -1 ) );
        REQUIRE( maxHandshake.valid );
        REQUIRE( maxHandshake.parentPid == static_cast<std::uint64_t>( -1 ) );
    }

    SECTION( "Invalid parsing" ) {
        auto const mismatch = parseWorkerHandshake( "1:42", 43 );
        REQUIRE_FALSE( mismatch.valid );
        REQUIRE_FALSE( parseWorkerHandshake( nullptr, 5 ).valid );

        char const* const badValues[] = { "",
                                          "1",
                                          "1:",
                                          "2:5",
                                          "01:5",
                                          "1:5x",
                                          "1:+5",
                                          "1:-5",
                                          "1: 5",
                                          "1:5 ",
                                          "1:18446744073709551616" };
        for ( char const* bad : badValues ) {
            REQUIRE_FALSE( parseWorkerHandshake( bad, 5 ).valid );
        }
    }

    SECTION( "Length bounds" ) {
        std::string maxLength = "1:" + std::string( 30, '0' );
        REQUIRE( maxLength.size() == 32 );
        auto const boundaryHandshake =
            parseWorkerHandshake( maxLength.c_str(), 0 );
        REQUIRE( boundaryHandshake.valid );
        REQUIRE( boundaryHandshake.parentPid == 0 );

        std::string tooLong = "1:" + std::string( 31, '0' );
        REQUIRE( tooLong.size() == 33 );
        REQUIRE_FALSE( parseWorkerHandshake( tooLong.c_str(), 0 ).valid );
    }

    SECTION( "Worker environment entry matches the handshake format" ) {
        std::string const entry = workerEnvironmentEntry();
        std::string const prefix = std::string( kWorkerEnvVar ) + "=1:";
        REQUIRE( entry.size() > prefix.size() );
        REQUIRE( entry.compare( 0, prefix.size(), prefix ) == 0 );
        std::string const value = entry.substr( entry.find( '=' ) + 1 );
        REQUIRE( value.compare( 0, 2, "1:" ) == 0 );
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
}

TEST_CASE( "Registry fingerprint follows the FNV-1a wire format",
           "[parallel][primitives][approvals]" ) {
    using Catch::Detail::Parallel::registryFingerprint;

    SECTION( "Golden value pins the byte layout" ) {
        ParallelRegistryFixture fixture;
        fixture.add( "", "a", "[t]", "f.cpp", 1 );
        REQUIRE( registryFingerprint( fixture.handles ) ==
                 0x715baadeb3fcb854ull );
        REQUIRE( registryFingerprint( fixture.handles ) ==
                 registryFingerprint( fixture.handles ) );
    }

    SECTION( "Empty registry is the FNV offset basis" ) {
        ParallelRegistryFixture fixture;
        REQUIRE( registryFingerprint( fixture.handles ) ==
                 14695981039346656037ull );
    }

    SECTION( "Tags are excluded" ) {
        ParallelRegistryFixture first;
        first.add( "", "a", "[one]", "f.cpp", 1 );
        ParallelRegistryFixture second;
        second.add( "", "a", "[two]", "f.cpp", 1 );
        REQUIRE( registryFingerprint( first.handles ) ==
                 registryFingerprint( second.handles ) );
    }

    SECTION( "Name, class, file, line and order change the fingerprint" ) {
        ParallelRegistryFixture base;
        base.add( "cls", "name", "[t]", "f.cpp", 1 );

        ParallelRegistryFixture nameChanged;
        nameChanged.add( "cls", "other", "[t]", "f.cpp", 1 );
        REQUIRE( registryFingerprint( base.handles ) !=
                 registryFingerprint( nameChanged.handles ) );

        ParallelRegistryFixture classChanged;
        classChanged.add( "other", "name", "[t]", "f.cpp", 1 );
        REQUIRE( registryFingerprint( base.handles ) !=
                 registryFingerprint( classChanged.handles ) );

        ParallelRegistryFixture fileChanged;
        fileChanged.add( "cls", "name", "[t]", "g.cpp", 1 );
        REQUIRE( registryFingerprint( base.handles ) !=
                 registryFingerprint( fileChanged.handles ) );

        ParallelRegistryFixture lineChanged;
        lineChanged.add( "cls", "name", "[t]", "f.cpp", 2 );
        REQUIRE( registryFingerprint( base.handles ) !=
                 registryFingerprint( lineChanged.handles ) );

        ParallelRegistryFixture forward;
        forward.add( "", "first", "", "f.cpp", 1 );
        forward.add( "", "second", "", "f.cpp", 2 );
        ParallelRegistryFixture reversed;
        reversed.add( "", "second", "", "f.cpp", 2 );
        reversed.add( "", "first", "", "f.cpp", 1 );
        REQUIRE( registryFingerprint( forward.handles ) !=
                 registryFingerprint( reversed.handles ) );
    }
}

TEST_CASE( "toRegistryIndices maps run list handles by TestCaseInfo identity",
           "[parallel][primitives][approvals]" ) {
    using Catch::Detail::Parallel::toRegistryIndices;

    ParallelRegistryFixture fixture;
    fixture.add( "", "alpha", "[one]", "f.cpp", 10 );
    fixture.add( "cls", "beta", "[two]", "g.cpp", 20 );
    fixture.add( "", "duplicate", "[a]", "h.cpp", 30 );
    fixture.add( "", "duplicate", "[b]", "h.cpp", 31 );

    SECTION( "Identity order" ) {
        std::vector<Catch::TestCaseHandle const*> runList = {
            fixture.handles.data(),
            &fixture.handles[1],
            &fixture.handles[2],
            &fixture.handles[3] };
        std::vector<std::uint64_t> indices;
        std::string error;
        REQUIRE(
            toRegistryIndices( runList, fixture.handles, indices, error ) );
        REQUIRE( error.empty() );
        REQUIRE( indices == std::vector<std::uint64_t>{ 0, 1, 2, 3 } );
    }

    SECTION( "Shuffled copies of handles map by TestCaseInfo identity" ) {
        std::vector<Catch::TestCaseHandle> copies( fixture.handles.begin(),
                                                   fixture.handles.end() );
        std::vector<Catch::TestCaseHandle const*> runList = {
            copies.data() + 2, copies.data(), copies.data() + 3 };
        std::vector<std::uint64_t> indices;
        std::string error;
        REQUIRE(
            toRegistryIndices( runList, fixture.handles, indices, error ) );
        REQUIRE( indices == std::vector<std::uint64_t>{ 2, 0, 3 } );
        REQUIRE( error.empty() );
    }

    SECTION( "Filtered subset" ) {
        std::vector<Catch::TestCaseHandle const*> runList = {
            &fixture.handles[1], &fixture.handles[3] };
        std::vector<std::uint64_t> indices;
        std::string error;
        REQUIRE(
            toRegistryIndices( runList, fixture.handles, indices, error ) );
        REQUIRE( indices == std::vector<std::uint64_t>{ 1, 3 } );
    }

    SECTION( "Same name with different tags maps to different indices" ) {
        std::vector<Catch::TestCaseHandle const*> runList = {
            &fixture.handles[2], &fixture.handles[3] };
        std::vector<std::uint64_t> indices;
        std::string error;
        REQUIRE(
            toRegistryIndices( runList, fixture.handles, indices, error ) );
        REQUIRE( indices.size() == 2 );
        REQUIRE( indices[0] == 2 );
        REQUIRE( indices[1] == 3 );
        REQUIRE( indices[0] != indices[1] );
    }

    SECTION( "Empty run list" ) {
        std::vector<Catch::TestCaseHandle const*> runList;
        std::vector<std::uint64_t> indices = { 99 };
        std::string error;
        REQUIRE(
            toRegistryIndices( runList, fixture.handles, indices, error ) );
        REQUIRE( indices.empty() );
    }

    SECTION( "Unknown TestCaseInfo fails with a clear error" ) {
        Catch::TestCaseInfo unknown(
            Catch::StringRef(),
            Catch::NameAndTags{ Catch::StringRef( "unknown" ),
                                Catch::StringRef() },
            Catch::SourceLineInfo( "u.cpp", 1 ) );
        Catch::TestCaseHandle unknownHandle( &unknown, nullptr );
        std::vector<Catch::TestCaseHandle const*> runList = {
            fixture.handles.data(), &unknownHandle };
        std::vector<std::uint64_t> indices;
        std::string error;
        REQUIRE_FALSE(
            toRegistryIndices( runList, fixture.handles, indices, error ) );
        REQUIRE( error == "test case 'unknown' is not in the test registry" );
    }
}
