//
//  DoodleDeviceMemoryAllocator.h
//  Doodle
//
//  Created by 郭智 on 2026/12/22.
//

#pragma once

#include "Utility/DoodleCommon.h"

namespace Doodle
{
    //只在接口签名与成员指针里出现，完整定义留给源文件
    class DoodleVulkanDevice;

    //分配器的内部数据结构，不对外使用
    namespace DeviceMemory
    {
        /**
         * 块内的一段内存区间 [offset, offset + size)
         */
        struct DeviceMemorySlice
        {
            VkDeviceSize offset = 0;
            VkDeviceSize size = 0;

            /**
             * 区间末尾，offset + size
             */
            [[nodiscard]] VkDeviceSize End() const
            {
                return offset + size;
            }

            /**
             * 本段能否放下一段「尺寸为 requiredSize、起始按 alignment 对齐」的区间
             *
             * @return 对齐后的起始偏移；放不下时返回空
             */
            [[nodiscard]] std::optional<VkDeviceSize> TryFit(VkDeviceSize requiredSize, VkDeviceSize alignment) const;
        };

        /**
         * 一块 VkDeviceMemory
         */
        struct DeviceMemoryBlock
        {
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkDeviceSize size = 0;

            /**
             * 整块的持久映射基址；不是 CPU 可见类型时为空
             */
            void* pMappedData = nullptr;

            /**
             * 按偏移升序、互不相邻（相邻的已合并）的空闲区间
             */
            std::vector<DeviceMemorySlice> freeSlices;

            /**
             * 块里活着的区间数，归零即为空块
             */
            uint32_t allocationCount = 0;

            /**
             * 独占块：为一个超过半块的请求单独建的，尺寸就是那次请求的尺寸。
             * 不参与切分，空了立刻释放，不当备用块
             */
            bool isDedicated = false;

            /**
             * 在块内 first-fit 找一段满足尺寸与对齐的空闲区间，切出来
             *
             * 先只找不改，找不到时块原样不动。容量预留是唯一可能抛的地方，排在修改之前
             *
             * @return 区间偏移；块里放不下时返回空
             */
            [[nodiscard]] std::optional<VkDeviceSize> TryAllocate(VkDeviceSize requiredSize, VkDeviceSize alignment);

            /**
             * 把一段区间还回块的空闲表，与相邻空闲区合并，并减少一个存活分配
             *
             * 不抛异常：空闲表容量已在 TryAllocate 时预留好，这里的插入不会再分配内存
             */
            void Return(VkDeviceSize offset, VkDeviceSize rangeSize);

            /**
             * 块里是否已经没有存活的区间
             */
            [[nodiscard]] bool IsEmpty() const
            {
                return allocationCount == 0;
            }

            /**
             * 解除映射并释放这块 VkDeviceMemory。不动所属池的块表，由调用方移除
             */
            void Destroy(VkDevice device);
        };

        /**
         * 一个内存类型的池
         */
        class DeviceMemoryPool
        {
        public:
            /**
             * 一次池内分配的结果
             */
            struct AllocationResult
            {
                /**
                 * 命中的块，或新建的块
                 */
                DeviceMemoryBlock* block = nullptr;

                /**
                 * 区间在块内的偏移
                 */
                VkDeviceSize offset = 0;

                /**
                 * 这次分配是否新建了块；分配器据此更新块统计
                 */
                bool createdNewBlock = false;
            };

            /**
             * 绑定逻辑设备并设定本池对应的内存类型、普通块大小与建块时是否整块映射；
             * Initialize 时由分配器调用一次。device 须活过池的所有操作
             */
            void Initialize(VkDevice device, const uint32_t memoryTypeIndex, VkDeviceSize blockSize, const bool mapMemory)
            {
                m_device = device;
                m_memoryTypeIndex = memoryTypeIndex;
                m_blockSize = blockSize;
                m_mapMemory = mapMemory;
            }

            /**
             * 从池里分配一段区间：先在已有普通块里 first-fit，找不到或请求超过半块就新建块，
             * 新块上切出第一段。失败时抛异常且不改变池状态
             *
             * @param requiredSize 要分配的资源尺寸（memoryRequirements.size）
             * @param alignment 区间对齐（memoryRequirements.alignment）
             */
            [[nodiscard]] AllocationResult TryAllocate(VkDeviceSize requiredSize, VkDeviceSize alignment);

            /**
             * 按 VkDeviceMemory 句柄找块；块数很少，线性查找
             *
             * @return 找到的块；不属于本池时返回空
             */
            [[nodiscard]] DeviceMemoryBlock* FindBlock(VkDeviceMemory memory);

            /**
             * 块已经空时决定并执行回收：独占块直接释放；普通块仅当池里已有另一块空的普通块时释放，
             * 否则留下当本池唯一备用块
             *
             * @return 是否真的释放了块
             */
            bool TryReleaseEmptyBlock(DeviceMemoryBlock& block);

            /**
             * 解除池里每一块的映射并释放内存，然后清空块表
             */
            void DestroyAllBlocks();

            /**
             * 只读访问池里的块，供分配器统计泄漏信息
             */
            [[nodiscard]] const std::vector<DeviceMemoryBlock>& GetBlocks() const
            {
                return m_blocks;
            }

        private:
            /**
             * 在已有的普通块里 first-fit 找空闲区间并切出来，独占块不参与切分
             *
             * @param offset 成功时写入区间在块内的偏移
             * @return 命中的块；没有块放得下时返回空
             */
            [[nodiscard]] DeviceMemoryBlock* TryAllocateExisting(VkDeviceSize size, VkDeviceSize alignment,
                                                                 VkDeviceSize& offset);

            /**
             * 建一块内存、切出第一段并加进池里；需要时整块持久映射。失败时不留下任何东西
             *
             * @param requiredSize 要分配的资源尺寸（memoryRequirements.size）
             * @param alignment 区间对齐（memoryRequirements.alignment）
             * @param blockSize 新块总大小：普通块是固定块大小，独占块就是 requiredSize
             * @param isDedicated 是否独占块
             * @param offset 成功时写入切出的区间在块内的偏移
             * @return 新块的指针；在下一次建块或移除块前有效
             */
            [[nodiscard]] DeviceMemoryBlock* CreateBlock(VkDeviceSize requiredSize, VkDeviceSize alignment,
                                                         VkDeviceSize blockSize, const bool isDedicated,
                                                         VkDeviceSize& offset);

            /**
             * 把建好的块加进池里，只给 CreateBlock 用
             */
            void AddBlock(DeviceMemoryBlock&& block)
            {
                m_blocks.push_back(std::move(block));
            }

            /**
             * 从块表里移除一块。只动块表，不销毁 VkDeviceMemory
             */
            void RemoveBlock(const DeviceMemoryBlock& block);

            /**
             * 除了 block 自己，池里是否已经有空的普通块
             */
            [[nodiscard]] bool HasOtherEmptyNormalBlock(const DeviceMemoryBlock& block) const;

            /**
             * 逻辑设备句柄，Initialize 时由分配器写入；非拥有，须活过池的所有操作
             */
            VkDevice m_device = VK_NULL_HANDLE;

            /**
             * 本池对应的内存类型下标，Initialize 时由分配器写入
             */
            uint32_t m_memoryTypeIndex = 0;

            /**
             * 普通块大小，也是判断独占块的阈值（请求超过它的一半就建独占块）
             */
            VkDeviceSize m_blockSize = 0;

            /**
             * 新建块时是否整块持久映射（本池内存类型是否 CPU 可见）
             */
            bool m_mapMemory = false;

            /**
             * 普通块与独占块混放；块数很少，Free 时按 memory 句柄线性查找
             */
            std::vector<DeviceMemoryBlock> m_blocks;
        };

        /**
         * 分配器的统计：只记观测数据，不参与任何分配决策
         *
         * 建块、放块、分配是否成功由分配器判定后通知这里：RecordAllocation 与
         * RecordBlockCreated 只在 pool.TryAllocate 成功后调用（新建块时两者都调），
         * RecordBlockRelease 只认 TryReleaseEmptyBlock 真的释放了块（留作备用的空块不算）。
         * 失败抛出的路径不通知，统计不变
         *
         * 块内的 allocationCount 与空闲表不归这里：它们是分配器的核心状态，
         * 泄漏报告只读取它们算出区间数与已用字节
         */
        class DeviceMemoryStatistics
        {
        public:
            /**
             * 一次分配成功：累计分配数加一
             */
            void RecordAllocation();

            /**
             * 新建了一块内存：累计建块数、活块数加一并更新峰值
             */
            void RecordBlockCreated();

            /**
             * 一块内存真的被释放（vkFreeMemory）之后调用；留作备用的空块不算释放
             */
            void RecordBlockRelease();

            /**
             * 逐块检查一个池里未还清区间的块，每块打一条泄漏 Error
             *
             * 此刻还活着的块只该是各池留的空备用块。有区间没还就是有资源漏了 Destroy，
             * 或者销毁顺序错了（资源晚于本对象销毁）—— 两种都要报出来
             *
             * 已用字节 = 块大小 - 空闲表各段之和，即没还的区间尺寸之和，不含对齐空隙
             *
             * @param memoryTypeIndex 池对应的内存类型下标，写进日志
             * @param pool 要检查的池，只读
             */
            void ReportLeaks(uint32_t memoryTypeIndex, const DeviceMemoryPool& pool) const;

            /**
             * 打一行退出统计：累计分配数、累计建块数、峰值块数、销毁时活块数
             *
             * 活块数取调用时的值。Destroy 释放块不经过 RecordBlockRelease，所以
             * Destroy 里在所有块释放之后调用，拿到的仍是销毁开始前的块数
             */
            void LogSummary() const;

            /**
             * 四个计数器清零，供下次 Initialize 后重新统计
             */
            void Reset();

        private:
            /**
             * Allocate 的累计成功次数（即切出过多少段区间）
             */
            uint32_t m_allocationCount = 0;

            /**
             * 累计成功建块次数，即日志里的 vkAllocateMemory calls；
             * 调用失败或建块后映射失败的都不计入
             */
            uint32_t m_createdBlockCount = 0;

            /**
             * 此刻活着的块数与历史峰值：建块加一，块真的释放减一，峰值只在建块时更新
             */
            uint32_t m_liveBlockCount = 0;
            uint32_t m_peakBlockCount = 0;
        };

    }

    /**
     * 设备内存子分配器：从大块 VkDeviceMemory 里切区间给资源用
     *
     * 存在的理由：vkAllocateMemory 是重操作，而且规范只保证 maxMemoryAllocationCount
     * ≥ 4096，很多桌面驱动就报这个数。一个资源一次分配，资源一多就会撞上限。
     * 本类把分配次数从「随资源数增长」改成「随内存块数增长」
     *
     * 结构是两层：
     *
     * - **池**：按 memoryTypeIndex 分，一个内存类型一个池。类型由
     *   DoodleVulkanDevice::FindMemoryType 按「资源允许的类型 × 调用方要的属性」选出
     * - **块**：池由若干块 VkDeviceMemory 组成。普通块的大小按内存类型定 ——
     *   CPU 可见的类型 16 MB，其余 64 MB；超过半块的请求单独占一块（独占块），
     *   免得一个大资源把普通块切得只剩碎片。块内用一张按偏移排序的空闲区间表，
     *   first-fit 加 memoryRequirements.alignment 对齐，释放时和相邻空闲区合并
     *
     * 块完全空了就释放，但每个池最多留一块空的普通块备用：上传时「分配中转 → 拷贝 →
     * 释放中转」这一来一回，不至于每次都真的 vkAllocateMemory / vkFreeMemory 一轮
     *
     * **映射在块上，不在资源上**。同一块 VkDeviceMemory 不能 map 两次，而一块里
     * 住着好几个资源，所以 CPU 可见类型的块在建出来时整块持久映射一次，块销毁前才
     * unmap。分配结果里的映射指针就是「块的基址 + offset」
     *
     * **现在只接缓冲**。图像以后也会接进来，但要按 bufferImageGranularity 分到不同的池：
     * 同一块内存里线性资源（缓冲）与非线性资源（optimal 平铺的图像）相邻时，两者之间
     * 必须隔开这个粒度，否则驱动可能把它们放进同一个页而互相干扰。与其在一块里处处
     * 算粒度，不如让两类资源各住各的池。所以池表现在叫 m_bufferPools，接图像时在
     * 「资源种类」这一层再分一次（加一个 Allocate(VkImage, EMemoryType) 重载），
     * 块与空闲区间表的逻辑不变
     *
     * **资源句柄只借用不接管**。VkBuffer 由资源类创建和销毁：Allocate 成功时完成
     * 分配与绑定，失败时只回滚自己切出的区间，不销毁调用方的句柄
     *
     * **不加锁**：目前资源都在主线程串行加载与销毁。将来有异步加载线程时，
     * Allocate / Free 要么加锁，要么按线程分池
     *
     * 生命周期：由 DoodleVulkanManager 持有，设备建好后 Initialize、设备销毁前 Destroy。
     * 进程内唯一一份，构造时登记、析构时注销，取用见 GetInstance
     */
    class DoodleDeviceMemoryAllocator
    {
        //内部数据结构定义在 DeviceMemory 命名空间，这里引入短名给本类成员使用
        using MemorySlice = DeviceMemory::DeviceMemorySlice;
        using MemoryBlock = DeviceMemory::DeviceMemoryBlock;
        using MemoryPool = DeviceMemory::DeviceMemoryPool;
        using MemoryStatistics = DeviceMemory::DeviceMemoryStatistics;

    public:
        /**
         * 内存分档：资源要的内存是哪一档
         *
         * 不是 Vulkan 的 VkMemoryType（那是物理设备给出的内存类型，按索引排），
         * 而是对「这块内存住哪、CPU 能不能碰」的封闭分档。每一档既规定了分配时
         * 必须全部满足的属性位，也决定了分配结果里会不会带 CPU 映射指针：
         *
         * - DeviceLocal 即使恰好落到 CPU 可见的内存类型上，pMappedData 也为空 ——
         *   调用方没要的能力不交出去
         * - HostWritable 的块建出来时整块持久映射，pMappedData 一定非空
         *
         * 超出这两档的需求（CPU 读回、非一致内存、统一内存直写）等真有调用者时
         * 再加档位 —— 每加一档都要同时定义「要求哪些属性位 + 配套的写入/同步语义」，
         * 而不是把原始 flags 摊回调用方
         */
        enum class EMemoryType
        {
            /**
             * 设备本地：要求 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
             *
             * 通常落在显存，GPU 访问最快。不向调用方交出映射指针：
             * 内容只能经中转缓冲或 GPU 侧操作写入。适合初始化后内容不再变化、
             * GPU 高频读取的数据（顶点、索引、静态贴图）
             */
            DeviceLocal,

            /**
             * CPU 可直接写：要求 HOST_VISIBLE | HOST_COHERENT
             *
             * CPU 可以通过分配结果里的 pMappedData 直接写，写完不需要手动 flush。
             * 适合每帧更新或一次性写入的小数据（UBO、中转缓冲）。GPU 读它要过总线，
             * 不适合大块静态数据
             */
            HostWritable,
        };

        /**
         * 一次分配的结果：一段 [offset, offset + size) 的区间
         *
         * 按值交给调用方保存，Free 时原样交回。默认值（memory 为空）表示「没有分配」，
         * Free 对它是空操作
         */
        struct AllocationResult
        {
            /**
             * 区间所在的那块内存。Free 时在池里找回所属块的键
             */
            VkDeviceMemory memory = VK_NULL_HANDLE;

            /**
             * 区间在块内的偏移，已经按 memoryRequirements.alignment 对齐
             */
            VkDeviceSize offset = 0;

            /**
             * 区间尺寸，即 memoryRequirements.size —— 不是资源的逻辑尺寸
             */
            VkDeviceSize size = 0;

            /**
             * CPU 写入的指针：块的持久映射基址 + offset
             *
             * 只有 memoryType 为 HostWritable 时才有值；DeviceLocal 恒为空，
             * 即使它恰好落在一个 CPU 可见的内存类型上 —— 调用方没要的能力不交出去
             */
            void* pMappedData = nullptr;

            /**
             * 所属池的内存类型索引，Free 时用来找回池
             */
            uint32_t memoryTypeIndex = 0;
        };

        /**
         * 构造时把自己登记为「当前那一份」，析构时注销（见 GetInstance）
         */
        DoodleDeviceMemoryAllocator();
        ~DoodleDeviceMemoryAllocator();

        //登记关系是一对一的，复制一份出来另一份对 GetInstance 不可见
        DoodleDeviceMemoryAllocator(const DoodleDeviceMemoryAllocator&) = delete;
        DoodleDeviceMemoryAllocator& operator=(const DoodleDeviceMemoryAllocator&) = delete;

        /**
         * 取当前那一份分配器
         *
         * 与 DoodleCommandManager::GetInstance 同一个理由与口径：资源类（缓冲）
         * 建在各处，却都要从这里分内存；与其沿着每一层把引用传下来，不如开一个全局入口。
         * 构造之前 / 析构之后取用是未定义行为。Allocate 的前置条件是分配器已经 Initialize、
         * 尚未 Destroy，由持有者 DoodleVulkanManager 的初始化与销毁顺序保证，本类不检查
         */
        [[nodiscard]] static DoodleDeviceMemoryAllocator& GetInstance();

        /**
         * 绑定设备并读出内存类型表。不分配任何内存 —— 块在第一次需要时才建
         *
         * @param device 已初始化的 Vulkan 设备，须活过本对象的 Destroy
         * @throws std::logic_error 已经初始化过
         */
        void Initialize(const DoodleVulkanDevice& device);

        /**
         * 释放所有块，并打一行分配统计
         *
         * 还有没 Free 的区间就是泄漏：逐块用 Log::Error 报出来，内存照样释放 ——
         * 设备马上就要销毁，留着也没有意义。未初始化或已销毁时是空操作
         *
         * @note 前置条件：所有用本分配器的资源都已销毁、GPU 已空闲
         */
        void Destroy();

        /**
         * 给缓冲查需求、选内存类型、切一段区间并绑定
         *
         * @param buffer 已经建好的 VkBuffer，所有权仍归调用方。本函数只借用它：
         *        成功时完成分配与 vkBindBufferMemory，失败时不留下占用的区间，
         *        也不销毁 buffer
         * @param memoryType 内存分档，取 DeviceLocal 或 HostWritable
         * @return 分配结果，调用方保存并在释放资源时交回 Free
         *
         * @note 前置条件由调用环境保证，这里不检查：分配器已经 Initialize 且尚未 Destroy；
         *       buffer 是由当前逻辑设备建出的有效句柄，而且还没有绑定内存
         *
         * @throws std::runtime_error 找不到合适的内存类型、
         *         vkAllocateMemory / vkMapMemory / vkBindBufferMemory 失败。
         *         失败时本对象状态不变
         */
        [[nodiscard]] AllocationResult Allocate(VkBuffer buffer, const EMemoryType memoryType);

        /**
         * 归还一段区间，并把 allocation 复位成默认值
         *
         * allocation 为默认值（没有分配）时是空操作，调用方可以在清理路径上无条件调用。
         * 不抛异常：空闲表在 Allocate 时已经预留好容量，这里的插入不会再分配内存
         *
         * @note 前置条件：用这段区间的资源已经销毁、GPU 不再访问它
         */
        void Free(AllocationResult& allocation);

    private:
        /**
         * 把 EMemoryType 翻译成 Vulkan 必须全部满足的属性位
         *
         * 翻译只在分配器内部这一处发生
         *
         * @throws std::runtime_error 未知的档位
         */
        [[nodiscard]] static VkMemoryPropertyFlags ToMemoryPropertyFlags(const EMemoryType memoryType);

        /**
         * 把一段区间还给池；块空了时交给池决定释放还是留作备用
         *
         * @return 块是否真的被释放（vkFreeMemory）
         */
        static bool ReleaseRange(MemoryPool& pool, MemoryBlock& block, VkDeviceSize offset, VkDeviceSize size);

        /**
         * 内存类型是否 CPU 可见。决定块大小以及块建出来时要不要映射
         */
        [[nodiscard]] bool IsHostVisible(const uint32_t memoryTypeIndex) const;

        /**
         * CPU 可见内存类型的普通块大小。这类内存往往来自较小的堆
         * （比如独显上 256 MB 的 BAR 区），而且整块都要映射，块不宜太大
         */
        static constexpr VkDeviceSize kHostVisibleBlockSize = 16ull * 1024 * 1024;

        /**
         * 其余（设备本地）内存类型的普通块大小
         */
        static constexpr VkDeviceSize kDeviceLocalBlockSize = 64ull * 1024 * 1024;

        /**
         * 当前这一份，构造时登记、析构时注销，取用见 GetInstance
         */
        static DoodleDeviceMemoryAllocator* s_pInstance;

        /**
         * Vulkan设备层，在 Initialize 时绑定
         */
        const DoodleVulkanDevice* m_pDevice = nullptr;

        /**
         * 每个内存类型的属性位，Initialize 时从物理设备读一次
         */
        std::array<VkMemoryPropertyFlags, VK_MAX_MEMORY_TYPES> m_memoryTypeFlags{};

        /**
         * 缓冲的池，按 memoryTypeIndex 下标。接图像时在它旁边按资源种类再分一层
         */
        std::array<MemoryPool, VK_MAX_MEMORY_TYPES> m_bufferPools;

        /**
         * 分配统计：只在 Allocate / Free 的成功路径上累加，Destroy 时由它输出泄漏与汇总
         */
        MemoryStatistics m_statistics;
    };
}
