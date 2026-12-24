//
//  DoodleDeviceMemoryAllocator.cpp
//  Doodle
//
//  Created by 郭智 on 2026/12/22.
//

#include "DoodleDeviceMemoryAllocator.h"
#include "DoodleVulkanDevice.h"
#include "Platform/DoodleLog.h"

namespace Doodle
{
    //内部结构定义在 DeviceMemory 命名空间；这里引入短名，成员定义不必反复写全限定名
    using DeviceMemory::DeviceMemoryBlock;
    using DeviceMemory::DeviceMemoryPool;
    using DeviceMemory::DeviceMemorySlice;
    using DeviceMemory::DeviceMemoryStatistics;

    std::optional<VkDeviceSize> DeviceMemorySlice::TryFit(VkDeviceSize requiredSize, VkDeviceSize alignment) const
    {
        //alignment 由驱动给，规范保证是 2 的幂；这里按通用写法向上取整
        const VkDeviceSize alignedOffset = (offset + alignment - 1) / alignment * alignment;
        if (alignedOffset + requiredSize <= End())
        {
            return alignedOffset;
        }

        return std::nullopt;
    }

    std::optional<VkDeviceSize> DeviceMemoryBlock::TryAllocate(VkDeviceSize requiredSize, VkDeviceSize alignment)
    {
        //先只找、不改：找不到时块原样不动
        auto sliceIter = freeSlices.begin();
        VkDeviceSize alignedOffset = 0;
        for (; sliceIter != freeSlices.end(); ++sliceIter)
        {
            const std::optional<VkDeviceSize> fitOffset = sliceIter->TryFit(requiredSize, alignment);
            if (fitOffset.has_value())
            {
                alignedOffset = *fitOffset;
                break;
            }
        }

        if (sliceIter == freeSlices.end())
        {
            return std::nullopt;
        }

        //空闲区间数不会超过「活着的区间数 + 1」（区间之间的空隙，含对齐留下的空隙）。
        //算上这次切分临时多出的一段，预留到 allocationCount + 2：这里是唯一可能抛的地方，
        //而且排在任何修改之前；之后的切分与 Return 里的插入都不会再分配内存
        const auto sliceIndex = sliceIter - freeSlices.begin();
        freeSlices.reserve(allocationCount + 2);
        sliceIter = freeSlices.begin() + sliceIndex;

        //把命中的空闲区间切成「对齐前的空隙」与「区间之后的余量」两段，哪段为空就不留。
        //对齐空隙不记在分配上：它作为一段小空闲区留在表里，Return 时会与归还的区间合并回去
        const VkDeviceSize headSize = alignedOffset - sliceIter->offset;
        const VkDeviceSize tailOffset = alignedOffset + requiredSize;
        const VkDeviceSize tailSize = sliceIter->End() - tailOffset;

        if (headSize > 0 && tailSize > 0)
        {
            sliceIter->size = headSize;
            freeSlices.insert(sliceIter + 1, { .offset = tailOffset, .size = tailSize });
        }
        else if (headSize > 0)
        {
            sliceIter->size = headSize;
        }
        else if (tailSize > 0)
        {
            sliceIter->offset = tailOffset;
            sliceIter->size = tailSize;
        }
        else
        {
            freeSlices.erase(sliceIter);
        }

        ++allocationCount;
        return alignedOffset;
    }

    void DeviceMemoryBlock::Return(VkDeviceSize offset, VkDeviceSize rangeSize)
    {
        //空闲表按偏移升序：找到第一个在它后面的空闲区，前一个就是它前面的空闲区
        const auto nextIter = std::lower_bound(freeSlices.begin(), freeSlices.end(), offset,
            [](const DeviceMemorySlice& slice, VkDeviceSize value)
            {
                return slice.offset < value;
            });

        const bool mergesWithPrevious = nextIter != freeSlices.begin() &&
            std::prev(nextIter)->End() == offset;
        const bool mergesWithNext = nextIter != freeSlices.end() && offset + rangeSize == nextIter->offset;

        if (mergesWithPrevious && mergesWithNext)
        {
            //三段并成一段：前一段吞下本段与后一段
            std::prev(nextIter)->size += rangeSize + nextIter->size;
            freeSlices.erase(nextIter);
        }
        else if (mergesWithPrevious)
        {
            std::prev(nextIter)->size += rangeSize;
        }
        else if (mergesWithNext)
        {
            nextIter->offset = offset;
            nextIter->size += rangeSize;
        }
        else
        {
            //容量已在 TryAllocate 里预留，这次插入不会分配内存
            freeSlices.insert(nextIter, { .offset = offset, .size = rangeSize });
        }

        --allocationCount;
    }

    void DeviceMemoryBlock::Destroy(VkDevice device)
    {
        if (memory == VK_NULL_HANDLE)
        {
            return;
        }

        //映射是 CPU 与内存之间的临时关系，释放内存前先解除
        if (pMappedData != nullptr)
        {
            vkUnmapMemory(device, memory);
            pMappedData = nullptr;
        }

        vkFreeMemory(device, memory, nullptr);
        memory = VK_NULL_HANDLE;
    }

    DeviceMemoryPool::AllocationResult DeviceMemoryPool::TryAllocate(VkDeviceSize requiredSize, VkDeviceSize alignment)
    {
        VkDeviceSize offset = 0;

        //first-fit：按块的先后、块内按偏移，第一个放得下的就用。
        //独占块整块都给了那一个资源，不参与切分；请求超过半块直接建独占块
        if (requiredSize <= m_blockSize / 2)
        {
            if (DeviceMemoryBlock* existingBlock = TryAllocateExisting(requiredSize, alignment, offset))
            {
                return AllocationResult
                {
                    .block = existingBlock,
                    .offset = offset,
                    .createdNewBlock = false
                };
            }
        }

        //现有的块都放不下（或者请求超过半块）：建一块新的。超过半块的请求按自己的尺寸
        //单独占一块，免得普通块被一个大资源切得只剩碎片
        const bool isDedicated = requiredSize > m_blockSize / 2;
        DeviceMemoryBlock* block = CreateBlock(requiredSize,
                                               alignment,
                                               isDedicated ? requiredSize : m_blockSize,
                                               isDedicated,
                                               offset);
        return AllocationResult
        {
            .block = block,
            .offset = offset,
            .createdNewBlock = true
        };
    }

    DeviceMemoryBlock* DeviceMemoryPool::CreateBlock(VkDeviceSize requiredSize,
                                                     VkDeviceSize alignment,
                                                     VkDeviceSize blockSize,
                                                     const bool isDedicated,
                                                     VkDeviceSize& offset)
    {
        const VkMemoryAllocateInfo allocateInfo
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = blockSize,
            .memoryTypeIndex = m_memoryTypeIndex
        };

        DeviceMemoryBlock block
        {
            .size = blockSize,
            .isDedicated = isDedicated
        };
        if (vkAllocateMemory(m_device, &allocateInfo, nullptr, &block.memory) != VK_SUCCESS)
        {
            throw std::runtime_error("device memory pool: failed to allocate device memory!");
        }

        //从这里起内存已经拿到手：映射、首次切分、块表插入任一步失败，都要经 Destroy
        //还回去再抛，池里不留下半成品
        try
        {
            //CPU 可见的块整块持久映射：同一块内存只能 map 一次，而块里会住好几个资源，
            //映射只能归块。映射一直保留到 Destroy
            if (m_mapMemory &&
                vkMapMemory(m_device, block.memory, 0, VK_WHOLE_SIZE, 0, &block.pMappedData) != VK_SUCCESS)
            {
                block.pMappedData = nullptr;
                throw std::runtime_error("device memory pool: failed to map device memory!");
            }

            block.freeSlices.push_back({ .offset = 0, .size = blockSize });

            //新块从偏移 0 开始整段空闲，0 对任何对齐都成立，必然放得下。
            //这里还可能抛的只有预留空闲表容量时的 bad_alloc：块还没进池，销毁局部块即可
            const std::optional<VkDeviceSize> allocatedOffset = block.TryAllocate(requiredSize, alignment);
            if (!allocatedOffset.has_value())
            {
                throw std::runtime_error("device memory pool: failed to allocate from new block!");
            }

            offset = *allocatedOffset;
            AddBlock(std::move(block));
            return &m_blocks.back();
        }
        catch (...)
        {
            block.Destroy(m_device);
            throw;
        }
    }

    DeviceMemoryBlock* DeviceMemoryPool::FindBlock(VkDeviceMemory memory)
    {
        const auto blockIter = std::find_if(m_blocks.begin(), m_blocks.end(),
            [memory](const DeviceMemoryBlock& block)
            {
                return block.memory == memory;
            });
        return blockIter != m_blocks.end() ? &*blockIter : nullptr;
    }

    DeviceMemoryBlock* DeviceMemoryPool::TryAllocateExisting(VkDeviceSize size,
        VkDeviceSize alignment,
        VkDeviceSize& offset)
    {
        for (DeviceMemoryBlock& block : m_blocks)
        {
            if (block.isDedicated)
            {
                continue;
            }

            const std::optional<VkDeviceSize> allocatedOffset = block.TryAllocate(size, alignment);
            if (allocatedOffset.has_value())
            {
                offset = *allocatedOffset;
                return &block;
            }
        }

        return nullptr;
    }

    bool DeviceMemoryPool::TryReleaseEmptyBlock(DeviceMemoryBlock& block)
    {
        //独占块直接释放；普通块在池里已经有一块空的备用时释放，
        //否则留下当备用 —— 每个池最多一块空闲的普通块
        if (!block.isDedicated && !HasOtherEmptyNormalBlock(block))
        {
            return false;
        }

        block.Destroy(m_device);
        RemoveBlock(block);
        return true;
    }

    bool DeviceMemoryPool::HasOtherEmptyNormalBlock(const DeviceMemoryBlock& block) const
    {
        for (const DeviceMemoryBlock& other : m_blocks)
        {
            if (&other != &block && !other.isDedicated && other.IsEmpty())
            {
                return true;
            }
        }

        return false;
    }

    void DeviceMemoryPool::RemoveBlock(const DeviceMemoryBlock& block)
    {
        const auto blockIter = std::find_if(m_blocks.begin(), m_blocks.end(),
            [&block](const DeviceMemoryBlock& candidate)
            {
                return &candidate == &block;
            });
        if (blockIter != m_blocks.end())
        {
            m_blocks.erase(blockIter);
        }
    }

    void DeviceMemoryPool::DestroyAllBlocks()
    {
        for (DeviceMemoryBlock& block : m_blocks)
        {
            block.Destroy(m_device);
        }

        m_blocks.clear();
    }

    void DeviceMemoryStatistics::RecordAllocation()
    {
        ++m_allocationCount;
    }

    void DeviceMemoryStatistics::RecordBlockCreated()
    {
        ++m_createdBlockCount;
        ++m_liveBlockCount;
        m_peakBlockCount = std::max(m_peakBlockCount, m_liveBlockCount);
    }

    void DeviceMemoryStatistics::RecordBlockRelease()
    {
        --m_liveBlockCount;
    }

    void DeviceMemoryStatistics::ReportLeaks(const uint32_t memoryTypeIndex,
                                             const DeviceMemoryPool& pool) const
    {
        for (const DeviceMemoryBlock& block : pool.GetBlocks())
        {
            if (block.IsEmpty())
            {
                continue;
            }

            //已用字节是现算的：空闲表里留着对齐空隙，所以块大小减去空闲总和
            //恰好等于没还的区间尺寸之和
            VkDeviceSize freeBytes = 0;
            for (const DeviceMemorySlice& slice : block.freeSlices)
            {
                freeBytes += slice.size;
            }

            const std::string message =
                "device memory allocator: leaked " + std::to_string(block.allocationCount) +
                " allocation(s), " + std::to_string(block.size - freeBytes) +
                " bytes in a " + std::to_string(block.size) + "-byte block of memory type " +
                std::to_string(memoryTypeIndex);
            Log::Error(message.c_str());
        }
    }

    void DeviceMemoryStatistics::LogSummary() const
    {
        const std::string summary =
            "device memory allocator: " + std::to_string(m_allocationCount) + " allocations served by " +
            std::to_string(m_createdBlockCount) + " vkAllocateMemory calls, peak " +
            std::to_string(m_peakBlockCount) + " blocks, " + std::to_string(m_liveBlockCount) +
            " blocks alive at destroy";
        Log::Info(summary.c_str());
    }

    void DeviceMemoryStatistics::Reset()
    {
        m_allocationCount = 0;
        m_createdBlockCount = 0;
        m_liveBlockCount = 0;
        m_peakBlockCount = 0;
    }

    DoodleDeviceMemoryAllocator* DoodleDeviceMemoryAllocator::s_pInstance = nullptr;

    DoodleDeviceMemoryAllocator::DoodleDeviceMemoryAllocator()
    {
        //与 DoodleCommandManager 同一个套路：本工程由 DoodleVulkanManager 按值持有一份
        s_pInstance = this;
    }

    DoodleDeviceMemoryAllocator::~DoodleDeviceMemoryAllocator()
    {
        if (s_pInstance == this)
        {
            s_pInstance = nullptr;
        }
    }

    DoodleDeviceMemoryAllocator& DoodleDeviceMemoryAllocator::GetInstance()
    {
        return *s_pInstance;
    }

    void DoodleDeviceMemoryAllocator::Initialize(const DoodleVulkanDevice& device)
    {
        if (m_pDevice != nullptr)
        {
            throw std::logic_error("device memory allocator: already initialized!");
        }

        //内存类型表在设备的生命周期内不变，读一次存下来：每次分配都要按它决定
        //块大小与要不要映射，没必要每次都去问物理设备
        VkPhysicalDeviceMemoryProperties2 memoryProperties
        {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2
        };
        vkGetPhysicalDeviceMemoryProperties2(device.GetPhysicalDevice(), &memoryProperties);

        const auto& types = memoryProperties.memoryProperties;
        for (uint32_t i = 0; i < types.memoryTypeCount; ++i)
        {
            m_memoryTypeFlags[i] = types.memoryTypes[i].propertyFlags;
        }

        //池自己记住设备、内存类型、普通块大小与是否映射，分配策略全由池内部决定
        const auto logicalDevice = device.GetLogicalDevice();
        for (uint32_t i = 0; i < VK_MAX_MEMORY_TYPES; ++i)
        {
            const bool isHostVisible = IsHostVisible(i);
            m_bufferPools[i].Initialize(logicalDevice,
                                        i,
                                        isHostVisible ? kHostVisibleBlockSize : kDeviceLocalBlockSize,
                                        isHostVisible);
        }

        m_pDevice = &device;
    }

    void DoodleDeviceMemoryAllocator::Destroy()
    {
        if (m_pDevice == nullptr)
        {
            return;
        }

        //逐块报泄漏再释放。DestroyAllBlocks 不通知统计类，所以汇总行里的
        //活块数仍是销毁开始前的值
        for (uint32_t memoryTypeIndex = 0; memoryTypeIndex < VK_MAX_MEMORY_TYPES; ++memoryTypeIndex)
        {
            m_statistics.ReportLeaks(memoryTypeIndex, m_bufferPools[memoryTypeIndex]);
            m_bufferPools[memoryTypeIndex].DestroyAllBlocks();
        }

        //一行退出统计：vkAllocateMemory 次数随块数走、不随分配次数走，就是本类在起作用
        m_statistics.LogSummary();
        m_statistics.Reset();

        m_memoryTypeFlags = {};
        m_pDevice = nullptr;
    }

    DoodleDeviceMemoryAllocator::AllocationResult DoodleDeviceMemoryAllocator::Allocate(VkBuffer buffer, const EMemoryType memoryType)
    {
        //设备非空由持有者 DoodleVulkanManager 的初始化/销毁顺序保证，本类不检查
        const auto logicalDevice = m_pDevice->GetLogicalDevice();

        //需求由驱动给：尺寸可能大于缓冲的逻辑尺寸（内部对齐、元数据），
        //alignment 决定区间起点，memoryTypeBits 限定可选的内存类型
        VkMemoryRequirements memoryRequirements;
        vkGetBufferMemoryRequirements(logicalDevice, buffer, &memoryRequirements);

        const uint32_t memoryTypeIndex = m_pDevice->FindMemoryType(memoryRequirements.memoryTypeBits, ToMemoryPropertyFlags(memoryType));
        MemoryPool& pool = m_bufferPools[memoryTypeIndex];
        const MemoryPool::AllocationResult poolResult = pool.TryAllocate(memoryRequirements.size, memoryRequirements.alignment);
        MemoryBlock* block = poolResult.block;

        //把两者绑起来。绑定失败要把刚切的区间还回池里再抛；统计还没记，
        //按「失败路径不通知统计」的规则，回滚时也不记块释放
        if (vkBindBufferMemory(logicalDevice, buffer, block->memory, poolResult.offset) != VK_SUCCESS)
        {
            ReleaseRange(pool, *block, poolResult.offset, memoryRequirements.size);
            throw std::runtime_error("device memory allocator: failed to bind buffer memory!");
        }

        //只记成功的结果：TryAllocate 抛出或绑定失败时上面已退出，统计不变
        if (poolResult.createdNewBlock)
        {
            m_statistics.RecordBlockCreated();
        }
        m_statistics.RecordAllocation();

        //映射指针只交给要了 HostWritable 的调用方。块是否映射看的是内存类型，
        //DeviceLocal 在统一内存的机器上也可能落到 CPU 可见的类型里，但调用方没要就不交
        void* pMappedData = nullptr;
        if (memoryType == EMemoryType::HostWritable)
        {
            pMappedData = static_cast<std::byte*>(block->pMappedData) + poolResult.offset;
        }

        return AllocationResult
        {
            .memory = block->memory,
            .offset = poolResult.offset,
            .size = memoryRequirements.size,
            .pMappedData = pMappedData,
            .memoryTypeIndex = memoryTypeIndex
        };
    }

    void DoodleDeviceMemoryAllocator::Free(AllocationResult& allocation)
    {
        if (allocation.memory == VK_NULL_HANDLE)
        {
            return;
        }

        //下面两种都是调用顺序错了。本函数在资源的 Destroy 里、常常也在异常清理路径上，
        //不往外抛，只报出来
        if (m_pDevice == nullptr || allocation.memoryTypeIndex >= VK_MAX_MEMORY_TYPES)
        {
            Log::Error("device memory allocator: free after destroy or with an invalid allocation");
            allocation = {};
            return;
        }

        MemoryPool& pool = m_bufferPools[allocation.memoryTypeIndex];
        MemoryBlock* block = pool.FindBlock(allocation.memory);
        if (block == nullptr)
        {
            Log::Error("device memory allocator: free of an allocation that does not belong to any block");
            allocation = {};
            return;
        }

        const VkDeviceSize offset = allocation.offset;
        const VkDeviceSize size = allocation.size;
        allocation = {};

        //块空了，由池决定释放还是留作备用；留作备用不算释放，统计不变
        if (ReleaseRange(pool, *block, offset, size))
        {
            m_statistics.RecordBlockRelease();
        }
    }

    VkMemoryPropertyFlags DoodleDeviceMemoryAllocator::ToMemoryPropertyFlags(const EMemoryType memoryType)
    {
        switch (memoryType)
        {
            case EMemoryType::DeviceLocal:
                return VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            case EMemoryType::HostWritable:
                return VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            default:
                throw std::runtime_error("device memory allocator: unknown memory type!");
        }
    }

    bool DoodleDeviceMemoryAllocator::ReleaseRange(MemoryPool& pool,
                                                   MemoryBlock& block,
                                                   VkDeviceSize offset,
                                                   VkDeviceSize size)
    {
        block.Return(offset, size);
        if (!block.IsEmpty())
        {
            return false;
        }

        return pool.TryReleaseEmptyBlock(block);
    }

    bool DoodleDeviceMemoryAllocator::IsHostVisible(const uint32_t memoryTypeIndex) const
    {
        return (m_memoryTypeFlags[memoryTypeIndex] & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    }
}
