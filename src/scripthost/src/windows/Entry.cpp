#include "Server.h"

#include <gs/platform/Console.h>

#include <windows.h>

#include <string>
#include <vector>

int wmain(int argc, wchar_t** argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        args.push_back(gs::platform::wideToUtf8(argv[index] != nullptr ? argv[index] : L""));
    }
    return gs::scripthost::serve(args);
}
