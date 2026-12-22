//
//  DoodleDescriptorPool.h
//  Doodle
//

#pragma once

#include "Utility/DoodleCommon.h"

namespace Doodle
{
    //只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;

    /**
     * 描述符池：一个或多个 VkDescriptorPool 块的封装
     *
     * 只做 VkDescriptorPool 的创建、分配与销毁，不认识 pass、材质、shader；
     * 也不持有布局、UBO、贴图。调用方自己保存分配出来的集合句柄与失效时机。
     * 每块池只声明一种描述符类型及其总数。
     *
     * 两种模式：
     * - Fixed：只有一块，满了 Allocate 直接返回池错误，不追加；
     *   用于集合数固定的场合（如 DoodleRenderPass 的每帧常量）。
     * - Growing：一块用完再按相同规格追加一块（VkDescriptorPool 自身不能扩容），
     *   分配撞到池满/碎片错误时自动追加再试一次；用于集合数随资产增长的场合
     *   （如全部材质的 set 1）。
     *
     * 池都用 flags = 0 创建：集合不单独释放，寿命与池一致，Destroy 时一起失效。
     * 不可复制：复制一份就是两个对象各自去销毁同一组 VkDescriptorPool。
     */
    class DoodleDescriptorPool
    {
    public:
        /**
         * 池的增长模式
         */
        enum class EMode
        {
            /**
             * 固定大小：只有一块，分配失败不追加
             */
            Fixed,

            /**
             * 自增长：分配遇到池满时追加一块再试一次
             */
            Growing,
        };

    public:
        /**
         * 定下池的增长模式；构造只记模式，资源由 Initialize 建
         */
        explicit DoodleDescriptorPool(const EMode mode)
            : m_mode(mode), m_poolSize{}
        {
        }

        DoodleDescriptorPool(const DoodleDescriptorPool&) = delete;
        DoodleDescriptorPool& operator=(const DoodleDescriptorPool&) = delete;

        /**
         * 建出第一块池
         *
         * @param device 已初始化的 Vulkan 设备
         * @param poolSize 每块池声明的描述符类型与总数，descriptorCount 须大于 0
         * @param maxSetsPerPool 每块池最多能分配的集合数，须大于 0
         *
         * @throw std::logic_error 本对象已经初始化过
         * @throw std::runtime_error 第一块池创建失败（对象回到未初始化状态）
         */
        void Initialize(const DoodleVulkanDevice& device,
                        VkDescriptorPoolSize poolSize,
                        const uint32_t maxSetsPerPool);

        /**
         * 从当前最后一块池分配 count 个集合
         *
         * Growing 模式遇到 VK_ERROR_OUT_OF_POOL_MEMORY 或 VK_ERROR_FRAGMENTED_POOL
         * 时追加一块同规格的池并重试一次；Fixed 模式直接把结果返回给调用方。
         *
         * @param layout 这 count 个集合共用的布局（Vulkan 要求按 count 重复传布局，
         *        本类内部处理，调用方只给一份）
         * @param count 要分配的集合数，1 到 maxSetsPerPool 之间
         * @param outSets 接收句柄的数组，至少有 count 项
         * @return Vulkan 分配结果；成功为 VK_SUCCESS
         *
         * @throw std::runtime_error Growing 模式追加块时创建池失败
         *
         * @note 前置条件：已 Initialize；count 在 1 到 maxSetsPerPool 之间
         * @note 返回非 VK_SUCCESS 时 outSets 的内容未定义
         */
        [[nodiscard]] VkResult Allocate(VkDescriptorSetLayout layout,
                                        const uint32_t count,
                                        VkDescriptorSet* outSets);

        /**
         * 销毁所有池块；池里的集合随之失效
         *
         * 可以重复调用；从未初始化时是空操作。
         */
        void Destroy();

    private:
        /**
         * 按当前规格建一块 VkDescriptorPool 并追加到列表
         *
         * @throw std::runtime_error vkCreateDescriptorPool 失败
         */
        void CreatePool();

        /**
         * 从指定池分配 count 个集合
         *
         * @param descriptorPool 从哪块池分配
         * @param pLayouts 每集合一份布局句柄的数组，共 count 项
         * @param count 要分配的集合数
         * @param outSets 接收句柄的数组，至少有 count 项
         * @return Vulkan 分配结果；成功为 VK_SUCCESS
         */
        [[nodiscard]] VkResult AllocateFromPool(VkDescriptorPool descriptorPool,
                                                const VkDescriptorSetLayout* pLayouts,
                                                const uint32_t count,
                                                VkDescriptorSet* outSets) const;

    private:
        /**
         * Vulkan 设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 增长模式；构造时定下，之后不变
         */
        const EMode m_mode;

        /**
         * 每块池声明的描述符类型与总数，追加块时复用
         */
        VkDescriptorPoolSize m_poolSize;

        /**
         * 每块池的 maxSets
         */
        uint32_t m_maxSetsPerPool = 0;

        /**
         * 已创建的池块；Fixed 模式恒为一块，Growing 模式按需追加
         */
        std::vector<VkDescriptorPool> m_pools;
    };
}
