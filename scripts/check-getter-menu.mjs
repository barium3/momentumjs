#!/usr/bin/env node
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const source=fs.readFileSync(new URL('../src/plugin/controllers/getter_menu.jsx.inc',import.meta.url),'utf8').match(/R"MMENU\(([\s\S]*)\)MMENU"/)[1];
const context=vm.createContext({}, {codeGeneration:{strings:false}});
vm.runInContext(`
class CompItem {
  constructor(id,name,layers=[]) {this.id=id;this.name=name;this.layers=layers;}
  get numLayers() {return this.layers.length;}
  layer(index) {return this.layers[index-1];}
}
const PropertyType={PROPERTY:1,INDEXED_GROUP:2,NAMED_GROUP:3};
const PropertyValueType={OneD:1,TwoD:2,TwoD_SPATIAL:3,ThreeD:4,ThreeD_SPATIAL:5,COLOR:6,SHAPE:7,TEXT_DOCUMENT:8,LAYER_INDEX:9,MASK_INDEX:10};
const ownerLayer={id:101,name:'Momentum',numProperties:0};
const shape={id:102,name:'形状',numProperties:1};
const owner=new CompItem(1,'当前合成',[ownerLayer,shape]);
const safe=new CompItem(2,'素材 "A"',[{id:201,name:'Video',numProperties:0}]);
const nested=new CompItem(3,'Includes owner',[{id:301,name:'Precomp',source:owner}]);
const cyclicA=new CompItem(4,'Cycle A'),cyclicB=new CompItem(5,'Cycle B');
cyclicA.layers=[{id:401,name:'B',source:cyclicB}];
cyclicB.layers=[{id:501,name:'A',source:cyclicA}];
owner.layers.push({id:103,name:'Safe precomp',source:safe},{id:104,name:'Recursive',source:nested});
const group={name:'Transform',matchName:'ADBE Transform Group',propertyType:PropertyType.NAMED_GROUP,
  propertyIndex:1,parentProperty:shape,numProperties:2};
const opacity={name:'Opacity',matchName:'ADBE Opacity',propertyIndex:1,parentProperty:group,
  propertyType:PropertyType.PROPERTY,propertyValueType:PropertyValueType.OneD};
const path={name:'路径',matchName:'ADBE Vector Shape',propertyIndex:2,parentProperty:group,
  propertyType:PropertyType.PROPERTY,propertyValueType:PropertyValueType.SHAPE};
shape.property=n=>group;
group.property=n=>n===1?opacity:path;
const items=[owner,safe,nested,cyclicA,cyclicB,{id:6,name:'Footage'}];
const app={project:{numItems:items.length,item:n=>items[n-1]}};
var menu=(${source});
`,context);
function menu(field,previous='') {
  context.args=[field,previous ? JSON.parse(previous) : null,1,101];
  return JSON.parse(vm.runInContext('menu.apply(null,args)',context));
}
let choices=menu(0);
assert.equal(choices.length,6,'only compositions and None');
assert.equal(choices[0].binding,'');
assert.equal(choices[0].selected,true);
const current=choices.find(x=>x.label==='当前合成');
assert.equal(JSON.parse(current.binding).type,'pending-pixels','allow selecting current comp before safe layer');
assert.equal(JSON.parse(choices.find(x=>x.label==='Includes owner').binding).type,'pending-pixels');
const safe=choices.find(x=>x.label==='素材 "A"');
assert.equal(JSON.parse(safe.binding).type,'pixels');
assert.equal(JSON.parse(safe.binding).layerId,0,'new safe comp defaults to entire comp');
choices=menu(1,current.binding);
assert.equal(choices[0].enabled,false,'entire owner comp must not recurse');
assert.equal(choices.find(x=>x.label==='1. Momentum').enabled,false);
assert.equal(choices.find(x=>x.label==='2. 形状').enabled,true);
assert.equal(choices.find(x=>x.label==='3. Safe precomp').enabled,true);
assert.equal(choices.find(x=>x.label==='4. Recursive').enabled,false);
const shapePixels=choices.find(x=>x.label==='2. 形状').binding;
assert.equal(JSON.parse(shapePixels).type,'pixels');
assert.equal(menu(1,shapePixels).find(x=>x.label==='2. 形状').selected,true);
assert.equal(menu(1,safe.binding)[0].selected,true);
assert.deepEqual(menu(1),[],'layer list unavailable until comp selected');
assert.deepEqual(menu(1,JSON.stringify({version:1,compId:999})),[],'deleted comp is harmless');
vm.runInContext("owner.layers.push({id:105,name:'Generated',comment:'Momentum pixel source v1/1/102',numProperties:0})",context);
assert(!menu(1,current.binding).some(x=>x.label.includes('Generated')));

const cleanup=fs.readFileSync(new URL('../src/plugin/controllers/getter_relay_cleanup.jsx.inc',import.meta.url),'utf8')
  .match(/R"MCLEAN\(([\s\S]*)\)MCLEAN"/)[1];
const result=vm.runInNewContext(`
  class SolidSource {}
  class CompItem {
    constructor(){this.id=12;this.layers=[];}
    get numLayers(){return this.layers.length;}
    layer(i){return this.layers[i-1];}
  }
  const comp=new CompItem(), solidsRemoved=[], begin=[], end=[];
  const app={project:{numItems:1,item:()=>comp,renderQueue:{rendering:false}},
    beginUndoGroup:n=>begin.push(n),endUndoGroup:()=>end.push(1)};
  function add(id,sourceId,extra={}) {
    const tag="Momentum pixel source v1/12/"+sourceId;
    const solid={comment:tag,mainSource:new SolidSource(),usedIn:[],remove:()=>solidsRemoved.push(id)};
    const layer={id,source:solid,comment:tag,enabled:false,guideLayer:true,locked:true,
      property:()=>({numProperties:1,property:()=>({matchName:"ADBE Set Channels"})}),
      remove(){comp.layers=comp.layers.filter(x=>x!==this);},...extra};
    comp.layers.push(layer);return layer;
  }
  add(100,20);add(101,21);add(102,22);add(103,23,{locked:false});
  const edited=add(104,24);edited.source.comment="user solid";
  const sharedSolid=add(105,25);sharedSolid.source.usedIn=[{}];
  add(106,26); // Old arbitrary binding identifies this source without a relay ID.
  const sweep=(${cleanup});
  app.project.renderQueue.rendering=true;sweep([]);
  app.project.renderQueue.rendering=false;sweep([100,101],[[12,26],[99,22]]);
  ({ids:comp.layers.map(x=>x.id),solidsRemoved,groups:begin.length,closed:end.length});
`);
assert.deepEqual(Array.from(result.ids),[100,101,103,104,106],'new and legacy bindings, shared references and user edits are protected');
assert.deepEqual(Array.from(result.solidsRemoved),[102],'only unused managed solids are removed');
assert.equal(result.groups,1);
assert.equal(result.closed,1);
console.log('Pixel dropdown checks passed: cascading choices, UTF-8 labels, cycle exclusion and missing sources.');
