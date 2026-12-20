//
//  DoodleShader.cpp
//  Doodle
//
//  Created by 郭智 on 2026/11/6.
//

#include "DoodleShader.h"

#include <stdexcept>

#include "../Vulkan/DoodlePipelineWarmupQueue.h"
#include "DoodleShaderReflection.h"
#include "Vulkan/DoodleVulkanDevice.h"

namespace Doodle
{
    DoodleShader::DoodleShader(const std::string_view assetPath)
        : DoodleAsset(assetPath)
    {
    }

    void DoodleShader::Initialize(const DoodleShaderInitInfo& initInfo)
    {
        m_pDevice = &initInfo.device;

        //先反射与核对、再动设备：不合法的着色器不留下任何句柄。
        //任何一步失败都用 Destroy 把已经建出的东西收掉，再原样往外抛；
        //资产路径由调用方（加载器）补。清理放在函数这一层、不挪进循环：
        //那样清理对不对，就取决于循环里的 catch 会不会一直重抛
        try
        {
            //第一步：反射各 pass 的字节码，核对每帧常量与 push constant，把各 pass 的
            //set 1 合并成整个着色器的一张属性表，并按属性契约核对。这一步不碰设备
            m_shaderProperties = DoodleShaderReflection::Reflect(initInfo.passInitInfos);

            //第二步：占位并填好各 pass 的数据。这里只有内存分配会失败，此时还没有句柄可漏。
            //字节码各拷一份留在 pass 数据里：pass 第一次解析管线时，管线记下这份数据的地址，
            //格式变化原地重建时还要读它。
            //pass 不重复由 loader 保证，这里拿到的总是新节点
            for (const DoodleShaderPassInitInfo& passInitInfo : initInfo.passInitInfos)
            {
                DoodleShaderPass& pass = m_passes.try_emplace(passInitInfo.passType).first->second;
                pass.vertexBytecode = passInitInfo.vertexBytecode;
                pass.fragmentBytecode = passInitInfo.fragmentBytecode;
                pass.renderState = passInitInfo.renderState;
                pass.vertexFormat = initInfo.vertexFormat;
                pass.instanceFormat = initInfo.instanceFormat;
            }

            //第三步：最后才建那一份 set 1 布局；建出来之后再失败（下面的投递），
            //由 Destroy 统一收掉
            m_shaderDescriptorSetLayout = CreateShaderDescriptorSetLayout();

            //一切状态都已就绪，此刻起可以拿这些 pass 数据向任何 pass 的管线表要管线。
            //投递给渲染侧，在下一帧取帧之前统一建出来，不落进命令录制。
            //必须是 try 里的最后一步：投递本身也可能失败（加锁、扩容），失败时照样
            //收掉布局；投出去之后就不能再失败，否则队列里会留下一个要被删掉的着色器。
            //loader 那一侧同理：DoodleAssetLoader::Load 在 Create 之前就占好缓存位置，
            //Initialize 返回之后着色器一定留在缓存里
            DoodlePipelineWarmupQueue::GetInstance().Push(*this);
        }
        catch (...)
        {
            Destroy();
            throw;
        }
    }

    void DoodleShader::Destroy()
    {
        if (m_pDevice == nullptr)
        {
            return;
        }

        //set 1 布局可能与管线表里的管线布局、材质里缓存的 set 1 存在「出生关系」，
        //但它先于它们销毁是合法的（见类注释）。各 pass 数据只存字节码与状态，不持有句柄；
        //失败在建布局之前时，这里还是 VK_NULL_HANDLE
        if (m_shaderDescriptorSetLayout != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorSetLayout(m_pDevice->GetLogicalDevice(), m_shaderDescriptorSetLayout, nullptr);
            m_shaderDescriptorSetLayout = VK_NULL_HANDLE;
        }
        m_passes.clear();
        m_shaderProperties.clear();

        m_pDevice = nullptr;
    }

    const DoodleShaderPass* DoodleShader::GetPass(const EDoodleRenderPassType pass) const
    {
        const auto it = m_passes.find(pass);
        if (it == m_passes.end())
        {
            return nullptr;
        }

        return &it->second;
    }

    VkDescriptorSetLayout DoodleShader::CreateShaderDescriptorSetLayout() const
    {
        if (m_shaderProperties.empty())
        {
            return VK_NULL_HANDLE;
        }

        //属性表按 binding 升序，且由 DoodleShaderReflection 核对过：每个属性就是一个
        //数量为 1 的 combined image sampler
        std::vector<VkDescriptorSetLayoutBinding> layoutBindings;
        layoutBindings.reserve(m_shaderProperties.size());
        for (const DoodleShaderProperty& property : m_shaderProperties)
        {
            layoutBindings.push_back(
            {
                .binding = property.binding,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .descriptorCount = 1,
                .stageFlags = property.stageFlags,
                .pImmutableSamplers = nullptr
            });
        }

        const VkDescriptorSetLayoutCreateInfo createInfo
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = static_cast<uint32_t>(layoutBindings.size()),
            .pBindings = layoutBindings.data()
        };

        VkDescriptorSetLayout shaderDescriptorSetLayout = VK_NULL_HANDLE;
        if (vkCreateDescriptorSetLayout(m_pDevice->GetLogicalDevice(), &createInfo, nullptr, &shaderDescriptorSetLayout) != VK_SUCCESS)
        {
            throw std::runtime_error("failed to create the set 1 layout");
        }

        return shaderDescriptorSetLayout;
    }
}
