#include "CliEntry.h"

#include <gs/platform/Console.h>

#include <string>
#include <vector>

int main(int argc, char** argv)
{
    std::vector<std::wstring> wideArgs;
    wideArgs.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        wideArgs.push_back(gs::platform::utf8ToWide(argv[i] ? argv[i] : ""));
    }
    std::vector<wchar_t*> wargv;
    wargv.reserve(wideArgs.size() + 1);
    for (auto& arg : wideArgs) {
        wargv.push_back(arg.data());
    }
    wargv.push_back(nullptr);
    return gs::cli::runCliMain(argc, wargv.data());
}
