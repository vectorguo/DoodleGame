//
//  DoodleScreen.h
//  Doodle
//
//  Created by 郭智 on 2026/12/10.
//

#pragma once

#include "Utility/DoodleCommon.h"

namespace Doodle
{
    //只在 Update 的签名里出现，完整定义留给源文件
    class DoodleSwapChain;

    /**
     * 全局屏幕参数查询，用法与命名对齐 Unity 的 Screen
     *
     *     DoodleScreen::GetWidth()
     *     DoodleScreen::GetHeight()
     *     DoodleScreen::GetAspect()
     *
     * 查询的是**本帧快照**：DoodleApplication 每帧在场景更新之前把交换链交给 Update
     * 刷一次，同一帧内所有组件看到同一份值。游戏层不要为了尺寸去碰交换链或窗口。
     *
     * **尺寸是用户看到的方向**（显示方向），像素为单位。Android 横屏时交换链做了
     * 预旋转，图像是面板自然方向的 1080×2400，这里给的是用户看到的 2400×1080。
     * 图像方向的尺寸只在 Vulkan 层内部有用（深度图、视口、渲染区域），那边继续
     * 直接问交换链，不走本类。
     *
     * **来源是交换链，不是窗口**：交换链会把尺寸夹到表面允许的范围内，窗口报的
     * 不一定是实际呈现的那一份；投影必须和真正画出来的画面一致。尺寸与显示→图像旋转
     * 来自同一次 Update、同一个交换链，相机拿去拼最终投影时两者不会错开。
     *
     * Update 接交换链作参数、而不是存一份交换链引用随取随读：快照让同一帧内读到的
     * 值固定；表面没了时交换链会把尺寸清零，直接读会读到 0，快照则保留上一次的值。
     *
     * **一直是最近一次有效值**：表面没了（Android 切后台）或交换链还没建时尺寸为 0，
     * 本类忽略这次刷新、保留上一次的全部值，免得宽高比除以 0。运行时初始化
     * （渲染管理器 Initialize 之后）就会刷第一次，所以加载启动场景时组件的
     * OnAwake 已经能读到有效值；在那之前尺寸与宽高比是 0，显示→图像旋转是单位阵。
     *
     * 没有 dpi / safeArea / orientation：现在没有谁提供这些数据，加了只会是一份
     * 没人推进的空数据。将来需要时再补，语义按 Unity 对齐。
     *
     * 刷新只归 DoodleApplication：快照必须和帧边界对齐，游戏层不要自己调
     * Update（它是 private，应用是 friend）。
     *
     * 线程：只在主线程使用。
     */
    class DoodleScreen final
    {
        friend class DoodleApplication;

    public:
        DoodleScreen() = delete;

        /**
         * 屏幕宽度，像素，显示方向
         */
        [[nodiscard]] static int GetWidth();

        /**
         * 屏幕高度，像素，显示方向
         */
        [[nodiscard]] static int GetHeight();

        /**
         * 显示方向的宽高比 width / height
         *
         * 和 GetWidth / GetHeight 是同一次刷新算出来的
         */
        [[nodiscard]] static float GetAspect();

        /**
         * 「显示方向 → 交换链图像方向」的旋转矩阵
         *
         * 画面是按用户看到的方向（显示方向，GetWidth / GetHeight 那一组）算的；交换链
         * 声明了 preTransform = currentTransform（"画面已经转好了"），合成器不会再替我们转，
         * 所以要在 Vulkan 裁剪空间里把画面转到图像自己的朝向上 —— 合成器那边的旋转正好
         * 把它抵消。Vulkan / Android 文档里把这一步叫 pre-rotation（预旋转）。
         *
         * 渲染内部用（DoodleCamera::GetProjectionMatrix 拿它拼最终投影），游戏层用不到。
         * 桌面恒为单位阵；Android 横屏时是 90 / 270 度绕裁剪空间 Z 轴的旋转。
         * 只转不缩放，所以宽高比必须事先按显示方向算好（GetAspect）
         */
        [[nodiscard]] static const glm::mat4& GetDisplayToImageRotation();

    private:
        /**
         * 按交换链当前状态刷新快照：显示方向的宽高、宽高比与「显示 → 图像」旋转
         *
         * 交换链尺寸为 0（表面没了 / 还没建）时什么都不做，保留上一次的值。
         * 每帧在场景更新之前调一次；运行时初始化完渲染管理器之后也调一次
         *
         * @param swapChain 本帧要呈现到的交换链；只在调用期间读取，不保存
         */
        static void Update(const DoodleSwapChain& swapChain);

        /**
         * 按交换链的 preTransform 生成「显示方向 → 图像方向」的旋转矩阵
         *
         * @param preTransform 交换链声明的朝向。IDENTITY（以及桌面不会出现的镜像位）时返回单位阵
         */
        [[nodiscard]] static glm::mat4 MakeDisplayToImageRotation(const VkSurfaceTransformFlagBitsKHR preTransform);

    private:
        /**
         * 屏幕宽度，像素
         */
        static int s_width;

        /**
         * 屏幕高度，像素
         */
        static int s_height;

        /**
         * 宽高比，刷新时随宽高一起算好
         */
        static float s_aspect;

        /**
         * 「显示方向 → 图像方向」的旋转矩阵，刷新时按交换链的 preTransform 算好
         */
        static glm::mat4 s_displayToImageRotation;
    };
}
