//
//  DoodleMaterial.cpp
//  Doodle
//

#include "DoodleMaterial.h"

#include <array>
#include <stdexcept>
#include <string>

#include "Rendering/DoodleShader.h"
#include "Rendering/DoodleShaderProperty.h"
#include "Rendering/DoodleTexture.h"
#include "Vulkan/DoodleDescriptorPool.h"
#include "Vulkan/DoodleRenderPipeline.h"
#include "Vulkan/DoodleVulkanDevice.h"

namespace Doodle
{
    VkDescriptorSet DoodleMaterial::GetOrCreateDescriptorSet() const
    {
        if (m_descriptorSetResolved)
        {
            return m_descriptorSet;
        }

        const DoodleShader* pShader = GetShader();
        if (pShader == nullptr)
        {
            throw std::logic_error("material has no shader");
        }

        //着色器没有声明属性：没有 set 1，录制侧不绑。也记下来，之后每帧只查一次缓存
        const VkDescriptorSetLayout setLayout = pShader->GetShaderDescriptorSetLayout();
        if (setLayout == VK_NULL_HANDLE)
        {
            m_descriptorSet = VK_NULL_HANDLE;
            m_descriptorSetResolved = true;
            return VK_NULL_HANDLE;
        }

        //属性数由着色器加载时按属性契约卡住，这里只防御：下面的写入数组按上限开在栈上
        const std::vector<DoodleShaderProperty>& properties = pShader->GetShaderProperties();
        if (properties.size() > kMaxShaderProperties)
        {
            throw std::logic_error("shader declares more properties than kMaxShaderProperties");
        }

        //设备、共享材质池与默认白图都从渲染管线单例取：只在 pass 录制期间调用，
        //此时渲染管线已初始化、尚未销毁
        DoodleRenderPipeline& renderPipeline = DoodleRenderPipeline::GetInstance();
        const DoodleVulkanDevice& device = renderPipeline.GetDevice();
        const DoodleTexture& defaultTexture = renderPipeline.GetDefaultMaterialTexture();

        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        const VkResult allocateResult = renderPipeline.GetMaterialDescriptorPool().Allocate(setLayout, 1, &descriptorSet);
        if (allocateResult != VK_SUCCESS)
        {
            throw std::runtime_error("failed to allocate material descriptor set (VkResult " +
                                     std::to_string(static_cast<int>(allocateResult)) + ")");
        }

        //每个属性写一张：材质配了就用材质的，没配就用默认白图。
        //贴图上传完成后就是 SHADER_READ_ONLY_OPTIMAL，这里不需要再做布局转换；
        //view 与 sampler 都来自贴图资产。
        //imageInfos 要活到 vkUpdateDescriptorSets 返回 —— 写入结构里存的是它的地址
        std::array<VkDescriptorImageInfo, kMaxShaderProperties> imageInfos{};
        std::array<VkWriteDescriptorSet, kMaxShaderProperties> descriptorWrites{};
        for (std::size_t i = 0; i < properties.size(); ++i)
        {
            const DoodleTexture* pTexture = GetTexture(properties[i].name);
            const DoodleTexture& texture = pTexture != nullptr ? *pTexture : defaultTexture;

            imageInfos[i] =
            {
                .sampler = texture.GetSampler(),
                .imageView = texture.GetImageView(),
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            };

            descriptorWrites[i] =
            {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = descriptorSet,
                .dstBinding = properties[i].binding,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &imageInfos[i]
            };
        }

        vkUpdateDescriptorSets(device.GetLogicalDevice(),
                               static_cast<uint32_t>(properties.size()),
                               descriptorWrites.data(),
                               0,
                               nullptr);

        m_descriptorSet = descriptorSet;
        m_descriptorSetResolved = true;
        return descriptorSet;
    }
}
