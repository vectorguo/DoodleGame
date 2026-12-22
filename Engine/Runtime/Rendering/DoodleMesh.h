//
//  DoodleMesh.h
//  Doodle
//
//  Created by 郭智 on 2026/10/24.
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "Asset/DoodleAsset.h"
#include "DoodleVertex.h"
#include "Vulkan/DoodleGraphicsBuffer.h"

namespace Doodle
{
    /**
     * 网格里一段共用同一材质的连续索引区间
     *
     * 不另建缓冲，只是网格索引段的切片；字段直接对应 vkCmdDrawIndexed 的参数。
     * 区间有序、首尾相接、覆盖整个索引段，由 DoodleMesh::Initialize 校验；
     * materialIndex 的合法性由 DoodleMeshRenderer 保证
     */
    struct DoodleSubmesh
    {
        /**
         * 该段第一个索引的下标，从索引段开头数起；是下标不是字节偏移
         */
        uint32_t firstIndex = 0;

        /**
         * 该段的索引条数
         */
        uint32_t indexCount = 0;

        /**
         * 材质槽：DoodleMeshRenderer 材质表里的下标，导入器从 0 连续分配
         */
        uint32_t materialIndex = 0;
    };

    /**
     * 网格资产：一块几何缓冲 + 子网格区间 + 顶点格式标签
     *
     * 顶点和索引放在同一块设备本地缓冲里，一份网格只分配一次、上传一次：
     * 顶点段从 0 开始，索引段从 GetGeometryIndexOffset 开始（对齐到 sizeof(uint32_t)，
     * vkCmdBindIndexBuffer 的要求）。索引固定为 uint32_t。
     *
     * 网格不保存材质，也不知道场景与绘制：materialIndex 只是槽号，材质由
     * DoodleMeshRenderer 按槽配置。顶点格式必须与绘制它的管线一致。
     *
     * 不可复制、不可移动（基类已禁止）；GPU 资源不随析构释放，
     * 须在 GPU 空闲时显式 Destroy
     */
    class DoodleMesh : public DoodleAsset
    {
    public:
        /**
         * 运行时动态创建：没有资产路径，不能被序列化
         */
        DoodleMesh() = default;

        /**
         * 文件资产
         *
         * @param assetPath 资产的加载路径
         */
        explicit DoodleMesh(std::string_view assetPath);

        /**
         * 校验子网格，把顶点和索引合成一块缓冲送上设备
         *
         * 只有这一层是泛型的：模板把 vector 拆成「首地址 + 字节数」，
         * 连同 TVertex::kVertexFormat 交给 InitializeBuffers
         *
         * @param device 已初始化的 Vulkan 设备，命令管理层的传输池已建好
         * @param vertices 顶点数据，不得为空
         * @param indices 索引数据，每个值都必须小于 vertices.size()
         * @param submeshes 按材质切好的索引区间，须满足 DoodleSubmesh 的不变量
         *
         * @throw std::runtime_error 顶点为空或子网格不合法；在创建任何 GPU 资源之前抛出
         *
         * @note 内部会提交一次拷贝并等待完成，只能在初始化期调用
         */
        template <typename TVertex>
        void Initialize(const DoodleVulkanDevice& device,
                        const std::vector<TVertex>& vertices,
                        const std::vector<uint32_t>& indices,
                        const std::vector<DoodleSubmesh>& submeshes)
        {
            InitializeBuffers(device,
                              vertices.data(),
                              vertices.size() * sizeof(TVertex),
                              TVertex::kVertexFormat,
                              indices,
                              submeshes);
        }

        /**
         * 销毁几何缓冲，回到未初始化状态
         *
         * @note 前置条件：GPU 已空闲
         */
        void Destroy();

        /**
         * 几何缓冲句柄：绑顶点用偏移 0，绑索引用 GetGeometryIndexOffset
         */
        [[nodiscard]] VkBuffer GetGeometryBuffer() const
        {
            return m_geometryBuffer.GetBuffer();
        }

        /**
         * 索引段在几何缓冲里的字节偏移，即 vkCmdBindIndexBuffer 的 offset
         */
        [[nodiscard]] VkDeviceSize GetGeometryIndexOffset() const
        {
            return m_geometryIndexOffset;
        }

        /**
         * 顶点格式，须与绘制它的管线一致
         */
        [[nodiscard]] EVertexFormat GetVertexFormat() const
        {
            return m_vertexFormat;
        }

        /**
         * 取第 submeshIndex 段子网格；不做边界检查，越界是调用方的错误
         */
        [[nodiscard]] const DoodleSubmesh& GetSubmesh(uint32_t submeshIndex) const
        {
            return m_submeshes[submeshIndex];
        }

        /**
         * 全部子网格区间
         */
        [[nodiscard]] const std::vector<DoodleSubmesh>& GetSubmeshes() const
        {
            return m_submeshes;
        }

        /**
         * 材质槽数量：最大 materialIndex + 1，每次现算
         */
        [[nodiscard]] uint32_t GetMaterialSlotCount() const
        {
            uint32_t slotCount = 0;
            for (const DoodleSubmesh& submesh : m_submeshes)
            {
                const uint32_t slot = submesh.materialIndex + 1;
                if (slot > slotCount)
                {
                    slotCount = slot;
                }
            }
            return slotCount;
        }

    private:
        /**
         * Initialize 的类型擦除实现：校验、拼装、上传都只有这一份
         *
         * @param vertexData 顶点数据首地址，按 vertexFormat 的布局排列
         * @param vertexDataSize 顶点数据的字节数
         */
        void InitializeBuffers(const DoodleVulkanDevice& device,
                               const void* vertexData,
                               VkDeviceSize vertexDataSize,
                               const EVertexFormat vertexFormat,
                               const std::vector<uint32_t>& indices,
                               const std::vector<DoodleSubmesh>& submeshes);

    private:
        /**
         * 顶点格式标签，Initialize 时写入
         */
        EVertexFormat m_vertexFormat = EVertexFormat::PosNormalUv;

        /**
         * 几何缓冲：[0, 顶点字节数) 是顶点段，[m_geometryIndexOffset, 末尾) 是索引段
         */
        DoodleGraphicsBuffer m_geometryBuffer;

        /**
         * 索引段的字节偏移
         */
        VkDeviceSize m_geometryIndexOffset = 0;

        /**
         * 子网格区间，CPU 侧数据
         */
        std::vector<DoodleSubmesh> m_submeshes;
    };
}
