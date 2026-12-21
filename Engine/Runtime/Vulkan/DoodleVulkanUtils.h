//
//  DoodleVulkanUtils.h
//  Doodle
//

#pragma once

#include "Utility/DoodleCommon.h"

namespace Doodle
{
    /**
     * Vulkan 的纯函数工具箱
     *
     * 收进来的门槛有两条，都满足才放：
     *
     *   1. 不碰任何 Vulkan 句柄、不依赖设备状态。输入是规范里的值类型
     *      （枚举、extent、能力结构），输出是算出来的值，同样的输入永远同样的输出
     *   2. 它陈述的是**Vulkan 规定的事实**，不是本工程的偏好。选 surface format、
     *      选 present mode、选 compositeAlpha 那些"我们要什么"留在各自持有设备的层
     *
     * 第二条不写清楚，这里迟早变成杂物间：一旦开始收"要给设备指针才能算"的
     * 函数，它和 DoodleVulkanDevice 就没区别了，而且没人说得清某段逻辑该去哪
     *
     * 全是静态方法，没有实例也不该有：工具没有生命周期，造一个对象出来只会
     * 让人以为它持有了什么
     */
    class DoodleVulkanUtils final
    {
    public:
        DoodleVulkanUtils() = delete;

        /**
         * 这个变换会不会把图像的宽高对调（90 / 270）
         *
         * 交换链据此决定图像尺寸，投影据此把宽高比换回来 —— 两处必须是同一个判断。
         * 差一个就会得到一张"看着像对的"歪图：比例没错，FOV 错了，很难看出来
         *
         * @param transform 交换链实际填进 preTransform 的那个变换（即表面的 currentTransform）
         */
        [[nodiscard]] static bool SwapsExtent(VkSurfaceTransformFlagBitsKHR transform);

        /**
         * 把交换链图像尺寸换成**显示方向**（用户看到的方向）的尺寸
         *
         * 交换链图像的宽高和用户看到的宽高在 90/270 时是对调的，这里再对调回来。
         * 投影的宽高比必须按这一组算：拿图像那一组宽高比去调 perspective，会把 FOV
         * 压到长边上，转回显示方向后既错 FOV 又两轴不一致
         *
         * @param imageExtent 交换链图像的尺寸（不是 currentExtent 那个显示方向的尺寸）
         * @param preTransform 交换链声明的朝向
         * @return 显示方向的宽高；输入为 0 时原样给出 0，由使用方决定怎么处理
         */
        [[nodiscard]] static VkExtent2D GetDisplayExtent(VkExtent2D imageExtent, VkSurfaceTransformFlagBitsKHR preTransform);
    };
}
