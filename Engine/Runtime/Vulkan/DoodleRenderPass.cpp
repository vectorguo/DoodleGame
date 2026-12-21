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
        //显式销毁让回收时机确定；析构也会兜底，这里先置空，随后清表触发的析构都是空操作
        DestroyPipelines();

        //管线先走：它们的管线布局引用每帧常量的描述符集布局。然后拆本 pass 的常量资源
        DestroyPassUboResources();

        m_pDevice = nullptr;
    }

    void DoodleRenderPass::PreRender(const DoodleFrameContext& frameContext)
    {
        //帧栅栏之后、录制之前：先把本帧的每帧常量写好
        UpdatePassUbo(frameContext);
    }

    void DoodleRenderPass::PostRender(const DoodleFrameContext& frameContext)
    {
        //预留：本 pass 录制之后的每帧收尾，现在没有要做的事
        (void)frameContext;
    }

    void DoodleRenderPass::WarmupShaders(const std::vector<const DoodleShader*>& shaders)
    {
        for (const DoodleShader* pShader : shaders)
        {
            if (pShader != nullptr)
            {
                CreatePipeline(*pShader);
            }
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
        for (auto& pair : m_pipelines)
        {
            pair.second->Rebuild(attachmentFormats);
        }

        //全部成功才记下新格式：之后再解析的管线也用它
        m_passAttachmentFormats = attachmentFormats;
    }

    void DoodleRenderPass::CreatePipeline(const DoodleShader& shader)
    {
        //已经有就直接返回：预热队列重复投递同一个着色器时只是一次查表
        if (m_pipelines.contains(&shader))
        {
            return;
        }

        //没有本 pass 的描述：队列里可能有别的 pass 专用的着色器，正常跳过。
        //不抛异常，让「本 pass 用不到」和「建不出来」分开处理
        const DoodleShaderPass* pShaderPass = shader.GetPass(m_passType);
        if (pShaderPass == nullptr)
        {
            return;
        }

        //先建后收：Initialize 失败时自己收掉已建部分，对象回到未初始化状态；
        //成功之后才放进表，表里不会出现半截对象。emplace 因内存不足失败时，
        //持有对象的 unique_ptr 析构，由析构里的 Destroy 兜底回收
        auto pPipeline = std::make_unique<DoodleVulkanPipelineObject>();
        pPipeline->Initialize(
        {
            //逐绘制项数据走 push constant：管线布局按契约里的范围声明，
            //派生 pass 录制时的 vkCmdPushConstants 读 m_passLayout.drawItemDataRange，是同一份
            .device = *m_pDevice,
            .passUboDescriptorSetLayout = m_passUboDescriptorSetLayout,
            .shaderDescriptorSetLayout = shader.GetShaderDescriptorSetLayout(),
            .pushConstantRange = m_passLayout.drawItemDataRange,
            .attachmentFormats = m_passAttachmentFormats,
            .shaderPass = *pShaderPass
        });
        m_pipelines.emplace(&shader, std::move(pPipeline));
    }

    const DoodleVulkanPipelineObject* DoodleRenderPass::GetPipeline(const DoodleShader& shader) const
    {
        const auto it = m_pipelines.find(&shader);
        return it != m_pipelines.end() ? it->second.get() : nullptr;
    }

    void DoodleRenderPass::DestroyPipelines()
    {
        for (auto& pair : m_pipelines)
        {
            pair.second->Destroy();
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
