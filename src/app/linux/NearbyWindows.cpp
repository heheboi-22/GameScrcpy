// Linux nearby phone DNS-SD browser stub behind NearbyBrowser.
#include "NearbyWindows.h"

namespace gs::app {

namespace {

class LinuxNearbyBrowser final : public NearbyBrowser
{
public:
    void start(Sink) override {}
    void stop() override {}
};

}

std::unique_ptr<NearbyBrowser> makeWindowsNearbyBrowser()
{
    return std::make_unique<LinuxNearbyBrowser>();
}

}
