//
//  DoodleRenderPass.cpp
//  Doodle
//
//  Created by 郭智 on 2026/11/8.
//

#include "DoodleRenderPass.h"

#include "DoodleVulkanDevice.h"
#include "Rendering/DoodleShader.h"

namespace Doodle
{
    void DoodleRenderPass::Initialize(const DoodleVulkanDevice& device)
    {
        m_pDevice = &device;

        //附件格式向派生类要一次记下：之后新建的管线都按这份建。派生类在调这里之前已经绑好了自己的附件来源
        m_passAttachmentFormats = GetAttachmentFormats();

        //每帧常量资源，每个 pass 一份
        CreatePassUboResources();
    }

    void DoodleRenderPass::Destroy()
    {
        //表里的管线是显式 Destroy 的：DoodleVulkanPipelineObject 的析构不收句柄
        DestroyPipelines();

        //管线先走：它们的管线布局引用每帧常量的描述符集布局。然后拆本 pass 的常量资源
        DestroyPassUboResources();

        m_pDevice = nullptr;
    }

    void DoodleRenderPass::WarmupShaders(const std::vector<const DoodleShader*>& shaders)
    {
        //只解析 / 创建管线，不录制：把编译代价和失败点放在加载边界上。
        //与 Render 走同一个 ResolvePipeline，预热过的着色器在第一帧只多一次查表。
        //队列里只会出现初始化成功的着色器；空指针只可能是调用方传错，
        //预热不是校验入口，跳过即可
        for (const DoodleShader* pShader : shaders)
        {
            if (pShader == nullptr)
            {
                continue;
            }

            //队列里可能有只给别的 pass 用的着色器（例如 shadow-only）；
            //没有本 pass 数据就跳过，真正的缺失由录制前的解析拦下
            if (pShader->GetPass(m_passType) == nullptr)
            {
                continue;
            }

            //结果不用：解析本身就会把管线建出来并填进表
            static_cast<void>(ResolvePipeline(*pShader));
        }
    }

    void DoodleRenderPass::OnAttachmentsRecreated()
    {
        //按附件现取一份，和表里管线建的时候用的那份比：只变尺寸时格式相同，管线不用动
        const DoodleRenderPassAttachmentFormats attachmentFormats = GetAttachmentFormats();
        if (attachmentFormats == m_passAttachmentFormats)
        {
            return;
        }

        //每条管线按自己记下的着色器 pass 数据、用新的附件格式重建；对象不动，交出去的引用有效
        for (auto& entry : m_pipelines)
        {
            entry.second->Rebuild(attachmentFormats);
        }

        //全部成功才记下新格式：之后再解析的管线也用它
        m_passAttachmentFormats = attachmentFormats;
    }

    const DoodleVulkanPipelineObject& DoodleRenderPass::ResolvePipeline(const DoodleShader& shader)
    {
        const auto it = m_pipelines.find(&shader);
        if (it != m_pipelines.end())
        {
            return *it->second;
        }

        const DoodleShaderPass* pPass = shader.GetPass(m_passType);
        if (pPass == nullptr)
        {
            throw std::invalid_argument("shader '" + shader.GetAssetPath() + "' has no description for this pass");
        }

        return CreatePipeline(shader, *pPass);
    }

    const DoodleVulkanPipelineObject& DoodleRenderPass::CreatePipeline(const DoodleShader& shader, const DoodleShaderPass& shaderPass)
    {
        //每帧常量的描述符集布局在 Initialize 里建好；没有它说明 pass 还没初始化（或已经销毁），
        //建出来的管线在录制时没有可绑的常量集，不如当场说清楚
        if (m_passUboDescriptorSetLayout == VK_NULL_HANDLE)
        {
            throw std::logic_error("graphics pipeline: pass has no per-frame constants descriptor set layout");
        }

        //先把条目放进表、再建管线：放表这一步只可能因为内存不足失败，
        //那时还什么都没建；建管线失败就把刚放进去的条目摘掉 —— 两条失败路径都不留
        //半截状态，也不会漏掉已经建出来的句柄
        const auto inserted = m_pipelines.emplace(&shader, std::make_unique<DoodleVulkanPipelineObject>());

        try
        {
            //逐绘制项数据走 push constant：管线布局按契约里的范围声明，
            //派生 pass 录制时的 vkCmdPushConstants 经 GetDrawItemDataRange 取的是同一份
            inserted.first->second->Initialize(
            {
                .device = *m_pDevice,
                .passUboDescriptorSetLayout = m_passUboDescriptorSetLayout,
                .pushConstantRange = GetDrawItemDataRange(),
                .attachmentFormats = m_passAttachmentFormats,
                .shaderPass = shaderPass
            });
        }
        catch (...)
        {
            //Initialize 失败时自己会收掉已建的部分，这里只需要把条目拿走
            m_pipelines.erase(inserted.first);
            throw;
        }

        return *inserted.first->second;
    }

    void DoodleRenderPass::DestroyPipelines()
    {
        for (auto& entry : m_pipelines)
        {
            entry.second->Destroy();
        }
        m_pipelines.clear();
    }

    void DoodleRenderPass::CreatePassUboResources()
    {
        //初始化器是手写的两个，个数必须和常量一致；改常量时在这里编译期报错
        static_assert(MAX_FRAMES_IN_FLIGHT == 2, "descriptorSetLayouts 的初始化器个数必须和 MAX_FRAMES_IN_FLIGHT 同步");

        //每帧常量的绑定与大小按本 pass 的契约取：着色器加载时按同一份核对
        try
        {
            //UBO 每帧更新，走 HostWritable 类型（CPU 直接写），不走设备本地 + 中转。
            //映射由第一次 Write 建立，这里只负责分配
            for (DoodleGraphicsBuffer& buffer : m_passUbos)
            {
                buffer.Initialize(
                    *m_pDevice,
                    m_passLayout.uboSize,
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                    DoodleGraphicsBuffer::EMemoryType::HostWritable);
            }

            //创建UBO的DescriptorSetLayout
            const VkDescriptorSetLayoutCreateInfo descriptorSetLayoutInfo
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = 1,
                .pBindings = &m_passLayout.uboBinding
            };
            const auto descriptorSetLayoutCreateResult = vkCreateDescriptorSetLayout(
                m_pDevice->GetLogicalDevice(),
                &descriptorSetLayoutInfo,
                nullptr,
                &m_passUboDescriptorSetLayout);
            if (descriptorSetLayoutCreateResult != VK_SUCCESS)
            {
                throw std::runtime_error("failed to create the per-frame constants descriptor set layout!");
            }

            //创建DescriptorPool
            constexpr VkDescriptorPoolSize descriptorPoolSize
            {
                .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .descriptorCount = MAX_FRAMES_IN_FLIGHT
            };
            const VkDescriptorPoolCreateInfo descriptorPoolInfo
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .flags = 0,
                .maxSets = MAX_FRAMES_IN_FLIGHT,
                .poolSizeCount = 1,
                .pPoolSizes = &descriptorPoolSize
            };
            const auto descriptorPoolCreateResult = vkCreateDescriptorPool(
                m_pDevice->GetLogicalDevice(),
                &descriptorPoolInfo,
                nullptr,
                &m_passUboDescriptorPool);
            if (descriptorPoolCreateResult != VK_SUCCESS)
            {
                throw std::runtime_error("failed to create the per-frame constants descriptor pool!");
            }

            //从DescriptorPool中分配DescriptorSet
            VkDescriptorSetLayout descriptorSetLayouts[MAX_FRAMES_IN_FLIGHT]{m_passUboDescriptorSetLayout, m_passUboDescriptorSetLayout};
            const VkDescriptorSetAllocateInfo descriptorSetAllocInfo
            {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = m_passUboDescriptorPool,
                .descriptorSetCount = MAX_FRAMES_IN_FLIGHT,
                //pSetLayouts 要求「每个集合一个布局句柄」，不会自动广播同一个布局，所以即使所有集合共用同一份布局，也要把它重复 N 次
                .pSetLayouts = descriptorSetLayouts
            };
            const auto descriptorSetAllocResult = vkAllocateDescriptorSets(
                m_pDevice->GetLogicalDevice(),
                &descriptorSetAllocInfo,
                m_passUboDescriptorSets.data());
            if (descriptorSetAllocResult != VK_SUCCESS)
            {
                throw std::runtime_error("failed to allocate the per-frame constants descriptor sets!");
            }

            //把第 i 块 UBO 接到第 i 个集合的 binding 上。
            //这一步是 host 侧更新，不是录制命令；集合在首次绘制前写完，之后不再改
            for (std::size_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
            {
                const VkDescriptorBufferInfo bufferInfo
                {
                    .buffer = m_passUbos[i].GetBuffer(),
                    .offset = 0,
                    .range = m_passLayout.uboSize
                };

                const VkWriteDescriptorSet descriptorWrite
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstSet = m_passUboDescriptorSets[i],
                    .dstBinding = m_passLayout.uboBinding.binding,
                    .dstArrayElement = 0,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    .pBufferInfo = &bufferInfo
                };

                vkUpdateDescriptorSets(m_pDevice->GetLogicalDevice(), 1, &descriptorWrite, 0, nullptr);
            }
        }
        catch (...)
        {
            //任一步失败都走同一套清理：池 → 布局 → UBO；然后再把异常交给调用方
            DestroyPassUboResources();
            throw;
        }
    }

    void DoodleRenderPass::DestroyPassUboResources()
    {
        //池先走：集合的寿命与池一致，随池一起失效
        if (m_passUboDescriptorPool != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorPool(m_pDevice->GetLogicalDevice(), m_passUboDescriptorPool, nullptr);
            m_passUboDescriptorPool = VK_NULL_HANDLE;
        }

        //布局只在创建管线布局时被读过一次；管线已经先于这里销毁
        if (m_passUboDescriptorSetLayout != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorSetLayout(m_pDevice->GetLogicalDevice(), m_passUboDescriptorSetLayout, nullptr);
            m_passUboDescriptorSetLayout = VK_NULL_HANDLE;
        }

        //在池销毁后把悬空值擦掉
        m_passUboDescriptorSets.fill(VK_NULL_HANDLE);

        //Destroy 内部会先解除持久映射，再销毁 buffer/memory；未初始化时是空操作
        for (DoodleGraphicsBuffer& buffer : m_passUbos)
        {
            buffer.Destroy();
        }
    }
}
