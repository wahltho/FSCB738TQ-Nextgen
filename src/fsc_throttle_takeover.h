#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

namespace fsc {

class ThrottleTakeover {
public:
    using Clock = std::chrono::steady_clock;
    using Pair = std::array<float, 2>;
    enum class Authority { Unknown, Armed, Off, ModeActive };
    enum class Event { None, Align, IdleProbe, AlternateProbe, Released, Timeout, Cancelled, Paired };

    struct Sample {
        int raw = 0;
        uint64_t sequence = 0;
        float position = 0;
    };

    struct Inputs {
        Clock::time_point now{};
        int cycle = 0;
        uint64_t connection = 0;
        bool connected = false;
        bool simOwned = false;
        bool forwardAvailable = false;
        Authority authority = Authority::Unknown;
        std::optional<bool> locked;
        std::optional<Pair> virtualLever;
        std::optional<Pair> actuator;
        std::array<Sample, 2> lever{};
        int deadband = 1;
        int smoothMs = 0;
        float syncBand = 0;
    };

    struct Outputs {
        bool suppressLegacy = false;
        std::optional<Pair> axis;
        std::optional<Pair> actuator;
        Event event = Event::None;
    };

    void reset() {
        const bool suppress = suppressAfterReset_ || phase_ != Phase::Waiting;
        *this = ThrottleTakeover{};
        suppressAfterReset_ = suppress;
    }

    Outputs update(const Inputs& in) {
        const bool newConnection = connection_ != in.connection;
        const bool locked = in.locked.value_or(false);
        const bool simOwned = in.simOwned || locked;
        const bool off = in.authority == Authority::Off;
        const bool armed = in.authority == Authority::Armed;
        const bool ready = in.connected && in.forwardAvailable && in.locked &&
                           valid(in.virtualLever) && valid(in.actuator) &&
                           usable(in.lever[0]) && usable(in.lever[1]);
        const bool wasActive = phase_ != Phase::Waiting;
        const bool lockReasserted = locked && (phase_ == Phase::Manual || phase_ == Phase::Paired);

        if (newConnection || suppressAfterReset_ || !ready || !off || lockReasserted) {
            const bool cancelled = wasActive || suppressAfterReset_;
            const bool suppress = cancelled || (simOwned && !armed);
            phase_ = Phase::Waiting;
            suppressAfterReset_ = false;
            connection_ = in.connection;
            for (std::size_t i = 0; i < channel_.size(); ++i) {
                channel_[i] = Channel{};
                if (in.connected && usable(in.lever[i])) {
                    channel_[i].accepted = in.lever[i];
                }
            }
            return {suppress, {}, {}, cancelled ? Event::Cancelled : Event::None};
        }

        std::array<std::optional<Leg>, 2> moves;
        for (std::size_t i = 0; i < channel_.size(); ++i) {
            moves[i] = noteMovement(channel_[i], in.lever[i], std::max(1, in.deadband));
        }
        if (phase_ == Phase::Waiting) {
            if (!simOwned) {
                for (std::size_t i = 0; i < channel_.size(); ++i) {
                    channel_[i].accepted = in.lever[i];
                }
                return {};
            }
            if (!moves[0] && !moves[1]) {
                return {true, {}, {}, Event::None};
            }
            requester_ = moves[0] ? 0 : 1;
            phase_ = Phase::AwaitUnlock;
            deadline_ = in.now + std::chrono::milliseconds(750);
            probe_ = 0;
            frames_ = 0;
        }

        if (phase_ == Phase::AwaitUnlock) {
            for (std::size_t i = 0; i < channel_.size(); ++i) {
                if (moves[i]) {
                    auto& pending = channel_[i].pending;
                    if (pending && pending->direction() == moves[i]->direction()) {
                        pending->to = moves[i]->to;
                    } else {
                        pending = moves[i];
                    }
                }
            }
            if (in.now >= deadline_) {
                phase_ = Phase::Waiting;
                for (std::size_t i = 0; i < channel_.size(); ++i) {
                    channel_[i] = Channel{};
                    channel_[i].accepted = in.lever[i];
                }
                return {true, {}, {}, Event::Timeout};
            }
            if (!locked) {
                phase_ = Phase::Manual;
                lastOutput_ = in.now;
                for (std::size_t i = 0; i < channel_.size(); ++i) {
                    auto& ch = channel_[i];
                    ch.target = ch.emitted = (*in.actuator)[i];
                    if (ch.pending) {
                        applyLeg(ch, *ch.pending, true);
                        ch.pending.reset();
                    }
                }
                return {true, in.actuator, in.actuator, Event::Released};
            }
            if (frames_ != 0 && in.cycle == probeCycle_) {
                return {true, {}, {}, Event::None};
            }
            if (frames_ == 2) {
                ++probe_;
                frames_ = 0;
            }
            if (probe_ == 3) {
                return {true, {}, {}, Event::None};
            }
            Pair axis = *in.virtualLever;
            if (probe_ != 0) {
                axis[1 - requester_] = probe_ == 1 ? 0.0f : 0.25f;
            }
            constexpr std::array<Event, 3> events{Event::Align, Event::IdleProbe, Event::AlternateProbe};
            const Event event = frames_ == 0 ? events[probe_] : Event::None;
            probeCycle_ = in.cycle;
            ++frames_;
            return {true, axis, {}, event};
        }

        const float dt = std::max(0.0f, std::chrono::duration<float>(in.now - lastOutput_).count());
        lastOutput_ = in.now;
        Pair target{};
        if (phase_ == Phase::Paired) {
            const float tau = std::max(0, in.smoothMs) / 1000.0f;
            const float alpha = tau == 0 ? 1.0f : dt / (tau + dt);
            for (std::size_t i = 0; i < channel_.size(); ++i) {
                auto& ch = channel_[i];
                ch.target += alpha * (ch.accepted->position - ch.target);
                target[i] = ch.target;
            }
            if (in.syncBand > 0 && std::fabs(target[0] - target[1]) <= in.syncBand) {
                target.fill((target[0] + target[1]) * 0.5f);
            }
        } else {
            for (std::size_t i = 0; i < channel_.size(); ++i) {
                auto& ch = channel_[i];
                if (moves[i]) {
                    applyLeg(ch, *moves[i], ch.direction == 0);
                }
                target[i] = ch.target;
            }
        }

        const float step = std::min(0.04f, 2.0f * dt);
        Pair output{};
        for (std::size_t i = 0; i < channel_.size(); ++i) {
            auto& ch = channel_[i];
            const float delta = target[i] - ch.emitted;
            ch.emitted = std::fabs(delta) <= step ? target[i] : ch.emitted + std::copysign(step, delta);
            if (ch.reconciling && ch.emitted == ch.accepted->position) {
                ch.absolute = true;
            }
            output[i] = ch.emitted;
        }
        Event event = Event::None;
        if (phase_ == Phase::Manual && channel_[0].absolute && channel_[1].absolute) {
            phase_ = Phase::Paired;
            for (auto& ch : channel_) {
                ch.target = ch.emitted;
            }
            event = Event::Paired;
        }
        return {true, output, output, event};
    }

private:
    enum class Phase { Waiting, AwaitUnlock, Manual, Paired };
    struct Leg {
        float from;
        float to;
        int direction() const { return to > from ? 1 : -1; }
    };
    struct Channel {
        std::optional<Sample> accepted;
        uint64_t seenSequence = 0;
        std::optional<Leg> pending;
        float target = 0;
        float emitted = 0;
        int direction = 0;
        bool reconciling = false;
        bool absolute = false;
    };

    static bool validRatio(float value) {
        return std::isfinite(value) && value >= 0 && value <= 1;
    }
    static bool valid(const std::optional<Pair>& pair) {
        return pair && validRatio((*pair)[0]) && validRatio((*pair)[1]);
    }
    static bool usable(const Sample& sample) {
        return sample.sequence != 0 && validRatio(sample.position);
    }
    static std::optional<Leg> noteMovement(Channel& ch, const Sample& sample, int deadband) {
        if (!ch.accepted) {
            ch.accepted = sample;
        }
        if (sample.sequence == ch.seenSequence || sample.sequence == ch.accepted->sequence) {
            return {};
        }
        ch.seenSequence = sample.sequence;
        const int direction = ch.pending ? ch.pending->direction() : ch.direction;
        const bool finishingAtStop = (direction < 0 && sample.position == 0) ||
                                     (direction > 0 && sample.position == 1);
        if (sample.position == ch.accepted->position ||
            (!finishingAtStop && std::abs(sample.raw - ch.accepted->raw) <= deadband)) {
            return {};
        }
        const Leg leg{ch.accepted->position, sample.position};
        ch.accepted = sample;
        return leg;
    }
    static void applyLeg(Channel& ch, Leg leg, bool allowCapture) {
        constexpr float captureBand = 0.025f;
        const int direction = leg.direction();
        const bool reachesStop = (leg.to == 0 && direction < 0) || (leg.to == 1 && direction > 0);
        const bool crosses = (leg.from - ch.emitted) * direction <= 0 &&
                             (leg.to - ch.emitted) * direction >= 0;
        const bool reverses = ch.direction != 0 && ch.direction != direction;
        if (reachesStop || crosses ||
            ((ch.absolute || ch.reconciling) && (leg.to - ch.emitted) * direction >= 0)) {
            ch.target = leg.to;
            ch.reconciling = true;
            ch.absolute = ch.target == ch.emitted;
        } else {
            const bool captures = allowCapture && std::fabs(leg.from - ch.emitted) > captureBand &&
                                  std::fabs(leg.to - ch.emitted) <= captureBand;
            const float base = reverses ? ch.emitted : ch.target;
            ch.target = captures ? ch.emitted : std::clamp(base + (leg.to - leg.from), 0.0f, 1.0f);
            ch.reconciling = false;
            ch.absolute = false;
        }
        ch.direction = direction;
    }

    Phase phase_ = Phase::Waiting;
    std::array<Channel, 2> channel_{};
    uint64_t connection_ = 0;
    bool suppressAfterReset_ = false;
    std::size_t requester_ = 0;
    std::size_t probe_ = 0;
    int frames_ = 0;
    int probeCycle_ = 0;
    Clock::time_point deadline_{};
    Clock::time_point lastOutput_{};
};

}  // namespace fsc
