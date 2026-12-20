//
//  DoodleShader.h
//  Doodle
//
//  Created by 郭智 on 2026/11/6.
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "Asset/DoodleAsset.h"
#include "Rendering/DoodleShaderProperty.h"
#include "Rendering/DoodleShaderPass.h"
#include "Rendering/DoodleVertex.h"
#include "Vulkan/DoodleRenderPassLayout.h"

namespace Doodle
{
    //只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;

    /**
     * 一个 pass 的初始化输入：pass 类型、渲染状态与两段 SPIR-V
     *
     * 由 DoodleShaderLoader 填好交给 DoodleShader::Initialize。
     */
    struct DoodleShaderPassInitInfo
    {
        /**
         * 属于哪个 pass
         */
        EDoodleRenderPassType passType = EDoodleRenderPassType::Forward;

        /**
         * 这个 pass 的渲染状态
         */
        DoodleRenderState renderState;

        /**
         * 顶点着色器的 SPIR-V
         */
        std::vector<std::byte> vertexBytecode;

        /**
         * 片元着色器的 SPIR-V
         */
        std::vector<std::byte> fragmentBytecode;
    };

    /**
     * 初始化着色器资产的全部输入
     *
     * 字段都是必填：必填项用引用，漏填直接编译不过。以后加输入往这里加字段，
     * Initialize 的签名不动。
     */
    struct DoodleShaderInitInfo
    {
        /**
         * 已初始化的 Vulkan 设备
         */
        const DoodleVulkanDevice& device;

        /**
         * 顶点格式（资产级，所有 pass 共用）
         */
        EVertexFormat vertexFormat;

        /**
         * 实例格式（资产级，所有 pass 共用）
         */
        EInstanceFormat instanceFormat;

        /**
         * 每个 pass 一项；至少一项、不能重复、字节码长度合法
         *
         * 这几条由 DoodleShaderLoader 保证，Initialize 不核对。只在本次调用期间
         * 读取，字节码会各拷一份进 pass 数据
         */
        const std::vector<DoodleShaderPassInitInfo>& passInitInfos;
    };

    /**
     * 着色器资产：每个 pass 一对 SPIR-V + 渲染状态，以及一份 set 1 布局
     *
     * 放在 Rendering：它和网格、纹理、材质一样是「画什么」的内容；把 SPIR-V
     * 变成管线是 Vulkan 层的事。
     *
     * **只能由 DoodleShaderLoader 创建**：构造、Initialize 与 Destroy 都是私有
     * 的，loader 是友元。着色器资产常驻、地址稳定 —— 预热队列和各 pass 的管线表
     * 都按这份地址引用它，loader 之外创建会留下悬空指针。
     *
     * **本类不持有管线**：管线由各渲染 pass 的管线表创建和持有。本类按 pass
     * 提供一份 DoodleShaderPass（GetPass），供各 pass 在录制 / 预热时取用。
     *
     * **set 1 整个着色器一份**：各 pass 的属性合并成一张属性表，只建一份布局，
     * 所有 pass 的管线共用。反射与契约核对由 DoodleShaderReflection 完成，不符合
     * 就加载失败。
     *
     * 生命周期：资产先于渲染器销毁。set 1 布局会先于用它建的管线布局和材质集合
     * 销毁，Vulkan 允许这种顺序（布局只在创建管线布局时读一次）；销毁之后管线
     * 不会再按 pass 数据地址重建。
     */
    class DoodleShader : public DoodleAsset
    {
        friend class DoodleShaderLoader;

    private:
        /**
         * 只能由 DoodleShaderLoader 创建：路径交给 DoodleAsset 保存并校验非空
         *
         * @param assetPath 描述文件的路径，如 "Shaders/lit.shader.json"
         */
        explicit DoodleShader(std::string_view assetPath);

        /**
         * 反射各 pass 的字节码、核对两份契约、建 set 1 布局，并记下各 pass 的描述
         *
         * 先反射与核对，全部通过才动设备：不合法就什么都不建。
         *
         * @param info 设备、顶点 / 实例格式与各 pass 的输入
         *
         * @throw std::runtime_error 反射失败，或违反 DoodleRenderPassLayout /
         *        DoodleShaderProperty.h 的约定
         * @note 前置条件：尚未初始化；passInitInfos 满足 DoodleShaderInitInfo 里的约定
         */
        void Initialize(const DoodleShaderInitInfo& info);

        /**
         * 销毁 set 1 布局、清空各 pass 的描述；可重复调用，由 loader 的 DestroyAsset 调用
         *
         * @note 前置条件：没有管线还要按它的 pass 数据原地重建（管线只记地址）
         */
        void Destroy();

    public:
        /**
         * 取某个 pass 的数据；没有该 pass 时返回 nullptr
         *
         * 返回的指针在 Destroy 之前有效。
         */
        [[nodiscard]] const DoodleShaderPass* GetPass(EDoodleRenderPassType pass) const;

        /**
         * 这个着色器的属性，按 binding 升序；没有声明属性时为空
         *
         * 材质加载器按属性名核对材质文件，材质首次绘制时按属性写自己的 set 1。
         * 在 Destroy 之前有效。
         */
        [[nodiscard]] const std::vector<DoodleShaderProperty>& GetShaderProperties() const
        {
            return m_shaderProperties;
        }

        /**
         * 这个着色器的 set 1 布局，所有 pass 共用；没有声明属性时为 VK_NULL_HANDLE
         *
         * 材质首次绘制时按它从渲染管线的共享池分配自己的 set 1。
         */
        [[nodiscard]] VkDescriptorSetLayout GetShaderDescriptorSetLayout() const
        {
            return m_shaderDescriptorSetLayout;
        }

    private:
        /**
         * 按属性表建这个着色器的 set 1 布局
         *
         * 每个属性是一个数量为 1 的 combined image sampler —— 已由DoodleShaderReflection 核对过
         *
         * @return 建好的布局；属性表为空时返回 VK_NULL_HANDLE
         */
        [[nodiscard]] VkDescriptorSetLayout CreateShaderDescriptorSetLayout() const;

    private:
        /**
         * Vulkan 设备，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 每个 pass 一份数据，按 pass 做键；没有的 pass 不在表里
         *
         * 只在 Initialize 里插入、不再增删，所以节点地址稳定、GetPass 返回的指针一直有效。
         * 查找只用 find（operator[] 会插入空数据）
         */
        std::map<EDoodleRenderPassType, DoodleShaderPass> m_passes;

        /**
         * 属性表：各 pass 的 set 1 合并后的结果，按 binding 升序；也是建set 1 布局的输入
         */
        std::vector<DoodleShaderProperty> m_shaderProperties;

        /**
         * 整个着色器的 set 1 布局，Destroy 时销毁；没有属性时为 VK_NULL_HANDLE
         */
        VkDescriptorSetLayout m_shaderDescriptorSetLayout = VK_NULL_HANDLE;
    };
}
