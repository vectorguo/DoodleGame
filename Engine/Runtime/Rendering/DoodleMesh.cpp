//
//  DoodleMesh.cpp
//  Doodle
//
//  Created by 郭智 on 2026/10/24.
//

#include "DoodleMesh.h"

#include <cstring>
#include <stdexcept>

namespace Doodle
{
    DoodleMesh::DoodleMesh(const std::string_view assetPath)
        : DoodleAsset(assetPath)
    {
    }

    void DoodleMesh::InitializeBuffers(const DoodleVulkanDevice& device,
                                       const void* vertexData,
                                       VkDeviceSize vertexDataSize,
                                       const EVertexFormat vertexFormat,
                                       const std::vector<uint32_t>& indices,
                                       const std::vector<DoodleSubmesh>& submeshes)
    {
        // 先校验，后上传：析构不释放 GPU 资源，上传途中抛出会留下无主缓冲；
        // 子网格区间错了校验层也不会报，只会画面缺块
        if (vertexDataSize == 0)
        {
            throw std::runtime_error("mesh has no vertices");
        }
        if (submeshes.empty())
        {
            throw std::runtime_error("mesh has no submeshes");
        }

        uint64_t coveredIndices = 0;
        for (const DoodleSubmesh& submesh : submeshes)
        {
            if (submesh.indexCount == 0)
            {
                throw std::runtime_error("mesh has an empty submesh");
            }
            if (submesh.firstIndex != coveredIndices)
            {
                throw std::runtime_error("mesh submeshes must be ordered and contiguous");
            }

            coveredIndices += submesh.indexCount;
            if (coveredIndices > indices.size())
            {
                throw std::runtime_error("mesh submesh range is out of bounds");
            }
        }
        if (coveredIndices != indices.size())
        {
            throw std::runtime_error("mesh submeshes do not cover all indices");
        }

        // vkCmdBindIndexBuffer 的 offset 须是索引类型大小的整数倍
        constexpr VkDeviceSize indexAlignment = sizeof(uint32_t);
        const VkDeviceSize geometryIndexOffset = (vertexDataSize + indexAlignment - 1) / indexAlignment * indexAlignment;
        const VkDeviceSize indexDataSize = indices.size() * sizeof(uint32_t);

        // 拼成一段连续字节一次上传；vector 值初始化，对齐空隙为 0
        std::vector<uint8_t> geometryData(static_cast<size_t>(geometryIndexOffset + indexDataSize));
        std::memcpy(geometryData.data(), vertexData, static_cast<size_t>(vertexDataSize));
        std::memcpy(geometryData.data() + geometryIndexOffset, indices.data(), static_cast<size_t>(indexDataSize));

        m_geometryBuffer.Initialize(device,
                                    geometryData.size(),
                                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                    DoodleGraphicsBuffer::EMemoryType::DeviceLocal,
                                    geometryData.data());

        // 缓冲建成后才写成员，Initialize 抛出时网格仍是未初始化状态
        m_geometryIndexOffset = geometryIndexOffset;
        m_vertexFormat = vertexFormat;
        m_submeshes.assign(submeshes.begin(), submeshes.end());
    }

    void DoodleMesh::Destroy()
    {
        m_geometryBuffer.Destroy();
        m_geometryIndexOffset = 0;
        m_submeshes.clear();
    }
}
