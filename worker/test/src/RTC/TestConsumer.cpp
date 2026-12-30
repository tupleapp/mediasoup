#include "common.hpp"
#include "FBS/rtpParameters.h"
#include "FBS/transport.h"
#include "RTC/Consumer.hpp"
#include "RTC/RTP/Packet.hpp"
#include "RTC/RTP/RtpStream.hpp"
#include "RTC/RTP/RtpStreamRecv.hpp"
#include "RTC/RtpDictionaries.hpp"
#include "flatbuffers/buffer.h"
#include "mocks/include/MockShared.hpp"
#include <catch2/catch_test_macros.hpp>

namespace
{
	// NOLINTBEGIN(readability-identifier-naming)
	const uint8_t payloadType = 111;
	mocks::MockShared shared(/*getTimeUs*/
	                         []() -> int64_t
	                         {
		                         return 1000 * 1000;
	                         });
	// NOLINTEND(readability-identifier-naming)

	class RtpStreamRecvListener : public RTC::RTP::RtpStreamRecv::Listener
	{
	public:
		void OnRtpStreamScore(
		  RTC::RTP::RtpStream* /*rtpStream*/, uint8_t /*score*/, uint8_t /*previousScore*/) override
		{
		}

		void OnRtpStreamSendRtcpPacket(RTC::RTP::RtpStreamRecv* rtpStream, RTC::RTCP::Packet* packet) override
		{
		}

		uint8_t OnRtpStreamNeedWorstRemoteFractionLost(RTC::RTP::RtpStreamRecv* /*rtpStream*/) override
		{
			return 0;
		}

		void OnRtpStreamSpatialLayerActivityChanged(
		  RTC::RTP::RtpStreamRecv* /*rtpStream*/, uint8_t /*spatialLayer*/, bool /*isActive*/) override
		{
		}
	};

	class ConsumerListener : public RTC::Consumer::Listener
	{
		void OnConsumerSendRtpPacket(RTC::Consumer* /*consumer*/, RTC::RTP::Packet* packet) final
		{
			this->sent.push_back(packet->GetSequenceNumber());
		};
		void OnConsumerRetransmitRtpPacket(RTC::Consumer* consumer, RTC::RTP::Packet* packet) final
		{
		}
		void OnConsumerKeyFrameRequested(RTC::Consumer* consumer, uint32_t mappedSsrc) final {};
		void OnConsumerNeedBitrateChange(RTC::Consumer* consumer) final {};
		void OnConsumerProducerClosed(RTC::Consumer* consumer) final {};

	public:
		// Verifies that the given number of packets have been sent,
		// and that the sequence numbers are consecutive.
		void Verify(size_t size)
		{
			REQUIRE(this->sent.size() == size);

			if (this->sent.size() <= 1)
			{
				return;
			}

			auto currentSeq = this->sent[0];

			for (auto it = std::next(this->sent.begin()); it != this->sent.end(); ++it)
			{
				REQUIRE(*it == currentSeq + 1);
				currentSeq = *it;
			}
		}

	private:
		std::vector<uint16_t> sent;
	};

	flatbuffers::Offset<::flatbuffers::Vector<::flatbuffers::Offset<FBS::RtpParameters::RtpEncodingParameters>>> createRtpEncodingParameters(
	  flatbuffers::FlatBufferBuilder& builder)
	{
		std::vector<flatbuffers::Offset<FBS::RtpParameters::RtpEncodingParameters>> encodings;

		auto encoding = RTC::RtpEncodingParameters();

		encoding.ssrc = 1234567890;

		encodings.emplace_back(encoding.FillBuffer(builder));

		return builder.CreateVector(encodings);
	};

	flatbuffers::Offset<FBS::RtpParameters::RtpParameters> createRtpParameters(
	  flatbuffers::FlatBufferBuilder& builder)
	{
		auto rtpParameters = RTC::RtpParameters();
		auto codec         = RTC::RtpCodecParameters();
		auto encoding      = RTC::RtpEncodingParameters();

		codec.mimeType.SetMimeType("audio/opus");
		codec.payloadType = payloadType;

		encoding.ssrc = 1234567890;

		rtpParameters.mid        = "mid";
		rtpParameters.rtcp.cname = "cname";
		rtpParameters.codecs.emplace_back(codec);
		rtpParameters.encodings.emplace_back(encoding);
		rtpParameters.headerExtensions = std::vector<RTC::RtpHeaderExtensionParameters>();

		return rtpParameters.FillBuffer(builder);
	};

	std::unique_ptr<RTC::Consumer> createConsumer(ConsumerListener* listener)
	{
		flatbuffers::FlatBufferBuilder bufferBuilder;

		auto consumerId          = bufferBuilder.CreateString("consumerId");
		auto producerId          = bufferBuilder.CreateString("producerId");
		auto rtpParameters       = createRtpParameters(bufferBuilder);
		auto consumableEncodings = createRtpEncodingParameters(bufferBuilder);

		auto consumeRequestBuilder = FBS::Transport::ConsumeRequestBuilder(bufferBuilder);

		consumeRequestBuilder.add_consumerId(consumerId);
		consumeRequestBuilder.add_producerId(producerId);
		consumeRequestBuilder.add_kind(FBS::RtpParameters::MediaKind::AUDIO);
		consumeRequestBuilder.add_rtpParameters(rtpParameters);
		consumeRequestBuilder.add_type(FBS::RtpParameters::Type::SIMPLE);
		consumeRequestBuilder.add_consumableRtpEncodings(consumableEncodings);
		consumeRequestBuilder.add_paused(false);
		consumeRequestBuilder.add_preferredLayers(0);
		consumeRequestBuilder.add_ignoreDtx(false);

		auto offset = consumeRequestBuilder.Finish();
		bufferBuilder.Finish(offset);

		auto* buf = bufferBuilder.GetBufferPointer();

		const auto* consumeRequest = flatbuffers::GetRoot<FBS::Transport::ConsumeRequest>(buf);

		return std::make_unique<RTC::Consumer>(
		  &shared,
		  consumeRequest->consumerId()->str(),
		  consumeRequest->producerId()->str(),
		  listener,
		  consumeRequest);
	}

	std::unique_ptr<RTC::RTP::RtpStreamRecv> createRtpStreamRecv()
	{
		RtpStreamRecvListener streamRecvListener;
		RTC::RTP::RtpStream::Params params;

		return std::make_unique<RTC::RTP::RtpStreamRecv>(
		  &streamRecvListener, std::addressof(shared), params, 0, false);
	}

	/**
	 * Centralize common setup and helper methods.
	 */
	class Fixture
	{
	public:
		Fixture()
		  : listener(std::make_unique<ConsumerListener>()),
		    consumer(createConsumer(listener.get())),
		    rtpStream(createRtpStreamRecv())
		{
			// NOTE: This must be static because the Consumer stores the given vector
			// pointer which is supposed to exist in the associated Producer (but here
			// there is no associated Producer).
			const std::vector<uint8_t> scores{ 10 };

			consumer->ProducerRtpStreamScores(&scores);

			// NOTE: mappedSsrc here MUST be 1234567890 (otherwise Consumer will crash).
			// This is guaranteed by Producer class, however here we must do it manually.
			consumer->ProducerNewRtpStream(rtpStream.get(), 1234567890);
		}

		const std::unique_ptr<ConsumerListener> listener;
		const std::unique_ptr<RTC::Consumer> consumer;
		const std::unique_ptr<RTC::RTP::RtpStreamRecv> rtpStream;
	};
} // namespace

SCENARIO("Consumer with SimpleProducerStreamManager", "[rtp][consumer]")
{
	// TODO: We should NOT parse RTP packets for tests anymore. We should use
	// RTC::RTP::Packet::Factory() instead.
	// clang-format off
	alignas(4) uint8_t buffer[] =
	{
		0x80, 0x01, 0x00, 0x08,
		0x00, 0x00, 0x00, 0x04,
		0x49, 0x96, 0x02, 0xD2, // SSRC: 1234567890 (must be this exact value).
		// Payload (4 bytes).
		0xFF, 0xFF, 0xFF, 0xFF,
		// From here this is just buffer enough for the variable length payload so
		// when cloning the packet it doesn't read non allocated memory.
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
		0xFF, 0xFF, 0xFF, 0xFF,
	};
	// clang-format on

	// This is the size of the original packet.
	const size_t originalPacketLength{ 16 };

	SECTION("RTP packets are not forwarded when the consumer is not active")
	{
		Fixture fixture;
		auto* packet = RTC::RTP::Packet::Parse(buffer, originalPacketLength + 64);
		std::shared_ptr<RTC::RTP::Packet> sharedPacket{ nullptr };

		packet->SetPayloadType(payloadType);

		fixture.consumer->SendRtpPacket(packet, sharedPacket);

		fixture.listener->Verify(0);

		delete packet;
	}

	SECTION("RTP packets are not forwarded for unsupported payload types")
	{
		Fixture fixture;

		// Indicate that the transport is connected in order to activate the consumer.
		dynamic_cast<RTC::Consumer*>(fixture.consumer.get())->TransportConnected();

		auto* packet = RTC::RTP::Packet::Parse(buffer, originalPacketLength + 64);
		std::shared_ptr<RTC::RTP::Packet> sharedPacket{ nullptr };

		packet->SetPayloadType(payloadType + 1);

		fixture.consumer->SendRtpPacket(packet, sharedPacket);
		fixture.listener->Verify(0);

		delete packet;
	}

	SECTION("RTP packets with empty payload are not forwarded")
	{
		Fixture fixture;

		// Indicate that the transport is connected in order to activate the consumer.
		dynamic_cast<RTC::Consumer*>(fixture.consumer.get())->TransportConnected();

		auto* packet = RTC::RTP::Packet::Parse(buffer, originalPacketLength + 0);
		std::shared_ptr<RTC::RTP::Packet> sharedPacket{ nullptr };

		packet->SetPayloadType(payloadType + 1);

		fixture.consumer->SendRtpPacket(packet, sharedPacket);
		fixture.listener->Verify(0);

		delete packet;
	}

	SECTION("outgoing RTP packets are forwarded with increased sequence number")
	{
		Fixture fixture;

		// Indicate that the transport is connected in order to activate the consumer.
		dynamic_cast<RTC::Consumer*>(fixture.consumer.get())->TransportConnected();

		auto* packet = RTC::RTP::Packet::Parse(buffer, originalPacketLength + 64);
		std::shared_ptr<RTC::RTP::Packet> sharedPacket{ nullptr };

		uint16_t seq{ 1 };

		// NOTE: The Router creates a new shared packet for every packet received
		// from the Producer, so we must reset it before every send (the Consumer
		// fills it with a clone of the packet if it stores it).
		packet->SetSequenceNumber(seq++);
		packet->SetPayloadType(payloadType);

		fixture.consumer->SendRtpPacket(packet, sharedPacket);

		packet->SetSequenceNumber(seq++);
		sharedPacket.reset();

		fixture.consumer->SendRtpPacket(packet, sharedPacket);

		packet->SetSequenceNumber(seq++);
		sharedPacket.reset();

		fixture.consumer->SendRtpPacket(packet, sharedPacket);

		packet->SetSequenceNumber(seq++);
		// Remove the payload so it won't be sent.
		packet->RemovePayload();
		sharedPacket.reset();

		fixture.consumer->SendRtpPacket(packet, sharedPacket);

		fixture.listener->Verify(3);

		delete packet;
	}
}

SCENARIO("Consumer with reserved bitrate", "[rtp][consumer]")
{
	// Tells how many of the points that a Consumer of two spatial layers with two
	// temporal ones offers are reserved.
	const auto getReservedOptions = [](bool reserveBitrate) -> size_t
	{
		constexpr uint32_t Ssrc{ 1234567890 };

		int64_t nowUs{ 1000 * 1000 };
		mocks::MockShared clockShared(/*getTimeUs*/
		                              [&nowUs]() -> int64_t
		                              {
			                              return nowUs;
		                              });

		RTC::RtpEncodingParameters encoding;

		encoding.ssrc            = Ssrc;
		encoding.scalabilityMode = "L2T2";

		RTC::RtpCodecParameters codec;

		codec.mimeType.SetMimeType("video/VP9");
		codec.payloadType = payloadType;

		RTC::RtpParameters rtpParameters;

		rtpParameters.mid        = "mid";
		rtpParameters.rtcp.cname = "cname";
		rtpParameters.codecs.push_back(codec);
		rtpParameters.encodings.push_back(encoding);

		flatbuffers::FlatBufferBuilder builder;

		const std::vector<flatbuffers::Offset<FBS::RtpParameters::RtpEncodingParameters>> encodings{
			encoding.FillBuffer(builder)
		};

		builder.Finish(
		  FBS::Transport::CreateConsumeRequestDirect(
		    builder,
		    "consumerId",
		    "producerId",
		    FBS::RtpParameters::MediaKind::VIDEO,
		    rtpParameters.FillBuffer(builder),
		    FBS::RtpParameters::Type::SVC,
		    std::addressof(encodings),
		    /*paused*/ false,
		    /*preferred_layers*/ 0,
		    /*ignore_dtx*/ false,
		    reserveBitrate));

		RtpStreamRecvListener streamRecvListener;
		RTC::RTP::RtpStream::Params params;

		params.ssrc           = Ssrc;
		params.clockRate      = 90000;
		params.spatialLayers  = 2;
		params.temporalLayers = 2;
		params.payloadType    = payloadType;
		params.mimeType       = codec.mimeType;

		RTC::RTP::RtpStreamRecv rtpStream(
		  std::addressof(streamRecvListener), std::addressof(clockShared), params, 0, false);

		ConsumerListener listener;
		RTC::Consumer consumer(
		  std::addressof(clockShared),
		  "consumerId",
		  "producerId",
		  std::addressof(listener),
		  flatbuffers::GetRoot<FBS::Transport::ConsumeRequest>(builder.GetBufferPointer()));

		const std::vector<uint8_t> scores{ 10 };

		consumer.ProducerRtpStreamScores(std::addressof(scores));
		consumer.ProducerNewRtpStream(std::addressof(rtpStream), Ssrc);
		consumer.TransportConnected();

		// A packet of every layer in turn, spread in time since a bitrate is
		// measured over the period its samples span. The third payload byte of VP9
		// carries the temporal layer in its three highest bits and the spatial one
		// in bits 1 to 3.
		alignas(4) uint8_t buffer[112]{ 0x80, payloadType, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
		                                0x49, 0x96,        0x02, 0xD2, 0xAC, 0x01, 0x00, 0x01 };

		for (uint16_t seq{ 1 }; seq <= 100; ++seq)
		{
			const uint8_t spatialLayer  = seq % 2;
			const uint8_t temporalLayer = (seq / 2) % 2;

			buffer[14] = (temporalLayer << 5) | (spatialLayer << 1);

			const std::unique_ptr<RTC::RTP::Packet> packet{ RTC::RTP::Packet::Parse(
				buffer, sizeof(buffer), sizeof(buffer)) };

			packet->SetSequenceNumber(seq);
			rtpStream.ReceivePacket(packet.get(), nowUs);

			nowUs += 10 * 1000;
		}

		const auto bitrateOptions = consumer.GetBitrateOptions();

		// Sending nothing, both temporal layers of the lowest spatial one and the
		// highest temporal layer of the other one.
		REQUIRE(bitrateOptions.options.size() == 4);

		return bitrateOptions.reservedOptions;
	};

	SECTION("every temporal layer of the lowest spatial one is reserved if asked to")
	{
		REQUIRE(getReservedOptions(/*reserveBitrate*/ true) == 2);
	}

	SECTION("nothing is reserved by default")
	{
		REQUIRE(getReservedOptions(/*reserveBitrate*/ false) == 0);
	}
}
