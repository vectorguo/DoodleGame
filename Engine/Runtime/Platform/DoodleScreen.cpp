//
//  DoodleScreen.cpp
//  Doodle
//
//  Created by 郭智 on 2026/12/10.
//

#include "DoodleScreen.h"

#include "Vulkan/DoodleSwapChain.h"

namespace Doodle
{
    int DoodleScreen::s_width = 0;
    int DoodleScreen::s_height = 0;
    float DoodleScreen::s_aspect = 0.0f;
    glm::mat4 DoodleScreen::s_displayToImageRotation(1.0f);

    int DoodleScreen::GetWidth()
    {
        return s_width;
    }

    int DoodleScreen::GetHeight()
    {
        return s_height;
    }

    float DoodleScreen::GetAspect()
    {
        return s_aspect;
    }

    const glm::mat4& DoodleScreen::GetDisplayToImageRotation()
    {
        return s_displayToImageRotation;
    }

    void DoodleScreen::Update(const DoodleSwapChain& swapChain)
    {
        // 表面没了 / 交换链还没建时尺寸是 0（preTransform 也被复位）：整份保留上一次的
        // 有效值，不让宽高比变成 0 或除以 0，也不让旋转和尺寸错开
        const VkExtent2D displayExtent = swapChain.GetDisplayExtent();
        if (displayExtent.width == 0 || displayExtent.height == 0)
        {
            return;
        }

        s_width = static_cast<int>(displayExtent.width);
        s_height = static_cast<int>(displayExtent.height);
        s_aspect = static_cast<float>(displayExtent.width) / static_cast<float>(displayExtent.height);
        s_displayToImageRotation = MakeDisplayToImageRotation(swapChain.GetPreTransform());
    }

    glm::mat4 DoodleScreen::MakeDisplayToImageRotation(const VkSurfaceTransformFlagBitsKHR preTransform)
    {
        glm::mat4 rotation(1.0f);

        // 列向量写法：[0] 是第 0 列，[1] 是第 1 列
        switch (preTransform)
        {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:
            // (x, y) → (-y, x)。Vulkan 的 NDC y 朝下，屏幕上看着是逆时针 90 度
            rotation[0] = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
            rotation[1] = glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f);
            break;

        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR:
            rotation[0] = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
            rotation[1] = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
            break;

        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR:
            rotation[0] = glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f);
            rotation[1] = glm::vec4(0.0f, -1.0f, 0.0f, 0.0f);
            break;

        default:
            // IDENTITY（桌面恒为此值），以及镜像位：不转
            break;
        }

        return rotation;
    }
}
