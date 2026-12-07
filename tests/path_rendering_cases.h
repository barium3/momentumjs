#pragma once

#include <iostream>
#include <chrono>
#include <limits>
#include "rendering/bitmap/planning/geometry.h"
#include "compute_path_kernel_cases.h"

namespace path_tests {
using namespace momentum;
namespace geo = bitmap::planning::geometry;
using Point = std::pair<double, double>;

inline SceneCommand Path(const std::vector<Point>& points, bool closed, bool fill = false) {
  SceneCommand command;
  command.type = "path";
  command.hasFill = fill;
  command.hasStroke = true;
  command.strokeWeight = 4;
  command.strokeCap = STROKE_CAP_ROUND;
  command.strokeJoin = STROKE_JOIN_ROUND;
  command.stroke = PF_Pixel{128, 255, 255, 255};
  command.fill = PF_Pixel{255, 80, 80, 80};
  PathSubpath subpath;
  for (auto point : points) {
    PathSegment segment;
    segment.type = subpath.segments.empty() ? PATH_SEGMENT_MOVE_TO : PATH_SEGMENT_LINE_TO;
    segment.point = {{"pixels", point.first}, {"pixels", point.second}};
    subpath.segments.push_back(segment);
  }
  if (closed) { PathSegment close; close.type = PATH_SEGMENT_CLOSE; subpath.segments.push_back(close); }
  command.path.subpaths.push_back(subpath);
  return command;
}

inline bool Covers(const bitmap::BitmapDrawPlan& plan, Point p) {
  for (const auto& t : plan.strokeTriangles) {
    const double x1=t.x1,y1=t.y1,x2=t.x2,y2=t.y2,x3=t.x3,y3=t.y3;
    const double a = (x2-x1)*(p.second-y1)-(y2-y1)*(p.first-x1);
    const double b = (x3-x2)*(p.second-y2)-(y3-y2)*(p.first-x2);
    const double c = (x1-x3)*(p.second-y3)-(y1-y3)*(p.first-x3);
    if ((a>=-1e-6 && b>=-1e-6 && c>=-1e-6) || (a<=1e-6 && b<=1e-6 && c<=1e-6)) return true;
  }
  return false;
}

inline int Run() {
  int failures = 0;
  auto check = [&](bool condition, const char* name) {
    if (!condition) { std::cerr << "PATH FAIL: " << name << '\n'; ++failures; }
  };
  geo::FlattenedPath retrace;
  retrace.vertices = {{10,20},{50,20},{10,20}};
  geo::Normalize(&retrace);
  check(retrace.vertices.size()==3, "open path retains coincident end point");
  auto test = [&](SceneCommand command, Point sample, const char* name) {
    ScenePayload scene; scene.canvasWidth=64; scene.canvasHeight=64; scene.commands.push_back(command);
    PF_LayerDef output{}; output.width=64; output.height=64;
    bitmap::BitmapDrawPlan plan; std::string error;
    const bool ok = bitmap::planning::Build(&output, 1, 0, scene, &plan, &error);
    check(ok, name);
    if(!Covers(plan,sample)) std::cerr<<"Missing GPU point "<<sample.first<<","<<sample.second<<" width="<<command.strokeWeight<<"\n";
    check(Covers(plan, sample), name);
    std::vector<PF_Pixel> pixels(64*64);
    RenderSceneToRaster8(&pixels,64,64,scene,{},&error);
    if(!pixels[static_cast<int>(sample.second)*64+static_cast<int>(sample.first)].alpha)
      std::cerr<<"Missing CPU pixel "<<sample.first<<","<<sample.second<<" width="<<command.strokeWeight<<"\n";
    check(pixels[static_cast<int>(sample.second)*64+static_cast<int>(sample.first)].alpha>0, name);
    if (!command.hasFill) {
      for (auto pixel : pixels) if (pixel.alpha>128) { check(false,"stroke overlaps must blend only once"); break; }
    }
    const auto gpu=path_kernel_tests::Render(plan);
    int differences=0;
    for(std::size_t i=0;i<pixels.size();++i)
      if(std::fabs(pixels[i].alpha-gpu[i].w*255)>2) ++differences;
    if(differences>4) {std::cerr<<name<<": "<<differences<<" CPU/GPU pixels differ\n";check(false,"CPU/GPU coverage agreement");}
    return plan;
  };
  test(Path({{10,20},{50,20},{10,20}},false),{30,20},"open reversal stays visible");
  test(Path({{10,20},{50,20}},true),{30,20},"closed two-point path stays visible");
  test(Path({{10,10},{50,50},{10,50},{50,10}},true),{30,30},"closed self crossing stays visible");
  test(Path({{10,10},{10,10},{50,10},{50,10},{50,50}},false),{30,10},"duplicate points stay visible");
  auto filled = test(Path({{10,10},{50,50},{10,50},{50,10}},true,true),{30,30},"self crossing fill is supported");
  if (!filled.pathFills.empty()) {
    check(!filled.drawBatches.empty() && filled.drawBatches.back().type==bitmap::BitmapDrawPlan::DRAW_BATCH_STROKES,
      "fill executes before stroke");
  }
  auto zero=Path({{10,10},{50,10}},false); zero.strokeWeight=0;
  ScenePayload scene; scene.canvasWidth=64;scene.canvasHeight=64;scene.commands.push_back(zero);
  PF_LayerDef output{};output.width=64;output.height=64;bitmap::BitmapDrawPlan plan;std::string error;
  check(bitmap::planning::Build(&output,1,0,scene,&plan,&error) && plan.strokeTriangles.empty(),"zero stroke width draws nothing");
  std::vector<PF_Pixel> zeroPixels(64*64);
  RenderSceneToRaster8(&zeroPixels,64,64,scene,{},&error);
  check(std::all_of(zeroPixels.begin(),zeroPixels.end(),[](PF_Pixel p){return p.alpha==0;}),"zero stroke width also draws nothing on CPU");
  for(int cap:{STROKE_CAP_ROUND,STROKE_CAP_SQUARE,STROKE_CAP_PROJECT}) {
    for(int join:{STROKE_JOIN_ROUND,STROKE_JOIN_BEVEL,STROKE_JOIN_MITER}) {
      auto cusp=Path({{8,32},{54,32},{10,32.05},{52,50}},false);
      cusp.strokeCap=cap;cusp.strokeJoin=join;
      test(cusp,{30,32},"near reversal, all caps/joins");
      auto crossing=Path({{8,8},{55,55},{8,55},{55,8}},false);
      crossing.strokeCap=cap;crossing.strokeJoin=join;
      test(crossing,{30,30},"open crossing, all caps/joins");
    }
  }
  auto curve=Path({{8,32}},false);
  PathSegment cubic;cubic.type=PATH_SEGMENT_CUBIC_TO;
  cubic.control1={{"pixels",80},{"pixels",-10}};
  cubic.control2={{"pixels",-20},{"pixels",75}};
  cubic.point={{"pixels",56},{"pixels",32}};
  curve.path.subpaths[0].segments.push_back(cubic);
  test(curve,{32,32},"folded cubic remains visible");
  auto thin=Path({{10,30.5},{50,30.5}},false);thin.strokeWeight=.5;
  const auto thinPlan=test(thin,{30,30.5},"fractional stroke width");
  const auto thinPixels=path_kernel_tests::Render(thinPlan);
  check(thinPixels[30*64+30].w>0 && thinPixels[30*64+30].w<.4,"thin strokes keep fractional coverage");
  auto scaled=Path({{5,15},{25,15}},false);scaled.transform=MakeScale(2,2);
  test(scaled,{30,30},"scaled stroke width agrees on CPU and GPU");
  auto stretched=Path({{20,10},{20,50}},false);stretched.transform=MakeScale(2,1);
  const auto stretchedPlan=test(stretched,{43.5,30},"nonuniform scale transforms actual stroke geometry");
  check(!Covers(stretchedPlan,{44.1,30}),"nonuniform stroke does not use average scale");
  auto reflected=Path({{10,10},{45,45}},false);reflected.transform={-1,0,.2,1,60,0};
  test(reflected,{38,27.5},"reflected and sheared stroke");
  auto line=Path({},false);line.type="line";line.x1={"pixels",20};line.y1={"pixels",10};
  line.x2={"pixels",20};line.y2={"pixels",50};line.transform=MakeScale(2,1);
  test(line,{43.5,30},"line API shares transformed path stroking");
  auto point=Path({},false);point.type="point";point.x={"pixels",20};point.y={"pixels",20};point.transform=MakeScale(2,1);
  test(point,{40,20},"point API shares transformed path stroking");
  auto compoundStroke=Path({{10,10},{50,50}},false);
  compoundStroke.path.subpaths.push_back(Path({{10,50},{50,10}},false).path.subpaths[0]);
  test(compoundStroke,{30,30},"overlapping subpaths blend together once");
  auto collapsed=Path({{10,10},{50,50}},false);collapsed.transform=MakeScale(0,0);
  scene.commands={collapsed};plan={};
  check(bitmap::planning::Build(&output,1,0,scene,&plan,&error) && plan.strokeTriangles.empty(),"zero scale must not leave a dot");
  auto ring=Path({{8,8},{56,8},{56,56},{8,56}},true,true);
  auto hole=Path({{20,20},{20,44},{44,44},{44,20}},true).path.subpaths[0];hole.isContour=true;
  ring.path.subpaths.push_back(hole);
  const auto ringPlan=test(ring,{8,30},"compound path with a hole");
  check(path_kernel_tests::Render(ringPlan)[32*64+32].w==0,"hole remains transparent");
  auto bad=Path({{10,10},{std::numeric_limits<double>::quiet_NaN(),20}},false);
  check(geo::FlattenPath(&output,MakeIdentityTransform(),bad.path.subpaths[0]).vertices.empty(),"nonfinite coordinates are rejected before subdivision");
  auto distant=Path({{1e12,1e12},{1e12+50,1e12+50}},true,true);
  scene.commands={distant};std::vector<PF_Pixel> offscreen(64*64);
  check(RenderSceneToRaster8(&offscreen,64,64,scene,{},&error),"offscreen path is bounded by canvas");
  test(Path({{10,10},{50,10},{50,50},{10,10}},false),{30,30},"open loop preserves final segment");
  auto narrow=Path({{28,28},{32,28},{32,32},{28,32}},true);narrow.strokeWeight=16;
  test(narrow,{30,30},"wide stroke fills a collapsed inner ring");
  unsigned random=20261001;
  for(int iteration=0;iteration<12;++iteration) {
    std::vector<Point> points;
    for(int i=0;i<8;++i) {
      random=random*1664525u+1013904223u;double x=8+(random%4800)/100.0;
      random=random*1664525u+1013904223u;double y=8+(random%4800)/100.0;
      points.push_back({x,y});
    }
    auto command=Path(points,iteration%2);
    command.strokeJoin=STROKE_JOIN_MITER+iteration%3;
    command.strokeWeight=1+iteration;
    test(command,{(points[0].first+points[1].first)/2,(points[0].second+points[1].second)/2},"seeded overlapping paths");
  }
  std::vector<Point> dense;
  for(int i=0;i<1000;++i)dense.push_back({double(i),32+12*std::sin(i*.03)});
  bitmap::BitmapDrawPlan densePlan;
  const auto start=std::chrono::steady_clock::now();
  geo::AddPolylineStroke(dense,false,2,STROKE_CAP_ROUND,STROKE_JOIN_ROUND,PF_Pixel{255,255,255,255},&densePlan);
  const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
  check(!densePlan.fillTriangles.empty(),"dense stroke produces geometry");
  std::cerr<<"1000-point stroke planning: "<<elapsed<<" ms, "<<densePlan.fillTriangles.size()<<" triangles\n";
  std::cerr << "Path rendering failures: " << failures << '\n';
  return failures;
}
}
