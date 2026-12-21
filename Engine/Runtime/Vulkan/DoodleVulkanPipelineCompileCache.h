//
//  DoodleVulkanPipelineCompileCache.h
//  Doodle
//
//  Created by 郭智 on 2026/11/6.
//

#pragma once

#include "Utility/DoodleCommon.h"

namespace Doodle
{
    //只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;

    /**
     * 驱动编译缓存：一个 VkPipelineCache
     *
     * 和 DoodleRenderPass 不是一回事：那是我们自己写的、每个 pass 一张
     * 「按描述查找、创建并持有管线」的表；这一个属于驱动，缓存的是着色器的
     * 编译结果 —— 同样的着色器与状态再建一条管线（换个渲染状态、格式变了
     * 原地重建）时，驱动可以跳过编译。
     *
     * **句柄全进程只有一份，是静态的**：DoodleRenderPipeline 持有本类的实例，
     * 只负责 Initialize / Destroy 的时序；真正建管线的 DoodleVulkanPipelineObject
     * 在 Initialize / Rebuild 时直接经静态 GetPipelineCache 取，不需要由 pass
     * 沿层传下来。代价是这层依赖变成隐式的：调用点看不出缓存是否已经初始化。
     * 所以只开这一处口子（消费者只有 DoodleVulkanPipelineObject），别把静态入口
     * 往别处铺；未初始化 / 已销毁时拿到 VK_NULL_HANDLE，而 Vulkan 把空缓存当作
     * 「不使用缓存」，建管线照常成功。
     *
     * 建的时候不带 VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT，所以
     * 它是内部同步的：以后后台线程并行建管线，多个线程同时用它不需要外面再加锁。
     *
     * 存盘、跨次运行复用是已知必须做的一步：大世界的加载卡顿，尤其是 Android 上的
     * 管线编译卡顿，主要靠它解决。前提是平台层先有一个可写目录（Android 的
     * internalDataPath、macOS 的 Application Support、Windows 的 LocalAppData），
     * 而现在的 DoodleFileSystem 只能读，所以单独排期。到那一步时：读盘的字节从
     * Initialize 的 initialData 进来；写盘的字节由本类新增的方法用
     * vkGetPipelineCacheData 取出来。规范要求驱动在数据头（厂商 / 设备 / 缓存 UUID）
     * 对不上时把缓存当成空的，但有些 Android 驱动对损坏的数据不够健壮，
     * 读盘那一侧要先自己核对数据头再交给驱动。
     *
     * 生命周期：由 DoodleRenderPipeline 排在描述符管理器之后建、所有 pass 之后拆。
     * 拆掉它不影响已经建好的管线 —— 管线只在创建那一刻读它 —— 但管线原地重建时
     * 还要用，所以让它活得比 pass 久。
     */
    class DoodleVulkanPipelineCompileCache
    {
    public:
        DoodleVulkanPipelineCompileCache() = default;

        //句柄的生死在本类手里：复制一份就是两个对象各自去销毁同一个句柄
        DoodleVulkanPipelineCompileCache(const DoodleVulkanPipelineCompileCache&) = delete;
        DoodleVulkanPipelineCompileCache& operator=(const DoodleVulkanPipelineCompileCache&) = delete;

        /**
         * 建驱动编译缓存
         *
         * @param device 已初始化的 Vulkan 设备
         * @param initialData 上一次运行存下来的缓存数据；空表示从零开始。
         *        现在总是传空（存盘还没做，见类注释）
         *
         * @note 前置条件：尚未初始化。句柄是静态的，本类只应有一个实例
         *       （DoodleRenderPipeline 的成员）
         */
        void Initialize(const DoodleVulkanDevice& device, const std::vector<std::byte>& initialData);

        /**
         * 销毁驱动编译缓存
         *
         * 可以重复调用。前置条件：没有线程正在用它建管线
         */
        void Destroy();

        /**
         * 本进程的驱动编译缓存句柄，传给 vkCreateGraphicsPipelines
         *
         * 静态入口，全进程只有一份，见类注释。未初始化 / 已销毁时是
         * VK_NULL_HANDLE，可直接当「不使用缓存」传给 vkCreateGraphicsPipelines
         */
        [[nodiscard]] static VkPipelineCache GetPipelineCache()
        {
            return s_pipelineCache;
        }

    private:
        /**
         * Vulkan设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 驱动编译缓存；全进程一份，Initialize / Destroy 写、清
         */
        static VkPipelineCache s_pipelineCache;
    };
}
