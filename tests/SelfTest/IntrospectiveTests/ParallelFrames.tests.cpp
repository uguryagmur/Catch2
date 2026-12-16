
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>
#include <catch2/internal/catch_random_number_generator.hpp>

#include <chrono>
#include <cstdint>
#include <string>

namespace Parallel = Catch::Detail::Parallel;

namespace {
    std::string makeFrameHeader( std::uint8_t version,
                                 std::uint8_t type,
                                 std::uint8_t flags,
                                 std::uint8_t reserved,
                                 std::uint32_t payloadLength ) {
        std::string out;
        out.push_back( static_cast<char>( version ) );
        out.push_back( static_cast<char>( type ) );
        out.push_back( static_cast<char>( flags ) );
        out.push_back( static_cast<char>( reserved ) );
        for ( int i = 0; i < 4; ++i ) {
            out.push_back(
                static_cast<char>( ( payloadLength >> ( 8 * i ) ) & 0xffu ) );
        }
        return out;
    }

    std::string makeFrame( std::uint8_t version,
                           std::uint8_t type,
                           std::uint8_t flags,
                           std::uint8_t reserved,
                           std::uint32_t declaredLength,
                           Catch::StringRef payload ) {
        std::string out =
            makeFrameHeader( version, type, flags, reserved, declaredLength );
        out.append( payload.data(), payload.size() );
        return out;
    }

} // namespace

TEST_CASE( "appendFrames writes little-endian frame headers",
           "[parallel][frames][approvals]" ) {
    using Catch::StringRef;
    using Parallel::appendFrames;
    using Parallel::kFlagMore;
    using Parallel::kFrameHeaderSize;
    using Parallel::kMaxFramePayload;
    using Parallel::kProtocolVersion;
    using Parallel::MessageType;

    SECTION( "Golden bytes for a three-byte payload" ) {
        std::string out = "prefix";
        appendFrames( MessageType::Hello, StringRef( "abc" ), out );
        std::string expected = "prefix";
        expected += std::string( "\x01\x01\x00\x00\x03\x00\x00\x00"
                                 "abc",
                                 11 );
        REQUIRE( out == expected );
    }

    SECTION( "Empty payload is one zero-length frame" ) {
        std::string out;
        appendFrames( MessageType::TestEnd, StringRef(), out );
        REQUIRE( out.size() == kFrameHeaderSize );
        REQUIRE( out == std::string( "\x01\x02\x00\x00\x00\x00\x00\x00", 8 ) );
    }

    SECTION( "Exactly one maximum frame payload is a single frame" ) {
        std::string payload( kMaxFramePayload, 'x' );
        std::string out;
        appendFrames( MessageType::AssertionEnded, StringRef( payload ), out );
        REQUIRE( out.size() == kFrameHeaderSize + kMaxFramePayload );
        REQUIRE( static_cast<std::uint8_t>( out[0] ) == kProtocolVersion );
        REQUIRE( static_cast<std::uint8_t>( out[1] ) ==
                 static_cast<std::uint8_t>( MessageType::AssertionEnded ) );
        REQUIRE( static_cast<std::uint8_t>( out[2] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[3] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[4] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[5] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[6] ) == 0x10 );
        REQUIRE( static_cast<std::uint8_t>( out[7] ) == 0 );
        REQUIRE( out.substr( kFrameHeaderSize ) == payload );
    }

    SECTION( "One byte over maximum frame payload uses two frames" ) {
        std::string payload( kMaxFramePayload, 'a' );
        payload.push_back( 'b' );
        std::string out;
        appendFrames( MessageType::SectionEnded, StringRef( payload ), out );
        REQUIRE( out.size() == 2 * kFrameHeaderSize + payload.size() );

        REQUIRE( static_cast<std::uint8_t>( out[2] ) == kFlagMore );
        REQUIRE( static_cast<std::uint8_t>( out[4] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[5] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[6] ) == 0x10 );
        REQUIRE( static_cast<std::uint8_t>( out[7] ) == 0 );

        std::size_t const secondHeader = kFrameHeaderSize + kMaxFramePayload;
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 0] ) ==
                 kProtocolVersion );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 1] ) ==
                 static_cast<std::uint8_t>( MessageType::SectionEnded ) );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 2] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 3] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 4] ) == 1 );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 5] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 6] ) == 0 );
        REQUIRE( static_cast<std::uint8_t>( out[secondHeader + 7] ) == 0 );
        REQUIRE( out.back() == 'b' );
    }
}

TEST_CASE( "FrameReader round trips single and multi-frame messages",
           "[parallel][frames][approvals]" ) {
    using Catch::StringRef;
    using Parallel::appendFrames;
    using Parallel::FrameReader;
    using Parallel::kFrameHeaderSize;
    using Parallel::Message;
    using Parallel::MessageType;

    SECTION( "Empty payload round trip" ) {
        std::string stream;
        appendFrames( MessageType::TestEnd, StringRef(), stream );
        REQUIRE( stream.size() == kFrameHeaderSize );

        FrameReader reader;
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        reader.feed( stream.data(), stream.size() );
        REQUIRE( reader.next( msg ) == FrameReader::Status::MessageReady );
        REQUIRE( msg.type == MessageType::TestEnd );
        REQUIRE( msg.payload.empty() );
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "Five MiB message round trip in 64 KiB feeds" ) {
        std::string payload( 5u * 1024u * 1024u, '\0' );
        for ( std::size_t i = 0; i < payload.size(); ++i ) {
            payload[i] = static_cast<char>( ( i * 31u + 7u ) % 251u );
        }
        std::string stream;
        appendFrames( MessageType::WorkerError, StringRef( payload ), stream );
        REQUIRE( stream.size() == 5 * kFrameHeaderSize + payload.size() );

        FrameReader reader;
        Message msg;
        bool gotMessage = false;
        std::size_t offset = 0;
        while ( offset < stream.size() ) {
            std::size_t const remaining = stream.size() - offset;
            std::size_t const chunk = remaining < 65536u ? remaining : 65536u;
            reader.feed( stream.data() + offset, chunk );
            offset += chunk;
            for ( ;; ) {
                FrameReader::Status const status = reader.next( msg );
                if ( status == FrameReader::Status::MessageReady ) {
                    REQUIRE_FALSE( gotMessage );
                    REQUIRE( msg.type == MessageType::WorkerError );
                    REQUIRE( msg.payload == payload );
                    gotMessage = true;
                    continue;
                }
                REQUIRE( status == FrameReader::Status::NeedMore );
                break;
            }
        }
        REQUIRE( gotMessage );
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "Feeding one byte at a time" ) {
        std::string payload( 257, '\0' );
        for ( std::size_t i = 0; i < payload.size(); ++i ) {
            payload[i] = static_cast<char>( ( i * 17u ) % 256u );
        }
        std::string stream;
        appendFrames( MessageType::SectionEnded, StringRef( payload ), stream );

        FrameReader reader;
        Message msg;
        for ( std::size_t i = 0; i < stream.size(); ++i ) {
            reader.feed( &stream[i], 1 );
            FrameReader::Status const status = reader.next( msg );
            if ( i + 1 == stream.size() ) {
                REQUIRE( status == FrameReader::Status::MessageReady );
                REQUIRE( msg.type == MessageType::SectionEnded );
                REQUIRE( msg.payload == payload );
            } else {
                REQUIRE( status == FrameReader::Status::NeedMore );
            }
        }
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "One MiB of empty frames is consumed quickly" ) {
        std::string const frame = makeFrameHeader(
            Parallel::kProtocolVersion,
            static_cast<std::uint8_t>( MessageType::TestCaseStarting ),
            0,
            0,
            0 );
        std::size_t const frameCount = ( 1024u * 1024u ) / frame.size();
        std::string stream;
        stream.reserve( frameCount * frame.size() );
        for ( std::size_t i = 0; i < frameCount; ++i ) {
            stream += frame;
        }

        FrameReader reader;
        Message msg;
        auto const start = std::chrono::steady_clock::now();
        reader.feed( stream.data(), stream.size() );
        std::size_t count = 0;
        bool allValid = true;
        while ( reader.next( msg ) == FrameReader::Status::MessageReady ) {
            if ( msg.type != MessageType::TestCaseStarting ||
                 !msg.payload.empty() ) {
                allValid = false;
            }
            ++count;
        }
        auto const elapsed = std::chrono::duration<double>(
                                 std::chrono::steady_clock::now() - start )
                                 .count();
        REQUIRE( allValid );
        REQUIRE( count == frameCount );
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE( reader.bufferedBytes() == 0 );
        REQUIRE( elapsed < 1.0 );
    }

    SECTION( "Two messages in one feed" ) {
        std::string stream;
        appendFrames( MessageType::Hello, StringRef( "first" ), stream );
        appendFrames( MessageType::WorkerError, StringRef( "second" ), stream );

        FrameReader reader;
        Message msg;
        reader.feed( stream.data(), stream.size() );
        REQUIRE( reader.next( msg ) == FrameReader::Status::MessageReady );
        REQUIRE( msg.type == MessageType::Hello );
        REQUIRE( msg.payload == "first" );
        REQUIRE( reader.next( msg ) == FrameReader::Status::MessageReady );
        REQUIRE( msg.type == MessageType::WorkerError );
        REQUIRE( msg.payload == "second" );
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE( reader.bufferedBytes() == 0 );
    }
}

TEST_CASE( "FrameReader rejects malformed frame headers",
           "[parallel][frames][approvals]" ) {
    using Parallel::FrameReader;
    using Parallel::kMaxFramePayload;
    using Parallel::kProtocolVersion;
    using Parallel::Message;

    struct BadHeader {
        char const* name;
        std::uint8_t version;
        std::uint8_t type;
        std::uint8_t flags;
        std::uint8_t reserved;
        std::uint32_t length;
    };
    static BadHeader const cases[] = {
        { "wrong version", 2, 1, 0, 0, 0 },
        { "zero version", 0, 1, 0, 0, 0 },
        { "unknown type zero", 1, 0, 0, 0, 0 },
        { "unknown type gap", 1, 29, 0, 0, 0 },
        { "unknown type high", 1, 200, 0, 0, 0 },
        { "unknown flag bit", 1, 1, 0x02, 0, 0 },
        { "unknown flag with more", 1, 1, 0x03, 0, 0 },
        { "nonzero reserved", 1, 1, 0, 1, 0 },
        { "nonzero reserved high", 1, 1, 0, 0xff, 0 },
        { "payload length one past maximum", 1, 1, 0, 0, kMaxFramePayload + 1 },
        { "payload length max u32", 1, 1, 0, 0, 0xffffffffu },
    };

    for ( BadHeader const& bad : cases ) {
        INFO( "case: " << bad.name );
        FrameReader reader;
        std::string const header = makeFrameHeader(
            bad.version, bad.type, bad.flags, bad.reserved, bad.length );
        reader.feed( header.data(), header.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
        REQUIRE_FALSE( reader.errorMessage().empty() );
        REQUIRE_FALSE( reader.limitExceeded() );
        REQUIRE( reader.bufferedBytes() == 0 );

        // The error is latched.
        std::string const valid = makeFrame(
            kProtocolVersion,
            static_cast<std::uint8_t>( Parallel::MessageType::Hello ),
            0,
            0,
            0,
            Catch::StringRef() );
        reader.feed( valid.data(), valid.size() );
        REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
        REQUIRE_FALSE( reader.limitExceeded() );
    }

    SECTION( "Oversized payload is rejected before buffering it" ) {
        FrameReader reader;
        std::string input =
            makeFrameHeader( kProtocolVersion, 1, 0, 0, kMaxFramePayload + 1 );
        input.append( 1024u * 1024u, 'x' );
        reader.feed( input.data(), input.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
        REQUIRE_FALSE( reader.errorMessage().empty() );
        REQUIRE_FALSE( reader.limitExceeded() );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "Maximum payload length header is accepted and waits" ) {
        FrameReader reader;
        std::string const header =
            makeFrameHeader( kProtocolVersion, 1, 0, 0, kMaxFramePayload );
        reader.feed( header.data(), header.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE_FALSE( reader.limitExceeded() );
        REQUIRE( reader.bufferedBytes() == header.size() );
    }
}

TEST_CASE( "FrameReader rejects type changes inside a logical message",
           "[parallel][frames][approvals]" ) {
    using Parallel::FrameReader;
    using Parallel::kFlagMore;
    using Parallel::kProtocolVersion;
    using Parallel::Message;
    using Parallel::MessageType;

    std::string const firstFrame =
        makeFrame( kProtocolVersion,
                   static_cast<std::uint8_t>( MessageType::TestCaseStarting ),
                   kFlagMore,
                   0,
                   2,
                   Catch::StringRef( "ab" ) );
    FrameReader reader;
    Message msg;
    reader.feed( firstFrame.data(), firstFrame.size() );
    REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
    REQUIRE_FALSE( reader.limitExceeded() );

    std::string const secondHeader = makeFrameHeader(
        kProtocolVersion,
        static_cast<std::uint8_t>( MessageType::SectionStarting ),
        0,
        0,
        2 );
    reader.feed( secondHeader.data(), secondHeader.size() );
    REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
    REQUIRE_FALSE( reader.errorMessage().empty() );
    REQUIRE_FALSE( reader.limitExceeded() );
    REQUIRE( reader.bufferedBytes() == 0 );
}

TEST_CASE( "FrameReader enforces the maximum logical message size",
           "[parallel][frames][approvals]" ) {
    using Catch::StringRef;
    using Parallel::appendFrames;
    using Parallel::FrameReader;
    using Parallel::kFlagMore;
    using Parallel::kProtocolVersion;
    using Parallel::Message;
    using Parallel::MessageType;

    constexpr std::uint64_t kSmallLimit = 4096;

    SECTION( "Single frame over the limit" ) {
        FrameReader reader( kSmallLimit );
        std::string const payload( static_cast<std::size_t>( kSmallLimit ) + 1u,
                                   'a' );
        std::string stream;
        appendFrames( MessageType::WorkerError, StringRef( payload ), stream );
        reader.feed( stream.data(), stream.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
        REQUIRE( reader.limitExceeded() );
        REQUIRE_FALSE( reader.errorMessage().empty() );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "Limit is enforced as soon as the header is valid" ) {
        FrameReader reader( kSmallLimit );
        std::string const header = makeFrameHeader(
            kProtocolVersion,
            static_cast<std::uint8_t>( MessageType::WorkerError ),
            0,
            0,
            static_cast<std::uint32_t>( kSmallLimit + 1 ) );
        reader.feed( header.data(), header.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
        REQUIRE( reader.limitExceeded() );
        REQUIRE_FALSE( reader.errorMessage().empty() );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "Multi-frame messages are limited cumulatively" ) {
        FrameReader reader( kSmallLimit );
        std::string const firstPayload( 3000, 'a' );
        std::string const firstFrame =
            makeFrame( kProtocolVersion,
                       static_cast<std::uint8_t>( MessageType::Hello ),
                       kFlagMore,
                       0,
                       static_cast<std::uint32_t>( firstPayload.size() ),
                       StringRef( firstPayload ) );
        reader.feed( firstFrame.data(), firstFrame.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
        REQUIRE( reader.bufferedBytes() == firstPayload.size() );

        std::string const secondHeader =
            makeFrameHeader( kProtocolVersion,
                             static_cast<std::uint8_t>( MessageType::Hello ),
                             0,
                             0,
                             2000 );
        reader.feed( secondHeader.data(), secondHeader.size() );
        REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
        REQUIRE( reader.limitExceeded() );
        REQUIRE_FALSE( reader.errorMessage().empty() );
        REQUIRE( reader.bufferedBytes() == 0 );
    }

    SECTION( "Messages exactly at the limit are accepted" ) {
        FrameReader reader( kSmallLimit );
        std::string const firstPayload( 2048, 'a' );
        std::string const secondPayload( 2048, 'b' );
        std::string stream =
            makeFrame( kProtocolVersion,
                       static_cast<std::uint8_t>( MessageType::Hello ),
                       kFlagMore,
                       0,
                       static_cast<std::uint32_t>( firstPayload.size() ),
                       StringRef( firstPayload ) );
        stream += makeFrame( kProtocolVersion,
                             static_cast<std::uint8_t>( MessageType::Hello ),
                             0,
                             0,
                             static_cast<std::uint32_t>( secondPayload.size() ),
                             StringRef( secondPayload ) );

        reader.feed( stream.data(), stream.size() );
        Message msg;
        REQUIRE( reader.next( msg ) == FrameReader::Status::MessageReady );
        REQUIRE( msg.type == MessageType::Hello );
        REQUIRE( msg.payload.size() == 4096 );
        REQUIRE( msg.payload == firstPayload + secondPayload );
        REQUIRE_FALSE( reader.limitExceeded() );
        REQUIRE( reader.next( msg ) == FrameReader::Status::NeedMore );
    }
}

TEST_CASE( "FrameReader survives mutated frame streams",
           "[parallel][frames][approvals]" ) {
    using Catch::SimplePcg32;
    using Catch::StringRef;
    using Parallel::appendFrames;
    using Parallel::FrameReader;
    using Parallel::Message;
    using Parallel::MessageType;

    static std::uint8_t const types[] = { 1,
                                          2,
                                          3,
                                          16,
                                          17,
                                          18,
                                          19,
                                          20,
                                          21,
                                          22,
                                          23,
                                          24,
                                          25,
                                          26,
                                          27,
                                          28,
                                          64,
                                          65,
                                          66 };
    constexpr std::uint32_t typeCount =
        static_cast<std::uint32_t>( sizeof( types ) / sizeof( types[0] ) );

    SimplePcg32 rng( 0x5EED );
    auto nextRandom = [&rng]( std::uint32_t bound ) -> std::uint32_t {
        return bound == 0 ? 0 : rng() % bound;
    };

    for ( int iteration = 0; iteration < 20000; ++iteration ) {
        std::string validStream;
        std::uint32_t const messageCount = 1 + nextRandom( 3 );
        for ( std::uint32_t m = 0; m < messageCount; ++m ) {
            auto const rawType = types[nextRandom( typeCount )];
            std::uint32_t const payloadSize = nextRandom( 40 ) == 0
                                                  ? 1000 + nextRandom( 3000 )
                                                  : nextRandom( 256 );
            std::string payload( payloadSize, '\0' );
            for ( std::uint32_t i = 0; i < payloadSize; ++i ) {
                payload[i] = static_cast<char>( nextRandom( 256 ) );
            }
            appendFrames( static_cast<MessageType>( rawType ),
                          StringRef( payload ),
                          validStream );
        }

        std::string mutated = validStream;
        std::uint32_t const mutation = nextRandom( 3 );
        if ( mutation == 0 ) {
            std::uint32_t const newSize =
                nextRandom( static_cast<std::uint32_t>( mutated.size() + 1 ) );
            mutated.resize( newSize );
        } else if ( mutation == 1 ) {
            if ( !mutated.empty() ) {
                std::uint32_t const flips = 1 + nextRandom( 4 );
                for ( std::uint32_t f = 0; f < flips; ++f ) {
                    std::uint32_t const pos = nextRandom(
                        static_cast<std::uint32_t>( mutated.size() ) );
                    auto const bit =
                        static_cast<std::uint8_t>( 1u << nextRandom( 8 ) );
                    mutated[pos] = static_cast<char>(
                        static_cast<std::uint8_t>( mutated[pos] ) ^ bit );
                }
            }
        } else {
            std::uint32_t const insertions = 1 + nextRandom( 4 );
            for ( std::uint32_t i = 0; i < insertions; ++i ) {
                std::uint32_t const pos = nextRandom(
                    static_cast<std::uint32_t>( mutated.size() + 1 ) );
                char const byte = static_cast<char>( nextRandom( 256 ) );
                mutated.insert( pos, 1, byte );
            }
        }

        FrameReader reader;
        Message msg;
        std::size_t offset = 0;
        bool sawError = false;
        while ( offset < mutated.size() ) {
            std::uint32_t const chunkSize = 1 + nextRandom( 64 );
            std::size_t const remaining = mutated.size() - offset;
            std::size_t const take =
                chunkSize < remaining ? chunkSize : remaining;
            reader.feed( mutated.data() + offset, take );
            offset += take;
            for ( ;; ) {
                FrameReader::Status const status = reader.next( msg );
                if ( status == FrameReader::Status::MessageReady ) { continue; }
                REQUIRE( ( status == FrameReader::Status::NeedMore ||
                           status == FrameReader::Status::Error ) );
                if ( status == FrameReader::Status::Error ) {
                    REQUIRE_FALSE( reader.errorMessage().empty() );
                    sawError = true;
                }
                break;
            }
            if ( sawError ) { break; }
        }
        if ( !sawError ) {
            for ( ;; ) {
                FrameReader::Status const status = reader.next( msg );
                if ( status == FrameReader::Status::MessageReady ) { continue; }
                REQUIRE( ( status == FrameReader::Status::NeedMore ||
                           status == FrameReader::Status::Error ) );
                if ( status == FrameReader::Status::Error ) {
                    REQUIRE_FALSE( reader.errorMessage().empty() );
                    sawError = true;
                }
                break;
            }
        }
        if ( sawError ) {
            std::string const errorBefore = reader.errorMessage();
            char const extra[] = { '\x01', '\x01', '\x00', '\x00' };
            reader.feed( extra, sizeof( extra ) );
            REQUIRE( reader.next( msg ) == FrameReader::Status::Error );
            REQUIRE( reader.errorMessage() == errorBefore );
        }
    }
}
