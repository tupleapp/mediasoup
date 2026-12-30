#include "common.hpp"
#include "RTC/BWE/BitrateAllocator.hpp"
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

SCENARIO("BWE BitrateAllocator", "[bwe][bitrateallocator]")
{
	// A candidate that can run at any of the given bitrates and nowhere in
	// between, which is what a Consumer with its layers is.
	class TestCandidate : public RTC::BWE::BitrateAllocator::Candidate
	{
	public:
		TestCandidate(std::string id, uint8_t weight, std::vector<int64_t> bitrates)
		  : id(std::move(id)), weight(weight), bitrates(std::move(bitrates))
		{
		}

	public:
		const std::string& GetBitrateAllocationId() const override
		{
			return this->id;
		}

		uint8_t GetBitrateWeight() const override
		{
			return this->weight;
		}

		BitrateOptions GetBitrateOptions() const override
		{
			BitrateOptions bitrateOptions;

			// Running at nothing is one of the points, priced at zero.
			bitrateOptions.options.push_back({ .bitrate = 0, .layers = {} });

			if (this->silent)
			{
				bitrateOptions.currentOption = 0;

				return bitrateOptions;
			}

			for (size_t idx{ 0 }; idx <= this->maxPoint; ++idx)
			{
				bitrateOptions.options.push_back(
				  {
				    .bitrate = this->bitrates.at(idx), .layers = { 0, static_cast<int16_t>(idx) }
        });
			}

			bitrateOptions.currentOption   = this->currentOption;
			bitrateOptions.reservedOptions = this->reservedOptions;

			return bitrateOptions;
		}

		void SetBitrateOption(const BitrateOption& option) override
		{
			this->bitrate       = option.bitrate;
			this->currentOption = option.layers.temporal + 1;

			this->timesGivenAPoint++;
		}

		// Bitrate it ended the round at.
		int64_t GetBitrate() const
		{
			return this->bitrate;
		}

		// How often it was told to run at a point, so that a round that walks it
		// through several of them is told from one that applies each one on the way.
		uint8_t GetTimesGivenAPoint() const
		{
			return this->timesGivenAPoint;
		}

		// Cap the application put on it, as an index into the bitrates.
		void SetMaxPoint(size_t maxPoint)
		{
			this->maxPoint = maxPoint;
		}

		// How many of its points go before those of anybody else.
		void SetReservedOptions(size_t reservedOptions)
		{
			this->reservedOptions = reservedOptions;
		}

		// Whether what it forwards is putting nothing out, so no point has a price.
		void SetSilent(bool silent)
		{
			this->silent = silent;
		}

		// Where a previous round left it, as an index into the points it offers,
		// zero being not sending anything.
		void SetCurrentOption(size_t currentOption)
		{
			this->currentOption = currentOption;
			this->bitrate       = currentOption == 0 ? 0 : this->bitrates.at(currentOption - 1);
		}

	private:
		const std::string id;
		const uint8_t weight;
		const std::vector<int64_t> bitrates;
		size_t maxPoint{ 0 };
		size_t reservedOptions{ 0 };
		bool silent{ false };

		// What it is running at, and which of its points that is, with no value
		// while it has never been given any.
		int64_t bitrate{ 0 };
		std::optional<size_t> currentOption;

		uint8_t timesGivenAPoint{ 0 };
	};

	// A candidate with a single point to run at, which is what a Consumer of
	// audio, of a pipe or of a single stream is.
	class TestFixedCandidate : public RTC::BWE::BitrateAllocator::Candidate
	{
	public:
		TestFixedCandidate(std::string id, int64_t outputBitrate)
		  : id(std::move(id)), outputBitrate(outputBitrate)
		{
		}

	public:
		const std::string& GetBitrateAllocationId() const override
		{
			return this->id;
		}

		uint8_t GetBitrateWeight() const override
		{
			FAIL("a candidate with a single point must not be asked for its weight");

			return 0;
		}

		BitrateOptions GetBitrateOptions() const override
		{
			return { .options = { { .bitrate = this->outputBitrate, .layers = {} } }, .currentOption = 0 };
		}

		void SetBitrateOption(const BitrateOption& /*option*/) override
		{
			FAIL("a candidate with a single point must not be given any");
		}

	private:
		const std::string id;
		const int64_t outputBitrate;
	};

	// Three points a sender of three simulcast layers could run at.
	const std::vector<int64_t> candidateBitrates{ 100, 200, 400 };

	SECTION("two candidates that want the same get the same")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidateA("a", /*weight*/ 1, candidateBitrates);
		TestCandidate candidateB("b", /*weight*/ 1, candidateBitrates);

		candidateA.SetMaxPoint(2);
		candidateB.SetMaxPoint(2);

		bitrateAllocator.Distribute(500, { std::addressof(candidateA), std::addressof(candidateB) });

		// The last point costs 200, and once both have climbed to 200 what is left
		// pays for neither of them.
		REQUIRE(candidateA.GetBitrate() == 200);
		REQUIRE(candidateB.GetBitrate() == 200);
	}

	SECTION("the one with twice the weight climbs with what the other cannot afford")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidateA("a", /*weight*/ 2, candidateBitrates);
		TestCandidate candidateB("b", /*weight*/ 1, candidateBitrates);

		candidateA.SetMaxPoint(2);
		candidateB.SetMaxPoint(2);

		bitrateAllocator.Distribute(700, { std::addressof(candidateA), std::addressof(candidateB) });

		// Both take their first point out of the opening round, and from there the
		// heavier one gets two thirds of what is left, which is what pays for the
		// 200 of its last point.
		REQUIRE(candidateA.GetBitrate() == 400);
		REQUIRE(candidateB.GetBitrate() == 200);
	}

	SECTION("what the application caps is left for the others")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidateA("a", /*weight*/ 1, candidateBitrates);
		TestCandidate candidateB("b", /*weight*/ 1, candidateBitrates);

		// The application only wants the lowest layer of the first one.
		candidateA.SetMaxPoint(0);
		candidateB.SetMaxPoint(2);

		bitrateAllocator.Distribute(500, { std::addressof(candidateA), std::addressof(candidateB) });

		// The capped one stops taking after its first point and the other one gets
		// all the way up, which half of what was left would not have paid for.
		REQUIRE(candidateA.GetBitrate() == 100);
		REQUIRE(candidateB.GetBitrate() == 400);
	}

	SECTION("a candidate that wants nothing is left out")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidateA("a", /*weight*/ 0, candidateBitrates);
		TestCandidate candidateB("b", /*weight*/ 1, candidateBitrates);

		candidateA.SetMaxPoint(2);
		candidateB.SetMaxPoint(2);

		bitrateAllocator.Distribute(500, { std::addressof(candidateA), std::addressof(candidateB) });

		REQUIRE(candidateA.GetBitrate() == 0);
		REQUIRE(candidateA.GetTimesGivenAPoint() == 0);
		REQUIRE(candidateB.GetBitrate() == 400);
	}

	SECTION("the point only one of them can have does not always fall to the same one")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidateA("a", /*weight*/ 1, candidateBitrates);
		TestCandidate candidateB("b", /*weight*/ 1, candidateBitrates);

		candidateA.SetMaxPoint(2);
		candidateB.SetMaxPoint(2);

		bitrateAllocator.Distribute(600, { std::addressof(candidateA), std::addressof(candidateB) });

		REQUIRE(candidateA.GetBitrate() == 400);
		REQUIRE(candidateB.GetBitrate() == 200);

		// The next round starts the group one position further along, so this time
		// it is the other one that climbs.
		TestCandidate otherCandidateA("a", /*weight*/ 1, candidateBitrates);
		TestCandidate otherCandidateB("b", /*weight*/ 1, candidateBitrates);

		otherCandidateA.SetMaxPoint(2);
		otherCandidateB.SetMaxPoint(2);

		bitrateAllocator.Distribute(
		  600, { std::addressof(otherCandidateA), std::addressof(otherCandidateB) });

		REQUIRE(otherCandidateA.GetBitrate() == 200);
		REQUIRE(otherCandidateB.GetBitrate() == 400);
	}

	SECTION("it tells what it takes for the candidates left with nothing to send again")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestFixedCandidate fixedCandidate("fixed", /*outputBitrate*/ 300);
		TestCandidate sendingCandidate("a", /*weight*/ 2, { 100, 200 });
		TestCandidate droppedCandidateB("b", /*weight*/ 1, { 500 });
		TestCandidate droppedCandidateC("c", /*weight*/ 1, { 1000 });

		sendingCandidate.SetMaxPoint(1);

		// The second point of the one that keeps sending doesn't count, since it can
		// go down to the first one. The dropped ones pay the margin of climbing back:
		// 300 + 100 + 500 * 1.2 + 1000 * 1.2.
		REQUIRE(
		  bitrateAllocator.Distribute(
		    500,
		    { std::addressof(fixedCandidate),
				  std::addressof(sendingCandidate),
				  std::addressof(droppedCandidateB),
				  std::addressof(droppedCandidateC) }) == 2200);
		REQUIRE(sendingCandidate.GetBitrate() == 200);
		REQUIRE(droppedCandidateB.GetBitrate() == 0);
		REQUIRE(droppedCandidateC.GetBitrate() == 0);

		// And there is nothing to tell once every one of them sends something.
		REQUIRE(
		  bitrateAllocator.Distribute(
		    400, { std::addressof(fixedCandidate), std::addressof(sendingCandidate) }) == 0);
		REQUIRE(sendingCandidate.GetBitrate() == 100);
		REQUIRE(bitrateAllocator.Distribute(0, { std::addressof(fixedCandidate) }) == 0);
	}

	SECTION("what a candidate with a single point puts out comes off the top")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestFixedCandidate fixedCandidate("a", /*outputBitrate*/ 300);
		TestCandidate candidate("b", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);

		bitrateAllocator.Distribute(700, { std::addressof(fixedCandidate), std::addressof(candidate) });

		// Of the 700, the 300 of the one that cannot be moved are already spoken
		// for, and the 400 that are left pay for every point of the other one.
		REQUIRE(candidate.GetBitrate() == 400);
	}

	SECTION("nothing is given out when a single point already fills the downlink")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestFixedCandidate fixedCandidate("a", /*outputBitrate*/ 500);
		TestCandidate candidate("b", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);

		bitrateAllocator.Distribute(400, { std::addressof(fixedCandidate), std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 0);
	}

	SECTION("nothing is committed until the whole round is over")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidate("a", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);

		// It climbs three points within the same round, and what it ends at is the
		// last one and not whatever it passed through.
		bitrateAllocator.Distribute(400, { std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 400);
		REQUIRE(candidate.GetTimesGivenAPoint() == 1);
	}

	SECTION("climbing above the point it is running at costs the margin on top")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidate("a", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);
		candidate.SetCurrentOption(1);

		// The 200 of the point above costs 240 to climb to, so the 120 left after
		// paying the 100 it is already running at do not reach the 140 of the climb.
		bitrateAllocator.Distribute(220, { std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 100);
		REQUIRE(candidate.GetTimesGivenAPoint() == 0);
	}

	SECTION("climbing above the point it is running at happens once the margin is paid")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidate("a", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);
		candidate.SetCurrentOption(1);

		// With 240 there are 140 left after the 100 it is already running at, which
		// is what climbing to the 200 costs.
		bitrateAllocator.Distribute(240, { std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 200);
	}

	SECTION("one that has never been given a point pays no margin")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidate("a", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);

		// The very same 220 that leave a candidate running at 100 where it is take
		// a fresh one up to 200, since it is not climbing back to anything.
		bitrateAllocator.Distribute(220, { std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 200);
	}

	SECTION("one that was left sending nothing pays the margin to come back")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidate("a", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);
		candidate.SetCurrentOption(0);

		// Its lowest point costs 100 and climbing to it costs 120, which is what
		// keeps a candidate that was dropped from coming straight back.
		bitrateAllocator.Distribute(110, { std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 0);
		REQUIRE(candidate.GetTimesGivenAPoint() == 0);
	}

	SECTION("dropping to a cheaper point costs just its price")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate candidate("a", /*weight*/ 1, candidateBitrates);

		candidate.SetMaxPoint(2);
		candidate.SetCurrentOption(3);

		// Coming down from 400 to 100 pays the 100 the point costs and no margin,
		// since the margin is only for going above where it is running.
		bitrateAllocator.Distribute(150, { std::addressof(candidate) });

		REQUIRE(candidate.GetBitrate() == 100);
	}

	SECTION("reserved points go before anything the others are given")
	{
		// A screen share with three frame rates and two webcams.
		const auto distribute = [](int64_t bitrate, size_t reservedOptions) -> std::vector<int64_t>
		{
			RTC::BWE::BitrateAllocator bitrateAllocator;

			TestCandidate share("share", /*weight*/ 255, { 1000, 1750, 2900 });
			TestCandidate webcamA("a", /*weight*/ 200, { 150, 600 });
			TestCandidate webcamB("b", /*weight*/ 180, { 150, 600 });

			share.SetMaxPoint(2);
			share.SetReservedOptions(reservedOptions);
			webcamA.SetMaxPoint(1);
			webcamB.SetMaxPoint(1);

			bitrateAllocator.Distribute(
			  bitrate, { std::addressof(webcamA), std::addressof(webcamB), std::addressof(share) });

			return { share.GetBitrate(), webcamA.GetBitrate(), webcamB.GetBitrate() };
		};

		// The webcams go down to nothing before the share loses any frame rate.
		REQUIRE(distribute(4100, 3) == std::vector<int64_t>{ 2900, 600, 600 });
		REQUIRE(distribute(4000, 3) == std::vector<int64_t>{ 2900, 600, 150 });
		REQUIRE(distribute(3200, 3) == std::vector<int64_t>{ 2900, 150, 150 });
		REQUIRE(distribute(3100, 3) == std::vector<int64_t>{ 2900, 150, 0 });
		REQUIRE(distribute(2900, 3) == std::vector<int64_t>{ 2900, 0, 0 });
		// And they get what is left once it does.
		REQUIRE(distribute(2899, 3) == std::vector<int64_t>{ 1750, 600, 150 });
		REQUIRE(distribute(1000, 3) == std::vector<int64_t>{ 1000, 0, 0 });
		REQUIRE(distribute(999, 3) == std::vector<int64_t>{ 0, 600, 150 });
		// With nothing reserved they climb their first point before the share climbs
		// its second.
		REQUIRE(distribute(1900, 0) == std::vector<int64_t>{ 1000, 600, 150 });
	}

	SECTION("a candidate with reserved points stops only once its lowest one has not fit for a while")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate share("share", /*weight*/ 255, { 1000 });
		TestCandidate webcam("webcam", /*weight*/ 200, { 150 });

		share.SetReservedOptions(1);

		const auto distribute = [&bitrateAllocator, &share, &webcam](int64_t bitrate, int64_t nowMs) -> void
		{
			bitrateAllocator.Distribute(
			  bitrate, { std::addressof(share), std::addressof(webcam) }, { .nowMs = nowMs });
		};

		distribute(1150, 0);

		REQUIRE(share.GetBitrate() == 1000);
		REQUIRE(webcam.GetBitrate() == 150);

		// The webcam makes room for it right away.
		distribute(500, 1000);

		REQUIRE(share.GetBitrate() == 1000);
		REQUIRE(webcam.GetBitrate() == 0);

		// Fitting again starts the count over.
		distribute(1000, 4000);
		distribute(500, 4500);
		distribute(500, 8499);

		REQUIRE(share.GetBitrate() == 1000);

		// So does having nothing to send for a moment.
		share.SetSilent(true);
		distribute(500, 8499);
		share.SetSilent(false);
		distribute(500, 9000);
		distribute(500, 12999);

		REQUIRE(share.GetBitrate() == 1000);

		distribute(500, 13000);

		REQUIRE(share.GetBitrate() == 0);
	}

	SECTION("a candidate with reserved points that stopped waits longer every time it does not last")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate share("share", /*weight*/ 255, { 1000 });

		share.SetReservedOptions(1);

		int64_t nowMs{ 0 };

		// Tells how long it sends nothing for after the bitrate drops and is then
		// steady at the given one.
		const auto getStoppedMs = [&bitrateAllocator, &share, &nowMs](int64_t bitrate) -> int64_t
		{
			const auto distribute = [&bitrateAllocator, &share, &nowMs](int64_t bitrate) -> void
			{
				nowMs += 100;
				bitrateAllocator.Distribute(bitrate, { std::addressof(share) }, { .nowMs = nowMs });
			};

			while (share.GetBitrate() > 0)
			{
				distribute(500);
			}

			const int64_t stoppedAtMs = nowMs;

			while (share.GetBitrate() == 0)
			{
				distribute(bitrate);
			}

			return nowMs - stoppedAtMs;
		};

		bitrateAllocator.Distribute(1000, { std::addressof(share) }, { .nowMs = nowMs });

		REQUIRE(getStoppedMs(1500) == 5000);
		REQUIRE(getStoppedMs(1500) == 10000);
		REQUIRE(getStoppedMs(1500) == 20000);
		REQUIRE(getStoppedMs(1500) == 40000);
		REQUIRE(getStoppedMs(1500) == 40000);

		// It does not wait that long when there is plenty of bitrate, just for it to
		// prove steady.
		REQUIRE(getStoppedMs(2000) <= 5000);

		// Once it lasts it is back to the shortest wait.
		for (const int64_t endMs = nowMs + 20000; nowMs < endMs; nowMs += 100)
		{
			bitrateAllocator.Distribute(1500, { std::addressof(share) }, { .nowMs = nowMs });
		}

		REQUIRE(getStoppedMs(1500) == 5000);
	}

	SECTION("climbing back along with reserved points takes bitrate that has lasted")
	{
		// Tells what the share and the webcam run at when the bitrate jumps from what
		// pays for the lowest point of each to what pays for everything, at the jump
		// and some time later.
		const auto distribute = [](size_t reservedOptions, int64_t rttMs) -> std::vector<int64_t>
		{
			RTC::BWE::BitrateAllocator bitrateAllocator;

			TestCandidate share("share", /*weight*/ 255, { 1000, 2000 });
			TestCandidate webcam("webcam", /*weight*/ 200, { 150, 600 });

			share.SetMaxPoint(1);
			share.SetReservedOptions(reservedOptions);
			webcam.SetMaxPoint(1);

			const std::vector<RTC::BWE::BitrateAllocator::Candidate*> candidates{ std::addressof(share),
			                                                                      std::addressof(webcam) };

			bitrateAllocator.Distribute(1150, candidates, { .nowMs = 0, .rttMs = 10 });
			bitrateAllocator.Distribute(5000, candidates, { .nowMs = 1000, .rttMs = rttMs });

			std::vector<int64_t> bitrates{ share.GetBitrate(), webcam.GetBitrate() };

			bitrateAllocator.Distribute(5000, candidates, { .nowMs = 2500, .rttMs = rttMs });
			bitrateAllocator.Distribute(5000, candidates, { .nowMs = 5000, .rttMs = rttMs });

			bitrates.push_back(share.GetBitrate());
			bitrates.push_back(webcam.GetBitrate());

			return bitrates;
		};

		// The webcam only waits while packets are queued.
		REQUIRE(distribute(2, /*rttMs*/ 50) == std::vector<int64_t>{ 1000, 600, 2000, 600 });
		REQUIRE(distribute(2, /*rttMs*/ 51) == std::vector<int64_t>{ 1000, 150, 2000, 600 });
		// And nobody waits when nothing is reserved.
		REQUIRE(distribute(0, /*rttMs*/ 51) == std::vector<int64_t>{ 2000, 600, 2000, 600 });
	}

	SECTION("retransmissions are paid for when they come from a queue")
	{
		const auto distribute = [](size_t reservedOptions, int64_t rttMs) -> int64_t
		{
			RTC::BWE::BitrateAllocator bitrateAllocator;

			TestCandidate share("share", /*weight*/ 255, { 1000, 2000 });

			share.SetMaxPoint(1);
			share.SetReservedOptions(reservedOptions);

			bitrateAllocator.Distribute(2000, { std::addressof(share) }, { .nowMs = 0, .rttMs = 10 });
			bitrateAllocator.Distribute(
			  2000,
			  { std::addressof(share) },
			  { .nowMs = 100, .rttMs = rttMs, .retransmissionBitrate = 1000 });

			return share.GetBitrate();
		};

		REQUIRE(distribute(2, /*rttMs*/ 50) == 2000);
		REQUIRE(distribute(2, /*rttMs*/ 51) == 1000);
		REQUIRE(distribute(0, /*rttMs*/ 51) == 2000);
	}

	SECTION("what it takes to send again counts the reserved points")
	{
		RTC::BWE::BitrateAllocator bitrateAllocator;

		TestCandidate share("share", /*weight*/ 255, { 1000, 2000 });
		TestCandidate webcam("webcam", /*weight*/ 200, { 500 });

		share.SetMaxPoint(1);
		share.SetReservedOptions(2);

		// The webcam only gets what both points of the share leave, and pays the
		// margin of climbing back: 2000 + 500 * 1.2.
		REQUIRE(
		  bitrateAllocator.Distribute(2100, { std::addressof(share), std::addressof(webcam) }) == 2600);
		REQUIRE(share.GetBitrate() == 2000);
		REQUIRE(webcam.GetBitrate() == 0);
	}
}
