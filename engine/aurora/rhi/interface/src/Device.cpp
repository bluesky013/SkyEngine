//
// Created by Zach Lee on 2026/3/29.
//

#include <aurora/rhi/Device.h>

namespace sky::aurora {

    void Device::Shutdown()
    {
        WaitIdle();
    }

    bool Device::Init(const DeviceInit &init)
    {
        if (!init.transientPoolBytes || init.transientPoolBytes > DeviceInit::MAX_TRANSIENT_POOL_BYTES ||
            !IsValidTransientAliasingMode(init.transientAliasingMode))
            return false;
        if (!OnInit(init)) {
            return false;
        }

        UpdateDeviceCaps();

        return true;
    }

} // namespace sky::aurora
