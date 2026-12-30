#define MS_CLASS "RTC::BWE::BitrateAllocator"
// #define MS_LOG_DEV_LEVEL 3

#include "RTC/BWE/BitrateAllocator.hpp"
#include "Logger.hpp"
#include "RTC/BWE/BitrateUtils.hpp"

namespace RTC
{
	namespace BWE
	{
		/* Static. */

		// What a point above the one a candidate is running at costs on top of its
		// own price, which is what keeps a link hovering around that price from
		// having the candidate go up and down.
		static constexpr double HysteresisFactor{ 1.2 };

		/* Instance methods. */

		int64_t BitrateAllocator::Distribute(
		  int64_t availableBitrate, const std::vector<Candidate*>& candidates, const Downlink& downlink)
		{
			MS_TRACE();

			// Forget the candidates that went away.
			std::erase_if(
			  this->mapReservedStates,
			  [&candidates](const std::pair<std::string, ReservedState>& kv) -> bool
			  {
				  const auto& id = kv.first;

				  return std::ranges::none_of(
				    candidates,
				    [&id](const Candidate* candidate) -> bool
				    {
					    return candidate->GetBitrateAllocationId() == id;
				    });
			  });

			// Whoever wants bitrate, heaviest first and, within the same weight, by id,
			// so that the outcome of a round does not depend on where each one happens
			// to sit in the map of the caller.
			std::vector<Entry> entries;

			entries.reserve(candidates.size());

			int64_t totalWeight{ 0 };
			// What the cheapest point of every candidate takes.
			int64_t takenBitrate{ 0 };
			// What the candidates that have nothing to choose take.
			int64_t fixedBitrate{ 0 };
			bool isAnyReserved{ false };

			for (auto* candidate : candidates)
			{
				auto bitrateOptions = candidate->GetBitrateOptions();

				MS_ASSERT(!bitrateOptions.options.empty(), "candidate offers no point at all");

				// Everyone takes at least its cheapest point, which is the least it may
				// send and so is not up for discussion. For one that can move that is
				// the point of sending nothing, priced at zero, while one that cannot
				// takes what it is putting out off the top.
				takenBitrate += bitrateOptions.options.front().bitrate;

				// A candidate with a single point has nothing to bid for, so it does
				// not take part in the round beyond the price just subtracted. That is
				// a simple sender, of audio or of video, and a pipe one, since both
				// forward whole streams and have no layers to pick. And also one that
				// is paused or inactive for any other reason, whose one point is
				// priced at zero.
				if (bitrateOptions.options.size() == 1)
				{
					fixedBitrate += bitrateOptions.options.front().bitrate;

					// It has nothing to pay for right now, as happens with a still screen,
					// so it cannot be said that its lowest point does not fit.
					const auto it = this->mapReservedStates.find(candidate->GetBitrateAllocationId());

					if (it != this->mapReservedStates.end())
					{
						auto& state = it->second;

						state.unaffordableSinceMs.reset();
					}

					continue;
				}

				const uint8_t weight = candidate->GetBitrateWeight();

				if (weight > 0)
				{
					const size_t reservedOptions =
					  std::min(bitrateOptions.reservedOptions, bitrateOptions.options.size() - 1);

					entries.push_back(
					  Entry{ .candidate       = candidate,
						       .options         = std::move(bitrateOptions.options),
						       .currentOption   = bitrateOptions.currentOption,
						       .reservedOptions = reservedOptions });

					totalWeight += weight;
					isAnyReserved = isAnyReserved || reservedOptions > 0;
				}
			}

			const bool isQueued =
			  downlink.rttMs.has_value() &&
			  downlink.rttMs.value() >
			    this->recentMinRttMs.Update(downlink.rttMs.value(), downlink.nowMs) + QueuedRttMs;

			// Retransmissions take up the downlink too. Without a queue the losses are
			// not due to what is being sent, so sending less would not avoid them.
			if (isAnyReserved && isQueued)
			{
				availableBitrate = std::max<int64_t>(0, availableBitrate - downlink.retransmissionBitrate);
			}

			const int64_t steadyBitrate = this->recentMinBitrate.Update(availableBitrate, downlink.nowMs);

			if (isAnyReserved)
			{
				for (auto& entry : entries)
				{
					// Holding the others back makes less get delivered, which under loss
					// lowers the available bitrate even more, so it is only done when
					// there is a queue to drain.
					if (entry.reservedOptions > 0 || isQueued)
					{
						entry.unsteadyBitrate = availableBitrate - steadyBitrate;
					}
				}
			}

			// What cannot be moved may already be more than the downlink bears.
			availableBitrate = std::max<int64_t>(0, availableBitrate - takenBitrate);

			if (entries.empty())
			{
				return 0;
			}

			std::ranges::sort(
			  entries,
			  [](const Entry& a, const Entry& b) -> bool
			  {
				  if (a.candidate->GetBitrateWeight() != b.candidate->GetBitrateWeight())
				  {
					  return a.candidate->GetBitrateWeight() > b.candidate->GetBitrateWeight();
				  }
				  else
				  {
					  return a.candidate->GetBitrateAllocationId() < b.candidate->GetBitrateAllocationId();
				  }
			  });

			RotateWeightGroups(entries);

			availableBitrate = ClimbReserved(entries, availableBitrate, steadyBitrate, downlink.nowMs);

			// First round: one point each, in order, so that every candidate climbs
			// its first before anybody climbs a second. This is the floor every
			// candidate is entitled to, and giving more than one point here would
			// hand whoever goes first everything there is. Those with reserved points
			// already had their turn.
			for (auto& entry : entries)
			{
				if (entry.reservedOptions == 0 && CanClimb(entry, availableBitrate))
				{
					availableBitrate -= GetClimbBitrate(entry);

					entry.option++;
				}
			}

			// Later rounds: what is left is split by weight, so that twice the weight
			// is twice the share. What a candidate does not take stays for the next
			// round, since a share may be too small for any point of its own.
			while (availableBitrate > 0)
			{
				const int64_t bitrateBeforeRound = availableBitrate;

				for (auto& entry : entries)
				{
					// NOTE: Taken out of what the round started with and not out of what
					// is left right now, since otherwise the share of each one would be
					// smaller than the share of whoever went before it and the order
					// would decide the outcome. There is always enough left to cover it:
					// the shares are whole numbers, so they add up to no more than what
					// the round started with, and nobody takes more than its own.
					const int64_t share =
					  (bitrateBeforeRound * entry.candidate->GetBitrateWeight()) / totalWeight;

					availableBitrate -= ClimbWith(entry, share, availableBitrate);
				}

				if (availableBitrate == bitrateBeforeRound)
				{
					// Nobody could climb with its share. What is in the way may be the
					// share rather than the bitrate, since a share is a fraction of what
					// is left and the price of a point is not, so what is left is offered
					// whole before giving up. Otherwise bitrate would sit unused while
					// someone could have taken it.
					for (auto& entry : entries)
					{
						availableBitrate -= ClimbWith(entry, availableBitrate, availableBitrate);
					}

					// Not even that moved anything, so no further round will.
					if (availableBitrate == bitrateBeforeRound)
					{
						break;
					}
				}
			}

			// Nothing is committed until the whole round is over, since a candidate may
			// climb more than one point and applying each climb on its own would switch
			// layers on the way to the same place.
			for (const auto& entry : entries)
			{
				if (!entry.currentOption.has_value() || entry.currentOption.value() != entry.option)
				{
					entry.candidate->SetBitrateOption(entry.options.at(entry.option));
				}
			}

			this->numDistributions++;

			return GetResumeBitrate(entries, fixedBitrate);
		}

		int64_t BitrateAllocator::GetResumeBitrate(const std::vector<Entry>& entries, int64_t fixedBitrate)
		{
			MS_TRACE();

			int64_t resumeBitrate{ fixedBitrate };
			bool isAnyDropped{ false };

			for (const auto& entry : entries)
			{
				const int64_t firstBitrate = entry.options.at(1).bitrate;

				if (entry.option > 0)
				{
					// The dropped ones only get what the reserved points leave.
					resumeBitrate += entry.reservedOptions > 0 ? entry.options.at(entry.reservedOptions).bitrate
					                                           : firstBitrate;
				}
				else
				{
					// It is now running at nothing, so coming back costs the margin too.
					resumeBitrate += BitrateUtils::ApplyBitrateFactor(firstBitrate, HysteresisFactor);
					isAnyDropped = true;
				}
			}

			return isAnyDropped ? resumeBitrate : 0;
		}

		int64_t BitrateAllocator::ClimbReserved(
		  std::vector<Entry>& entries, int64_t availableBitrate, int64_t steadyBitrate, int64_t nowMs)
		{
			MS_TRACE();

			for (auto& entry : entries)
			{
				if (entry.reservedOptions == 0)
				{
					continue;
				}

				if (UpdateReservedState(entry, availableBitrate, steadyBitrate, nowMs))
				{
					availableBitrate = std::max<int64_t>(0, availableBitrate - GetClimbBitrate(entry));

					entry.option++;

					continue;
				}

				while (entry.option < entry.reservedOptions && CanClimb(entry, availableBitrate))
				{
					availableBitrate -= GetClimbBitrate(entry);

					entry.option++;
				}
			}

			return availableBitrate;
		}

		bool BitrateAllocator::UpdateReservedState(
		  Entry& entry, int64_t availableBitrate, int64_t steadyBitrate, int64_t nowMs)
		{
			MS_TRACE();

			auto& state          = this->mapReservedStates[entry.candidate->GetBitrateAllocationId()];
			const bool isSending = entry.currentOption.value_or(0) > 0;
			const bool isStopped = entry.currentOption.has_value() && !isSending;

			// Plenty of bitrate means that the downlink has recovered, so there is no
			// need to wait.
			const bool isPlenty =
			  std::min(availableBitrate, steadyBitrate) >= 2 * entry.options.at(1).bitrate;

			if (isStopped && nowMs < state.resumeNotBeforeMs && !isPlenty)
			{
				entry.isHeldBack = true;

				return false;
			}

			if (CanClimb(entry, availableBitrate))
			{
				state.unaffordableSinceMs.reset();

				if (isStopped)
				{
					state.resumedAtMs = nowMs;
				}

				return false;
			}

			if (!isSending)
			{
				return false;
			}

			if (!state.unaffordableSinceMs.has_value())
			{
				state.unaffordableSinceMs = nowMs;
			}

			if (nowMs - state.unaffordableSinceMs.value() < ReservedStopDelayMs)
			{
				return true;
			}

			const bool isShortLived =
			  state.resumedAtMs.has_value() && nowMs - state.resumedAtMs.value() < ShortLivedResumeMs;

			state.unaffordableSinceMs.reset();
			state.resumeDelayMs =
			  isShortLived ? std::min(state.resumeDelayMs * 2, MaxResumeDelayMs) : MinResumeDelayMs;
			state.resumeNotBeforeMs = nowMs + state.resumeDelayMs;

			return false;
		}

		bool BitrateAllocator::CanClimb(const Entry& entry, int64_t availableBitrate)
		{
			MS_TRACE();

			if (entry.isHeldBack)
			{
				return false;
			}

			return GetClimbBitrate(entry) <=
			       availableBitrate - (IsClimbingBack(entry) ? entry.unsteadyBitrate : 0);
		}

		int64_t BitrateAllocator::ClimbWith(Entry& entry, int64_t bitrate, int64_t availableBitrate)
		{
			MS_TRACE();

			int64_t takenBitrate{ 0 };

			// A candidate may climb more than one point with what it is offered, and
			// may climb one that costs nothing or gives bitrate back.
			while (entry.option + 1 < entry.options.size())
			{
				const int64_t climbBitrate = GetClimbBitrate(entry);

				if (climbBitrate > bitrate - takenBitrate || !CanClimb(entry, availableBitrate - takenBitrate))
				{
					break;
				}

				takenBitrate += climbBitrate;

				entry.option++;
			}

			return takenBitrate;
		}

		int64_t BitrateAllocator::GetClimbBitrate(const Entry& entry)
		{
			MS_TRACE();

			MS_ASSERT(entry.option + 1 < entry.options.size(), "no point above the one being held");

			const int64_t heldBitrate = entry.options.at(entry.option).bitrate;
			const int64_t nextBitrate = entry.options.at(entry.option + 1).bitrate;

			const int64_t requiredBitrate =
			  IsClimbingBack(entry) ? BitrateUtils::ApplyBitrateFactor(nextBitrate, HysteresisFactor)
				                      : nextBitrate;

			return requiredBitrate - heldBitrate;
		}

		bool BitrateAllocator::IsClimbingBack(const Entry& entry)
		{
			MS_TRACE();

			// A candidate that has never been given a point is not climbing back to
			// anything, so it pays the price and no more.
			return entry.currentOption.has_value() && entry.option + 1 > entry.currentOption.value();
		}

		int64_t BitrateAllocator::RecentMin::Update(int64_t value, int64_t nowMs)
		{
			MS_TRACE();

			if (!this->periodStartMs.has_value())
			{
				this->periodStartMs = nowMs;
				this->min           = value;
				this->previousMin   = value;
			}
			else if (nowMs - this->periodStartMs.value() >= this->periodMs)
			{
				this->periodStartMs = nowMs;
				this->previousMin   = this->min;
				this->min           = value;
			}

			this->min = std::min(this->min, value);

			return std::min(this->min, this->previousMin);
		}

		void BitrateAllocator::RotateWeightGroups(std::vector<Entry>& entries) const
		{
			MS_TRACE();

			// Within a group of equal weight the order is otherwise always the same,
			// so the first one would always be the one to get the point that nothing
			// left over could pay for. Each round starts the group one position
			// further along.
			auto groupBegin = entries.begin();

			while (groupBegin != entries.end())
			{
				const uint8_t weight = groupBegin->candidate->GetBitrateWeight();

				auto groupEnd = groupBegin;

				while (groupEnd != entries.end() && groupEnd->candidate->GetBitrateWeight() == weight)
				{
					++groupEnd;
				}

				const auto groupSize = static_cast<uint64_t>(std::distance(groupBegin, groupEnd));

				std::rotate(
				  groupBegin, groupBegin + static_cast<int64_t>(this->numDistributions % groupSize), groupEnd);

				groupBegin = groupEnd;
			}
		}
	} // namespace BWE
} // namespace RTC
