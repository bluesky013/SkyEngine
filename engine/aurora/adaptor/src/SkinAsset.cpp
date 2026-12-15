#include <aurora/adaptor/assets/SkinAsset.h>

#include <framework/serialization/BinaryArchive.h>

namespace sky::aurora {

    void SkinAssetData::clear()
    {
        sourceOwner = {};
        binding     = {};
        validation  = {};
    }

    void SkinAssetData::Save(BinaryOutputArchive &ar) const
    {
        ar.SaveValue(version);
        ar.SaveValue(sourceOwner);
        ar.SaveValue(binding.mode);
        ar.SaveValue(binding.input.modelSpaceSignature);
        ar.SaveValue(binding.targetLayoutSignature);
        ar.SaveValue(static_cast<uint32_t>(binding.input.slots.size()));
        for (const auto &slot : binding.input.slots) {
            ar.SaveValue(slot);
        }
        ar.SaveValue(static_cast<uint32_t>(binding.binds.size()));
        for (const auto &bind : binding.binds) {
            ar.SaveValue(bind.targetBone);
            ar.SaveValue(bind.targetIndex);
            ar.SaveValue(reinterpret_cast<const char *>(bind.inverseBind.v), sizeof(bind.inverseBind.v));
        }
    }

    void SkinAssetData::Load(BinaryInputArchive &ar)
    {
        SkinAssetData candidate;
        const auto    fail = [&](SkinError error, const char *message) {
            ar.Invalidate();
            // Preserve previously valid output on decode failure; fresh/invalid objects record the failure status.
            if (!(version == CURRENT_VERSION && validation && !binding.binds.empty())) {
                clear();
                validation = {error, message};
            }
        };

        ar.LoadValue(candidate.version);
        if (!ar.IsValid() || candidate.version != CURRENT_VERSION) {
            fail(SkinError::UnsupportedVersion, "obsolete AuroraSkin product; recook the owner source");
            return;
        }
        const auto readName = [&ar](std::string &value) {
            uint32_t length = 0;
            ar.LoadValue(length);
            if (!ar.IsValid() || length > 4096) {
                return false;
            }
            value.resize(length);
            if (length != 0) {
                ar.LoadValue(value.data(), length);
            }
            return ar.IsValid() && value.find('\0') == std::string::npos;
        };
        ar.LoadValue(candidate.sourceOwner);
        uint8_t modeValue = 0;
        ar.LoadValue(modeValue);
        if (!ar.IsValid() || modeValue >= static_cast<uint8_t>(SkinBindingMode::END)) {
            fail(SkinError::InvalidData, "invalid Skin binding mode");
            return;
        }
        candidate.binding.mode = static_cast<SkinBindingMode>(modeValue);
        ar.LoadValue(candidate.binding.input.modelSpaceSignature);
        ar.LoadValue(candidate.binding.targetLayoutSignature);
        uint32_t count = 0;
        ar.LoadValue(count);
        if (!ar.IsValid() || count == 0 || count > 256) {
            fail(SkinError::InvalidData, "invalid Skin input slot count");
            return;
        }
        candidate.binding.input.slots.resize(count);
        for (auto &slot : candidate.binding.input.slots) {
            if (!readName(slot)) {
                fail(SkinError::InvalidData, "invalid Skin input slot name");
                return;
            }
        }
        ar.LoadValue(count);
        if (!ar.IsValid() || count != candidate.binding.input.slots.size()) {
            fail(SkinError::InvalidData, "Skin bind count differs from its input layout");
            return;
        }
        candidate.binding.binds.resize(count);
        for (auto &bind : candidate.binding.binds) {
            if (!readName(bind.targetBone)) {
                fail(SkinError::InvalidData, "invalid Skin target name");
                return;
            }
            ar.LoadValue(bind.targetIndex);
            ar.LoadValue(reinterpret_cast<char *>(bind.inverseBind.v), sizeof(bind.inverseBind.v));
        }
        if (!ar.IsValid()) {
            fail(SkinError::InvalidData, "truncated Skin binding data");
            return;
        }
        candidate.validation = Skin::Validate(candidate.binding);
        if (!candidate.validation) {
            fail(candidate.validation.error, candidate.validation.message.c_str());
            return;
        }
        *this = std::move(candidate);
    }

} // namespace sky::aurora
