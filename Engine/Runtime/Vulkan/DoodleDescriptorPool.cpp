//
//  DoodleDescriptorPool.cpp
//  Doodle
//

#include "DoodleDescriptorPool.h"

#include <stdexcept>
#include <string>
#include <vector>

#include "DoodleVulkanDevice.h"

namespace Doodle
{
    void DoodleDescriptorPool::Initialize(const DoodleVulkanDevice& device,
                                          VkDescriptorPoolSize poolSize,
                                          const uint32_t maxSetsPerPool)
    {
        if (m_pDevice != nullptr)
        {
            throw std::logic_error("descriptor pool: Initialize called twice");
        }

        m_pDevice = &device;
        m_poolSize = poolSize;
        m_maxSetsPerPool = maxSetsPerPool;

        try
        {
            CreatePool();
        }
        catch (...)
        {
            //第一块建不出来时回到未初始化状态；Destroy 幂等，正好把已设的字段清掉
            Destroy();
            throw;
        }
    }

    VkResult DoodleDescriptorPool::Allocate(VkDescriptorSetLayout layout,
                                            const uint32_t count,
                                            VkDescriptorSet* outSets)
    {
        //vkAllocateDescriptorSets 的 pSetLayouts 要求「每个集合一份布局句柄」，
        //不会广播同一份布局，所以按 count 重复填入
        const std::vector layouts(count, layout);

        //Initialize 成功时至少有一块池；先试最后一块
        auto result = AllocateFromPool(m_pools.back(), layouts.data(), count, outSets);
        if (m_mode == EMode::Growing && (result == VK_ERROR_OUT_OF_POOL_MEMORY || result == VK_ERROR_FRAGMENTED_POOL))
        {
            CreatePool();
            result = AllocateFromPool(m_pools.back(), layouts.data(), count, outSets);
        }

        return result;
    }

    void DoodleDescriptorPool::Destroy()
    {
        if (m_pDevice != nullptr)
        {
            for (const VkDescriptorPool descriptorPool : m_pools)
            {
                if (descriptorPool != VK_NULL_HANDLE)
                {
                    //池销毁时，池里分配的描述符集自动失效，不需要逐个 vkFreeDescriptorSets
                    vkDestroyDescriptorPool(m_pDevice->GetLogicalDevice(), descriptorPool, nullptr);
                }
            }
        }

        m_pools.clear();
        m_poolSize = {};
        m_maxSetsPerPool = 0;
        m_pDevice = nullptr;
    }

    void DoodleDescriptorPool::CreatePool()
    {
        const VkDescriptorPoolCreateInfo poolInfo
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .flags = 0,
            .maxSets = m_maxSetsPerPool,
            .poolSizeCount = 1,
            .pPoolSizes = &m_poolSize
        };

        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        if (vkCreateDescriptorPool(m_pDevice->GetLogicalDevice(), &poolInfo, nullptr, &descriptorPool) == VK_SUCCESS)
        {
            m_pools.push_back(descriptorPool);
        }
        else
        {
            throw std::runtime_error("failed to create descriptor pool (maxSets " + std::to_string(m_maxSetsPerPool) + ")");
        }
    }

    VkResult DoodleDescriptorPool::AllocateFromPool(VkDescriptorPool descriptorPool,
                                                    const VkDescriptorSetLayout* pLayouts,
                                                    const uint32_t count,
                                                    VkDescriptorSet* outSets) const
    {
        const VkDescriptorSetAllocateInfo allocInfo
        {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = descriptorPool,
            .descriptorSetCount = count,
            .pSetLayouts = pLayouts
        };
        return vkAllocateDescriptorSets(m_pDevice->GetLogicalDevice(), &allocInfo, outSets);
    }
}
