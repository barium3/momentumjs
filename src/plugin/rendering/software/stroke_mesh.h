#pragma once

#include "scene/types.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace momentum {
namespace stroke_mesh {

using Point = std::pair<double, double>;
constexpr double pi = 3.14159265358979323846;
inline Point Sub(Point a, Point b) { return {a.first-b.first,a.second-b.second}; }
inline Point Add(Point a, Point b, double scale=1) { return {a.first+b.first*scale,a.second+b.second*scale}; }
inline double Cross(Point a, Point b) { return a.first*b.second-a.second*b.first; }
inline double Dot(Point a, Point b) { return a.first*b.first+a.second*b.second; }
inline bool Finite(Point p) { return std::isfinite(p.first) && std::isfinite(p.second); }
inline bool Same(Point a, Point b) { return std::hypot(a.first-b.first,a.second-b.second)<=1e-9; }

struct Piece {
  std::vector<Point> vertices;
  double minX, minY, maxX, maxY;
};
using Pieces = std::vector<Piece>;

inline void AddPiece(std::vector<Point> vertices, Pieces* pieces) {
  if (vertices.size()<3) return;
  double area=0;
  const Point origin=vertices.front();
  for (std::size_t i=0;i<vertices.size();++i) {
    if (!Finite(vertices[i])) return;
    area+=Cross(Sub(vertices[i],origin),Sub(vertices[(i+1)%vertices.size()],origin));
  }
  if (std::fabs(area)<=1e-15) return;
  if (area<0) std::reverse(vertices.begin(),vertices.end());
  Piece piece{std::move(vertices),origin.first,origin.second,origin.first,origin.second};
  for (auto p:piece.vertices) {
    piece.minX=std::min(piece.minX,p.first);piece.maxX=std::max(piece.maxX,p.first);
    piece.minY=std::min(piece.minY,p.second);piece.maxY=std::max(piece.maxY,p.second);
  }
  pieces->push_back(std::move(piece));
}

inline void Sector(Point center,double radius,double start,double angle,Pieces* pieces,double arcScale=1) {
  // At most 0.1 px chord error, with a bounded number of vertices for huge widths.
  const double step=2*std::acos(std::max(-1.0,std::min(1.0,1-0.1/(radius*arcScale))));
  const int count=std::min(512,std::max(4,static_cast<int>(std::ceil(std::fabs(angle)/std::max(0.01,std::min(pi/16,step))))));
  std::vector<Point> polygon{center};
  for(int i=0;i<=count;++i) {
    double a=start+angle*i/count;
    polygon.push_back({center.first+radius*std::cos(a),center.second+radius*std::sin(a)});
  }
  AddPiece(std::move(polygon),pieces);
}
inline void Disk(Point center,double radius,Pieces* pieces,double arcScale=1) {
  Sector(center,radius,0,pi,pieces,arcScale);Sector(center,radius,pi,pi,pieces,arcScale);
}

// Convex segments/joins are unioned, never triangulated as one self-crossing outline.
// Pieces of a single stroke must be composited together so overlaps retain their alpha.
inline void Append(const std::vector<Point>& source,bool closed,double radius,int cap,int join,Pieces* pieces,double arcScale=1) {
  if (!pieces || !std::isfinite(radius) || radius<=0) return;
  std::vector<Point> vertices;
  for (auto p:source) {
    if (!Finite(p)) return;
    if (vertices.empty() || !Same(vertices.back(),p)) vertices.push_back(p);
  }
  if (closed && vertices.size()>1 && Same(vertices.front(),vertices.back())) vertices.pop_back();
  if (vertices.empty()) return;
  if (vertices.size()==1) {
    if(cap==STROKE_CAP_ROUND) Disk(vertices[0],radius,pieces,arcScale);
    else if(cap==STROKE_CAP_PROJECT) {
      Point p=vertices[0];AddPiece({{p.first-radius,p.second-radius},{p.first+radius,p.second-radius},
        {p.first+radius,p.second+radius},{p.first-radius,p.second+radius}},pieces);
    }
    return;
  }
  const std::size_t segments=closed?vertices.size():vertices.size()-1;
  std::vector<Point> directions;
  for(std::size_t i=0;i<segments;++i) {
    Point a=vertices[i],b=vertices[(i+1)%vertices.size()],d=Sub(b,a);
    const double length=std::hypot(d.first,d.second);
    d={d.first/length,d.second/length};directions.push_back(d);
    const Point normal{-d.second,d.first};
    if (!closed && cap==STROKE_CAP_PROJECT) {
      if(i==0) a=Add(a,d,-radius);
      if(i+1==segments) b=Add(b,d,radius);
    }
    AddPiece({Add(a,normal,radius),Add(a,normal,-radius),Add(b,normal,-radius),Add(b,normal,radius)},pieces);
  }
  for(std::size_t i=closed?0:1;i<(closed?vertices.size():vertices.size()-1);++i) {
    const Point prev=directions[(i+segments-1)%segments],next=directions[i%segments],center=vertices[i];
    const double cross=Cross(prev,next),dot=Dot(prev,next);
    if(std::fabs(cross)<1e-10) {
      if(dot<0 && join==STROKE_JOIN_ROUND) Disk(center,radius,pieces,arcScale);
      continue;
    }
    const double side=cross>0?-1:1;
    const Point n1{-prev.second*side,prev.first*side},n2{-next.second*side,next.first*side};
    const Point p1=Add(center,n1,radius),p2=Add(center,n2,radius);
    if(join==STROKE_JOIN_ROUND) {
      Sector(center,radius,std::atan2(n1.second,n1.first),std::atan2(cross,dot),pieces,arcScale);
    } else if(join==STROKE_JOIN_MITER) {
      const Point intersection=Add(p1,prev,Cross(Sub(p2,p1),next)/cross);
      if(std::hypot(intersection.first-center.first,intersection.second-center.second)<=radius*10) {
        AddPiece({center,p1,intersection,p2},pieces);
      } else AddPiece({center,p1,p2},pieces);
    } else AddPiece({center,p1,p2},pieces);
  }
  if(!closed && cap==STROKE_CAP_ROUND) {
    const Point first=directions.front(),last=directions.back();
    Sector(vertices.front(),radius,std::atan2(first.second,first.first)+pi/2,pi,pieces,arcScale);
    Sector(vertices.back(),radius,std::atan2(last.second,last.first)-pi/2,pi,pieces,arcScale);
  }
}

inline bool Contains(const Piece& piece,Point p) {
  if(p.first<piece.minX || p.first>piece.maxX || p.second<piece.minY || p.second>piece.maxY) return false;
  for(std::size_t i=0;i<piece.vertices.size();++i) {
    Point a=piece.vertices[i],b=piece.vertices[(i+1)%piece.vertices.size()];
    if(Cross(Sub(b,a),Sub(p,a)) < -1e-10) return false;
  }
  return true;
}

// Flattening happens in screen space, but stroke width/caps belong to local
// space. Build there and transform the mesh, including nonuniform scale/shear.
inline void AppendTransformed(const std::vector<Point>& screenVertices,bool closed,double radius,
  int cap,int join,const Transform2D& transform,Pieces* pieces) {
  if(transform.a==1 && transform.d==1 && transform.b==0 && transform.c==0) {
    Append(screenVertices,closed,radius,cap,join,pieces);return;
  }
  const double determinant=transform.a*transform.d-transform.b*transform.c;
  if(!std::isfinite(determinant) || std::fabs(determinant)<1e-15) return;
  std::vector<Point> local;
  local.reserve(screenVertices.size());
  for(auto p:screenVertices) {
    const double x=p.first-transform.tx,y=p.second-transform.ty;
    local.push_back({(transform.d*x-transform.c*y)/determinant,
      (-transform.b*x+transform.a*y)/determinant});
  }
  Pieces built;
  const double arcScale=std::hypot(std::hypot(transform.a,transform.b),std::hypot(transform.c,transform.d));
  Append(local,closed,radius,cap,join,&built,arcScale);
  for(auto& piece:built) {
    for(auto& p:piece.vertices)
      p={transform.a*p.first+transform.c*p.second+transform.tx,
         transform.b*p.first+transform.d*p.second+transform.ty};
    AddPiece(std::move(piece.vertices),pieces);
  }
}
inline bool Contains(const Pieces& pieces,Point p) {
  for(const auto& piece:pieces) if(Contains(piece,p)) return true;
  return false;
}

// Clip an edge against a convex piece. Coincident edges on opposite sides are
// internal; same-side duplicates keep exactly one copy of the external edge.
inline bool CoveredInterval(Point a,Point b,const Piece& piece,bool earlier,double* begin,double* end) {
  const Point direction=Sub(b,a);
  double lo=0,hi=1;
  for(std::size_t i=0;i<piece.vertices.size();++i) {
    const Point q=piece.vertices[i],edge=Sub(piece.vertices[(i+1)%piece.vertices.size()],q);
    const double length=std::hypot(edge.first,edge.second);
    if(length<1e-12) continue;
    const double value=Cross(edge,Sub(a,q))/length,slope=Cross(edge,direction)/length;
    if(std::fabs(slope)<1e-10) {
      if(value < -1e-9) return false;
      if(std::fabs(value)<=1e-9 && Dot(edge,direction)>0 && !earlier) return false;
    } else {
      const double t=-value/slope;
      if(slope>0) lo=std::max(lo,t); else hi=std::min(hi,t);
      if(hi-lo<=1e-12) return false;
    }
  }
  *begin=lo;*end=hi;return hi-lo>1e-12;
}

template<typename Emit>
inline void Boundary(const Pieces& pieces,Emit emit) {
  // Sweep piece bounds to avoid comparing each curve segment with the entire path.
  std::vector<std::size_t> order(pieces.size());std::iota(order.begin(),order.end(),0);
  std::sort(order.begin(),order.end(),[&](std::size_t a,std::size_t b){return pieces[a].minX<pieces[b].minX;});
  std::vector<std::vector<std::size_t>> neighbors(pieces.size());
  for(std::size_t k=0;k<order.size();++k) {
    const std::size_t i=order[k];const auto& a=pieces[i];
    for(std::size_t l=k+1;l<order.size();++l) {
      const std::size_t j=order[l];const auto& b=pieces[j];
      if(b.minX>a.maxX+1e-9) break;
      if(b.minY>a.maxY+1e-9 || b.maxY<a.minY-1e-9) continue;
      neighbors[i].push_back(j);neighbors[j].push_back(i);
    }
  }
  for(std::size_t i=0;i<pieces.size();++i) {
    const auto& piece=pieces[i];
    for(std::size_t e=0;e<piece.vertices.size();++e) {
      Point a=piece.vertices[e],b=piece.vertices[(e+1)%piece.vertices.size()];
      if(Same(a,b)) continue;
      std::vector<std::pair<double,double>> covered;
      for(auto j:neighbors[i]) {
        double lo,hi;
        if(CoveredInterval(a,b,pieces[j],j<i,&lo,&hi)) covered.push_back({lo,hi});
      }
      std::sort(covered.begin(),covered.end());
      double cursor=0;
      for(auto interval:covered) {
        if(interval.first>cursor+1e-10) emit(Add(a,Sub(b,a),cursor),Add(a,Sub(b,a),interval.first));
        cursor=std::max(cursor,interval.second);
        if(cursor>=1) break;
      }
      if(cursor<1-1e-10) emit(Add(a,Sub(b,a),cursor),b);
    }
  }
}

} // namespace stroke_mesh
} // namespace momentum
