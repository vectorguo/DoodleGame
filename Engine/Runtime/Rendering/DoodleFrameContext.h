//
//  DoodleFrameContext.h
//  Doodle
//
//  Created by 郭智 on 2026/10/30.
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "DoodleDrawItem.h"

namespace Doodle
{
    //只以引用 / 指针出现，完整定义留给使用它们的源文件
    class DoodleCamera;
    class DoodleLight;

    /**
     * 一帧的起始状态
     *
     * Ready：命令缓冲已 begin，可交给渲染管线录制，之后 EndFrame 提交。
     * Skipped：没有可呈现的目标（表面已被拆掉），本帧什么都不做。
     * RecreateSwapChain：交换链与窗口对不上，本帧放弃，调用方重建后再来。
     */
    enum class EFrameStatus
    {
        Ready,
        Skipped,
        RecreateSwapChain,
    };

    /**
     * 一次 Render（一帧）的输入与状态
     *
     * 构造时填入相机与绘制项（主光源由构造函数取），后四个状态字段由
     * DoodleVulkanManager::BeginFrame 填写；只有 status == Ready 时
     * frameIndex / imageIndex / commandBuffer 才有效。
     *
     * 成员都是非拥有引用 / 指针，只在本次 Render 期间有效：camera 与 drawItems 必有
     * （drawItems 可为空，即只清屏）；pLight 可为空（没有启用的光源，着色器只剩环境项），
     * 因此用指针。本结构是调用点的栈上临时量，不保存、不跨帧复用。
     */
    struct DoodleFrameContext
    {
    public:
        DoodleFrameContext(const DoodleCamera* pCamera, const std::vector<DoodleDrawItem>& drawItems);

    public:
        /**
         * 本帧的相机
         */
        const DoodleCamera& camera;

        /**
         * 本帧要画的网格与模型矩阵；数组顺序就是绘制顺序
         */
        const std::vector<DoodleDrawItem>& drawItems;

        /**
         * 本帧的主光源；为空表示没有启用的光源
         */
        const DoodleLight* pLight = nullptr;

        /**
         * 本帧的状态；由 BeginFrame 填写，只有 Ready 时后面三项帧数据有效
         */
        EFrameStatus status = EFrameStatus::Skipped;

        /**
         * 在途帧索引，与 UBO / 深度图 / 命令缓冲同一个索引
         */
        uint32_t frameIndex = 0;

        /**
         * 本帧交换链图像索引，颜色附件与呈现靠它
         */
        uint32_t imageIndex = 0;

        /**
         * 已经 begin、等待录制的命令缓冲
         */
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    };
}
