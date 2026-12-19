//
//  DoodleShaderReflection.cpp
//  Doodle
//

#include "DoodleShaderReflection.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "DoodleShader.h"
#include "spirv_reflect/spirv_reflect.h"

namespace Doodle
{
    std::vector<DoodleShaderProperty> DoodleShaderReflection::Reflect(
        const std::vector<DoodleShaderPassInitInfo>& passes)
    {
        std::vector<PropertyBinding> propertyBindings;

        for (const DoodleShaderPassInitInfo& pass : passes)
        {
            StageBindings stageBindings;
            ReflectStage(pass.vertexBytecode, VK_SHADER_STAGE_VERTEX_BIT, stageBindings);
            ReflectStage(pass.fragmentBytecode, VK_SHADER_STAGE_FRAGMENT_BIT, stageBindings);

            ValidatePassBindings(pass.passType, stageBindings.frameBindings, stageBindings.pushConstantRanges);

            for (const PropertyBinding& binding : stageBindings.propertyBindings)
            {
                MergePropertyBinding(propertyBindings, binding);
            }
        }

        return ValidatePropertyBindings(propertyBindings);
    }

    void DoodleShaderReflection::ReflectStage(const std::vector<std::byte>& bytecode,
                                              const VkShaderStageFlagBits expectedStage,
                                              StageBindings& stageBindings)
    {
        const char* const stageName = GetStageName(expectedStage);

        //反射结果在 module 析构时释放（C++ 封装的 RAII）；本函数用完即弃，
        //后面只保留它读出来的值与偏移
        const spv_reflect::ShaderModule module(bytecode.size(), bytecode.data());
        if (module.GetResult() != SPV_REFLECT_RESULT_SUCCESS)
        {
            throw std::runtime_error(std::string("failed to reflect ") + stageName + " shader (SPIRV-Reflect result " +
                                     std::to_string(static_cast<int>(module.GetResult())) + ")");
        }

        const SpvReflectShaderStageFlagBits expectedReflectStage =
            expectedStage == VK_SHADER_STAGE_VERTEX_BIT
                ? SPV_REFLECT_SHADER_STAGE_VERTEX_BIT
                : SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT;
        if (module.GetShaderStage() != expectedReflectStage)
        {
            throw std::runtime_error(std::string("the ") + stageName + " bytecode is not a " + stageName + " shader");
        }

        //管线固定按 pName = "main" 建阶段；入口点不叫 main 的字节码在这里就拦下，
        //而不是等 vkCreateGraphicsPipelines 报一句看不出原因的错误
        const char* pEntryPoint = nullptr;
        for (uint32_t i = 0; i < module.GetEntryPointCount(); ++i)
        {
            const char* const pName = module.GetEntryPointName(i);
            if (pName != nullptr && std::string_view(pName) == "main")
            {
                pEntryPoint = pName;
            }
        }
        if (pEntryPoint == nullptr)
        {
            throw std::runtime_error(std::string("the ") + stageName + " shader has no entry point named 'main'");
        }

        //描述符绑定：按入口点取，按 set 归类后并进本 pass 的累加器。
        //同一份资源可能在两个阶段都声明（每帧常量的 UBO 就是），由各自的
        //Merge 合并，阶段取并集
        uint32_t bindingCount = 0;
        if (module.EnumerateEntryPointDescriptorBindings(pEntryPoint, &bindingCount, nullptr) != SPV_REFLECT_RESULT_SUCCESS)
        {
            throw std::runtime_error(std::string("failed to enumerate ") + stageName + " descriptor bindings");
        }
        if (bindingCount > 0)
        {
            std::vector<SpvReflectDescriptorBinding*> descriptorBindings(bindingCount);
            if (module.EnumerateEntryPointDescriptorBindings(pEntryPoint, &bindingCount, descriptorBindings.data()) != SPV_REFLECT_RESULT_SUCCESS)
            {
                throw std::runtime_error(std::string("failed to enumerate ") + stageName + " descriptor bindings");
            }

            for (const SpvReflectDescriptorBinding* pStageBinding : descriptorBindings)
            {
                const uint32_t set = pStageBinding->set;

                if (set == kPerFrameConstantsSetIndex)
                {
                    FrameBinding frameBinding;
                    frameBinding.binding = pStageBinding->binding;
                    frameBinding.descriptorType = static_cast<VkDescriptorType>(pStageBinding->descriptor_type);
                    frameBinding.descriptorCount = pStageBinding->count;
                    frameBinding.stageFlags = expectedStage;

                    //uniform / storage 块：记下着色器声明的字节数，核对时看它有没有
                    //超出这个 pass 的常量块
                    if (frameBinding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
                        frameBinding.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                    {
                        frameBinding.blockSize = pStageBinding->block.size;
                    }

                    MergeFrameBinding(stageBindings.frameBindings, frameBinding);
                }
                else if (set == kShaderPropertySetIndex)
                {
                    PropertyBinding propertyBinding;
                    propertyBinding.binding = pStageBinding->binding;
                    propertyBinding.descriptorType = static_cast<VkDescriptorType>(pStageBinding->descriptor_type);
                    propertyBinding.descriptorCount = pStageBinding->count;
                    propertyBinding.stageFlags = expectedStage;

                    //变量名来自 SPIR-V 的调试名（OpName）；字节码去掉了调试名时为空，
                    //set 1 会在 ValidatePropertyBindings 里因此被拒
                    propertyBinding.name = pStageBinding->name != nullptr ? pStageBinding->name : "";

                    MergePropertyBinding(stageBindings.propertyBindings, propertyBinding);
                }
                else
                {
                    //只有每帧常量与材质贴图（set 1）两个集合。别的集合没有宿主，
                    //声明了也没有人能给它分配集合
                    throw std::runtime_error("layout(set = " + std::to_string(set) +
                                             ") is not supported; a shader may only declare "
                                             "per-frame constants and material textures");
                }
            }
        }

        //push constant：记下这个阶段用到的那一段（偏移与大小）。可能没有，也可能
        //只有部分成员；核对交给 ValidatePassBindings
        uint32_t blockCount = 0;
        if (module.EnumerateEntryPointPushConstantBlocks(pEntryPoint, &blockCount, nullptr) != SPV_REFLECT_RESULT_SUCCESS)
        {
            throw std::runtime_error(std::string("failed to enumerate ") + stageName + " push constant blocks");
        }
        std::vector<SpvReflectBlockVariable*> pushConstantBlocks(blockCount);
        if (blockCount > 0 &&
            module.EnumerateEntryPointPushConstantBlocks(pEntryPoint, &blockCount, pushConstantBlocks.data()) != SPV_REFLECT_RESULT_SUCCESS)
        {
            throw std::runtime_error(std::string("failed to enumerate ") + stageName + " push constant blocks");
        }

        for (const SpvReflectBlockVariable* pBlock : pushConstantBlocks)
        {
            stageBindings.pushConstantRanges.push_back(
            {
                //花括号初始化里 enum 到 VkFlags 属于收窄转换，即使是常量也要显式转。
                //这里是运行期参数，MSVC 直接报 C2397
                .stageFlags = static_cast<VkShaderStageFlags>(expectedStage),
                .offset = pBlock->offset,
                .size = pBlock->size
            });
        }
    }

    void DoodleShaderReflection::MergeFrameBinding(std::vector<FrameBinding>& bindings,
                                                   const FrameBinding& binding)
    {
        const auto sameBinding = std::find_if(bindings.begin(), bindings.end(),
            [&binding](const FrameBinding& existing)
            {
                return existing.binding == binding.binding;
            });

        if (sameBinding == bindings.end())
        {
            bindings.push_back(binding);
            return;
        }

        //两个阶段声明同一个绑定：类型、数量、块大小必须一致，阶段取并集。
        //块大小不一致说明两边的声明已经漂移，不静默取其一
        if (sameBinding->descriptorType != binding.descriptorType ||
            sameBinding->descriptorCount != binding.descriptorCount ||
            sameBinding->blockSize != binding.blockSize)
        {
            throw std::runtime_error(
                "layout(set = " + std::to_string(kPerFrameConstantsSetIndex) + ", binding = " +
                std::to_string(binding.binding) + ") is declared differently in the vertex and fragment shaders");
        }
        sameBinding->stageFlags |= binding.stageFlags;
    }

    void DoodleShaderReflection::MergePropertyBinding(std::vector<PropertyBinding>& bindings,
                                                      const PropertyBinding& binding)
    {
        const auto sameBinding = std::find_if(bindings.begin(), bindings.end(),
            [&binding](const PropertyBinding& existing)
            {
                return existing.binding == binding.binding;
            });

        if (sameBinding == bindings.end())
        {
            //材质按名字配贴图：同一个名字占了两个 binding，就分不清该写进哪一个
            const auto sameName = std::find_if(bindings.begin(), bindings.end(),
                [&binding](const PropertyBinding& existing)
                {
                    return existing.name == binding.name;
                });
            if (sameName != bindings.end())
            {
                throw std::runtime_error("set 1 texture '" + binding.name + "' is declared at both binding " +
                                         std::to_string(sameName->binding) + " and binding " +
                                         std::to_string(binding.binding));
            }

            bindings.push_back(binding);
            return;
        }

        //所有阶段与 pass 合用一份 set 1：同一个 binding 必须是同一张贴图，阶段取并集。
        //名字不一致时材质不知道该配给哪个；类型或数量不一致说明声明已经漂移
        if (sameBinding->name != binding.name)
        {
            throw std::runtime_error("set 1 binding " + std::to_string(binding.binding) + " is '" +
                                     sameBinding->name + "' in one stage or pass and '" + binding.name +
                                     "' in another; all stages and passes of a shader share one set 1");
        }
        if (sameBinding->descriptorType != binding.descriptorType ||
            sameBinding->descriptorCount != binding.descriptorCount)
        {
            throw std::runtime_error("set 1 texture '" + binding.name + "' is declared differently in two stages or passes");
        }
        sameBinding->stageFlags |= binding.stageFlags;
    }

    void DoodleShaderReflection::ValidatePassBindings(const EDoodleRenderPassType passType,
                                                      const std::vector<FrameBinding>& frameBindings,
                                                      const std::vector<VkPushConstantRange>& pushConstantRanges)
    {
        //未知的 pass 枚举值在这里被拒：GetRenderPassLayout 只认已知的 pass
        const DoodleRenderPassLayout& passLayout = GetRenderPassLayout(passType);

        //每帧常量可以有，也可以没有；有就必须是这个 pass 的 UBO，且不能读出缓冲之外
        if (frameBindings.size() > 1)
        {
            throw std::runtime_error("per-frame constants must contain only the pass uniform buffer (binding 0)");
        }
        if (!frameBindings.empty())
        {
            const FrameBinding& frameBinding = frameBindings.front();
            const VkDescriptorSetLayoutBinding& passBinding = passLayout.uboBinding;
            if (frameBinding.binding != passBinding.binding ||
                frameBinding.descriptorType != passBinding.descriptorType ||
                frameBinding.descriptorCount != passBinding.descriptorCount)
            {
                throw std::runtime_error("per-frame constants must be a single uniform buffer at binding 0, as declared by the render pass layout");
            }
            if ((frameBinding.stageFlags & ~passBinding.stageFlags) != 0)
            {
                throw std::runtime_error("per-frame constants are used in a shader stage the render pass layout does not cover");
            }
            if (frameBinding.blockSize > passLayout.uboSize)
            {
                throw std::runtime_error(
                    "per-frame constants block is " + std::to_string(frameBinding.blockSize) +
                    " bytes but this pass allows " + std::to_string(passLayout.uboSize) +
                    " bytes");
            }
        }

        //push constant 只能落在本 pass 逐绘制项数据的范围之内、只用它覆盖的阶段：
        //超出范围时管线布局与录制侧的 push 对不上，校验层会在绘制时报
        for (const VkPushConstantRange& range : pushConstantRanges)
        {
            const VkPushConstantRange& passRange = passLayout.drawItemDataRange;
            if (range.offset < passRange.offset ||
                range.offset + range.size > passRange.offset + passRange.size ||
                (range.stageFlags & ~passRange.stageFlags) != 0)
            {
                throw std::runtime_error("push constants must fit in this pass's push constant range");
            }
        }
    }

    std::vector<DoodleShaderProperty> DoodleShaderReflection::ValidatePropertyBindings(
        std::vector<PropertyBinding>& propertyBindings)
    {
        if (propertyBindings.size() > kMaxShaderProperties)
        {
            throw std::runtime_error("set 1 declares " + std::to_string(propertyBindings.size()) +
                                     " textures; at most " + std::to_string(kMaxShaderProperties) +
                                     " are allowed");
        }

        for (const PropertyBinding& binding : propertyBindings)
        {
            //set 1 只放贴图：描述符管理器只往里写 combined image sampler，一个绑定一张
            if (binding.descriptorType != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
                binding.descriptorCount != 1)
            {
                throw std::runtime_error("set 1 binding " + std::to_string(binding.binding) +
                                         " must be a single combined image sampler (e.g. sampler2D)");
            }

            //材质按变量名配贴图：字节码去掉了调试名就对不上
            if (binding.name.empty())
            {
                throw std::runtime_error("set 1 binding " + std::to_string(binding.binding) +
                                         " has no variable name; materials assign textures by name, "
                                         "so the SPIR-V must keep its debug names");
            }
        }

        //按 binding 升序：属性表按这个顺序排（DoodleShader.h 的承诺），
        //建布局用的是同一份定义
        std::sort(propertyBindings.begin(), propertyBindings.end(),
                  [](const PropertyBinding& lhs, const PropertyBinding& rhs)
                  {
                      return lhs.binding < rhs.binding;
                  });

        std::vector<DoodleShaderProperty> properties;
        properties.reserve(propertyBindings.size());
        for (const PropertyBinding& binding : propertyBindings)
        {
            properties.push_back(
            {
                .binding = binding.binding,
                .stageFlags = binding.stageFlags,
                .name = binding.name
            });
        }
        return properties;
    }

    const char* DoodleShaderReflection::GetStageName(const VkShaderStageFlagBits stage)
    {
        switch (stage)
        {
        case VK_SHADER_STAGE_VERTEX_BIT:
            return "vertex";
        case VK_SHADER_STAGE_FRAGMENT_BIT:
            return "fragment";
        default:
            return "unknown";
        }
    }
}
