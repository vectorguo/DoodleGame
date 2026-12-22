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

        //派生类调用前已绑好附件来源；向它要一次附件格式，之后新建的管线都按这份建
        m_passAttachmentFormats = GetAttachmentFormats();

        //每帧常量资源，每个 pass 一份
        CreatePassUboResources();
    }

    void DoodleRenderPass::Destroy()
    {
        //显式销毁让回收时机确定；析构也会兜底，这里先清表置空，随后析构里触发的 Destroy 都是空操作
        DestroyPipelines();

        //管线先走：它们的管线布局引用每帧常量的描述符集布局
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
        //预留：本 pass 录制之后的每帧收尾，现在无事可做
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
        //现取一份和建管线时用的那份比：只变尺寸时格式相同，管线不用动
        const DoodleRenderPassAttachmentFormats attachmentFormats = GetAttachmentFormats();
        if (attachmentFormats == m_passAttachmentFormats)
        {
            return;
        }

        //每条管线原地重建：对象不动，交出去的引用有效
        for (auto& pair : m_pipelines)
        {
            pair.second->Rebuild(attachmentFormats);
        }

        //全部成功才记下新格式
        m_passAttachmentFormats = attachmentFormats;
    }

    void DoodleRenderPass::CreatePipeline(const DoodleShader& shader)
    {
        //已经建过就直接返回：预热队列重复投递同一个着色器时只是一次查表
        if (m_pipelines.contains(&shader))
        {
            return;
        }

        //没有本 pass 的描述：队列里可能有别的 pass 专用的着色器，正常跳过
        const DoodleShaderPass* pShaderPass = shader.GetPass(m_passType);
        if (pShaderPass == nullptr)
        {
            return;
        }

        //先建后收：初始化失败时不进表；emplace 失败时 unique_ptr 析构，由析构里的 Destroy 兜底回收
        auto pPipeline = std::make_unique<DoodleVulkanPipelineObject>();
        pPipeline->Initialize(
        {
            //逐绘制项数据走 push constant，范围取自本 pass 的契约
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
        //每帧常量的绑定与大小按本 pass 的契约取：着色器加载时按同一份核对
        try
        {
            //UBO 每帧更新，走 HostWritable（CPU 直接写）；映射由第一次 Write 建立，这里只负责分配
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

            //每帧常量用一个固定大小的池：MAX_FRAMES_IN_FLIGHT 个 UBO 描述符、同样多的集合
            m_passUboDescriptorPool.Initialize(
                *m_pDevice,
                {
                    .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                    .descriptorCount = MAX_FRAMES_IN_FLIGHT
                },
                MAX_FRAMES_IN_FLIGHT);

            //从池里分配每在途帧一个集合
            const VkResult descriptorSetAllocResult = m_passUboDescriptorPool.Allocate(
                m_passUboDescriptorSetLayout,
                MAX_FRAMES_IN_FLIGHT,
                m_passUboDescriptorSets.data());
            if (descriptorSetAllocResult != VK_SUCCESS)
            {
                throw std::runtime_error("failed to allocate the per-frame constants descriptor sets!");
            }

            //把第 i 块 UBO 接到第 i 个集合的 binding 上；host 侧更新，首次绘制前写完，之后不再改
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
            //任一步失败都走同一套清理，再把异常交给调用方
            DestroyPassUboResources();
            throw;
        }
    }

    void DoodleRenderPass::DestroyPassUboResources()
    {
        //池先走：集合的寿命与池一致，随池一起失效
        m_passUboDescriptorPool.Destroy();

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
