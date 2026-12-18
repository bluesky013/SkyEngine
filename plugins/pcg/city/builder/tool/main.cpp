//
// Created on 2026/12/02.
//

#include <framework/application/ModuleManager.h>
#include <iostream>
#include <pcg/city/builder/CityBuilder.h>

#if defined(SKY_PCG_STATIC_METADATA)
extern "C" sky::IModule *sky_module_create_PCG_City_Metadata();
extern "C" sky::IModule *sky_module_create_Content_Metadata();
#endif

int main(int argc, char **argv)
{
    sky::pcg::city::CityBuildRequest request;
    bool                             mode = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--stage-only") {
            if (mode)
                return 2;
            mode            = true;
            request.publish = false;
        } else if (arg == "--publish") {
            if (mode)
                return 2;
            mode            = true;
            request.publish = true;
        } else if (arg == "--plan-only")
            request.planOnly = true;
        else if ((arg == "--project" || arg == "--request" || arg == "--stage") && i + 1 < argc) {
            const auto value = std::filesystem::u8path(argv[++i]);
            if (arg == "--project")
                request.project = value;
            else if (arg == "--request")
                request.document = value;
            else
                request.stage = value;
        } else {
            std::cerr << "Usage: PCG.City.Build --project <skyproj> --request <project-relative document> --stage <new directory> "
                         "--stage-only|--publish [--plan-only]\n";
            return 2;
        }
    }
    if (!mode || request.project.empty() || request.document.empty() || request.stage.empty()) {
        std::cerr << "Missing required build arguments\n";
        return 2;
    }
    sky::ModuleManager modules;
#if defined(SKY_PCG_STATIC_METADATA)
    if (!modules.AddStaticModule("PCG.City.Metadata", [] { return std::unique_ptr<sky::IModule>(sky_module_create_PCG_City_Metadata()); }))
        return 2;
    if (!modules.AddStaticModule("Content.Metadata", [] { return std::unique_ptr<sky::IModule>(sky_module_create_Content_Metadata()); }))
        return 2;
#endif
    if (!modules.RegisterModule({"Content.Metadata", {}}) || !modules.RegisterModule({"PCG.City.Metadata", {}}) || !modules.TopoSort() ||
        !modules.LoadModules({}) || !modules.IsModuleInitialized("PCG.City.Metadata") || !modules.IsModuleInitialized("Content.Metadata")) {
        std::cerr << "PCG.City.Metadata initialization failed\n";
        return 2;
    }
    sky::pcg::city::CityBuildReport report;
    const auto                      status   = sky::pcg::city::BuildCity(request, report);
    const bool                      unloaded = modules.UnLoadModules();
    if (!status) {
        std::cerr << status.Describe() << '\n';
        return 1;
    }
    if (!unloaded) {
        std::cerr << "Metadata shutdown failed\n";
        return 2;
    }
    std::cout << "{\"cells\":" << report.cells << ",\"hlodClusters\":" << report.hlodClusters << ",\"instancedBatches\":" << report.instancedBatches
              << ",\"actors\":" << report.actors << ",\"triangles\":" << report.triangles << ",\"sourceGlbBytes\":" << report.sourceGlbBytes
              << ",\"planningDigest\":\"" << report.planningDigest << "\",\"geometryDigest\":\"" << report.geometryDigest
              << "\",\"planMs\":" << report.planMilliseconds << ",\"geometryMs\":" << report.geometryMilliseconds
              << ",\"sourceMs\":" << report.sourceMilliseconds << "}\n";
    return 0;
}
