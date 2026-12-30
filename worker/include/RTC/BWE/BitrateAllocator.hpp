#ifndef MS_RTC_BWE_BITRATE_ALLOCATOR_HPP
#define MS_RTC_BWE_BITRATE_ALLOCATOR_HPP

#include "common.hpp"
#include "RTC/ConsumerTypes.hpp"
#include <ankerl/unordered_dense.h>
#include <string>
#include <vector>

namespace RTC
{
	namespace BWE
	{
		/**
		 * Shares the available downlink bitrate out among the candidates that can
		 * use it.
		 *
		 * @remarks
		 * - What a candidate may send is not a continuous range but a handful of
		 *   operating points, since it forwards what somebody else encoded: one
		 *   combination of layers, at whatever that combination costs. So a
		 *   candidate offers the points it may run at with their price and this
		 *   picks one for each.
		 * - Not every candidate has any choice: audio, pipe and a sender of a
		 *   single stream offer the single point they are running at, which is
		 *   taken off the top and never bid for, since it takes up the downlink
		 *   just the same.
		 * - Climbing to a point above the one a candidate is running at costs more
		 *   than the point is worth, so that a link hovering around a price does
		 *   not have it going up and down. Dropping to a lower one costs just its
		 *   price.
		 * - A candidate may reserve its lowest points, which are then paid for
		 *   before anybody else is given anything. Climbing back in such a round
		 *   counts only on bitrate that has lasted, and a candidate with reserved
		 *   points is not left sending nothing until its lowest point has not fit
		 *   for a while, since both stopping and starting again are expensive.
		 */
		class BitrateAllocator
		{
		public:
			/**
			 * Climbing back in a round with reserved points counts only on the lowest
			 * bitrate of this period and the one before (ms).
			 */
			static constexpr int64_t SteadyBitratePeriodMs{ 2500 };
			/**
			 * The round trip time with empty queues is the lowest one of this period
			 * and the one before (ms).
			 */
			static constexpr int64_t MinRttPeriodMs{ 30000 };
			/**
			 * How far above the lowest round trip time it has to be to tell that
			 * packets are waiting in a queue (ms).
			 */
			static constexpr int64_t QueuedRttMs{ 40 };
			/**
			 * How long the lowest point of a candidate with reserved ones must not fit
			 * before it is left sending nothing (ms).
			 *
			 * @remarks
			 * - Longer than what a single key frame raises the measured price of that
			 *   point for.
			 */
			static constexpr int64_t ReservedStopDelayMs{ 4000 };
			/**
			 * How long it then waits before sending again (ms), which doubles up to
			 * the maximum every time sending again was short lived.
			 */
			static constexpr int64_t MinResumeDelayMs{ 5000 };
			static constexpr int64_t MaxResumeDelayMs{ 40000 };
			/**
			 * Sending again for less than this is short lived (ms).
			 */
			static constexpr int64_t ShortLivedResumeMs{ 20000 };

		public:
			/**
			 * Whoever may be given bitrate.
			 */
			class Candidate
			{
			public:
				/**
				 * One of the points a candidate may run at.
				 */
				struct BitrateOption
				{
					/**
					 * What running at it costs (bps).
					 */
					int64_t bitrate{ 0 };
					/**
					 * Layers the candidate runs at in it, both -1 for none at all.
					 *
					 * @remarks
					 * - Never looked at here, just handed back to the candidate when
					 *   this is the point it is given. A candidate with a single point
					 *   leaves it alone, since it is never given any point back.
					 */
					RTC::ConsumerTypes::VideoLayers layers;
				};

				/**
				 * The points a candidate may run at and which of them it is running
				 * at now.
				 */
				struct BitrateOptions
				{
					/**
					 * The points, least preferred first, which is normally cheapest
					 * first too. Never empty: a candidate with nothing to choose offers
					 * the single point it is running at.
					 *
					 * @remarks
					 * - Not sending anything is one of them, priced at zero, whenever
					 *   the candidate may be left silent.
					 */
					std::vector<BitrateOption> options;
					/**
					 * Which of them it is running at, or no value while it has never
					 * been given one.
					 *
					 * @remarks
					 * - A candidate that was dropped to sending nothing is running at
					 *   that point rather than at none, which is what keeps it from
					 *   climbing back without the margin a fresh one does not pay.
					 */
					std::optional<size_t> currentOption;
					/**
					 * How many points above the first one are paid for before anybody
					 * else is given anything.
					 *
					 * @remarks
					 * - It is given as many of them as the bitrate pays for, so it still
					 *   runs at a lower one when they do not all fit.
					 */
					size_t reservedOptions{ 0 };
				};

				virtual ~Candidate() = default;

			public:
				/**
				 * Tells one candidate from another, so that a round is reproducible
				 * rather than ordered by wherever they happen to sit in a map.
				 */
				virtual const std::string& GetBitrateAllocationId() const = 0;

				/**
				 * How much of what is left over this one gets relative to the others.
				 * Twice the weight is twice the share of what the first round did not
				 * take.
				 *
				 * @returns Zero if it wants nothing, in which case it is left out of
				 *   the round.
				 */
				virtual uint8_t GetBitrateWeight() const = 0;

				/**
				 * The points this one may run at right now, which change as the layers
				 * of what it forwards come and go.
				 *
				 * @remarks
				 * - Not sending at all is a point like any other, priced at zero,
				 *   which is what tells a candidate that was dropped to nothing from
				 *   one that has never been given anything.
				 */
				virtual BitrateOptions GetBitrateOptions() const = 0;

				/**
				 * Run at the given point from now on.
				 *
				 * @remarks
				 * - Only called once the whole round is over, only when the point is
				 *   not the one it was already running at, and never on a candidate
				 *   that offered a single point.
				 */
				virtual void SetBitrateOption(const BitrateOption& option) = 0;
			};

			/**
			 * What is known about the downlink besides its available bitrate.
			 *
			 * @remarks
			 * - It only makes a difference while a candidate reserves points.
			 */
			struct Downlink
			{
				/**
				 * Current time (ms).
				 */
				int64_t nowMs;
				/**
				 * Latest round trip time, or no value while there is none (ms).
				 */
				std::optional<int64_t> rttMs;
				/**
				 * What retransmitting lost packets takes (bps).
				 */
				int64_t retransmissionBitrate;
			};

		public:
			/**
			 * Give `availableBitrate` out among the candidates that want it.
			 *
			 * @remarks
			 * - The candidates are given on each call rather than kept, so that a
			 *   candidate that goes away needs no unregistering anywhere.
			 * - Every candidate is given, with points to choose from or without.
			 *   What the ones without offer is taken off `availableBitrate` first,
			 *   so the caller has nothing to work out beforehand.
			 * - No candidate may be destroyed while this runs, since the rest are
			 *   held as plain pointers across the calls made into each one.
			 *
			 * @returns The bitrate that would let every candidate run at least at the
			 *   first point that sends something, those that are sending at all their
			 *   reserved points, or zero when none of them was left
			 *   sending nothing.
			 */
			int64_t Distribute(
			  int64_t availableBitrate,
			  const std::vector<Candidate*>& candidates,
			  const Downlink& downlink = {});

		private:
			/**
			 * A candidate taking part in a round, along with the points it offered
			 * and the one it has been given so far.
			 */
			struct Entry
			{
				Candidate* candidate{ nullptr };
				std::vector<Candidate::BitrateOption> options;
				std::optional<size_t> currentOption;
				size_t reservedOptions{ 0 };
				size_t option{ 0 };
				/**
				 * Part of the available bitrate that has not lasted long enough for
				 * this candidate to climb back with it.
				 */
				int64_t unsteadyBitrate{ 0 };
				/**
				 * Whether it has to wait before sending again.
				 */
				bool isHeldBack{ false };
			};

			/**
			 * What is remembered between rounds of a candidate with reserved points.
			 */
			struct ReservedState
			{
				/**
				 * Since when its lowest point does not fit, or no value if it fits.
				 */
				std::optional<int64_t> unaffordableSinceMs;
				/**
				 * When it last started sending again.
				 */
				std::optional<int64_t> resumedAtMs;
				/**
				 * How long it had to wait the last time it was left sending nothing.
				 */
				int64_t resumeDelayMs{ 0 };
				/**
				 * Not to send again before this instant.
				 */
				int64_t resumeNotBeforeMs{ 0 };
			};

			/**
			 * Lowest of the latest values given to it.
			 *
			 * @remarks
			 * - It covers between one and two periods, since it keeps the lowest
			 *   value of the current period and the one of the period before.
			 */
			class RecentMin
			{
			public:
				explicit RecentMin(int64_t periodMs) : periodMs(periodMs)
				{
				}

			public:
				/**
				 * Take a value and tell the lowest of the latest ones, it included.
				 */
				int64_t Update(int64_t value, int64_t nowMs);

			private:
				const int64_t periodMs;
				std::optional<int64_t> periodStartMs;
				int64_t min{ 0 };
				int64_t previousMin{ 0 };
			};

		private:
			/**
			 * Climb the candidates with reserved points as many of them as the given
			 * bitrate pays for, heaviest candidate first, and tell how much of it is
			 * left.
			 */
			int64_t ClimbReserved(
			  std::vector<Entry>& entries, int64_t availableBitrate, int64_t steadyBitrate, int64_t nowMs);

			/**
			 * Decide whether a candidate with reserved points may stop sending or
			 * start again, and hold it back if it has to wait for the latter.
			 *
			 * @returns Whether it must be given its lowest point even though it does
			 *   not fit.
			 */
			bool UpdateReservedState(
			  Entry& entry, int64_t availableBitrate, int64_t steadyBitrate, int64_t nowMs);

			/**
			 * Whether the given bitrate pays for the next point.
			 */
			static bool CanClimb(const Entry& entry, int64_t availableBitrate);

			/**
			 * Climb a candidate as many points as the given bitrate pays for and
			 * tell how much of it was spent.
			 *
			 * @param availableBitrate - All that is left, which `bitrate` is the part
			 *   offered to this candidate of.
			 */
			static int64_t ClimbWith(Entry& entry, int64_t bitrate, int64_t availableBitrate);

			/**
			 * What a candidate has to be given to climb from the point it holds to
			 * the one above it, including the margin that keeps it from climbing
			 * back the instant it is dropped.
			 *
			 * @returns Zero or less when the point above is no dearer than the one
			 *   being held, which happens because the prices are measured bitrates
			 *   and a layer may well be sending less than the one below it. Climbing
			 *   to it then gives bitrate back instead of taking any, so it happens
			 *   even with nothing left to give out.
			 */
			static int64_t GetClimbBitrate(const Entry& entry);

			/**
			 * Whether the next point is above the one the candidate is running at.
			 */
			static bool IsClimbingBack(const Entry& entry);

			/**
			 * What `Distribute()` answers, once every candidate holds its point.
			 */
			static int64_t GetResumeBitrate(const std::vector<Entry>& entries, int64_t fixedBitrate);

			/**
			 * Move the starting point of every group of equal weight one position
			 * further along than the previous round did.
			 */
			void RotateWeightGroups(std::vector<Entry>& entries) const;

		private:
			// Rounds run so far, which is what moves the starting point of every group
			// of equal weight so that the point nobody else could pay for does not
			// always fall to the same candidate.
			uint64_t numDistributions{ 0 };
			// What the downlink has steadily borne lately.
			RecentMin recentMinBitrate{ SteadyBitratePeriodMs };
			// Round trip time of the downlink with nothing waiting in its queues.
			RecentMin recentMinRttMs{ MinRttPeriodMs };
			// By candidate id.
			ankerl::unordered_dense::map<std::string, ReservedState> mapReservedStates;
		};
	} // namespace BWE
} // namespace RTC

#endif
