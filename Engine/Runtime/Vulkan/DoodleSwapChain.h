//
// Created by 郭智 on 2026/10/2.
//

#pragma once

#include "Utility/DoodleCommon.h"

namespace Doodle
{
    //二者只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;
    class DoodleWindow;

    /**
     * 交换链层：窗口的呈现目标
     *
     * 生命周期与窗口尺寸绑定，重建时整层换掉，设备层不受影响。
     * 只读引用设备层，生命周期须短于 DoodleVulkanDevice
     */
    class DoodleSwapChain
    {
    public:
        /**
         * 初始化交换链
         * @param device 已初始化的Vulkan设备
         * @param window 窗口，用它取呈现尺寸
         */
        void Initialize(const DoodleVulkanDevice& device, const DoodleWindow& window);

        /**
         * 销毁交换链
         */
        void Destroy();

        /**
         * 获取交换链Handle
         */
        [[nodiscard]] VkSwapchainKHR GetSwapChain() const
        {
            return m_swapChain;
        }

        /**
         * 获取交换链图像格式
         */
        [[nodiscard]] VkFormat GetImageFormat() const
        {
            return m_swapChainImageFormat;
        }

        /**
         * 获取交换链图像尺寸
         *
         * 注意这是**图像**的尺寸，不是用户看到的那个尺寸。声明了 preTransform 之后，
         * 90/270 时两者宽高是对调的（见 DoodleVulkanUtils::SwapsExtent）
         */
        [[nodiscard]] VkExtent2D GetImageExtent() const
        {
            return m_swapChainImageExtent;
        }

        /**
         * 获取交换链图像的张数
         *
         * 由驱动决定，可能多于创建时请求的 minImageCount。按图像分配的资源用它定数量
         */
        [[nodiscard]] uint32_t GetImageCount() const
        {
            return static_cast<uint32_t>(m_swapChainImages.size());
        }

        /**
         * 获取第 imageIndex 张交换链图像
         *
         * 布局转换的屏障要它
         *
         * @param imageIndex vkAcquireNextImageKHR 返回的图像索引
         */
        [[nodiscard]] VkImage GetImage(const uint32_t imageIndex) const
        {
            return m_swapChainImages[imageIndex];
        }

        /**
         * 获取第 imageIndex 张交换链图像的视图
         *
         * 命令缓冲把它写进 VkRenderingAttachmentInfo，每帧现取
         *
         * @param imageIndex vkAcquireNextImageKHR 返回的图像索引
         */
        [[nodiscard]] VkImageView GetImageView(const uint32_t imageIndex) const
        {
            return m_swapChainImageViews[imageIndex];
        }

        /**
         * 获取用户看到的那个方向的尺寸（显示方向）
         *
         * 由图像尺寸按 preTransform 对调回来（见 DoodleVulkanUtils::GetDisplayExtent）。
         * 给本层之外用：DoodleScreen 每帧从这里刷新。交换链拆掉之后两者都是 0
         */
        [[nodiscard]] VkExtent2D GetDisplayExtent() const;

        /**
         * 获取交换链图像相对显示方向的朝向
         *
         * 本层如实声明了"画面已经转好"（preTransform = currentTransform），
         * 所以合成器不会再替我们转。投影要把这最后一转补上，
         * 否则整个画面会横躺在屏幕上，并且被按对调的宽高拉伸
         */
        [[nodiscard]] VkSurfaceTransformFlagBitsKHR GetPreTransform() const
        {
            return m_preTransform;
        }

    private:
        /**
         * 创建交换链
         * @param window 窗口，用它取呈现尺寸
         */
        void CreateSwapChain(const DoodleWindow& window);

        /**
         * 销毁交换链，并把图像格式、尺寸等状态一并复位
         */
        void DestroySwapChain();

        /**
         * 选择SurfaceFormat
         * @param availableSurfaceFormats 可用的SurfaceFormat
         * @return 选中的SurfaceFormat
         */
        [[nodiscard]] static VkSurfaceFormatKHR SelectSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& availableSurfaceFormats);

        /**
         * 选择PresentMode
         * @param availablePresentModes 可用的PresentMode
         * @return 选中的PresentMode
         */
        [[nodiscard]] static VkPresentModeKHR SelectSurfacePresentMode(const std::vector<VkPresentModeKHR>& availablePresentModes);

        /**
         * 选择CompositeAlpha
         *
         * 不能把 VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR 写死。桌面驱动基本都支持它，
         * 而大量 Android 驱动只提供 INHERIT —— 写死的话交换链创建会直接失败
         *
         * @param surfaceCapabilities 可用的SurfaceCapability
         * @return 选中的CompositeAlpha，都不可用时返回 INHERIT
         */
        [[nodiscard]] static VkCompositeAlphaFlagBitsKHR SelectCompositeAlpha(const VkSurfaceCapabilitiesKHR& surfaceCapabilities);

        /**
         * 选择交换链图像的尺寸
         *
         * 不是简单地把 currentExtent 拿回来：那个值是**显示方向**的尺寸，
         * 而声明了 preTransform 的交换链要在面板自然方向上分配图像，
         * 90/270 时宽高要对调。只对调 preTransform 不对调尺寸，
         * 合成器会按对调后的尺寸去读这张图，结果是转置 + 拉伸
         *
         * @param surfaceCapabilities 可用的SurfaceCapability
         * @param window 窗口，currentExtent 无效时用它兜底
         * @param preTransform 交换链将要声明的变换，决定要不要对调宽高
         * @return 交换链图像的尺寸
         */
        [[nodiscard]] static VkExtent2D SelectImageExtent(const VkSurfaceCapabilitiesKHR& surfaceCapabilities,
                                                          const DoodleWindow& window,
                                                          VkSurfaceTransformFlagBitsKHR preTransform);

        /**
         * 创建图像视图，每个交换链图像一个
         *
         * 前置条件：m_swapChainImageViews 必须为空。resize 不会重置已有槽位，
         * 未先销毁就再次调用会静默覆盖旧句柄并泄漏。重建时请走 Destroy 后重新 Initialize
         */
        void CreateImageViews();

        /**
         * 销毁图像视图，并把图像视图数组清空
         */
        void DestroyImageViews();

    private:
        /**
         * Vulkan设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 交换链
         */
        VkSwapchainKHR m_swapChain = VK_NULL_HANDLE;

        /**
         * 交换链图像格式
         */
        VkFormat m_swapChainImageFormat = VK_FORMAT_UNDEFINED;

        /**
         * 交换链图像尺寸
         */
        VkExtent2D m_swapChainImageExtent{};

        /**
         * 交换链图像的朝向
         *
         * 存下来而不是每次回查表面：它描述的是**这一张**交换链，
         * 重建之后可能变（旋转屏幕），那时会重新填
         */
        VkSurfaceTransformFlagBitsKHR m_preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

        /**
         * 交换链图像
         */
        std::vector<VkImage> m_swapChainImages;

        /**
         * 交换链图像视图
         */
        std::vector<VkImageView> m_swapChainImageViews;
    };
}
