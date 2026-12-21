//
//  DoodleShaderReflection.h
//  Doodle
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "Rendering/DoodleShaderProperty.h"
#include "Vulkan/DoodleRenderPassLayout.h"

namespace Doodle
{
    //只在接口签名里出现，完整定义在 DoodleShader.h：它归 DoodleShader 的初始化输入
    struct DoodleShaderPassInitInfo;

    /**
     * 着色器的加载期反射与契约核对
     *
     * 把各 pass 的两段字节码反射成描述符绑定与 push constant，按两份契约核对：
     * - 每帧常量与 push constant 按 DoodleRenderPassLayout；
     * - set 1 按 DoodleShaderProperty.h，跨 pass 合并成一份。
     *
     * 只读字节码、不碰设备、不建句柄。结果是一张按 binding 升序的属性表，
     * 由 DoodleShader 拿它建整个着色器共用的一份 set 1 布局。
     */
    class DoodleShaderReflection
    {
    public:
        /**
         * 反射所有 pass、核对两份契约，返回合并后的属性表
         *
         * 各 pass 的 set 1 按 binding 合并：同一个 binding 必须同名、同类型、同数量，
         * 阶段取并集；同一个名字不能占两个 binding。
         *
         * @param passes 每个 pass 一项；至少一项，同一个 pass 不能重复，两段字节码的
         *        长度都合法（由 DoodleShaderLoader 保证）
         * @return 按 binding 升序的属性；空表示整个着色器没有声明属性
         * @throw std::runtime_error 反射失败、阶段或入口点不对，或违反
         *        DoodleRenderPassLayout / DoodleShaderProperty.h 的约定
         */
        [[nodiscard]] static std::vector<DoodleShaderProperty>
        Reflect(const std::vector<DoodleShaderPassInitInfo>& passes);

    private:
        /**
         * set 0 的一个绑定：每帧常量
         */
        struct FrameBinding
        {
            uint32_t binding = 0;
            VkDescriptorType descriptorType = VK_DESCRIPTOR_TYPE_MAX_ENUM;
            uint32_t descriptorCount = 0;
            VkShaderStageFlags stageFlags = 0;

            /**
             * uniform / storage 块的字节数（最后一个成员的末尾）；其它类型为 0
             */
            uint32_t blockSize = 0;
        };

        /**
         * set 1 的一个绑定：着色器属性
         */
        struct PropertyBinding
        {
            uint32_t binding = 0;
            VkDescriptorType descriptorType = VK_DESCRIPTOR_TYPE_MAX_ENUM;
            uint32_t descriptorCount = 0;
            VkShaderStageFlags stageFlags = 0;

            /**
             * GLSL 里的变量名；材质按它与贴图对上
             */
            std::string name;
        };

        /**
         * 一个 pass 已反射出的结果
         *
         * 顶点与片元共用一个累加器：两个阶段对同一绑定的声明在这里合并，
         * push constant 区间也按阶段各记一项。
         */
        struct StageBindings
        {
            std::vector<FrameBinding> frameBindings;
            std::vector<PropertyBinding> propertyBindings;
            std::vector<VkPushConstantRange> pushConstantRanges;
        };

        /**
         * 反射一段字节码，把绑定与 push constant 合并进 stageBindings
         *
         * 入口点必须叫 main；set 0 / set 1 分别归到两类绑定，其它 set 直接拒绝。
         *
         * @param bytecode SPIR-V
         * @param expectedStage 这段字节码应当是哪个阶段
         * @param stageBindings 入参出参：本 pass 已反射的部分，新结果并进来
         * @throw std::runtime_error 反射失败、阶段或入口点不对、声明了不支持的 set，
         *        或两个阶段对同一绑定的声明不一致
         */
        static void ReflectStage(const std::vector<std::byte>& bytecode,
                                 VkShaderStageFlagBits expectedStage,
                                 StageBindings& stageBindings);

        /**
         * 把一个 set 0 绑定并进列表：同 binding 必须类型、数量、块大小一致，
         * 阶段取并集
         *
         * @throw std::runtime_error 两个阶段对同一绑定的声明不一致
         */
        static void MergeFrameBinding(std::vector<FrameBinding>& bindings,
                                      const FrameBinding& binding);

        /**
         * 把一个 set 1 绑定并进列表：同 binding 必须同名、同类型、同数量，
         * 阶段取并集；同一个名字不能占两个 binding
         *
         * 顶点 + 片元的合并与跨 pass 的合并共用这一份规则。
         *
         * @throw std::runtime_error 声明不一致，或同一个名字出现在两个 binding
         */
        static void MergePropertyBinding(std::vector<PropertyBinding>& bindings,
                                         const PropertyBinding& binding);

        /**
         * 按 pass 契约核对 set 0 与 push constant
         *
         * @throw std::runtime_error 违反约定（见 DoodleRenderPassLayout）
         */
        static void ValidatePassBindings(EDoodleRenderPassType passType,
                                         const std::vector<FrameBinding>& frameBindings,
                                         const std::vector<VkPushConstantRange>& pushConstantRanges);

        /**
         * 按属性契约核对 set 1，排好序并转成属性表
         *
         * @throw std::runtime_error 违反约定（见 DoodleShaderProperty.h）
         */
        [[nodiscard]] static std::vector<DoodleShaderProperty> ValidatePropertyBindings(
            std::vector<PropertyBinding>& propertyBindings);

        /**
         * 一个阶段的可读名字，只用于报错
         */
        [[nodiscard]] static const char* GetStageName(VkShaderStageFlagBits stage);
    };
}
