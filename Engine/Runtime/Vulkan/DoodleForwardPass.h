//
//  DoodleForwardPass.h
//  Doodle
//
//  Created by 郭智 on 2026/11/8.
//

#pragma once

#include "DoodleRenderPass.h"

namespace Doodle
{
    //只在接口签名里出现，完整定义留给源文件
    class DoodleVulkanDevice;
    class DoodleSwapChain;
    class DoodleDepthImages;
    class DoodleShader;
    struct DoodleDrawItem;

    /**
     * 初始化前向 pass 的全部输入
     *
     * 附件格式由本 pass 从 swapChain / depthImages 现取，不由调用方给
     */
    struct DoodleForwardPassInitInfo
    {
        /**
         * 基类要的设备，原样转交
         */
        const DoodleVulkanDevice& device;

        /**
         * 颜色附件的来源
         */
        const DoodleSwapChain& swapChain;

        /**
         * 深度附件的来源
         */
        const DoodleDepthImages& depthImages;
    };

    /**
     * 前向主 pass：颜色附件来自交换链，深度附件来自深度图组
     *
     * 本类负责报出附件格式、写每帧常量、录制本 pass；管线表、预热、
     * 按附件格式重建管线以及常量资源本身都在基类
     */
    class DoodleForwardPass final : public DoodleRenderPass
    {
    public:
        DoodleForwardPass() : DoodleRenderPass(EDoodleRenderPassType::Forward)
        {
        }

        ~DoodleForwardPass() override = default;

        /**
         * 绑定颜色 / 深度附件来源，再初始化基类
         *
         * @param info 设备与附件来源，都必须活得比本 pass 久
         *
         * @note 前置条件：尚未初始化
         */
        void Initialize(const DoodleForwardPassInitInfo& info);

        /**
         * 录制前向 pass：附件布局转换、动态渲染、逐绘制项绘制
         *
         * 管线按材质的着色器查表；查不到的绘制项跳过，每个着色器只报一次错
         */
        void Render(const DoodleFrameContext& frameContext, const DoodleRenderPassContext& passContext) override;

    protected:
        /**
         * 颜色格式取自交换链，深度格式取自深度图组；附件重建后取到的就是新格式
         */
        [[nodiscard]] DoodleRenderPassAttachmentFormats GetAttachmentFormats() const override;

        /**
         * 把本帧的 view / proj 与主光源写进本帧的 per-pass UBO
         *
         * @param frameContext 只取其中的相机、光源与帧索引
         */
        void UpdatePassUbo(const DoodleFrameContext& frameContext) override;

    private:
        /**
         * 开始动态渲染：颜色 / 深度附件先清屏，绑好本帧的每帧常量，视口与剪裁按附件尺寸设好
         */
        void RecordBeginRendering(const DoodleFrameContext& frameContext) const;

        /**
         * 逐绘制项录制，每项一次索引绘制；管线与 set 1 只在变化时重绑
         */
        void RecordDrawItems(const DoodleFrameContext& frameContext, const DoodleRenderPassContext& passContext) const;

        /**
         * 结束动态渲染，与 RecordBeginRendering 成对
         */
        void RecordEndRendering(const DoodleFrameContext& frameContext) const;

        /**
         * 取一条绘制项在本 pass 的管线；材质没有着色器或着色器没有 forward 描述时为空
         *
         * 「绘制项 → 管线」的查表规则只写在这里：开画时找第一条能画的绘制项、
         * 绘制循环逐项取管线，都走它
         */
        [[nodiscard]] const DoodleVulkanPipelineObject* GetPipeline(const DoodleDrawItem& drawItem) const;

        /**
         * 开画之前，把交换链图像转成颜色附件布局
         */
        void RecordImageTransitionToColorAttachment(const DoodleFrameContext& frameContext) const;

        /**
         * 开画之前，把本帧的深度图转成深度附件布局
         */
        void RecordImageTransitionToDepthAttachment(const DoodleFrameContext& frameContext) const;

        /**
         * 画完之后，把交换链图像转回呈现布局
         */
        void RecordImageTransitionToPresent(const DoodleFrameContext& frameContext) const;

        /**
         * 报告一个因查不到管线而跳过的绘制项；同一个着色器只报一次
         *
         * 查不到说明着色器没有 forward 描述，是资产配置错误，运行中不会自己好，
         * 逐项或逐帧报都会刷屏
         *
         * @param pShader 绘制项材质的着色器；为空时按 <none> 报
         */
        void ReportMissingPipeline(const DoodleShader* pShader) const;
    private:
        /**
         * 颜色附件的来源，不拥有；原地重建，地址不变
         */
        const DoodleSwapChain* m_pSwapChain = nullptr;

        /**
         * 深度附件的来源，不拥有；原地重建，地址不变
         */
        const DoodleDepthImages* m_pDepthImages = nullptr;

        /**
         * 已经报过缺管线的着色器，只给 ReportMissingPipeline 去重
         *
         * 录制是 const，这份记录只影响日志、不影响录制结果，所以是 mutable。
         * 着色器常驻、地址稳定，不用清；以后卸载着色器时，在拆它的管线的同一处把它删掉
         */
        mutable std::unordered_set<const DoodleShader*> m_reportedMissingPipelineShaders;
    };
}
