#pragma once

// Execute the actual CUDA/OpenCL shared kernel math on the host, not a second
// approximation of it. Native device compilation is checked separately.
namespace path_kernel_tests {
static unsigned kernelX=0,kernelY=0;
#define MOMENTUM_KERNEL(name) inline void name
#define MOMENTUM_GLOBAL
#define MOMENTUM_INLINE inline
#define MOMENTUM_X kernelX
#define MOMENTUM_Y kernelY
#define MOMENTUM_SQRT std::sqrt
#define MOMENTUM_ABS std::fabs
#define MOMENTUM_ABS_INT std::abs
#define MOMENTUM_ROUND std::round
#define MOMENTUM_FLOOR std::floor
#include "rendering/bitmap/backends/compute/kernels_common.inc"
#undef MOMENTUM_KERNEL
#undef MOMENTUM_GLOBAL
#undef MOMENTUM_INLINE
#undef MOMENTUM_X
#undef MOMENTUM_Y
#undef MOMENTUM_SQRT
#undef MOMENTUM_ABS
#undef MOMENTUM_ABS_INT
#undef MOMENTUM_ROUND
#undef MOMENTUM_FLOOR

inline std::vector<MomentumFloat4> Render(const momentum::bitmap::BitmapDrawPlan& plan) {
  using Plan=momentum::bitmap::BitmapDrawPlan;
  std::vector<MomentumFloat4> pixels(64*64);
  const MomentumFloat4 clip{1,1,1,1};
  std::vector<MomentumFloat2> vertices;
  std::vector<MomentumContour> contours;
  for(auto p:plan.pathFillVertices) vertices.push_back({p.x,p.y});
  for(auto c:plan.pathFillContours) contours.push_back({c.vertexStart,c.vertexCount});
  for(const auto& batch:plan.drawBatches) {
    if(batch.type==Plan::DRAW_BATCH_PATH_FILLS) {
      for(std::size_t index=batch.start;index<batch.start+batch.count;++index) {
        const auto& fill=plan.pathFills[index];
        MomentumPathFillParams p{};
        p.regionWidth=p.regionHeight=p.canvasWidth=p.canvasHeight=64;
        p.contourStart=fill.contourStart;p.contourCount=fill.contourCount;
        p.boundsMinX=fill.minX;p.boundsMinY=fill.minY;p.boundsMaxX=fill.maxX;p.boundsMaxY=fill.maxY;
        p.clipWidth=p.clipHeight=1;
        p.colorR=fill.color.red/255.f;p.colorG=fill.color.green/255.f;p.colorB=fill.color.blue/255.f;p.colorA=fill.color.alpha/255.f;
        for(kernelY=0;kernelY<64;++kernelY)for(kernelX=0;kernelX<64;++kernelX)
          momentum_path_fill(pixels.data(),vertices.data(),contours.data(),&clip,p);
      }
    } else if(batch.type==Plan::DRAW_BATCH_STROKES || batch.type==Plan::DRAW_BATCH_FILLS) {
      const auto& source=batch.type==Plan::DRAW_BATCH_STROKES?plan.strokeTriangles:plan.fillTriangles;
      const auto& bounds=batch.type==Plan::DRAW_BATCH_STROKES?plan.strokeBoundaryEdges:plan.boundaryEdges;
      std::vector<MomentumTriangle> triangles;
      std::vector<MomentumEdge> edges;
      for(std::size_t i=batch.start;i<batch.start+batch.count;++i) {
        const auto& t=source[i];triangles.push_back({{t.x1,t.y1},{t.x2,t.y2},{t.x3,t.y3}});
      }
      for(std::size_t i=batch.explicitEdgeStart;i<batch.explicitEdgeStart+batch.explicitEdgeCount;++i) {
        auto e=bounds[i];edges.push_back({{e.x1,e.y1},{e.x2,e.y2}});
      }
      if(triangles.empty())continue;
      MomentumFillParams p{};
      p.regionWidth=p.regionHeight=p.canvasWidth=p.canvasHeight=64;
      p.boundsMaxX=p.boundsMaxY=64;p.boundsMinX=p.boundsMinY=-1;
      p.triangleCount=static_cast<unsigned>(triangles.size());p.edgeCount=static_cast<unsigned>(edges.size());p.clipWidth=p.clipHeight=1;
      const auto color=source[batch.start].color;
      p.colorR=color.red/255.f;p.colorG=color.green/255.f;p.colorB=color.blue/255.f;p.colorA=color.alpha/255.f;
      for(kernelY=0;kernelY<64;++kernelY)for(kernelX=0;kernelX<64;++kernelX)
        momentum_fill(pixels.data(),triangles.data(),edges.data(),vertices.data(),contours.data(),&clip,p);
    }
  }
  return pixels;
}
}
