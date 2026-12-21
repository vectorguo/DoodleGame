//
//  DoodleForwardPass.cpp
//  Doodle
//
//  Created by 郭智 on 2026/11/8.
//

#include "DoodleForwardPass.h"
#include "DoodleForwardPassData.h"

#include "DoodleDepthImages.h"
#include "DoodleSwapChain.h"
#include "Platform/DoodleLog.h"
#include "Rendering/DoodleCamera.h"
#include "Rendering/DoodleFrameContext.h"
#include "Rendering/DoodleLight.h"
#include "Rendering/DoodleMaterial.h"
#include "Rendering/DoodleShaderProperty.h"
#include "Rendering/DoodleMesh.h"
#include "Rendering/DoodleShader.h"

namespace Doodle
{
    void DoodleForwardPass::Initialize(const DoodleForwardPassInitInfo& info)
    {
        m_pSwapChain = &info.swapChain;
        m_pDepthImages = &info.depthImages;

        //基类初始化时会来取附件格式，附件来源必须先绑好
        DoodleRenderPass::Initialize(info.device);
    }

    DoodleRenderPassAttachmentFormats DoodleForwardPass::GetAttachmentFormats() const
    {
        return
        {
            .colorFormats = {m_pSwapChain->GetImageFormat()},
            .depthFormat = m_pDepthImages->GetFormat(),
            .sampleCount = VK_SAMPLE_COUNT_1_BIT
        };
    }

    void DoodleForwardPass::UpdatePassUbo(const DoodleFrameContext& frameContext)
    {
        DoodleForwardPassUbo ubo;

        ubo.view = frameContext.camera.GetViewMatrix();

        //相机给出的已是最终投影（含 Vulkan Y 翻转与预旋转），原样写入
        ubo.proj = frameContext.camera.GetProjectionMatrix();

        //方向已由 GetDirection 归一化，颜色预乘强度。
        //没有启用的光源时颜色写零，着色器只剩环境项；方向填定值只为让 UBO 内容确定
        if (frameContext.pLight != nullptr)
        {
            ubo.lightDirection = glm::vec4(frameContext.pLight->GetDirection(), 0.0f);
            ubo.lightColor = glm::vec4(frameContext.pLight->GetColor() * frameContext.pLight->GetIntensity(), 0.0f);
        }
        else
        {
            ubo.lightDirection = glm::vec4(0.0f, 0.0f, -1.0f, 0.0f);
            ubo.lightColor = glm::vec4(0.0f);
        }

        m_passUbos[frameContext.frameIndex].Write(&ubo, sizeof(ubo));
    }

    void DoodleForwardPass::Render(const DoodleFrameContext& frameContext, const DoodleRenderPassContext& passContext)
    {
        //材质描述符集与绘制项按下标一一对应。必须在录制前检查：
        //录到一半抛出，调用方随后 end 命令缓冲会撞校验错误
        if (passContext.materialDescriptorSets.size() != frameContext.drawItems.size())
        {
            throw std::invalid_argument("material descriptor sets must match the number of draw items");
        }

        RecordImageTransitionToColorAttachment(frameContext);
        RecordImageTransitionToDepthAttachment(frameContext);

        RecordBeginRendering(frameContext);
        RecordDrawItems(frameContext, passContext);
        RecordEndRendering(frameContext);

        RecordImageTransitionToPresent(frameContext);
    }

    void DoodleForwardPass::RecordBeginRendering(const DoodleFrameContext& frameContext) const
    {
        const VkCommandBuffer commandBuffer = frameContext.commandBuffer;
        const VkExtent2D imageExtent = m_pSwapChain->GetImageExtent();

        //两个附件的 imageLayout 只声明附件此刻的布局、不触发转换，
        //必须与开画前那两条屏障的 newLayout 一致
        const VkRenderingAttachmentInfo colorAttachment
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = m_pSwapChain->GetImageView(frameContext.imageIndex),
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue = {.color = {.float32 = {0.0f, 0.0f, 0.0f, 1.0f}}}
        };

        const VkRenderingAttachmentInfo depthAttachment
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = m_pDepthImages->GetImageView(frameContext.frameIndex),
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            //画完不再使用，瓦片式 GPU 可以省掉写回显存
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            //1.0 为远平面
            .clearValue = {.depthStencil = {.depth = 1.0f, .stencil = 0}}
        };

        const VkRenderingInfo renderingInfo
        {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea =
            {
                .offset = {0, 0},
                .extent = imageExtent,   //渲染区域应与附件尺寸一致，不一致时驱动要额外处理边界，会变慢
            },
            .layerCount = 1,   //图像数组的层数，与 imageArrayLayers 一致，不是图像张数
            .colorAttachmentCount = 1,
            .pColorAttachments = &colorAttachment,
            .pDepthAttachment = &depthAttachment
        };

        vkCmdBeginRendering(commandBuffer, &renderingInfo);

        //视口与剪裁是管线的动态状态，交换链尺寸变了不用重建管线
        const VkViewport viewport
        {
            .x = 0.0f,
            .y = 0.0f,
            .width = static_cast<float>(imageExtent.width),
            .height = static_cast<float>(imageExtent.height),
            .minDepth = 0.0f,
            .maxDepth = 1.0f
        };
        vkCmdSetViewport(commandBuffer, 0, 1, &viewport);

        const VkRect2D scissor
        {
            .offset = {0, 0},
            .extent = imageExtent
        };
        vkCmdSetScissor(commandBuffer, 0, 1, &scissor);

        //每帧常量（set 0）是 pass 级状态，和视口、剪裁一起在这里绑。
        //布局借第一条能画的绘制项的管线：本 pass 所有管线布局对 set 0 兼容，换管线不会让它失效。
        //一条能画的都没有时不用绑，绘制循环也不会用到
        const DoodleVulkanPipelineObject* pReferencePipeline = nullptr;
        for (const DoodleDrawItem& drawItem : frameContext.drawItems)
        {
            pReferencePipeline = GetPipeline(drawItem);
            if (pReferencePipeline != nullptr)
            {
                break;
            }
        }

        if (pReferencePipeline != nullptr)
        {
            const VkDescriptorSet passUboDescriptorSet = m_passUboDescriptorSets[frameContext.frameIndex];
            vkCmdBindDescriptorSets(
                commandBuffer,
                VK_PIPELINE_BIND_POINT_GRAPHICS,
                pReferencePipeline->GetPipelineLayout(),
                kPerFrameConstantsSetIndex,
                1,
                &passUboDescriptorSet,
                0,
                nullptr);
        }
    }

    void DoodleForwardPass::RecordDrawItems(const DoodleFrameContext& frameContext, const DoodleRenderPassContext& passContext) const
    {
        const VkCommandBuffer commandBuffer = frameContext.commandBuffer;
        const VkPushConstantRange drawItemDataRange = m_passLayout.drawItemDataRange;

        //已经绑定的PipelineObject
        const DoodleVulkanPipelineObject* pBoundPipeline = nullptr;

        VkDescriptorSet boundMaterialDescriptorSet = VK_NULL_HANDLE;
        for (std::size_t i = 0; i < frameContext.drawItems.size(); ++i)
        {
            const DoodleDrawItem& drawItem = frameContext.drawItems[i];
            const auto& mesh = *drawItem.pMesh;
            const auto& submesh = mesh.GetSubmesh(drawItem.submeshIndex);
            const auto& material = *drawItem.pMaterial;

            //管线在预热时已建好，这里只查表。查不到说明着色器没有 forward 描述（配置错误），跳过不画
            const DoodleShader* pShader = material.GetShader();
            const DoodleVulkanPipelineObject* pPipeline = GetPipeline(drawItem);
            if (pPipeline == nullptr)
            {
                ReportMissingPipeline(pShader);
            }
            else
            {
                if (pPipeline != pBoundPipeline)
                {
                    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pPipeline->GetGraphicsPipeline());
                    pBoundPipeline = pPipeline;

                    //各着色器的 set 1 布局可能不同，换管线后必须重绑
                    boundMaterialDescriptorSet = VK_NULL_HANDLE;
                }

                //材质贴图（set 1），与绘制项同下标；着色器没有声明贴图时为空，不绑
                const VkDescriptorSet materialDescriptorSet = passContext.materialDescriptorSets[i];
                if (materialDescriptorSet != VK_NULL_HANDLE && materialDescriptorSet != boundMaterialDescriptorSet)
                {
                    vkCmdBindDescriptorSets(
                        commandBuffer,
                        VK_PIPELINE_BIND_POINT_GRAPHICS,
                        pPipeline->GetPipelineLayout(),
                        kShaderPropertySetIndex,
                        1,
                        &materialDescriptorSet,
                        0,
                        nullptr);
                    boundMaterialDescriptorSet = materialDescriptorSet;
                }

                //push 范围取自本 pass 的契约，与建管线布局用的是同一份。
                //基色在这里从 sRGB 转线性：贴图采样结果是线性的，两者相乘要在同一空间
                const DoodleForwardPassDrawItemData drawItemData
                {
                    .localToWorld = drawItem.localToWorld,
                    .baseColor = material.GetBaseColor().SRGBToLinear().ToVec4()
                };
                vkCmdPushConstants(
                    commandBuffer,
                    pPipeline->GetPipelineLayout(),
                    drawItemDataRange.stageFlags,
                    drawItemDataRange.offset,
                    drawItemDataRange.size,
                    &drawItemData);

                //每个网格一条顶点流，对应管线顶点输入的 binding 0
                const VkBuffer vertexBuffer = mesh.GetVertexBuffer();
                constexpr VkDeviceSize offset = 0;
                vkCmdBindVertexBuffers(commandBuffer, 0, 1, &vertexBuffer, &offset);

                //DoodleMesh 的索引统一是 uint32_t
                vkCmdBindIndexBuffer(commandBuffer, mesh.GetIndexBuffer(), 0, VK_INDEX_TYPE_UINT32);

                //子网格是共享索引缓冲里的一段；索引值直接指向整份顶点缓冲，vertexOffset 为 0
                vkCmdDrawIndexed(commandBuffer,
                    submesh.indexCount,
                    1,
                    submesh.firstIndex,
                    0,
                    0);
            }
        }
    }

    void DoodleForwardPass::RecordEndRendering(const DoodleFrameContext& frameContext) const
    {
        vkCmdEndRendering(frameContext.commandBuffer);
    }

    const DoodleVulkanPipelineObject* DoodleForwardPass::GetPipeline(const DoodleDrawItem& drawItem) const
    {
        const DoodleShader* pShader = drawItem.pMaterial->GetShader();
        return pShader != nullptr ? DoodleRenderPass::GetPipeline(*pShader) : nullptr;
    }

    void DoodleForwardPass::RecordImageTransitionToColorAttachment(const DoodleFrameContext& frameContext) const
    {
        //oldLayout 取 UNDEFINED：旧内容反正要被清屏，不依赖上一帧留下的布局，
        //首帧、交换链重建后与平时走同一条路
        //
        //srcStageMask 必须与 DoodleVulkanManager::EndFrame 里等 imageAvailable 的 stageMask 一致，
        //转换才会排在这个信号量之后，否则呈现引擎可能还在读这张图。
        //srcAccessMask 取 NONE：之前只有呈现引擎读过它，读后写只需执行依赖
        const VkImageMemoryBarrier2 barrier
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .srcAccessMask = VK_ACCESS_2_NONE,
            .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            //交换链同族用 EXCLUSIVE、异族用 CONCURRENT，都不需要转移所有权
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = m_pSwapChain->GetImage(frameContext.imageIndex),
            .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };

        const VkDependencyInfo dependencyInfo
        {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &barrier
        };

        vkCmdPipelineBarrier2(frameContext.commandBuffer, &dependencyInfo);
    }

    void DoodleForwardPass::RecordImageTransitionToDepthAttachment(const DoodleFrameContext& frameContext) const
    {
        //带模板的格式要把模板切面一起声明
        const VkImageAspectFlags aspectMask =
            DoodleDepthImages::HasStencilComponent(m_pDepthImages->GetFormat())
                ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
                : VK_IMAGE_ASPECT_DEPTH_BIT;

        //src 为空：深度图每在途帧一张，本槽位上一轮的使用已由 DoodleVulkanManager::BeginFrame
        //等帧栅栏保证完成，这条屏障只转布局。oldLayout 取 UNDEFINED，理由同颜色附件。
        //dst 两个阶段都写：深度测试落在 early 还是 late 取决于着色器
        const VkImageMemoryBarrier2 barrier
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
            .srcAccessMask = VK_ACCESS_2_NONE,
            .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT
                          | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
            .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                           | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = m_pDepthImages->GetImage(frameContext.frameIndex),
            .subresourceRange =
            {
                .aspectMask = aspectMask,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };

        const VkDependencyInfo dependencyInfo
        {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &barrier
        };

        vkCmdPipelineBarrier2(frameContext.commandBuffer, &dependencyInfo);
    }

    void DoodleForwardPass::RecordImageTransitionToPresent(const DoodleFrameContext& frameContext) const
    {
        //srcAccessMask 取 COLOR_ATTACHMENT_WRITE：刚画的颜色要在转布局之前可用，
        //写成 NONE 呈现可能读到半成品。
        //dst 为空：交给呈现引擎的同步由 renderFinished 信号量负责（EndFrame 里按 ALL_COMMANDS signal）
        const VkImageMemoryBarrier2 barrier
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_NONE,
            .dstAccessMask = VK_ACCESS_2_NONE,
            .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = m_pSwapChain->GetImage(frameContext.imageIndex),
            .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1
            }
        };

        const VkDependencyInfo dependencyInfo
        {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = 1,
            .pImageMemoryBarriers = &barrier
        };

        vkCmdPipelineBarrier2(frameContext.commandBuffer, &dependencyInfo);
    }

    void DoodleForwardPass::ReportMissingPipeline(const DoodleShader* pShader) const
    {
        //配置错误不会自己消失：同一个着色器只在第一次遇到时报
        if (!m_reportedMissingPipelineShaders.insert(pShader).second)
        {
            return;
        }

        const std::string message =
            "forward pass: shader '" +
            (pShader != nullptr ? pShader->GetAssetPath() : std::string("<none>")) +
            "' has no forward pass description, draw items using it are skipped";
        Log::Error(message.c_str());
    }
}
