//
//  DoodleVulkanUtils.cpp
//  Doodle
//

#include "DoodleVulkanUtils.h"

namespace Doodle
{
    bool DoodleVulkanUtils::SwapsExtent(VkSurfaceTransformFlagBitsKHR transform)
    {
        //四个四分之一转里，只有 90 和 270 会把宽高对调。180 只是倒过来，尺寸不变
        switch (transform)
        {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
            return true;

        default:
            //IDENTITY、180，以及桌面从不会出现的镜像位：都不对调
            return false;
        }
    }

    VkExtent2D DoodleVulkanUtils::GetDisplayExtent(VkExtent2D imageExtent, VkSurfaceTransformFlagBitsKHR preTransform)
    {
        //和交换链定图像尺寸用的是同一个判断（SwapsExtent），两边才能对上
        if (SwapsExtent(preTransform))
        {
            return {imageExtent.height, imageExtent.width};
        }

        return imageExtent;
    }
}
