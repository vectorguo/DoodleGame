//
//  DoodleShaderPass.h
//  Doodle
//
//  Created by 郭智 on 2026/11/22.
//

#pragma once

#include "Utility/DoodleCommon.h"

#include "Rendering/DoodleRenderState.h"
#include "Rendering/DoodleVertex.h"

namespace Doodle
{
    /**
     * 着色器的一个 pass：两段 SPIR-V 与这个 pass 的管线输入
     *
     * 由 DoodleShader 按 pass 各持有一份。管线（DoodleVulkanPipelineObject）不拷贝，
     * 只记这一份的地址：附件格式变化时原地重建也直接读它，所以着色器资产要活到
     * 它的管线不再重建为止。
     *
     * 与 DoodleRenderPassLayout 的分工：那个是 pass 侧的契约（每帧常量与
     * push constant 的约定，加载时按它核对）；本类是着色器侧的内容。
     */
    struct DoodleShaderPass
    {
        /**
         * 顶点着色器的 SPIR-V
         */
        std::vector<std::byte> vertexBytecode;

        /**
         * 片元着色器的 SPIR-V
         */
        std::vector<std::byte> fragmentBytecode;

        /**
         * 渲染状态：剔除、深度、混合、深度偏移、拓扑
         */
        DoodleRenderState renderState;

        /**
         * 顶点格式：从顶点缓冲里怎么读数据
         */
        EVertexFormat vertexFormat = EVertexFormat::PosNormalUv;

        /**
         * 实例格式：逐实例数据流怎么读；None 表示没有第二条流
         */
        EInstanceFormat instanceFormat = EInstanceFormat::None;
    };
}
