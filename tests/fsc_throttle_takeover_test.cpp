#include "fsc_throttle_takeover.h"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using Controller = fsc::ThrottleTakeover;
using Authority = Controller::Authority;
using Event = Controller::Event;
using Pair = Controller::Pair;
using namespace std::chrono_literals;

#define CHECK(expr) do {                                                          \
    if (!(expr)) {                                                                \
        std::cerr << __FILE__ << ':' << __LINE__ << ": " << #expr << '\n';          \
        std::exit(1);                                                             \
    }                                                                             \
} while (false)

bool near(float a, float b) {
    return std::fabs(a - b) <= 0.00001f;
}

struct Rig {
    Controller controller;
    Controller::Inputs in;

    Rig(Pair sim = {0.4f, 0.4f}, Pair hardware = {0.9f, 0.9f}) {
        in.connection = 1;
        in.connected = true;
        in.simOwned = true;
        in.forwardAvailable = true;
        in.authority = Authority::Armed;
        in.virtualLever = sim;
        in.actuator = sim;
        in.locked = true;
        in.deadband = 4;
        send(0, hardware[0]);
        send(1, hardware[1]);
        CHECK(!tick().suppressLegacy);
    }

    void send(std::size_t channel, float position) {
        in.lever[channel] = {static_cast<int>(std::lround(200 * position)),
                            in.lever[channel].sequence + 1, position};
    }

    Controller::Outputs tick(std::chrono::milliseconds elapsed = 20ms, int cycles = 1) {
        in.now += elapsed;
        in.cycle += cycles;
        const auto out = controller.update(in);
        if (out.actuator) {
            in.actuator = out.actuator;
        }
        return out;
    }

    Controller::Outputs start(float left) {
        in.authority = Authority::Off;
        send(0, left);
        return tick();
    }

    Controller::Outputs unlock() {
        in.locked = false;
        auto out = tick();
        CHECK(out.event == Event::Released);
        CHECK(out.axis == out.actuator);
        return out;
    }
};

void noOutput(const Controller::Outputs& out) {
    CHECK(!out.axis && !out.actuator);
}

void kpdxPullAndIdle() {
    Rig r({0.400146f, 0.400146f}, {0.986014f, 0.979021f});
    const auto request = r.start(0.86f);
    CHECK(request.event == Event::Align && request.axis && !request.actuator);
    const auto release = r.unlock();
    CHECK(near((*release.actuator)[0], 0.400146f));
    const auto step = r.tick();
    CHECK(near((*step.actuator)[0], 0.360146f));
    CHECK(near((*step.actuator)[1], 0.400146f));

    r.send(0, 0);
    for (int i = 0; i < 12; ++i) {
        const float last = (*r.in.actuator)[0];
        const auto out = r.tick();
        CHECK((*out.actuator)[0] <= last);
        CHECK(last - (*out.actuator)[0] <= 0.04001f);
        CHECK(near((*out.actuator)[1], 0.400146f));
    }
    CHECK((*r.in.actuator)[0] == 0);
}

void lgmtPushAndStaggered() {
    Rig r({0.329323f, 0.41f}, {0.223776f, 0.244755f});
    CHECK(r.start(0.265734f).event == Event::Align);
    const auto release = r.unlock();
    CHECK(near((*release.actuator)[0], 0.329323f) && near((*release.actuator)[1], 0.41f));
    const auto first = r.tick();
    CHECK((*first.actuator)[0] > 0.329323f && near((*first.actuator)[1], 0.41f));
    r.tick(300ms);
    r.send(1, 0.30f);
    const auto second = r.tick();
    CHECK(near((*second.actuator)[0], 0.371281f));
    CHECK(near((*second.actuator)[1], 0.45f));
}

void pasiNormalCapture() {
    Rig r({0.312674f, 0.312674f}, {0.986014f, 1.0f});
    r.in.authority = Authority::Off;
    r.send(0, 0.328671f);
    r.send(1, 0.328671f);
    CHECK(r.tick().event == Event::Align);
    r.unlock();
    const auto held = r.tick();
    CHECK((*held.actuator == Pair{0.312674f, 0.312674f}));
    r.send(0, 0.37f);
    r.send(1, 0.38f);
    const auto manual = r.tick();
    CHECK((*manual.actuator)[0] > 0.312674f && (*manual.actuator)[1] > 0.312674f);
}

void alreadyUnlockedAndFastCrossings() {
    Rig r({0.4f, 0.6f}, {0.8f, 0.2f});
    r.in.locked = false;
    r.in.authority = Authority::Off;
    r.send(0, 0.2f);
    r.send(1, 0.8f);
    const auto release = r.tick();
    CHECK(release.event == Event::Released);
    CHECK((*release.actuator == Pair{0.4f, 0.6f}));
    for (int i = 0; i < 8; ++i) {
        r.tick();
    }
    CHECK((*r.in.actuator == Pair{0.2f, 0.8f}));
}

void latestLegAndReverseWithBacklog() {
    Rig r({0.4f, 0.6f}, {0.2f, 0.4f});
    CHECK(r.start(0.9f).event == Event::Align);
    r.send(0, 0.83f);
    r.unlock();
    CHECK((*r.tick().actuator)[0] < 0.4f);

    r.send(0, 1);
    CHECK((*r.tick().actuator)[0] > 0.36f);
    const float prior = (*r.in.actuator)[0];
    r.send(0, 0.95f);
    const auto reversed = r.tick();
    CHECK((*reversed.actuator)[0] < prior);
    CHECK(near((*reversed.actuator)[1], 0.6f));
}

void slewAndPairedFilter() {
    Rig r({0.4f, 0.6f}, {0.5f, 0.4f});
    r.in.smoothMs = 0;
    r.in.syncBand = 0.03f;
    r.in.authority = Authority::Off;
    r.send(0, 0);
    r.send(1, 1);
    CHECK(r.tick().event == Event::Align);
    r.unlock();
    CHECK(near((*r.tick(500ms).actuator)[0], 0.36f));
    CHECK(near((*r.tick(5ms).actuator)[0], 0.35f));
    bool paired = false;
    for (int i = 0; i < 20; ++i) {
        paired = (r.tick().event == Event::Paired) || paired;
    }
    CHECK(paired && (*r.in.actuator == Pair{0, 1}));
    r.send(0, 0.79f);
    r.send(1, 0.81f);
    CHECK(near((*r.tick().actuator)[0], 0.04f));
    CHECK(near((*r.in.actuator)[1], 0.96f));
    for (int i = 0; i < 24; ++i) {
        r.tick();
    }
    CHECK(near((*r.in.actuator)[0], 0.8f) && near((*r.in.actuator)[1], 0.8f));

    r.in.smoothMs = 100;
    r.send(0, 0.85f);
    r.send(1, 0.85f);
    const auto filtered = r.tick();
    CHECK((*filtered.actuator)[0] > 0.8f && (*filtered.actuator)[0] < 0.81f);
}

void intentOnlyFromFreshQualifiedMovement() {
    Rig r;
    r.send(0, 0.3f);
    CHECK(!r.tick().suppressLegacy);  // Pre-OFF movement is not retained.
    r.in.authority = Authority::Off;
    noOutput(r.tick());
    r.send(0, 0.31f);
    noOutput(r.tick());
    r.send(0, 0.32f);
    noOutput(r.tick());
    r.send(0, 0.33f);
    CHECK(r.tick().event == Event::Align);  // Cumulative, not per packet.
}

void noJumpOnAlreadyPeggedOtherLever() {
    Rig r({0.4f, 0.5f}, {0.9f, 1});
    CHECK(r.start(0.8f).event == Event::Align);
    r.unlock();
    r.send(1, 1);  // Another packet at the existing stop.
    CHECK(near((*r.tick().actuator)[1], 0.5f));
}

void finalCountsReachStopWithoutCreatingIntent() {
    Rig r({0.4f, 0.5f}, {0.90f, 0.99f});
    CHECK(r.start(0.985f).event == Event::Align);
    r.send(1, 1);
    CHECK(!r.tick().actuator);
    r.unlock();
    r.send(0, 1);
    for (int i = 0; i < 20; ++i) {
        r.tick();
    }
    CHECK((*r.in.actuator == Pair{1.0f, 0.5f}));
}

void probeOrderDuplicateCyclesAndTimeout() {
    Rig r({0.4f, 0.6f}, {0.2f, 0.2f});
    r.in.authority = Authority::Off;
    r.send(1, 0.3f);
    const auto align = r.tick();
    CHECK(align.event == Event::Align && (*align.axis == Pair{0.4f, 0.6f}) && !align.actuator);
    noOutput(r.tick(5ms, 0));
    CHECK(r.tick().axis);
    const auto idle = r.tick();
    CHECK(idle.event == Event::IdleProbe && (*idle.axis == Pair{0, 0.6f}) && !idle.actuator);
    CHECK(r.tick().axis);
    const auto alt = r.tick();
    CHECK(alt.event == Event::AlternateProbe && (*alt.axis == Pair{0.25f, 0.6f}) && !alt.actuator);
    CHECK(r.tick().axis);
    noOutput(r.tick());
    CHECK(r.tick(750ms).event == Event::Timeout);
    noOutput(r.tick());
    r.in.locked = false;
    noOutput(r.tick());  // Late acknowledgement is not manual intent.
    r.send(1, 0.4f);
    CHECK(r.tick().event == Event::Released);
}

void rearmOrModeChangeDuringAnyPhase() {
    for (int phase = 0; phase < 4; ++phase) {
        for (const auto authority : {Authority::Armed, Authority::ModeActive, Authority::Unknown}) {
            Rig r;
            CHECK(r.start(0.7f).event == Event::Align);
            if (phase == 3) {
                r.unlock();
                CHECK(r.tick().actuator);
            } else {
                for (int n = 0; n < phase * 2; ++n) {
                    CHECK(r.tick().axis);
                }
            }
            r.in.authority = authority;
            r.send(0, 0.35f);
            const auto cancelled = r.tick();
            noOutput(cancelled);
            CHECK(cancelled.event == Event::Cancelled && cancelled.suppressLegacy);
            r.in.authority = Authority::Off;
            noOutput(r.tick());
        }
    }
}

void lifecycleAndFeedbackFailures() {
    for (int cause = 0; cause < 8; ++cause) {
        Rig r;
        CHECK(r.start(0.7f).event == Event::Align);
        r.unlock();
        switch (cause) {
            case 0: r.controller.reset(); break;
            case 1: ++r.in.connection; break;
            case 2: r.in.connected = false; break;
            case 3: r.in.forwardAvailable = false; break; // e.g. Reverse, CFY or native assignment
            case 4: r.in.locked.reset(); break;
            case 5: r.in.actuator.reset(); break; // Short array read.
            case 6: (*r.in.virtualLever)[0] = std::numeric_limits<float>::quiet_NaN(); break;
            case 7: r.in.locked = true; break;
        }
        const auto cancelled = r.tick();
        noOutput(cancelled);
        CHECK(cancelled.event == Event::Cancelled && cancelled.suppressLegacy);
        noOutput(r.tick());
    }
}

void armedAndOutsideSimOwnershipStayLegacy() {
    Rig r;
    r.send(0, 0.3f);
    const auto armed = r.tick();
    CHECK(!armed.suppressLegacy);
    noOutput(armed);
    r.in.authority = Authority::Off;
    r.in.simOwned = false;
    r.in.locked = false;
    r.send(0, 0.5f);
    const auto outside = r.tick();
    CHECK(!outside.suppressLegacy);
    noOutput(outside);
}

// Model only the existing manual lock decision, not X-Plane's actuator behavior.
struct ZiboLock {
    bool lockSetting;
    bool syncSetting;
    float noise;
    Pair oldAxis;
    Pair virtualLever;
    std::array<int, 2> side;
    bool locked = true;

    void consume(Pair axis) {
        if (!locked) return;
        bool changed = false;
        for (std::size_t i = 0; i < 2; ++i) {
            const float delta = std::fabs(axis[i] - oldAxis[i]);
            changed |= delta >= noise || (lockSetting && axis[i] <= noise && delta <= noise);
        }
        if (!changed) return;
        if (!lockSetting || !syncSetting) {
            locked = false;
            return;
        }
        for (std::size_t i = 0; i < 2; ++i) {
            if (side[i] == 0) side[i] = axis[i] > virtualLever[i] ? 1 : 2;
            if ((side[i] == 1 && axis[i] <= virtualLever[i]) ||
                (side[i] == 2 && axis[i] >= virtualLever[i])) {
                locked = false;
            }
        }
    }
};

void ziboLockMatrix() {
    int total = 0;
    constexpr std::array<float, 5> reference{0.0f, 0.125f, 0.329323f, 0.400146f, 1.0f};
    for (const bool lock : {false, true}) for (const bool sync : {false, true})
    for (const float noise : {0.0f, 0.01f, 0.10f})
    for (const float x : reference) for (const float y : reference)
    for (const float prevX : reference) for (const float prevY : reference)
    for (const int side1 : {0, 1, 2}) for (const int side2 : {0, 1, 2})
    for (const int requester : {0, 1}) for (const bool deferred : {false, true}) {
        const Pair initial{x, y};
        Rig r(initial);
        ZiboLock zibo{lock, sync, noise, {prevX, prevY}, initial, {side1, side2}};
        r.in.authority = Authority::Off;
        r.send(requester, 0.5f);
        std::optional<Pair> previousProbe;
        bool released = false;
        for (int cycle = 0; cycle <= 6; ++cycle) {
            r.in.locked = zibo.locked;
            const auto out = r.tick(50ms);
            if (out.actuator) {
                CHECK(!zibo.locked && out.event == Event::Released && *out.actuator == initial);
                released = true;
                break;
            }
            if (deferred && previousProbe) {
                zibo.consume(*previousProbe);
            }
            if (!deferred && out.axis) {
                zibo.consume(*out.axis);
            }
            previousProbe = out.axis;
        }
        CHECK(released);
        ++total;
    }
    std::cout << total << " Zibo lock scenarios passed\n";
}

} // namespace

int main() {
    kpdxPullAndIdle();
    lgmtPushAndStaggered();
    pasiNormalCapture();
    alreadyUnlockedAndFastCrossings();
    latestLegAndReverseWithBacklog();
    slewAndPairedFilter();
    intentOnlyFromFreshQualifiedMovement();
    noJumpOnAlreadyPeggedOtherLever();
    finalCountsReachStopWithoutCreatingIntent();
    probeOrderDuplicateCyclesAndTimeout();
    rearmOrModeChangeDuringAnyPhase();
    lifecycleAndFeedbackFailures();
    armedAndOutsideSimOwnershipStayLegacy();
    ziboLockMatrix();
    std::cout << "14 throttle takeover test groups passed\n";
}
