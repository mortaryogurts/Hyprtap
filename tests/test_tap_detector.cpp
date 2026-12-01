#include "../TapDetector.hpp"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace FourFingerTap;

static int g_failures = 0;

#define EXPECT(condition)                                                                                                                                                          \
    do {                                                                                                                                                                           \
        if (!(condition)) {                                                                                                                                                        \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                                                                                      \
            ++g_failures;                                                                                                                                                          \
        }                                                                                                                                                                          \
    } while (0)

static input_event event(uint16_t type, uint16_t code, int32_t value) {
    input_event result = {};
    result.type        = type;
    result.code        = code;
    result.value       = value;
    return result;
}

class CTestDevice {
  public:
    CTestDevice(int fingers = 4, int timeoutMs = 350, double movement = 0.03) {
        m_detector.initFromRanges(0, 1000, 0, 1000, 10);
        m_detector.setConfigProvider([=] {
            return STapConfig{
                .fingers           = fingers,
                .timeoutMs         = timeoutMs,
                .movementTolerance = movement,
            };
        });
        m_detector.setTapCallback([this] { ++m_taps; });
    }

    void fingerDown(int slot, int x, int y) {
        feed(event(EV_ABS, ABS_MT_SLOT, slot));
        feed(event(EV_ABS, ABS_MT_TRACKING_ID, slot + 1));
        feed(event(EV_ABS, ABS_MT_POSITION_X, x));
        feed(event(EV_ABS, ABS_MT_POSITION_Y, y));
    }

    void fingerMove(int slot, int x, int y) {
        feed(event(EV_ABS, ABS_MT_SLOT, slot));
        feed(event(EV_ABS, ABS_MT_POSITION_X, x));
        feed(event(EV_ABS, ABS_MT_POSITION_Y, y));
    }

    void fingerUp(int slot) {
        feed(event(EV_ABS, ABS_MT_SLOT, slot));
        feed(event(EV_ABS, ABS_MT_TRACKING_ID, -1));
    }

    void frame() {
        feed(event(EV_SYN, SYN_REPORT, 0));
    }

    void tap(int fingers) {
        for (int i = 0; i < fingers; ++i)
            fingerDown(i, 400 + i * 40, 500);
        frame();

        for (int i = 0; i < fingers; ++i)
            fingerUp(i);
        frame();
    }

    void feed(const input_event& input) {
        m_detector.handleEvent(input);
    }

    int taps() const {
        return m_taps;
    }

  private:
    CTapDetector m_detector;
    int          m_taps = 0;
};

static void testFourFingerTap() {
    CTestDevice device;
    device.tap(4);
    EXPECT(device.taps() == 1);
}

static void testOtherFingerCounts() {
    CTestDevice one;
    one.tap(1);
    EXPECT(one.taps() == 0);

    CTestDevice three;
    three.tap(3);
    EXPECT(three.taps() == 0);

    CTestDevice five;
    five.tap(5);
    EXPECT(five.taps() == 0);
}

static void testConsecutiveTaps() {
    CTestDevice device;
    device.tap(4);
    device.tap(4);
    EXPECT(device.taps() == 2);
}

static void testMovementCancelsTap() {
    CTestDevice device;

    for (int i = 0; i < 4; ++i)
        device.fingerDown(i, 400 + i * 40, 500);
    device.frame();

    device.fingerMove(0, 600, 500); // 20% of the axis range
    device.frame();

    for (int i = 0; i < 4; ++i)
        device.fingerUp(i);
    device.frame();

    EXPECT(device.taps() == 0);
}

static void testSmallJitterIsStillATap() {
    CTestDevice device;

    for (int i = 0; i < 4; ++i)
        device.fingerDown(i, 400 + i * 40, 500);
    device.frame();

    device.fingerMove(0, 420, 515); // 2% and 1.5%, below the 3% tolerance
    device.frame();

    for (int i = 0; i < 4; ++i)
        device.fingerUp(i);
    device.frame();

    EXPECT(device.taps() == 1);
}

static void testLongPressIsNotATap() {
    CTestDevice device(4, 10, 0.03);

    for (int i = 0; i < 4; ++i)
        device.fingerDown(i, 400 + i * 40, 500);
    device.frame();

    std::this_thread::sleep_for(std::chrono::milliseconds(25));

    for (int i = 0; i < 4; ++i)
        device.fingerUp(i);
    device.frame();

    EXPECT(device.taps() == 0);
}

static void testPhysicalClickCancelsTap() {
    CTestDevice device;

    for (int i = 0; i < 4; ++i)
        device.fingerDown(i, 400 + i * 40, 500);
    device.frame();

    device.feed(event(EV_KEY, BTN_LEFT, 1));
    device.feed(event(EV_KEY, BTN_LEFT, 0));
    device.frame();

    for (int i = 0; i < 4; ++i)
        device.fingerUp(i);
    device.frame();

    EXPECT(device.taps() == 0);
}

static void testSynDroppedResetsState() {
    CTestDevice device;

    for (int i = 0; i < 4; ++i)
        device.fingerDown(i, 400 + i * 40, 500);
    device.frame();

    device.feed(event(EV_SYN, SYN_DROPPED, 0));

    for (int i = 0; i < 4; ++i)
        device.fingerUp(i);
    device.frame();

    EXPECT(device.taps() == 0);

    device.tap(4);
    EXPECT(device.taps() == 1);
}

int main() {
    testFourFingerTap();
    testOtherFingerCounts();
    testConsecutiveTaps();
    testMovementCancelsTap();
    testSmallJitterIsStillATap();
    testLongPressIsNotATap();
    testPhysicalClickCancelsTap();
    testSynDroppedResetsState();

    if (g_failures != 0) {
        std::printf("%d test(s) failed\n", g_failures);
        return 1;
    }

    std::printf("all fourfinger-tap detector tests passed\n");
    return 0;
}
