//
// Created by 郭智 on 2026/10/6.
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "DoodleRenderPassAttachmentFormats.h"
#include "Rendering/DoodleRenderState.h"

namespace Doodle
{
    //只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;
    struct DoodleShaderPass;

    /**
     * 建一条图形管线的全部输入
     *
     * 设备与 pass 侧的共享输入由外层提供，attachmentFormats / shaderPass 是本次
     * 要建什么样的输入。Vulkan 创建管线本来就是「一大包输入」的形态；以后加
     * specialization constants、dynamic state 时往这里加字段，Initialize 签名不动。
     *
     * 必填项用引用：漏填直接编译不过。passUboDescriptorSetLayout 为空时 Initialize
     * 会抛 invalid_argument（没有每帧常量的管线在录制时没有意义）。
     *
     * 驱动编译缓存不在这里：全进程只有一份，Initialize / Rebuild 内部经
     * DoodleVulkanPipelineCompileCache::GetPipelineCache 取，见它的类注释。
     */
    struct DoodleVulkanPipelineInitInfo
    {
        /**
         * 已初始化的 Vulkan 设备
         */
        const DoodleVulkanDevice& device;

        /**
         * 本 pass 每帧常量的描述符集布局：这个 pass 的所有管线共用它，换管线时不必重绑每帧常量
         */
        VkDescriptorSetLayout passUboDescriptorSetLayout = VK_NULL_HANDLE;

        /**
         * 这个着色器的 set 1 布局：由 DoodleShader 按反射结果建好，整个着色器一份
         *
         * 不持有，只在建管线布局时读一次；着色器没有声明贴图时为空，管线布局只有每帧常量。
         * 生命周期见 DoodleShader 的类注释
         */
        VkDescriptorSetLayout shaderDescriptorSetLayout = VK_NULL_HANDLE;

        /**
         * 本 pass 的 push constant 范围；与每帧常量的描述符集布局一起决定同一 pass 内管线布局的兼容性
         */
        VkPushConstantRange pushConstantRange{};

        /**
         * 附件格式与采样数
         */
        const DoodleRenderPassAttachmentFormats& attachmentFormats;

        /**
         * 着色器侧输入：着色器资产里的那份（DoodleShader::GetPass）
         *
         * 不拷贝，只记地址：Rebuild 还要按它重建，所以它要活到这条管线不再 Rebuild 为止
         */
        const DoodleShaderPass& shaderPass;
    };

    /**
     * 一条图形管线：按参数建出来的管线布局 + 管线
     *
     * 只拥有这两样东西。一条管线由三部分输入决定：
     * - 着色器侧输入：两段字节码、渲染状态、顶点与实例格式（DoodleShaderPass），
     *   以及整个着色器共用的 set 1 布局（InitInfo 里的 shaderDescriptorSetLayout）；
     * - pass 侧附件（DoodleRenderPassAttachmentFormats）：附件格式与采样数；
     * - pass 侧共享：本 pass 每帧常量的描述符集布局、本 pass 的 push constant 范围。
     *
     * 建管线时还会用全进程一份的驱动编译缓存（DoodleVulkanPipelineCompileCache），
     * 它不是本对象的输入：Initialize / Rebuild 内部直接取。
     *
     * 这三样是管线的创建输入。着色器侧那份定义在 DoodleShaderPass.h，
     * pass 侧那份定义在 DoodleRenderPassAttachmentFormats.h。着色器侧那份不拷贝、
     * 只记地址（见 m_pShaderPass）：附件格式变化时 Rebuild 还要按它重建。
     *
     * 本类不读文件、不认识门面、也不是单例：字节由要管线的一方读好传进来，
     * 设备与布局都是参数；唯一的全局依赖是驱动编译缓存（静态入口，见上）。
     * 同一份输入建几次都一样，谁来建、建几条由持有它的 pass（DoodleRenderPass）
     * 决定 —— 本类不再是「全工程那一条管线」
     *
     * 同一个 pass 内所有管线共用每帧常量的描述符集布局与 push constant 范围，是为了
     * 布局兼容：Vulkan 规定换管线后，已经绑好的描述符集要继续有效，两个管线布局的
     * push constant 范围必须相同，这个集合以及排在它前面的集合，布局也都必须相同。
     * 每帧常量排在最前面，共用这两样，换管线时就不必重新绑定它。
     * 跨 pass 不承诺兼容 —— 不同 pass 各自重绑自己的每帧常量。
     *
     * 不可复制：复制一份就是两个对象各自去销毁同一组句柄
     */
    class DoodleVulkanPipelineObject
    {
    public:
        DoodleVulkanPipelineObject() = default;

        /**
         * 析构兜底 Destroy
         *
         * 显式 Destroy 之后句柄已置空，这里是空操作；初始化成功但没交进任何表的
         * 对象（比如插入容器失败）在这里回收。前置条件：析构时设备还活着 ——
         * 显式路径由 DoodleRenderPass::Destroy 先置空保证，兜底路径由渲染管理器
         * 的成员析构顺序保证（渲染管线先于 Vulkan 后端）
         */
        ~DoodleVulkanPipelineObject();

        DoodleVulkanPipelineObject(const DoodleVulkanPipelineObject&) = delete;
        DoodleVulkanPipelineObject& operator=(const DoodleVulkanPipelineObject&) = delete;

        /**
         * 建管线布局与管线
         *
         * @param info 设备、每帧常量的描述符集布局、push constant 范围与着色器侧输入，
         *        见 DoodleVulkanPipelineInitInfo
         *
         * @throw std::invalid_argument 输入不合法（字节码为空、
         *        深度偏移因子不是有限值、每帧常量的描述符集布局为空……）
         * @throw std::runtime_error 布局 / 模块 / 管线创建失败
         *
         * @note 前置条件：尚未初始化。失败时已经建出来的部分会被收掉，
         *       对象回到未初始化状态
         */
        void Initialize(const DoodleVulkanPipelineInitInfo& info);

        /**
         * 销毁管线与管线布局
         *
         * 可以重复调用：句柄为空的部分直接跳过。前置条件：GPU 不再引用这条管线
         */
        void Destroy();

        /**
         * 换一套附件格式，重建管线本身；管线布局与对象地址不变
         *
         * 附件格式只影响管线：布局里是 set 布局与 push constant 范围，与格式无关。
         * 所以布局原样保留（也就不再读 set 1 布局），持有本对象引用的一方不受影响。
         * 着色器侧输入用 Initialize 时记下的那份。
         * 先建新的、成功了再拆旧的：建失败时旧管线原样可用，异常向上抛
         *
         * 由持有它的 pass 在附件格式变化时调用
         *
         * @param attachmentFormats 新的附件格式与采样数
         *
         * @throw std::logic_error 尚未初始化
         * @throw std::runtime_error 模块 / 管线创建失败
         *
         * @note 前置条件：GPU 已空闲 —— 旧管线可能还被在途的命令引用着；
         *       Initialize 时给的着色器资产还活着
         */
        void Rebuild(const DoodleRenderPassAttachmentFormats& attachmentFormats);

        /**
         * 管线布局：录制时绑定描述符集、推 push constant 都要用它来解释
         */
        [[nodiscard]] VkPipelineLayout GetPipelineLayout() const
        {
            return m_pipelineLayout;
        }

        /**
         * 图形管线
         */
        [[nodiscard]] VkPipeline GetGraphicsPipeline() const
        {
            return m_graphicsPipeline;
        }

    private:
        /**
         * 检查着色器侧输入里 Vulkan 不会替我们检查、或者检查了也只报在别处的那几条
         *
         * @throw std::invalid_argument 不合法
         */
        static void ValidateShaderPass(const DoodleShaderPass& shaderPass);

        /**
         * 建管线布局：每帧常量（+ set 1 的着色器布局）与本 pass 的 push constant 范围
         *
         * shaderDescriptorSetLayout 为空时只有每帧常量；pushConstantRange.size == 0
         * 时不声明 push constant
         */
        void CreatePipelineLayout(VkDescriptorSetLayout passUboDescriptorSetLayout,
                                  VkDescriptorSetLayout shaderDescriptorSetLayout,
                                  VkPushConstantRange pushConstantRange);

        /**
         * 销毁管线布局，并把句柄置空
         */
        void DestroyPipelineLayout();

        /**
         * 按附件格式与记下的着色器侧输入建一条管线，返回句柄
         *
         * 返回句柄而不是直接写成员：调用方决定什么时候装上它。
         * 前置条件：m_pShaderPass 已记下、m_pipelineLayout 已创建
         */
        [[nodiscard]] VkPipeline CreateGraphicsPipeline(const DoodleRenderPassAttachmentFormats& attachmentFormats) const;

        /**
         * 销毁图形管线，并把句柄置空
         */
        void DestroyGraphicsPipeline();

        /**
         * ECullMode → VkCullModeFlags
         */
        [[nodiscard]] static VkCullModeFlags ToVkCullMode(ECullMode cullMode);

        /**
         * ECompareOp → VkCompareOp
         */
        [[nodiscard]] static VkCompareOp ToVkCompareOp(ECompareOp compareOp);

        /**
         * EPrimitiveTopology → VkPrimitiveTopology
         */
        [[nodiscard]] static VkPrimitiveTopology ToVkPrimitiveTopology(EPrimitiveTopology topology);

        /**
         * 一个颜色附件的混合设置：EBlendMode 展开成 Vulkan 的混合因子
         */
        [[nodiscard]] static VkPipelineColorBlendAttachmentState MakeColorBlendAttachment(EBlendMode blendMode);

    private:
        /**
         * Vulkan设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 着色器侧输入：指向着色器资产里的那份，不持有；在 Initialize 时记下
         *
         * 只有建管线（Initialize / Rebuild）读它，Destroy 不读。所以资产先于本对象
         * 销毁时，只要之后不再 Rebuild，悬空的地址就不会被读到 —— 退出流程正是这样：
         * 资产管理器先于渲染器销毁，那之后管线只会被 Destroy
         */
        const DoodleShaderPass* m_pShaderPass = nullptr;

        /**
         * 管线布局：每帧常量（+ set 1 的材质贴图）与本 pass 的 push constant 范围
         */
        VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;

        /**
         * 图形管线
         */
        VkPipeline m_graphicsPipeline = VK_NULL_HANDLE;
    };
}
