
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#ifndef CATCH_PARALLEL_WIRE_HPP_INCLUDED
#define CATCH_PARALLEL_WIRE_HPP_INCLUDED

#include <catch2/catch_totals.hpp>
#include <catch2/internal/catch_stringref.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            constexpr std::uint8_t kProtocolVersion = 1;
            constexpr std::size_t kFrameHeaderSize = 8;
            constexpr std::uint32_t kMaxFramePayload = 1u << 20; // 1 MiB
            constexpr std::uint64_t kMaxMessageBytes =
                256ull << 20; // 256 MiB per logical message
            constexpr std::uint64_t kMaxTestBytes =
                256ull << 20; // 256 MiB per test: event bytes + raw stdout +
                              // raw stderr
            constexpr std::uint64_t kMaxBufferedBytes =
                1ull
                << 30; // 1 GiB completed-but-unreplayed records (backpressure)
            constexpr std::uint8_t kFlagMore = 0x01;

            enum class MessageType : std::uint8_t {
                Hello = 1,
                TestEnd = 2,
                WorkerError = 3, // child -> parent control
                TestCaseStarting = 16,
                TestCasePartialStarting = 17,
                SectionStarting = 18,
                AssertionStarting = 19,
                AssertionEnded = 20,
                SectionEnded = 21,
                TestCasePartialEnded = 22,
                TestCaseEnded = 23,
                BenchmarkPreparing = 24,
                BenchmarkStarting = 25,
                BenchmarkEnded = 26,
                BenchmarkFailed = 27,
                FatalErrorEncountered = 28, // child -> parent events
                Welcome = 64,
                Run = 65,
                Shutdown = 66 // parent -> child
            };

            bool isKnownMessageType( std::uint8_t raw );
            bool isEventType( MessageType type ); // 16-28

            struct Message {
                MessageType type;
                std::string payload;
            };

            // Appends one logical message encoded as one or more frames.
            void appendFrames( MessageType type,
                               StringRef payload,
                               std::string& out );

            class FrameReader {
            public:
                enum class Status {
                    NeedMore,
                    MessageReady,
                    Error
                };
                explicit FrameReader(
                    std::uint64_t maxMessageBytes = kMaxMessageBytes );
                void feed( char const* data, std::size_t size );
                Status next( Message& out );
                std::string const& errorMessage() const;
                bool limitExceeded() const;
                std::uint64_t bufferedBytes() const;

            private:
                std::uint64_t m_maxMessageBytes;
                std::string m_pendingBytes;
                std::size_t m_pendingOffset = 0;
                std::string m_messagePayload;
                MessageType m_messageType = MessageType::Hello;
                bool m_hasMessageType = false;
                bool m_failed = false;
                bool m_limitExceeded = false;
                std::string m_errorMessage;
            };

            class PayloadWriter {
            public:
                void u8( std::uint8_t );
                void u32( std::uint32_t );
                void u64( std::uint64_t );
                void i32( std::int32_t );
                void i64( std::int64_t );
                void f64( double );
                void boolean( bool );
                void string( StringRef ); // requires size fits in u32
                void counts( Counts const& );
                void totals( Totals const& );
                std::string const& data() const;
                std::string release();

            private:
                std::string m_data;
            };

            class PayloadReader {
            public:
                explicit PayloadReader( StringRef payload );
                bool u8( std::uint8_t& );
                bool u32( std::uint32_t& );
                bool u64( std::uint64_t& );
                bool i32( std::int32_t& );
                bool i64( std::int64_t& );
                bool f64( double& ); // rejects non-finite values
                // Reads any IEEE-754 double, including NaN and infinities.
                bool f64AllowNonFinite( double& );
                bool boolean( bool& );
                bool string( std::string& );
                bool counts( Counts& );
                bool totals( Totals& );
                bool ok() const;
                bool atEnd() const;
                std::string const& error() const;

            private:
                bool fail( char const* message );
                StringRef m_payload;
                std::size_t m_offset = 0;
                std::string m_error;
            };

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch

#endif // CATCH_PARALLEL_WIRE_HPP_INCLUDED
