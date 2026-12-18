// Linux AMSI scan fallback (Windows Defender AMSI is unavailable on Linux).
#include "AmsiScan.h"

namespace gs::app {

ext::ScanVerdict scanWithAmsi(std::string_view, std::string_view)
{
    return ext::ScanVerdict::Unavailable;
}

}
