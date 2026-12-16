//
// Created on 2026/10/30.
//

#pragma once

#include <core/environment/Singleton.h>
#include <memory>
#include <navigation/INavCrowd.h>
#include <navigation/NaviMesh.h>
#include <navigation/NaviMeshGenerator.h>

namespace sky::ai {
    class NaviMeshFactory : public Singleton<NaviMeshFactory> {
    public:
        class Impl {
        public:
            virtual ~Impl()                                = default;
            virtual NaviMesh          *CreateNaviMesh()    = 0;
            virtual NaviMeshGenerator *CreateGenerator()   = 0;
            virtual NaviQueryFilter   *CreateQueryFilter() = 0;
            virtual INavCrowd         *CreateCrowd()
            {
                return nullptr;
            }
        };
        CounterPtr<NaviMesh>          CreateNaviMesh();
        CounterPtr<NaviMeshGenerator> CreateGenerator();
        NaviQueryFilterPtr            CreateQueryFilter();
        std::unique_ptr<INavCrowd>    CreateCrowd();
        bool                          Register(Impl *impl);
        void                          UnRegister();

    private:
        friend class Singleton<NaviMeshFactory>;
        NaviMeshFactory() = default;
        std::unique_ptr<Impl> factory;
    };
} // namespace sky::ai
