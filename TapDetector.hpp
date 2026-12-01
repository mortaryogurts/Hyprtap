#pragma once

#include <linux/input.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <vector>

namespace FourFingerTap {

    struct STapConfig {
        int    fingers           = 4;
        int    timeoutMs         = 350;
        double movementTolerance = 0.03;
    };

    /*
        Recognizes a stationary multi-finger tap from a multitouch (protocol B)
        evdev stream. Deliberately independent from Hyprland so the gesture
        logic can be exercised with synthetic events in unit tests.
    */
    class CTapDetector {
      public:
        using TapCallback    = std::function<void()>;
        using ConfigProvider = std::function<STapConfig()>;

        bool initFromFd(int fd);
        void initFromRanges(double minX, double maxX, double minY, double maxY, size_t slotCount);

        void handleEvent(const input_event& event);
        void reset();

        void setConfigProvider(ConfigProvider&& provider);
        void setTapCallback(TapCallback&& callback);

      private:
        struct SFinger {
            bool   down      = false;
            bool   haveX     = false;
            bool   haveY     = false;
            double originX   = 0.0;
            double originY   = 0.0;
            double maxDeltaX = 0.0;
            double maxDeltaY = 0.0;
        };

        void   handleAbsolute(const input_event& event);
        void   handleKey(const input_event& event);
        void   frame();
        void   evaluate();
        void   resetFinger(size_t slot);
        size_t activeFingers() const;

        std::vector<SFinger>                  m_fingers;
        size_t                                m_currentSlot = 0;

        double                                m_minX        = 0.0;
        double                                m_scaleX      = 1.0;
        double                                m_minY        = 0.0;
        double                                m_scaleY      = 1.0;

        bool                                  m_sequence   = false;
        int                                   m_maxFingers = 0;
        bool                                  m_hardwareClick = false;
        std::chrono::steady_clock::time_point m_sequenceStart;

        ConfigProvider                        m_configProvider;
        TapCallback                           m_tapCallback;
    };
}
