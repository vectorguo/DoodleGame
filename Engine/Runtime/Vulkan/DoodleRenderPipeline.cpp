//
//  DoodleRenderPipeline.cpp
//  Doodle
//
//  Created by 郭智 on 2026/11/9.
//

#include "DoodleRenderPipeline.h"

#include "DoodlePipelineWarmupQueue.h"
#include "DoodleSwapChain.h"
#include "DoodleVulkanConfig.h"
#include "DoodleVulkanDevice.h"
#include "DoodleVulkanManager.h"
#include "Rendering/DoodleFrameContext.h"
#include "Rendering/DoodleShaderProperty.h"

namespace Doodle
{
    DoodleRenderPipeline* DoodleRenderPipeline::s_pInstance = nullptr;

    void DoodleRenderPipeline::Initialize(const DoodleVulkanManager& vulkanManager)
    {
        //只从后端取本次初始化需要的两样；以后要用新的后端服务，也从这个参数取，
        //Initialize 的签名与调用点不再变
        const DoodleVulkanDevice& device = vulkanManager.GetDevice();
        m_pDevice = &device;

        const DoodleSwapChain& swapChain = vulkanManager.GetSwapChain();
        m_pSwapChain = &swapChain;

        try
        {
            //深度图按交换链尺寸建。前向 pass 只吃它的格式，不吃对象本身
            m_depthImages.Initialize(device, swapChain.GetImageExtent());

            //材质描述符池（自增长）：集合按材质第一次绘制时由材质自己分配。
            //与默认白图一起：默认白图的上传借命令管理层的传输池 ——
            //门面必须先初始化命令管理层
            m_materialDescriptorPool.Initialize(
                device,
                {
                    .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    .descriptorCount = MATERIAL_DESCRIPTOR_SETS_PER_POOL * kMaxShaderProperties
                },
                MATERIAL_DESCRIPTOR_SETS_PER_POOL);

            //1×1 白图：材质没配的贴图属性绑定它，着色器只有一条采样路径
            constexpr unsigned char kWhitePixel[4] = {255, 255, 255, 255};
            m_defaultMaterialTexture.Initialize(device, 1, 1, kWhitePixel, sizeof(kWhitePixel));

            //驱动编译缓存先建：管线对象建管线时从静态入口取它，
            //所以必须排在第一条管线建出来之前
            m_pipelineCompileCache.Initialize(device, {});

            //初始化ShadowPass
            m_shadowPass.Initialize(
            {
                .device = device
            });

            //初始化ForwardPass
            m_forwardPass.Initialize(
            {
                .device = device,
                .swapChain = swapChain,
                .depthImages = m_depthImages
            });
        }
        catch (...)
        {
            Destroy();
            throw;
        }
    }

    void DoodleRenderPipeline::Destroy()
    {
        //待预热队列里是着色器的非拥有指针，资产可能已经先于本类销毁。
        //这里只丢指针、不解引用；放在早退之前，从未初始化的幂等路径也走一次
        m_pipelineWarmupQueue.Clear();

        if (m_pDevice != nullptr)
        {
            //按「使用者先、被使用者后」拆；pass 按渲染顺序的逆序走。
            //
            //pass 先走：管线与各自的每帧常量资源都由 pass 自己拆；接着驱动编译缓存；
            //材质描述符池（集合随之失效）与默认白图；
            //深度图不依赖上面的任何一层，最后走
            const auto passes = GetRenderPasses();
            for (auto iter = passes.rbegin(); iter != passes.rend(); ++iter)
            {
                (*iter)->Destroy();
            }
            m_pipelineCompileCache.Destroy();
            m_materialDescriptorPool.Destroy();
            m_defaultMaterialTexture.Destroy();
            m_depthImages.Destroy();

            m_pSwapChain = nullptr;
            m_pDevice = nullptr;
        }
    }

    void DoodleRenderPipeline::Render(const DoodleFrameContext& frameContext)
    {
        //材质 set 1 不在本层逐项解析：pass 拿到共享的材质描述符池与默认白图，
        //绘制某个材质时由材质自己首次分配并缓存 set 1。frameContext / passContext
        //只在本次 Render 期间有效。帧索引 / 图像索引 / 命令缓冲 / 绘制项都在
        //frameContext 里，不重复放进 passContext
        const DoodleRenderPassContext passContext
        {
            .materialDescriptorPool = m_materialDescriptorPool,
            .defaultMaterialTexture = m_defaultMaterialTexture
        };

        //按渲染顺序把每个 pass 录进同一条命令缓冲；pass 自己的附件与每帧常量
        //由各自的 pass 负责。每个 pass 依次 PreRender（写本帧常量）→ Render（录命令）→
        //PostRender（收尾）：本函数在 BeginFrame 的帧栅栏之后调用，这一帧的 UBO 已不再被 GPU 读
        for (auto* pRenderPass : GetRenderPasses())
        {
            pRenderPass->PreRender(frameContext);
            pRenderPass->Render(frameContext, passContext);
            pRenderPass->PostRender(frameContext);
        }
    }

    void DoodleRenderPipeline::WarmupPipelines()
    {
        //稳态队列为空，本函数只是一次加锁与一次判空 —— 成本不随绘制项数量增长
        const std::vector<const DoodleShader*> pendingShaders = m_pipelineWarmupQueue.Drain();
        if (pendingShaders.empty())
        {
            return;
        }

        //按渲染顺序逐个分发 —— 本函数只负责排空与分发，
        //每个 pass 自己决定要什么管线
        for (auto* pRenderPass : GetRenderPasses())
        {
            pRenderPass->WarmupShaders(pendingShaders);
        }
    }

    void DoodleRenderPipeline::OnSurfaceLost()
    {
        //深度图按交换链尺寸分配，表面没了就失去尺寸依据。
        //管线、per-pass 常量与描述符资源都与表面无关，保留下来 —— 重建它们代价太大
        m_depthImages.Destroy();
    }

    void DoodleRenderPipeline::OnSwapChainRecreated()
    {
        //旧深度图按旧尺寸分配，先拆再建。Destroy 幂等：
        //OnSurfaceLost 刚拆过、或交换链只是尺寸变了，两条路都能安全走到这里
        m_depthImages.Destroy();
        m_depthImages.Initialize(*m_pDevice, m_pSwapChain->GetImageExtent());

        //尺寸变化不影响管线（视口与剪裁是动态状态）；只有颜色 / 深度格式或
        //采样数真的变了，对应的管线才原地重建。判断在各 pass 里：按自己的附件现取格式，
        //和自己记下的那份比。这里按渲染顺序挨个通知，以后加 pass 不用改这一处
        for (auto* pRenderPass : GetRenderPasses())
        {
            pRenderPass->OnAttachmentsRecreated();
        }
    }

    std::array<DoodleRenderPass*, 2> DoodleRenderPipeline::GetRenderPasses()
    {
        //渲染顺序：阴影先、前向后。Destroy 逆序遍历这个数组
        return { &m_shadowPass, &m_forwardPass };
    }
}
