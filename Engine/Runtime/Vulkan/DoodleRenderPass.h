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
    class DoodleTexture;
    struct DoodleFrameContext;

    /**
     * 本帧各 pass 共用的输入
     *
     * 只装跨 pass 共享的东西；pass 自己的附件与常量资源都在 pass 内部（拥有或借用）。
     * 帧索引、图像索引、命令缓冲与绘制项都在 DoodleFrameContext 里，由 Render 的
     * 第一个参数提供。与 FrameContext 一样，只在本次 Render 期间有效。
     *
     * 命名口径：DoodleFrameContext 是整帧的输入与状态；本类是整帧共享的渲染资源；
     * 初始化输入用 ...InitInfo。
     */
    struct DoodleRenderPassContext
    {
        /**
         * 材质 set 1 的共享描述符池（自增长模式）
         *
         * 由 DoodleRenderPipeline 持有；pass 绘制时交给材质，材质首次用到某个
         * 属性时从它分配并写入自己的 set 1。set 0 的池不在这里，归各 pass 自己
         */
        DoodleDescriptorPool& materialDescriptorPool;

        /**
         * 材质没配的贴图属性绑定的 1×1 默认白图
         *
         * 由 DoodleRenderPipeline 持有；只读，写进材质 set 1 时用
         */
        const DoodleTexture& defaultMaterialTexture;
    };

    /**
     * 渲染 pass 基类：持有一种 pass 的全部管线与本 pass 的每帧常量资源
     *
     * 一个实例对应一种 pass（EDoodleRenderPassType）。具体是哪种由派生类决定：
     * DoodleForwardPass 是前向主 pass；以后阴影、延迟、后处理各派生一个。派生类在
     * 构造时报上自己的类型，负责自己的附件与 Render 录制，并按自己的附件报出格式
     * （GetAttachmentFormats：颜色 / 深度附件格式与采样数）；基类构造时按类型绑定 DoodleRenderPassLayout，
     * 负责每个 pass 一份的每帧常量（UBO / 描述符集）与逐绘制项数据范围，以及「着色器 → 管线」
     * 的创建、查找、持有与按附件格式原地重建。set 0 每帧常量的布局 / 池 / 集合由本类
     * 自己建与拆；材质 set 1 的集合由材质首次绘制时从渲染管线的共享池分配
     * （见 DoodleMaterial::GetOrCreateDescriptorSet），不在本类。
     *
     * **附件格式**：真相在派生类的附件来源里，派生类通过 GetAttachmentFormats 报。
     * 基类记一份表里管线建的时候用的（m_attachmentFormats）：Initialize 时问一次记下，之后新建的
     * 管线都按它建，表里始终是同一份格式。附件重建之后调 OnAttachmentsRecreated，
     * 现取一份和它比，变了才原地重建全部管线。建管线只读这份记录、不碰附件。
     *
     * **每个着色器在本 pass 一条管线**：键是着色器资产指针。渲染状态、顶点 / 实例
     * 格式、set 1 布局都是着色器描述的一部分，一个着色器在一个 pass 只有一份描述，
     * 不存在同一着色器要多条管线的情况。多个材质共用同一个着色器时，GetPipeline
     * 返回同一条管线；材质之间不同的是 set 1 与逐绘制项数据，不是管线。
     *
     * **按资产指针做键的前提**：着色器资产常驻，地址稳定（见 DoodleShader 的类注释）。
     * 同样的字节码出现在两个着色器资产里属于资产配置的重复，由资产侧的检查拦下；
     * 管线表不按内容去重，也因此不必对字节码做哈希与逐字节比对。
     *
     * **管线引用资产里的 pass 数据**：每条管线只记着色器 pass 数据的地址、不拷贝，
     * 原地重建时直接读资产里那份，所以资产要活到它的管线不再重建为止。退出时资产
     * 管理器先于渲染器销毁，那之后只剩 Destroy，不会再重建。以后卸载着色器时，
     * 要先把它的管线从各 pass 的表里拆掉，再销毁资产。
     *
     * **管线对象稳定**：每条管线单独堆上分配（unique_ptr），GetPipeline 返回的
     * 指针在 Destroy 之前一直有效。附件格式变化时 OnAttachmentsRecreated 原地重建，
     * 交出去的指针照样有效。
     *
     * **常驻，不淘汰**：管线数量等于本 pass 有描述的着色器数量，与世界多大无关，
     * 没有回收的必要。着色器资产同样常驻：大世界流式加载时卸载的是网格、贴图和
     * 材质，不是着色器。
     *
     * **线程**：只有渲染线程使用，不加锁（材质加载不再碰管线表，见 DoodleMaterial 的
     * 类注释）。以后要做后台并行预编译，再和任务系统一起定加锁范围 —— 管线表、附件
     * 格式都要重新过一遍。
     *
     * **生命周期**：由 DoodleRenderPipeline 持有，排在材质描述符池与驱动编译缓存之后建、
     * 之前拆 —— 原地重建时还要用到每帧常量的描述符集布局；驱动编译缓存由管线对象
     * 在创建时自己取（全进程静态句柄，见 DoodleVulkanPipelineCompileCache），本类不持有。
     * Destroy 先拆管线，再拆本 pass 的常量资源（池 → 布局 → UBO）。派生 pass 目前没有
     * 自己要拆的资源（前向 pass 的附件是借的）；以后哪个 pass 自己持有资源（比如阴影
     * pass 自己建 shadow map），在 Destroy 末尾加派生类的清理钩子，派生类不要覆盖 Destroy。
     *
     * 不可复制：表里的管线各自持有句柄
     */
    class DoodleRenderPass
    {
    protected:
        /**
         * @param passType 这个 pass 是哪一种：基类按它绑本 pass 的布局（GetRenderPassLayout）与着色器的描述
         */
        explicit DoodleRenderPass(const EDoodleRenderPassType passType)
            : m_passType(passType)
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
         * 可以重复调用，从未初始化时调用也安全。派生类不要覆盖本函数（见类注释）。
         * 前置条件：GPU 已空闲、没有线程还在用这个 pass
         */
        virtual void Destroy();

        /**
         * 把一个 pass 录进给定的命令缓冲
         *
         * 帧级数据（命令缓冲、帧 / 图像索引、绘制项）从 frameContext 取；
         * 材质 set 1 的共享池与默认白图从 passContext 取。pass 自己的附件与常量资源
         * 由派生类持有（拥有或借用）。附件怎么转布局、用哪条管线、怎么绑描述符
         * 与顶点缓冲、发多少 draw，都是这个 pass 的事；命令缓冲的 begin / end
         * 与提交归 DoodleVulkanManager。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         * @param passContext 本帧各 pass 共用的材质描述符池与默认白图；只在本次调用期间有效
         *
         * @note 前置条件：命令缓冲已经 begin、尚未 end；GPU 不会在本 pass
         *       录制期间改写它引用的附件
         */
        virtual void Render(const DoodleFrameContext& frameContext, const DoodleRenderPassContext& passContext) = 0;

        /**
         * 本 pass 录制之前的每帧准备：写本帧的每帧常量（UpdatePassUbo）
         *
         * 由 DoodleRenderPipeline 在每个 pass 的 Render 之前调用，位置在 BeginFrame 的
         * 帧栅栏之后 —— 栅栏保证这一帧的 UBO 不再被 GPU 读。不录任何命令。
         *
         * 非虚：调用时机与必做的步骤由基类定，派生类只实现其中的钩子（同 Initialize →
         * GetAttachmentFormats 的分工）。与 PostRender 成对，命名取 Pre / Post 而不是
         * Begin / End：Begin / End 在本工程指要配对收尾的作用域（BeginFrame / EndFrame、
         * BeginTransferCommand / EndTransferCommand），也容易和 Render 里的
         * vkCmdBeginRendering 混淆；这两个只是 Render 前后各一步，不开任何作用域。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         */
        void PreRender(const DoodleFrameContext& frameContext);

        /**
         * 本 pass 录制之后的每帧收尾，与 PreRender 成对
         *
         * 由 DoodleRenderPipeline 在每个 pass 的 Render 之后、EndFrame 之前调用。
         * 现在没有要做的事，是预留的位置：以后每个 pass 录完都要做的固定步骤放这里，
         * 需要派生类参与时在这里调一个 protected 钩子，不改 pipeline 的调用。
         *
         * Render 抛异常时不会调到这里：不要依赖它释放 PreRender 拿到的东西。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         */
        void PostRender(const DoodleFrameContext& frameContext);

        /**
         * 预先建出这批着色器在这个 pass 里会用到的管线，不录任何命令
         *
         * 由 DoodleRenderPipeline 在取帧之前每帧调用，输入是待预热队列
         * 排空的那批「刚初始化成功的着色器」。每帧从队列重算预期状态，不依赖
         * 调用方记住「预热过了」；稳态队列为空，本函数一次都不会被调用。
         * 只解析管线，不碰附件、描述符集与命令缓冲。
         *
         * 单位是着色器而不是绘制项：每个着色器在本 pass 只有一条管线，
         * 与绘制项数量无关。默认实现按着色器创建本 pass 的管线（CreatePipeline，
         * 已有即返回），没有本 pass 描述的着色器由它返回空、这里跳过 ——
         * 队列里可能有别的 pass 专用的着色器。还不能建管线的 pass（附件格式未定）
         * 覆盖成空实现；要按网格或深度状态创建管线的 pass，由那个 pass 自己覆盖。
         *
         * @param shaders 刚初始化成功、管线还没建的着色器
         *
         * @throw 管线建不出来时向上抛（与 CreatePipeline 同口径），由渲染管理器
         *        在取帧之前抛给应用
         *
         * @note 可重复调用；已经建过的管线不会重建。前置条件：已初始化、未 Destroy
         */
        virtual void WarmupShaders(const std::vector<const DoodleShader*>& shaders);

        /**
         * 附件重建之后调用：按派生类现取的附件格式和表里管线建的时候用的那份比，
         * 变了就原地重建这个 pass 的每一条管线
         *
         * 交换链重建（以后还有阴影图换格式）之后由 DoodleRenderPipeline 调用，每个 pass 都
         * 通知，不管这次重建的是不是它的附件。只变尺寸、或附件没动时格式相同，管线不动
         * （视口与剪裁是动态状态）。每条管线只换管线本身，管线布局与对象地址都不变，
         * 之前交出去的引用照样有效。
         *
         * 某一条建失败时异常向上抛：失败之前的几条已经是新格式，失败的那条和之后的
         * 还是旧格式（每条各自保证「建不出新的就留着旧的」），记录的附件格式保持旧值。
         * 这条路只会因设备级故障走到，调用方随后走销毁流程，不再继续画
         *
         * @note 前置条件：GPU 已空闲 —— 旧管线可能还被在途的命令引用着；派生类的附件
         *       已经重建好；表里的着色器资产都还活着（管线按资产里的 pass 数据重建）
         */
        void OnAttachmentsRecreated();

    protected:
        /**
         * 绑定这个 pass 共用的设备、按本 pass 的契约建常量资源，并记下附件格式；
         * 此时还没有任何管线
         *
         * 由派生类在自己的 Initialize 里调用，把调用方给的设备原样交给这里；
         * 每帧常量的绑定与大小、逐绘制项数据的范围由基类按构造时绑定的
         * DoodleRenderPassLayout 取。附件格式由基类在这里向派生类要一次（GetAttachmentFormats）
         * 记下，所以派生类要先绑好自己的附件来源再调这里。基类不关心这个 pass 的颜色 /
         * 深度附件从哪来。
         *
         * @param device 已初始化的 Vulkan 设备，必须活得比本 pass 久
         *
         * @throw std::runtime_error 常量资源建不出来；失败时已经建出的部分会被收掉
         *
         * @note 前置条件：尚未初始化
         */
        void Initialize(const DoodleVulkanDevice& device);

        /**
         * 本 pass 绑定的 Vulkan 设备；派生 pass 建 / 写自己的资源时取用
         *
         * 只能在 Initialize 之后、Destroy 之前调用
         */
        [[nodiscard]] const DoodleVulkanDevice& GetDevice() const
        {
            return *m_pDevice;
        }

        /**
         * 确保某个着色器在本 pass 有管线；已经有就什么都不做
         *
         * 只由预热路径（WarmupShaders）调用：会建管线、可能抛异常，必须发生在
         * 录制任何命令之前。着色器没有本 pass 的描述时直接返回 —— 队列里
         * 可能有别的 pass 专用的着色器，这是正常情况，不是错误。
         *
         * @throw 同 DoodleVulkanPipelineObject::Initialize：描述不合法或管线
         *        建不出来，失败时表里不留任何东西
         */
        void CreatePipeline(const DoodleShader& shader);

        /**
         * 取某个着色器在本 pass 的管线；没建过时返回 nullptr，不建
         *
         * 录制路径只走这里：纯查表、不创建、不抛。稳态下管线在着色器加载后
         * 已经由 WarmupShaders 建好，未命中说明这个着色器没有本 pass 的描述
         * （配置错误，或本就不该在本 pass 里画），由调用方决定跳过还是报告。
         *
         * 键是着色器资产。资产常驻、地址稳定（见类注释），表的大小只跟着着色器
         * 数量走；OnAttachmentsRecreated 原地重建不改变管线对象地址，已返回的指针一直有效。
         */
        [[nodiscard]] const DoodleVulkanPipelineObject* GetPipeline(const DoodleShader& shader) const;

        /**
         * 把本帧的每帧常量写进这一帧对应的 per-pass UBO（m_passUbos[frameIndex].Write）
         *
         * 只由 PreRender 调用，时机见那里：帧栅栏之后、本 pass 录制之前，所以这一帧的 UBO
         * 只能在这里写。每个 pass 写什么由派生类决定；基类给每个 pass 都建了 UBO，所以是
         * 纯虚 —— 暂时没有常量要写的 pass 显式给空实现。
         *
         * @param frameContext 整帧的输入与状态；只在本次调用期间有效
         */
        virtual void UpdatePassUbo(const DoodleFrameContext& frameContext) = 0;

        /**
         * 本 pass 的颜色 / 深度附件格式与采样数，由派生类按自己的附件现取
         *
         * 基类只在两处问：Initialize 时记下第一份（m_attachmentFormats），附件重建后
         * OnAttachmentsRecreated 再取一份来比。两处附件都在：调基类 Initialize 之前
         * 派生类已经绑好附件来源，比对在附件重建之后。还没有附件的 pass（阴影骨架）
         * 返回占位值
         */
        [[nodiscard]] virtual DoodleRenderPassAttachmentFormats GetAttachmentFormats() const = 0;

    private:
        /**
         * 销毁表里的每条管线并清空
         */
        void DestroyPipelines();

        /**
         * 按本 pass 的契约建出每帧常量的 UBO、描述符集布局、池与集合（每在途帧一个）
         *
         * 任一步失败都把已经建出的部分收掉再抛。调用前 m_pDevice 已经绑定。
         */
        void CreatePassUboResources();

        /**
         * 销毁每帧常量的池、描述符集布局与 UBO；空句柄 / 未初始化时是空操作
         *
         * 顺序：池（集合随之失效）→ 布局 → UBO。必须在管线之后调用
         */
        void DestroyPassUboResources();

    private:
        /**
         * Vulkan设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 这个 pass 是哪一种；构造时定下，之后不变
         */
        const EDoodleRenderPassType m_passType;

        /**
         * 管线表：着色器 → 本 pass 的管线
         *
         * 键是着色器资产指针：资产常驻、地址稳定（见类注释），规模只跟着着色器
         * 数量走。管线原地重建不改变对象地址，已返回的引用一直有效；Destroy 时
         * 连同条目一起清空
         */
        std::unordered_map<const DoodleShader*, std::unique_ptr<DoodleVulkanPipelineObject>> m_pipelines;

    protected:
        //以下字段派生 pass 直接访问。声明顺序即初始化顺序，不要把它们挪出这一段。
        //派生类只读或按下面各条注释的约定使用：句柄与 UBO 的创建 / 销毁、附件格式的更新都归基类，
        //派生类不要改写

        /**
         * 本 pass 的契约；构造时按 pass 类型从 GetRenderPassLayout 取，
         * 指向进程生命期的静态对象，不持有
         *
         * 派生 pass 录制时 vkCmdPushConstants 用其中的 drawItemDataRange；
         * 基类建管线布局用的也是这一份
         */
        const DoodleRenderPassLayout& m_passLayout;

        /**
         * 表里管线建的时候用的附件格式与采样数：Initialize 时按 GetAttachmentFormats 记下，
         * 新建的管线都按它建；格式变了，OnAttachmentsRecreated 把管线全部重建成功后才换
         *
         * 派生类只读：自己改它会让记录和表里的管线对不上
         */
        DoodleRenderPassAttachmentFormats m_passAttachmentFormats;

        /**
         * 每帧常量的 UBO：本 pass 每在途帧一块，HostWritable 类型
         *
         * 不随交换链重建：窗口缩放只改投影矩阵的内容，不改缓冲对象。
         * 数量必须与 MAX_FRAMES_IN_FLIGHT 一致。
         *
         * 派生类只在 UpdatePassUbo 里按 frameIndex 写（Write，字节数不得超过创建时的大小）；
         * 其他时候写会和 GPU 正在读的那一帧冲突
         */
        std::array<DoodleGraphicsBuffer, MAX_FRAMES_IN_FLIGHT> m_passUbos;

        /**
         * 本 pass 每帧常量的描述符集布局；这个 pass 的所有管线布局都用它
         */
        VkDescriptorSetLayout m_passUboDescriptorSetLayout = VK_NULL_HANDLE;

        /**
         * 每帧常量的描述符池（固定模式）；集合的寿命与池一致，随池一起失效
         */
        DoodleDescriptorPool m_passUboDescriptorPool{DoodleDescriptorPool::EMode::Fixed};

        /**
         * 每帧常量的描述符集：每在途帧一个，各自把该帧的 UBO 接到 binding 0
         *
         * 派生 pass 录制时按 frameIndex 取本帧那一个，在开画时绑定
         */
        std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> m_passUboDescriptorSets{};
    };
}
