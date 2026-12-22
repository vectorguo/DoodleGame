//
//  DoodleRenderPass.h
//  Doodle
//
//  Created by 郭智 on 2026/11/8.
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "DoodleDescriptorPool.h"
#include "DoodleGraphicsBuffer.h"
#include "DoodleRenderPassAttachmentFormats.h"
#include "DoodleRenderPassLayout.h"
#include "DoodleVulkanConfig.h"
#include "DoodleVulkanPipelineObject.h"

namespace Doodle
{
    //只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;
    class DoodleShader;
    struct DoodleFrameContext;

    /**
     * 渲染 pass 基类：持有一种 pass（EDoodleRenderPassType）的全部管线与本 pass 的每帧常量资源
     *
     * 派生类报上自己的类型，负责自己的附件与 Render 录制，并通过 GetAttachmentFormats 报出附件格式；
     * 基类按构造时绑定的 DoodleRenderPassLayout 管每帧常量（UBO / 描述符集布局 / 池 / 集合）与
     * 「着色器 → 管线」表。材质 set 1 不归本类（见 DoodleMaterial::GetOrCreateDescriptorSet）。
     *
     * **管线表**：每个着色器在本 pass 一条管线，键是着色器资产指针（资产常驻、地址稳定），多个材质
     * 共用同一条。管线只记资产里的 pass 数据地址、不拷贝，卸载着色器前要先把它的管线从表里拆掉。
     * 管线对象单独堆分配，原地重建不换地址，GetPipeline 返回的指针在 Destroy 之前一直有效。
     * 表不按字节码内容去重，也不淘汰，规模只跟着着色器数量走。
     *
     * **附件格式**：基类记下管线建的时候用的那份（m_passAttachmentFormats），新建的管线都按它建；
     * OnAttachmentsRecreated 时现取一份比，变了才原地重建全部管线。
     *
     * **线程**：只有渲染线程使用，不加锁。
     *
     * **生命周期**：由 DoodleRenderPipeline 持有，排在材质描述符池与驱动编译缓存之后建、之前拆。
     * Destroy 先拆管线，再拆常量资源（池 → 布局 → UBO）。派生类不要覆盖 Destroy；以后自己持有
     * 资源时在 Destroy 末尾加清理钩子。
     *
     * 不可复制：表里的管线各自持有句柄
     */
    class DoodleRenderPass
    {
    protected:
        /**
         * @param passType 这个 pass 是哪一种；基类按它绑定布局（GetRenderPassLayout）
         */
        explicit DoodleRenderPass(const EDoodleRenderPassType passType)
            : m_passType(passType)
            , m_passUboDescriptorPool(DoodleDescriptorPool::EMode::Fixed)
            , m_passLayout(GetRenderPassLayout(passType))
        {
        }

    public:
        virtual ~DoodleRenderPass() = default;

        DoodleRenderPass(const DoodleRenderPass&) = delete;
        DoodleRenderPass& operator=(const DoodleRenderPass&) = delete;

        /**
         * 销毁这个 pass 的全部管线与常量资源
         *
         * 可重复调用，派生类不要覆盖（见类注释）。
         * 前置条件：GPU 已空闲、没有线程还在用这个 pass
         */
        virtual void Destroy();

        /**
         * 把一个 pass 录进给定的命令缓冲
         *
         * 录什么（附件转换、管线、描述符、顶点缓冲、draw）由派生类决定；命令缓冲的 begin / end
         * 与提交归 DoodleVulkanManager。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         *
         * @note 前置条件：命令缓冲已经 begin、尚未 end；GPU 不会在本 pass 录制期间改写它引用的附件
         */
        virtual void Render(const DoodleFrameContext& frameContext) = 0;

        /**
         * 本 pass 录制之前的每帧准备：写本帧的每帧常量（UpdatePassUbo），不录命令
         *
         * 由 DoodleRenderPipeline 在每个 pass 的 Render 之前调用，位于 BeginFrame 的帧栅栏之后。
         * 非虚，与 PostRender 成对；不叫 Begin / End 是因为工程里 Begin / End 指要配对收尾的作用域。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         */
        void PreRender(const DoodleFrameContext& frameContext);

        /**
         * 本 pass 录制之后的每帧收尾，与 PreRender 成对
         *
         * 由 DoodleRenderPipeline 在每个 pass 的 Render 之后、EndFrame 之前调用。现在没有要做的事，
         * 是预留的位置；Render 抛异常时不会调到这里，不要依赖它释放 PreRender 拿到的东西。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         */
        void PostRender(const DoodleFrameContext& frameContext);

        /**
         * 预建这批着色器在这个 pass 里会用到的管线，不录命令
         *
         * 由 DoodleRenderPipeline 在取帧之前每帧调用，输入是待预热队列排空出的刚初始化成功的着色器。
         * 单位是着色器：每个着色器在本 pass 只有一条管线。默认实现逐个 CreatePipeline，没有本 pass
         * 描述的着色器跳过（队列里可能有别的 pass 专用的着色器）；还不能建管线的 pass 覆盖成空实现。
         *
         * @param shaders 刚初始化成功、管线还没建的着色器
         *
         * @throw 管线建不出来时向上抛（同 CreatePipeline）
         *
         * @note 可重复调用，已建过的不会重建。前置条件：已初始化、未 Destroy
         */
        virtual void WarmupShaders(const std::vector<const DoodleShader*>& shaders);

        /**
         * 附件重建之后调用：现取一份附件格式和建管线时用的那份比，变了就原地重建全部管线
         *
         * 由 DoodleRenderPipeline 在交换链重建后对每个 pass 调用。只变尺寸时格式相同，管线不动
         * （视口与剪裁是动态状态）；重建只换管线本身，管线布局与对象地址不变。
         * 某条建失败时异常向上抛，记录的附件格式保持旧值（调用方随后走销毁流程）。
         *
         * @note 前置条件：GPU 已空闲；派生类的附件已经重建好；着色器资产都还活着
         */
        void OnAttachmentsRecreated();

    protected:
        /**
         * 绑定设备、按本 pass 的契约建每帧常量资源，并记下附件格式；此时还没有管线
         *
         * 由派生类在自己的 Initialize 里调用；调用前先绑好附件来源（这里会问 GetAttachmentFormats）。
         *
         * @param device 已初始化的 Vulkan 设备，必须活得比本 pass 久
         *
         * @throw std::runtime_error 常量资源建不出来；失败时已经建出的部分会被收掉
         *
         * @note 前置条件：尚未初始化
         */
        void Initialize(const DoodleVulkanDevice& device);

        /**
         * 确保某个着色器在本 pass 有管线；已经有，或没有本 pass 的描述时什么都不做
         *
         * 只由预热路径（WarmupShaders）调用：会建管线、可能抛异常，必须在录制任何命令之前。
         *
         * @throw 同 DoodleVulkanPipelineObject::Initialize；失败时表里不留任何东西
         */
        void CreatePipeline(const DoodleShader& shader);

        /**
         * 取某个着色器在本 pass 的管线；没建过时返回 nullptr，不建、不抛
         *
         * 录制路径只走这里。未命中说明着色器没有本 pass 的描述，由调用方决定跳过还是报告。
         */
        [[nodiscard]] const DoodleVulkanPipelineObject* GetPipeline(const DoodleShader& shader) const;

        /**
         * 把本帧的每帧常量写进这一帧的 UBO（m_passUbos[frameIndex].Write）
         *
         * 只由 PreRender 调用（帧栅栏之后、本 pass 录制之前）。暂时没有常量要写的 pass 给空实现。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         */
        virtual void UpdatePassUbo(const DoodleFrameContext& frameContext) = 0;

        /**
         * 本 pass 的颜色 / 深度附件格式与采样数，由派生类按自己的附件现取
         *
         * 基类只在 Initialize 与 OnAttachmentsRecreated 两处调用；还没有附件的 pass 返回占位值
         */
        [[nodiscard]] virtual DoodleRenderPassAttachmentFormats GetAttachmentFormats() const = 0;

    private:
        /**
         * 销毁表里的每条管线并清空
         */
        void DestroyPipelines();

        /**
         * 按本 pass 的契约建出每帧常量的 UBO、描述符集布局、池与集合；任一步失败都收掉已建部分再抛
         */
        void CreatePassUboResources();

        /**
         * 销毁每帧常量的池、描述符集布局与 UBO；顺序：池 → 布局 → UBO，必须在管线之后调用
         */
        void DestroyPassUboResources();

    private:
        /**
         * 这个 pass 是哪一种；构造时定下，之后不变
         */
        const EDoodleRenderPassType m_passType;

        /**
         * 表里管线建的时候用的附件格式与采样数：Initialize 时按 GetAttachmentFormats 记下，
         * 新建的管线都按它建；OnAttachmentsRecreated 全部重建成功后才换新
         */
        DoodleRenderPassAttachmentFormats m_passAttachmentFormats;

        /**
         * 每帧常量的描述符集布局；这个 pass 的所有管线布局都用它
         */
        VkDescriptorSetLayout m_passUboDescriptorSetLayout = VK_NULL_HANDLE;

        /**
         * 每帧常量的描述符池（固定模式）；集合随池一起失效
         */
        DoodleDescriptorPool m_passUboDescriptorPool;

        /**
         * 管线表：着色器 → 本 pass 的管线
         */
        std::unordered_map<const DoodleShader*, std::unique_ptr<DoodleVulkanPipelineObject>> m_pipelines;

    protected:
        /**
         * Vulkan设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 本 pass 的契约；构造时按 pass 类型取，指向进程生命期的静态对象，不持有
         *
         * 派生 pass 录制时的 push constant 范围与基类建管线布局用的都是其中的 drawItemDataRange
         */
        const DoodleRenderPassLayout& m_passLayout;

        /**
         * 每帧常量的 UBO：每在途帧一块，HostWritable 类型，不随交换链重建
         *
         * 派生类只在 UpdatePassUbo 里按 frameIndex 写
         */
        std::array<DoodleGraphicsBuffer, MAX_FRAMES_IN_FLIGHT> m_passUbos;

        /**
         * 每帧常量的描述符集：每在途帧一个，各自把该帧的 UBO 接到 binding 0
         *
         * 派生 pass 录制时按 frameIndex 取本帧那一个绑定
         */
        std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> m_passUboDescriptorSets{};
    };
}
