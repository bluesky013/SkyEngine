#pragma once

#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/adaptor/renderer/SceneComponentEvent.h>

namespace sky::aurora {
    class SkeletalMeshComponent final : public SceneComponentAdaptor<SkeletalMeshComponentData> {
    public:
        COMPONENT_RUNTIME_INFO(SkeletalMeshComponent)
        static void Reflect(SerializationContext *context);
        void        SetConfig(const SkeletalMeshComponentData &value)
        {
            data = value;
            OnDataChanged({});
        }
        void SetMeshUuid(const Uuid &value)
        {
            data.mesh = value;
            OnDataChanged("mesh");
        }
        const Uuid &GetMeshUuid() const
        {
            return data.mesh;
        }
        void SetSkinUuid(const Uuid &value)
        {
            data.skin = value;
            OnDataChanged("skin");
        }
        const Uuid &GetSkinUuid() const
        {
            return data.skin;
        }
        void SetSkeletonUuid(const Uuid &value)
        {
            data.skeleton = value;
            OnDataChanged("skeleton");
        }
        const Uuid &GetSkeletonUuid() const
        {
            return data.skeleton;
        }
        void SetMaterialUuid(const Uuid &value)
        {
            data.material = value;
            OnDataChanged("material");
        }
        const Uuid &GetMaterialUuid() const
        {
            return data.material;
        }
        void SetPoseMode(SkeletalPoseMode value)
        {
            data.pose = value;
            OnDataChanged("pose");
        }
        SkeletalPoseMode GetPoseMode() const
        {
            return data.pose;
        }
        void SetPoseTargetActor(const Uuid &value)
        {
            data.poseTargetActor = value;
        }
        const Uuid &GetPoseTargetActor() const
        {
            return data.poseTargetActor;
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
    };
} // namespace sky::aurora
