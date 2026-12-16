
//              Copyright Catch2 Authors
// Distributed under the Boost Software License, Version 1.0.
//   (See accompanying file LICENSE.txt or copy at
//        https://www.boost.org/LICENSE_1_0.txt)

// SPDX-License-Identifier: BSL-1.0
#include <catch2/internal/catch_enforce.hpp>
#include <catch2/internal/catch_move_and_forward.hpp>
#include <catch2/internal/catch_parallel_wire.hpp>

#include <cmath>
#include <cstring>
#include <limits>

namespace Catch {
    namespace Detail {
        namespace Parallel {

            namespace {
                void parallelWireWriteU32( std::string& out,
                                           std::uint32_t value ) {
                    for ( int i = 0; i < 4; ++i ) {
                        out.push_back( static_cast<char>(
                            ( value >> ( 8 * i ) ) & 0xffu ) );
                    }
                }

                void parallelWireWriteU64( std::string& out,
                                           std::uint64_t value ) {
                    for ( int i = 0; i < 8; ++i ) {
                        out.push_back( static_cast<char>(
                            ( value >> ( 8 * i ) ) & 0xffu ) );
                    }
                }

                std::uint32_t parallelWireReadU32( char const* data ) {
                    std::uint32_t value = 0;
                    for ( int i = 0; i < 4; ++i ) {
                        value |= static_cast<std::uint32_t>(
                                     static_cast<unsigned char>( data[i] ) )
                                 << ( 8 * i );
                    }
                    return value;
                }

                std::uint64_t parallelWireReadU64( char const* data ) {
                    std::uint64_t value = 0;
                    for ( int i = 0; i < 8; ++i ) {
                        value |= static_cast<std::uint64_t>(
                                     static_cast<unsigned char>( data[i] ) )
                                 << ( 8 * i );
                    }
                    return value;
                }

                struct ParallelWireFrameReaderState {
                    std::uint64_t maxMessageBytes;
                    std::string& pendingBytes;
                    std::size_t& readOffset;
                    std::string& messagePayload;
                    MessageType& messageType;
                    bool& hasMessageType;
                    bool& failed;
                    bool& limitExceeded;
                    std::string& errorMessage;
                };

                constexpr std::uint8_t kParallelNoMessageType = 0;

                bool parallelWireMessageReady(
                    ParallelWireFrameReaderState const& state ) {
                    return !state.hasMessageType &&
                           static_cast<std::uint8_t>( state.messageType ) !=
                               kParallelNoMessageType;
                }

                void parallelWireFail( ParallelWireFrameReaderState& state,
                                       char const* message,
                                       bool limitWasExceeded ) {
                    if ( state.failed ) { return; }
                    state.failed = true;
                    state.limitExceeded = limitWasExceeded;
                    state.errorMessage = message;
                    state.pendingBytes.clear();
                    state.messagePayload.clear();
                    state.hasMessageType = false;
                    state.messageType =
                        static_cast<MessageType>( kParallelNoMessageType );
                    state.readOffset = 0;
                }

                void parallelWireCompactPending(
                    ParallelWireFrameReaderState& state ) {
                    if ( state.readOffset == 0 ) { return; }
                    if ( state.readOffset >= state.pendingBytes.size() ) {
                        state.pendingBytes.clear();
                        state.readOffset = 0;
                        return;
                    }
                    constexpr std::size_t kCompactThreshold = 64u * 1024u;
                    if ( state.readOffset >= kCompactThreshold &&
                         state.readOffset >= state.pendingBytes.size() / 2 ) {
                        state.pendingBytes.erase( 0, state.readOffset );
                        state.readOffset = 0;
                    }
                }

                void parallelWireProcessPending(
                    ParallelWireFrameReaderState& state ) {
                    if ( state.failed || parallelWireMessageReady( state ) ) {
                        return;
                    }
                    while ( !state.failed &&
                            !parallelWireMessageReady( state ) ) {
                        std::size_t const available =
                            state.pendingBytes.size() - state.readOffset;
                        if ( available < kFrameHeaderSize ) { break; }
                        char const* header =
                            state.pendingBytes.data() + state.readOffset;
                        auto const version =
                            static_cast<std::uint8_t>( header[0] );
                        if ( version != kProtocolVersion ) {
                            parallelWireFail(
                                state, "unsupported frame version", false );
                            return;
                        }
                        auto const rawType =
                            static_cast<std::uint8_t>( header[1] );
                        if ( !isKnownMessageType( rawType ) ) {
                            parallelWireFail(
                                state, "unknown frame message type", false );
                            return;
                        }
                        auto const flags =
                            static_cast<std::uint8_t>( header[2] );
                        constexpr std::uint8_t unknownFlagsMask =
                            static_cast<std::uint8_t>( ~kFlagMore );
                        if ( ( flags & unknownFlagsMask ) != 0 ) {
                            parallelWireFail(
                                state, "unsupported frame flags", false );
                            return;
                        }
                        auto const reserved =
                            static_cast<std::uint8_t>( header[3] );
                        if ( reserved != 0 ) {
                            parallelWireFail(
                                state,
                                "nonzero reserved frame header byte",
                                false );
                            return;
                        }
                        std::uint32_t const payloadLength =
                            parallelWireReadU32( header + 4 );
                        if ( payloadLength > kMaxFramePayload ) {
                            parallelWireFail(
                                state,
                                "frame payload length exceeds maximum",
                                false );
                            return;
                        }
                        MessageType const type =
                            static_cast<MessageType>( rawType );
                        if ( state.hasMessageType &&
                             type != state.messageType ) {
                            parallelWireFail(
                                state,
                                "frame message type changed within a logical "
                                "message",
                                false );
                            return;
                        }
                        std::size_t const payloadSize =
                            static_cast<std::size_t>( payloadLength );
                        if ( static_cast<std::uint64_t>( payloadSize ) >
                                 state.maxMessageBytes ||
                             state.messagePayload.size() >
                                 state.maxMessageBytes - payloadSize ) {
                            parallelWireFail(
                                state,
                                "logical message exceeds maximum message size",
                                true );
                            return;
                        }
                        std::size_t const frameSize =
                            kFrameHeaderSize + payloadSize;
                        if ( available < frameSize ) { break; }
                        if ( !state.hasMessageType ) {
                            state.messageType = type;
                            state.hasMessageType = true;
                        }
                        if ( payloadSize != 0 ) {
                            state.messagePayload.append(
                                header + kFrameHeaderSize, payloadSize );
                        }
                        state.readOffset += frameSize;
                        bool const hasMore = ( flags & kFlagMore ) != 0;
                        if ( !hasMore ) {
                            state.hasMessageType = false;
                            break;
                        }
                    }
                    if ( state.failed ) { return; }
                    parallelWireCompactPending( state );
                }
            } // namespace

            bool isKnownMessageType( std::uint8_t raw ) {
                switch ( raw ) {
                case 1:
                case 2:
                case 3:
                case 16:
                case 17:
                case 18:
                case 19:
                case 20:
                case 21:
                case 22:
                case 23:
                case 24:
                case 25:
                case 26:
                case 27:
                case 28:
                case 64:
                case 65:
                case 66:
                    return true;
                default:
                    return false;
                }
            }

            bool isEventType( MessageType type ) {
                auto const raw = static_cast<std::uint8_t>( type );
                return raw >= 16 && raw <= 28;
            }

            void appendFrames( MessageType type,
                               StringRef payload,
                               std::string& out ) {
                auto const rawType = static_cast<std::uint8_t>( type );
                std::size_t offset = 0;
                std::size_t remaining = payload.size();
                do {
                    std::size_t const chunk =
                        remaining > static_cast<std::size_t>( kMaxFramePayload )
                            ? static_cast<std::size_t>( kMaxFramePayload )
                            : remaining;
                    bool const hasMore = remaining > chunk;
                    out.push_back( static_cast<char>( kProtocolVersion ) );
                    out.push_back( static_cast<char>( rawType ) );
                    out.push_back(
                        static_cast<char>( hasMore ? kFlagMore : 0 ) );
                    out.push_back( '\0' );
                    parallelWireWriteU32( out,
                                          static_cast<std::uint32_t>( chunk ) );
                    if ( chunk != 0 ) {
                        out.append( payload.data() + offset, chunk );
                    }
                    offset += chunk;
                    remaining -= chunk;
                } while ( remaining > 0 );
            }

            FrameReader::FrameReader( std::uint64_t maxMessageBytes ):
                m_maxMessageBytes( maxMessageBytes ) {
                m_messageType =
                    static_cast<MessageType>( kParallelNoMessageType );
            }

            void FrameReader::feed( char const* data, std::size_t size ) {
                if ( m_failed || size == 0 || data == nullptr ) { return; }
                ParallelWireFrameReaderState state{ m_maxMessageBytes,
                                                    m_pendingBytes,
                                                    m_pendingOffset,
                                                    m_messagePayload,
                                                    m_messageType,
                                                    m_hasMessageType,
                                                    m_failed,
                                                    m_limitExceeded,
                                                    m_errorMessage };
                std::size_t offset = 0;
                while ( offset < size && !m_failed &&
                        !parallelWireMessageReady( state ) ) {
                    parallelWireProcessPending( state );
                    if ( m_failed || parallelWireMessageReady( state ) ) {
                        break;
                    }
                    std::size_t const available =
                        m_pendingBytes.size() - m_pendingOffset;
                    if ( available < kFrameHeaderSize ) {
                        std::size_t const needed = kFrameHeaderSize - available;
                        std::size_t const remaining = size - offset;
                        std::size_t const take =
                            remaining < needed ? remaining : needed;
                        m_pendingBytes.append( data + offset, take );
                        offset += take;
                        continue;
                    }
                    char const* header =
                        m_pendingBytes.data() + m_pendingOffset;
                    std::uint32_t const payloadLength =
                        parallelWireReadU32( header + 4 );
                    std::size_t const frameSize =
                        kFrameHeaderSize +
                        static_cast<std::size_t>( payloadLength );
                    std::size_t const missing = frameSize - available;
                    std::size_t const remaining = size - offset;
                    std::size_t const take =
                        remaining < missing ? remaining : missing;
                    m_pendingBytes.append( data + offset, take );
                    offset += take;
                }
                if ( !m_failed && offset < size ) {
                    m_pendingBytes.append( data + offset, size - offset );
                }
            }

            FrameReader::Status FrameReader::next( Message& out ) {
                if ( m_failed ) { return Status::Error; }
                ParallelWireFrameReaderState state{ m_maxMessageBytes,
                                                    m_pendingBytes,
                                                    m_pendingOffset,
                                                    m_messagePayload,
                                                    m_messageType,
                                                    m_hasMessageType,
                                                    m_failed,
                                                    m_limitExceeded,
                                                    m_errorMessage };
                if ( !parallelWireMessageReady( state ) ) {
                    parallelWireProcessPending( state );
                }
                if ( m_failed ) { return Status::Error; }
                if ( !parallelWireMessageReady( state ) ) {
                    return Status::NeedMore;
                }
                out.type = m_messageType;
                out.payload = CATCH_MOVE( m_messagePayload );
                m_messagePayload.clear();
                m_hasMessageType = false;
                m_messageType =
                    static_cast<MessageType>( kParallelNoMessageType );
                return Status::MessageReady;
            }

            std::string const& FrameReader::errorMessage() const {
                return m_errorMessage;
            }

            bool FrameReader::limitExceeded() const { return m_limitExceeded; }

            std::uint64_t FrameReader::bufferedBytes() const {
                return static_cast<std::uint64_t>(
                    ( m_pendingBytes.size() - m_pendingOffset ) +
                    m_messagePayload.size() );
            }

            void PayloadWriter::u8( std::uint8_t value ) {
                m_data.push_back( static_cast<char>( value ) );
            }

            void PayloadWriter::u32( std::uint32_t value ) {
                parallelWireWriteU32( m_data, value );
            }

            void PayloadWriter::u64( std::uint64_t value ) {
                parallelWireWriteU64( m_data, value );
            }

            void PayloadWriter::i32( std::int32_t value ) {
                parallelWireWriteU32( m_data,
                                      static_cast<std::uint32_t>( value ) );
            }

            void PayloadWriter::i64( std::int64_t value ) {
                parallelWireWriteU64( m_data,
                                      static_cast<std::uint64_t>( value ) );
            }

            void PayloadWriter::f64( double value ) {
                std::uint64_t bits = 0;
                static_assert( sizeof( bits ) == sizeof( value ),
                               "double and uint64_t have different sizes" );
                std::memcpy( &bits, &value, sizeof( bits ) );
                parallelWireWriteU64( m_data, bits );
            }

            void PayloadWriter::boolean( bool value ) {
                m_data.push_back( value ? '\x01' : '\x00' );
            }

            void PayloadWriter::string( StringRef value ) {
                CATCH_ENFORCE(
                    value.size() <= std::numeric_limits<std::uint32_t>::max(),
                    "parallel payload string length does not fit u32" );
                u32( static_cast<std::uint32_t>( value.size() ) );
                m_data.append( value.data(), value.size() );
            }

            void PayloadWriter::counts( Counts const& value ) {
                u64( value.passed );
                u64( value.failed );
                u64( value.failedButOk );
                u64( value.skipped );
            }

            void PayloadWriter::totals( Totals const& value ) {
                counts( value.assertions );
                counts( value.testCases );
            }

            std::string const& PayloadWriter::data() const { return m_data; }

            std::string PayloadWriter::release() {
                std::string result;
                result.swap( m_data );
                return result;
            }

            PayloadReader::PayloadReader( StringRef payload ):
                m_payload( payload ) {}

            bool PayloadReader::fail( char const* message ) {
                if ( m_error.empty() ) { m_error = message; }
                return false;
            }

            bool PayloadReader::u8( std::uint8_t& out ) {
                if ( !ok() ) { return false; }
                if ( m_payload.size() - m_offset < 1 ) {
                    return fail( "truncated payload" );
                }
                out = static_cast<std::uint8_t>(
                    static_cast<unsigned char>( m_payload[m_offset] ) );
                ++m_offset;
                return true;
            }

            bool PayloadReader::u32( std::uint32_t& out ) {
                if ( !ok() ) { return false; }
                if ( m_payload.size() - m_offset < 4 ) {
                    return fail( "truncated payload" );
                }
                out = parallelWireReadU32( m_payload.data() + m_offset );
                m_offset += 4;
                return true;
            }

            bool PayloadReader::u64( std::uint64_t& out ) {
                if ( !ok() ) { return false; }
                if ( m_payload.size() - m_offset < 8 ) {
                    return fail( "truncated payload" );
                }
                out = parallelWireReadU64( m_payload.data() + m_offset );
                m_offset += 8;
                return true;
            }

            bool PayloadReader::i32( std::int32_t& out ) {
                std::uint32_t raw = 0;
                if ( !u32( raw ) ) { return false; }
                out = static_cast<std::int32_t>( raw );
                return true;
            }

            bool PayloadReader::i64( std::int64_t& out ) {
                std::uint64_t raw = 0;
                if ( !u64( raw ) ) { return false; }
                out = static_cast<std::int64_t>( raw );
                return true;
            }

            bool PayloadReader::f64AllowNonFinite( double& out ) {
                std::uint64_t bits = 0;
                if ( !u64( bits ) ) { return false; }
                static_assert( sizeof( bits ) == sizeof( out ),
                               "double and uint64_t have different sizes" );
                double value = 0;
                std::memcpy( &value, &bits, sizeof( value ) );
                out = value;
                return true;
            }

            bool PayloadReader::f64( double& out ) {
                double value = 0;
                if ( !f64AllowNonFinite( value ) ) { return false; }
                if ( !std::isfinite( value ) ) {
                    return fail( "non-finite double value" );
                }
                out = value;
                return true;
            }

            bool PayloadReader::boolean( bool& out ) {
                std::uint8_t raw = 0;
                if ( !u8( raw ) ) { return false; }
                if ( raw > 1 ) { return fail( "invalid boolean value" ); }
                out = ( raw == 1 );
                return true;
            }

            bool PayloadReader::string( std::string& out ) {
                std::uint32_t length = 0;
                if ( !u32( length ) ) { return false; }
                if ( static_cast<std::size_t>( length ) >
                     m_payload.size() - m_offset ) {
                    return fail( "string length exceeds payload" );
                }
                out.assign( m_payload.data() + m_offset,
                            static_cast<std::size_t>( length ) );
                m_offset += static_cast<std::size_t>( length );
                return true;
            }

            bool PayloadReader::counts( Counts& out ) {
                Counts temp;
                if ( !u64( temp.passed ) || !u64( temp.failed ) ||
                     !u64( temp.failedButOk ) || !u64( temp.skipped ) ) {
                    return false;
                }
                out = temp;
                return true;
            }

            bool PayloadReader::totals( Totals& out ) {
                Totals temp;
                if ( !counts( temp.assertions ) || !counts( temp.testCases ) ) {
                    return false;
                }
                out = temp;
                return true;
            }

            bool PayloadReader::ok() const { return m_error.empty(); }

            bool PayloadReader::atEnd() const {
                return ok() && m_offset == m_payload.size();
            }

            std::string const& PayloadReader::error() const { return m_error; }

        } // namespace Parallel
    } // namespace Detail
} // namespace Catch
