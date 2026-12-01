#include "TapDetector.hpp"

#include <sys/ioctl.h>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace FourFingerTap;

static bool isClickButton(uint32_t button) {
    switch (button) {
        case BTN_LEFT:
        case BTN_RIGHT:
        case BTN_MIDDLE:
        case BTN_SIDE:
        case BTN_EXTRA:
        case BTN_FORWARD:
        case BTN_BACK:
        case BTN_TASK: return true;
        default: return false;
    }
}

bool CTapDetector::initFromFd(int fd) {
    input_absinfo xInfo = {};
    input_absinfo yInfo = {};
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &xInfo) < 0 || xInfo.maximum <= xInfo.minimum)
        return false;
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &yInfo) < 0 || yInfo.maximum <= yInfo.minimum)
        return false;

    size_t slotCount = 16;
    input_absinfo slotInfo = {};
    if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slotInfo) >= 0 && slotInfo.maximum >= slotInfo.minimum)
        slotCount = static_cast<size_t>(slotInfo.maximum - slotInfo.minimum + 1);

    initFromRanges(xInfo.minimum, xInfo.maximum, yInfo.minimum, yInfo.maximum, slotCount);
    return true;
}

void CTapDetector::initFromRanges(double minX, double maxX, double minY, double maxY, size_t slotCount) {
    if (maxX <= minX || maxY <= minY)
        return;

    m_minX   = minX;
    m_scaleX = 1.0 / (maxX - minX);
    m_minY   = minY;
    m_scaleY = 1.0 / (maxY - minY);

    m_fingers.assign(std::clamp<size_t>(slotCount, 1, 64), SFinger{});
    reset();
}

void CTapDetector::setConfigProvider(ConfigProvider&& provider) {
    m_configProvider = std::move(provider);
}

void CTapDetector::setTapCallback(TapCallback&& callback) {
    m_tapCallback = std::move(callback);
}

void CTapDetector::reset() {
    for (size_t i = 0; i < m_fingers.size(); ++i)
        resetFinger(i);

    m_currentSlot   = 0;
    m_sequence      = false;
    m_maxFingers    = 0;
    m_hardwareClick = false;
}

void CTapDetector::handleEvent(const input_event& event) {
    if (event.type == EV_SYN) {
        if (event.code == SYN_REPORT)
            frame();
        else if (event.code == SYN_DROPPED)
            reset(); // We lost events: state can no longer be trusted.
        return;
    }

    if (event.type == EV_ABS) {
        handleAbsolute(event);
        return;
    }

    if (event.type == EV_KEY)
        handleKey(event);
}

void CTapDetector::handleAbsolute(const input_event& event) {
    if (m_fingers.empty())
        return;

    switch (event.code) {
        case ABS_MT_SLOT: {
            if (event.value < 0 || event.value >= 64)
                return;

            const auto SLOT = static_cast<size_t>(event.value);
            if (SLOT >= m_fingers.size())
                m_fingers.resize(SLOT + 1);

            m_currentSlot = SLOT;
            break;
        }
        case ABS_MT_TRACKING_ID: {
            if (event.value == -1) {
                m_fingers[m_currentSlot].down = false;
                break;
            }

            resetFinger(m_currentSlot);
            m_fingers[m_currentSlot].down = true;
            break;
        }
        case ABS_MT_POSITION_X: {
            auto& finger = m_fingers[m_currentSlot];
            if (!finger.down)
                return;

            const double X = (event.value - m_minX) * m_scaleX;
            if (!finger.haveX) {
                finger.originX = X;
                finger.haveX   = true;
                finger.maxDeltaX = 0.0;
            } else
                finger.maxDeltaX = std::max(finger.maxDeltaX, std::abs(X - finger.originX));
            break;
        }
        case ABS_MT_POSITION_Y: {
            auto& finger = m_fingers[m_currentSlot];
            if (!finger.down)
                return;

            const double Y = (event.value - m_minY) * m_scaleY;
            if (!finger.haveY) {
                finger.originY   = Y;
                finger.haveY     = true;
                finger.maxDeltaY = 0.0;
            } else
                finger.maxDeltaY = std::max(finger.maxDeltaY, std::abs(Y - finger.originY));
            break;
        }
        default: break;
    }
}

void CTapDetector::handleKey(const input_event& event) {
    // A physical click during the touch sequence is not a tap.
    if (event.value == 1 && isClickButton(event.code))
        m_hardwareClick = true;
}

void CTapDetector::frame() {
    const auto ACTIVE = activeFingers();

    if (!m_sequence) {
        if (ACTIVE == 0)
            return;

        m_sequence      = true;
        m_sequenceStart = std::chrono::steady_clock::now();
        m_maxFingers    = static_cast<int>(ACTIVE);
        m_hardwareClick = false;
        for (size_t i = 0; i < m_fingers.size(); ++i) {
            if (!m_fingers[i].down)
                resetFinger(i);
        }
        return;
    }

    m_maxFingers = std::max(m_maxFingers, static_cast<int>(ACTIVE));
    if (ACTIVE != 0)
        return;

    evaluate();

    m_sequence      = false;
    m_maxFingers    = 0;
    m_hardwareClick = false;
    for (size_t i = 0; i < m_fingers.size(); ++i)
        resetFinger(i);
}

void CTapDetector::evaluate() {
    const auto CONFIG = m_configProvider ? m_configProvider() : STapConfig{};

    if (m_maxFingers != CONFIG.fingers)
        return;
    if (m_hardwareClick)
        return;

    const auto ELAPSED_MS = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_sequenceStart).count();
    if (ELAPSED_MS > CONFIG.timeoutMs)
        return;

    for (const auto& finger : m_fingers) {
        if (!finger.haveX && !finger.haveY)
            continue;

        if (finger.maxDeltaX > CONFIG.movementTolerance || finger.maxDeltaY > CONFIG.movementTolerance)
            return;
    }

    if (m_tapCallback)
        m_tapCallback();
}

void CTapDetector::resetFinger(size_t slot) {
    m_fingers[slot] = SFinger{};
}

size_t CTapDetector::activeFingers() const {
    return std::ranges::count_if(m_fingers, [](const auto& finger) { return finger.down; });
}
