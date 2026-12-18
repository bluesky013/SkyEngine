//
// Instanced static mesh component: renders one mesh across N local transforms
// in a single instanced GPU draw call per submesh.
//

#pragma once

#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/adaptor/renderer/SceneComponentEvent.h>

#include <vector>

namespace sky::aurora {

    class InstancedStaticMeshComponent : public SceneComponentAdaptor<InstancedStaticMeshComponentData> {
    public:
        InstancedStaticMeshComponent()           = default;
        ~InstancedStaticMeshComponent() override = default;

        COMPONENT_RUNTIME_INFO(InstancedStaticMeshComponent)

        static void Reflect(SerializationContext *context);

        void SetMeshUuid(const Uuid &uuid)
        {
            data.mesh = uuid;
            OnDataChanged("mesh");
        }
        const Uuid &GetMeshUuid() const
        {
            return data.mesh;
        }

        void SetMaterialUuid(const Uuid &uuid)
        {
            data.material = uuid;
            OnDataChanged("material");
        }
        const Uuid &GetMaterialUuid() const
        {
            return data.material;
        }

        void SetTransforms(std::vector<Matrix4> transforms)
        {
            data.transforms = std::move(transforms);
            OnDataChanged("transforms");
        }
        void AddInstance(const Matrix4 &transform)
        {
            data.transforms.push_back(transform);
            OnDataChanged("transforms");
        }
        void ClearInstances()
        {
            data.transforms.clear();
            OnDataChanged("transforms");
        }
        size_t GetInstanceCount() const
        {
            return data.transforms.size();
        }
        const std::vector<Matrix4> &GetTransforms() const
        {
            return data.transforms;
        }

        void SetCastShadow(bool value)
        {
            data.castShadow = value;
            OnDataChanged("castShadow");
        }
        bool GetCastShadow() const
        {
            return data.castShadow;
        }

        void SetReceiveShadow(bool value)
        {
            data.receiveShadow = value;
            OnDataChanged("receiveShadow");
        }
        bool GetReceiveShadow() const
        {
            return data.receiveShadow;
        }

        void SetDrawDistanceRange(float minDistance, float maxDistance)
        {
            data.minDrawDistance = minDistance;
            data.maxDrawDistance = maxDistance;
            OnDataChanged("drawDistance");
        }
        float GetMinDrawDistance() const
        {
            return data.minDrawDistance;
        }
        float GetMaxDrawDistance() const
        {
            return data.maxDrawDistance;
        }
    };

} // namespace sky::aurora
