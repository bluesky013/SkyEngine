//
// Created on 2026/12/15.
//

#include "SkyMcpBridge.h"

#include <iostream>
#include <string>
#include <string_view>

int main(int argc, char *argv[])
{
    std::string projectDir;
    std::string endpointFile;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--project" && i + 1 < argc) {
            projectDir = argv[++i];
        } else if (arg.rfind("--project=", 0) == 0) {
            projectDir = std::string(arg.substr(10));
        } else if (arg == "--endpoint-file" && i + 1 < argc) {
            endpointFile = argv[++i];
        } else if (arg.rfind("--endpoint-file=", 0) == 0) {
            endpointFile = std::string(arg.substr(16));
        } else if (arg == "--help" || arg == "-h") {
            std::cerr << "Usage: SkyMcpBridge [--project <dir>] [--endpoint-file <path>]\n";
            return 0;
        }
    }

    std::ios::sync_with_stdio(false);
    const auto            epPath = sky::mcp::ResolveMcpEndpointFile(projectDir, endpointFile);
    sky::mcp::SkyMcpStdioBridge bridge(epPath);
    return bridge.RunStdio(std::cin);
}
