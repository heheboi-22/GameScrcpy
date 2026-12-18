// Linux window frame placement (managed by Qt/Wayland compositor).

#include "gs/platform/WindowFrame.h"

namespace gs::platform {

bool placeWindowFrame(std::uintptr_t /*window*/, int /*x*/, int /*y*/, int /*width*/, int /*height*/) noexcept
{
    return false;
}

}
