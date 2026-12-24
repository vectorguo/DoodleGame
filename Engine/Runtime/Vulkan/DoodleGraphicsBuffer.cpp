//
//  DoodleGraphicsBuffer.cpp
//  Doodle
//
//  Created by 郭智 on 2026/10/16.
//

#include "DoodleGraphicsBuffer.h"
#include "DoodleCommandManager.h"
#include "DoodleVulkanManager.h"

#include <stdexcept>

namespace Doodle
{
    void DoodleGraphicsBuffer::Initialize(const EMemoryType memoryType,
                                          VkBufferUsageFlags bufferUsageFlags,
                                          VkDeviceSize bufferSize)
    {
        //两条前置条件在这里断掉，不留给校验层：bufferSize 为 0 建不出合法 VkBuffer；
        //重复初始化会把旧句柄覆盖掉，而调用方再也没有办法释放它们
        if (bufferSize == 0)
        {
            throw std::runtime_error("cannot initialize buffer: bufferSize must be greater than zero!");
        }

        if (m_buffer != VK_NULL_HANDLE || m_memoryAllocation.memory != VK_NULL_HANDLE)
        {
            throw std::logic_error("cannot initialize buffer: it is already initialized!");
        }

        //设备不在 Initialize 时注入：建 / 销 VkBuffer 都从后端单例现取
        const DoodleVulkanDevice& device = DoodleVulkanManager::GetInstance().GetDevice();

        //第一步：建对象。先放在局部量里；成员要等第二步分配成功后才写 ——
        //中途任何一步失败，对象仍停在「未初始化」，可以重试，也不会留下半成品
        VkBuffer buffer = VK_NULL_HANDLE;
        const VkBufferCreateInfo bufferInfo
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = bufferSize,
            .usage = bufferUsageFlags,
            //只有图形队列用它，独占即可。将来引入独立的传输队列做上传时，
            //或者这块缓冲要跨队列族共享时，这个字段才需要重新考虑
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE
        };
        if (vkCreateBuffer(device.GetLogicalDevice(), &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
        {
            throw std::runtime_error("failed to create buffer!");
        }

        //第二步：把缓冲交给分配器，由它查内存需求、选内存类型、切区间并绑定。
        //驱动要的分配尺寸、对齐与可选类型都在分配器里处理，本类不碰 Vulkan 的内存属性位。
        //
        //分配器失败时会回滚自己切出的区间，但不销毁 buffer；buffer 归本类所有，
        //由这里收掉，否则调用方拿不到句柄，也就没有机会释放它
        try
        {
            m_memoryAllocation = DoodleDeviceMemoryAllocator::GetInstance().Allocate(buffer, memoryType);
        }
        catch (...)
        {
            vkDestroyBuffer(device.GetLogicalDevice(), buffer, nullptr);
            throw;
        }

        //到这里分配结果已经写进成员，缓冲句柄也都就位；再把其余成员写进来。
        //全部写完，这个对象才算是「已初始化」
        m_buffer = buffer;
        m_bufferSize = bufferSize;
        m_memoryType = memoryType;
    }

    void DoodleGraphicsBuffer::Initialize(const EMemoryType memoryType,
                                          VkBufferUsageFlags bufferUsageFlags,
                                          const void* bufferData,
                                          VkDeviceSize bufferSize)
    {
        if (bufferData == nullptr)
        {
            throw std::runtime_error("cannot initialize buffer with data: initial data pointer is null!");
        }

        if (memoryType == EMemoryType::DeviceLocal)
        {
            //正式缓冲要当下面那次拷贝的目标，所以 TRANSFER_DST 由本函数补上 ——
            //调用方只需要报「这份数据将来用来干什么」（VERTEX_BUFFER / INDEX_BUFFER 之类）
            Initialize(memoryType, bufferUsageFlags | VK_BUFFER_USAGE_TRANSFER_DST_BIT, bufferSize);

            //中转：反过来，要能当源（TRANSFER_SRC），且内存得 CPU 碰得到。
            //
            //局部量，不是成员 —— 它建出来、写完、拷贝完、立刻销毁，寿命只覆盖本函数。
            //做成成员反而会凭空引入「它此刻是否有效」这个状态问题，而这个状态问题
            //本来不存在。它同时也是一份不变量：只要它还活着，数据就还没搬完
            DoodleGraphicsBuffer stagingBuffer;
            stagingBuffer.Initialize(EMemoryType::HostWritable, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, bufferSize);

            //先把数据写进中转，再录拷贝命令 —— 这个顺序是规范给的免费保证：
            //写在前、提交在后，拷贝命令读到的必然是写完的数据，中间不需要任何屏障。
            //详见 Write 末尾
            stagingBuffer.Write(bufferData, bufferSize);

            //到这里 CPU 的事做完了，剩下这次搬运由 GPU 自己完成。
            //入口与实现都在本类上，命令池从命令管理层的单例借
            stagingBuffer.CopyTo(*this, bufferSize);

            //销毁中转。这一步必须排在 CopyTo 之后 —— 它返回时拷贝才真正做完，
            //提前销毁就是销毁一份还在被命令引用的缓冲
            stagingBuffer.Destroy();
        }
        else
        {
            //HostWritable：分配后直接写，不经过中转
            Initialize(memoryType, bufferUsageFlags, bufferSize);
            Write(bufferData, bufferSize);
        }
    }

    void DoodleGraphicsBuffer::Destroy()
    {
        //从未初始化、或已经销毁过：没有句柄要收。这条早退让调用方可以在
        //失败清理路径上无条件遍历整个缓冲数组，不必自己记哪几块建过
        if (m_buffer == VK_NULL_HANDLE)
        {
            return;
        }

        //先销毁使用者，再归还被使用的区间。顺序反过来的话，区间可能立刻被下一个
        //资源切走（或者整块被释放），而这个 buffer 还绑在上面
        vkDestroyBuffer(DoodleVulkanManager::GetInstance().GetDevice().GetLogicalDevice(), m_buffer, nullptr);
        m_buffer = VK_NULL_HANDLE;

        //映射属于整块内存，由分配器在块释放时解除，这里不碰。
        //Free 会把 m_memoryAllocation 复位成「没有分配」
        DoodleDeviceMemoryAllocator::GetInstance().Free(m_memoryAllocation);

        m_bufferSize = 0;
    }

    void DoodleGraphicsBuffer::CopyTo(const DoodleGraphicsBuffer& dstBuffer, VkDeviceSize size) const
    {
        //命令层负责传输池、命令缓冲与拷贝命令的录制；本函数只把「拷哪一段」交给它。
        //对象存在不等于已 Initialize，真正的前置条件由 BeginTransferCommand 判断
        auto& commandManager = DoodleCommandManager::GetInstance();
        commandManager.BeginTransferCommand();
        commandManager.FillBufferTransferCommand(GetBuffer(), dstBuffer.GetBuffer(), size);
        commandManager.EndTransferCommand();
    }

    void DoodleGraphicsBuffer::CopyFrom(const DoodleGraphicsBuffer& srcBuffer, VkDeviceSize size)
    {
        //同一件事换个主语。机制只留一份：写成两份实现，
        //将来改其中一份（补同步、改错误处理）必然漏掉另一份
        srcBuffer.CopyTo(*this, size);
    }

    void DoodleGraphicsBuffer::Write(const void* bufferData, VkDeviceSize bufferSize)
    {
        //前置条件在这里断掉，不留给校验层：
        //  - 未初始化：没有内存可写
        //  - 不是 HostWritable：DeviceLocal 的 CPU 根本映射不到，写它必须走中转
        //  - 越界：memcpy 会踩坏后面的数据，校验层也查不到
        if (m_buffer == VK_NULL_HANDLE)
        {
            throw std::runtime_error("cannot write buffer: it is not initialized!");
        }

        if (m_memoryType != EMemoryType::HostWritable)
        {
            throw std::runtime_error("cannot write buffer: memory type is not host-writable!");
        }

        if (bufferSize > m_bufferSize)
        {
            throw std::runtime_error("write bufferSize exceeds buffer bufferSize!");
        }

        if (bufferData == nullptr)
        {
            throw std::runtime_error("cannot write buffer: source data is null!");
        }

        if (bufferSize == 0)
        {
            return;
        }

        //映射指针来自分配器：所在块建出来时就整块持久映射好了，这里直接写。
        //HostWritable 的属性位带 HOST_VISIBLE，分配器保证这个指针非空。
        //
        //HOST_COHERENT 保证写完不需要手动 flush；「GPU 什么时候读到」由下一次
        //vkQueueSubmit 负责，所以这里只 memcpy，不插屏障。
        //同步不归映射管：调用方必须保证此刻 GPU 没有在读/写这块缓冲
        std::memcpy(m_memoryAllocation.pMappedData, bufferData, static_cast<size_t>(bufferSize));
    }

}
