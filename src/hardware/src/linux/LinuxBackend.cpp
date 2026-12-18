// Linux hardware device backend stub behind gs::hardware::Backend.
#include "gs/hardware/Backend.h"

namespace gs::hardware {

namespace {

class LinuxBackend final : public Backend
{
public:
    [[nodiscard]] std::vector<DeviceInfo> devices() const override { return {}; }
    void watch(std::function<void()>) override {}
    void scan(bool) override {}
    void open(OpenRequest, Opened done) override
    {
        if (done) {
            done(OpenResult{.problem = "Hardware devices are not supported on Linux yet", .missing = true});
        }
    }
};

}

std::unique_ptr<Backend> makeWindowsBackend()
{
    return std::make_unique<LinuxBackend>();
}

}
