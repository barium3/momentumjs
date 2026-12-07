import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const source=fs.readFileSync(new URL('../src/plugin/controllers/getter_picker.jsx.inc',import.meta.url),'utf8').match(/R"MGETTER\(([\s\S]*)\)MGETTER"/)[1].replace(/\)MGETTER"\s*R"MGETTER\(/g, "");
const context=vm.createContext({assert}, {codeGeneration:{strings:false}});
vm.runInContext(`
const PropertyType={PROPERTY:1,INDEXED_GROUP:2};
const PropertyValueType={OneD:1,SHAPE:2};
class CompItem {
 constructor(id,name,layers){this.id=id;this.name=name;this.layers=layers;this.selectedLayers=[];this.selectedProperties=[];}
 get numLayers(){return this.layers.length;}
 layer(i){return this.layers[i-1];}
}
const path={name:'路径',matchName:'ADBE Vector Shape',propertyIndex:1,propertyType:1,propertyValueType:2,value:{vertices:[[0,0],[100,50]],closed:false,inTangents:[[0,0],[0,0]],outTangents:[[0,0],[0,0]]}};
const group={name:'路径 1',matchName:'ADBE Vector Shape - Group',propertyIndex:1,propertyType:2,numProperties:1,property:i=>path};
const layer={id:11,name:'形状',numProperties:1,property:i=>group};group.parentProperty=layer;path.parentProperty=group;
function option(name,matchName){return {name,matchName,propertyType:2,numProperties:1,property:()=>path};}
const audio=option('Audio','ADBE Audio Group'),material=option('Material','ADBE Material Options Group');
const empty={name:'Empty',propertyType:2,numProperties:0};
const elided={name:'Structural',matchName:'ADBE Structural',propertyType:2,elided:true,numProperties:1,property:()=>group};
const roots=[elided,audio,material,empty];
layer.numProperties=roots.length;layer.property=i=>roots[i-1];layer.hasAudio=false;layer.threeDLayer=false;
const media={id:12,name:'Media',hasAudio:true,audioEnabled:false,threeDLayer:true,numProperties:roots.length,property:i=>roots[i-1]};
const a=new CompItem(1,'A',[layer,media]),b=new CompItem(2,'B',[]);
const app={project:{activeItem:a,numItems:2,item:i=>[a,b][i-1]}};
let nativeWheelValue='0';
let clearNext=false, checkRestored=false, cancelNext=false;
class File { constructor(path){this.path=path;} get exists(){return true;} open(){return true;} read(){return nativeWheelValue;} close(){} }
class Control {
 constructor(type,text){this.drawn=[];this.graphics={BrushType:{SOLID_COLOR:1},PenType:{SOLID_COLOR:1},measureString:s=>[s.length*6,14],newBrush:()=>({}),newPen:()=>({}),newPath:()=>{},rectPath:(...args)=>{this.lastRect=args;},fillPath:()=>{},strokePath:()=>{},drawString:(s,pen,x,y)=>{this.drawn.push(s);this.lastTextPosition=[x,y];}};this.type=type;this.text=text||'';this.items=[];this.clears=0;this.layout={layout:()=>{this.laidOut=true;}};}
 get text(){return this.type==='edittext'?this._text.replace(/\\n/g,'\\r\\n'):this._text;}
 set text(value){this._text=String(value);this.textWrites=(this.textWrites||0)+1;}
 add(type,bounds,text,properties){const c=new Control(type,text===undefined?bounds:text);c.bounds=bounds;c.creationProperties=properties;c.index=this.items.length;c.parent=this;this.items.push(c);if(type==='node'||type==='item'){let root=this;while(root.parent&&root.type!=='treeview')root=root.parent;if(root.type==='treeview')assert.equal(root.visible,false,'tree must be hidden while nodes are appended');}return c;}
 get selection(){return this.chosen;}
 set selection(v){this.chosen=typeof v==='number'?this.items[v]:v;if(this.onChange)this.onChange();}
 removeAll(){this.clears++;this.items=[];this.selection=null;}
 notify(type){if(type==='onDraw'&&this.onDraw){this.drawn=[];this.onDraw();}}
 addEventListener(type,fn){(this.listeners??={})[type]=fn;}
 center(){} close(){}
 show(){
   assert.equal(this.laidOut,true);
   const [comps,layers,host,preview,message,actions]=this.items;
   const [canvas,scroll]=preview.items;
   const current=()=>host.items.find(x=>x.visible);
   assert.equal(actions.items[0].text,'Cancel');
   assert.equal(actions.items[2].text,'Select');
   const confirm=actions.items[2];
   for (const button of [actions.items[0],confirm]) {
     assert.equal(button.type,'button');
     assert.equal(button.onDraw,undefined,'ScriptUI paints the native button and its pressed state');
   }
   assert.equal(actions.items[0].creationProperties.name,'cancel');
   assert.equal(confirm.creationProperties.name,'ok');
   assert.equal(actions.items.length,3,'only two buttons and the spacer remain');
   assert.deepEqual(actions.items[0].preferredSize,actions.items[2].preferredSize);
   assert.equal(actions.spacing,0);
   assert.equal(actions.items[0].preferredSize[0]*2+actions.items[1].preferredSize[0]+actions.margins[0]+actions.margins[2],actions.preferredSize[0],
     'the right button reaches the opposite edge with equal inset');
   assert.equal(host.margins,0,'outer frame aligns with dropdowns');
   assert.equal(comps.items[0].text,'None');
   if(cancelNext){actions.items[0].onClick();return;}
   if(checkRestored){
     assert.equal(current().selection.sourceProperty,path,'restores the nested property through elided groups');
     assert.equal(confirm.enabled,true,'restored leaf is selectable');
     confirm.onClick();
     return;
   }
   if(clearNext){
     comps.selection=0;
     assert.equal(layers.items.length,0,'No source clears dependent layers');
     assert.equal(actions.items[2].enabled,true,'None can be selected');
     actions.items[2].onClick();
     return;
   }
   assert.equal(preview.type,'group','preview owns its scroll offset');
   assert.equal(canvas.type,'customView');
   assert.equal(scroll.type,'scrollbar');
   assert(scroll.bounds[3]-scroll.bounds[1]>scroll.bounds[2]-scroll.bounds[0],
     'scrollbar is vertical when created');
   assert.equal(canvas.drawn.length,0);
   assert.deepEqual(preview.preferredSize,[440,120],'preview stays at a fixed size');
   const first=current();
   assert.equal(first.items.length,1);
   layers.selection=1;
   assert.deepEqual(current().items.map(x=>x.entry.label),['路径 1','Audio','Material']);
   layers.selection=0;
   assert.equal(current(),first,'switching back reuses the tree');
   assert.equal(first.clears,1,'switching layers does not rebuild existing rows');
   comps.selection=2;
   assert.equal(current().items.length,0);
   assert.equal(canvas.drawn.length,0);
   comps.selection=1;
   assert.equal(current(),first);
   assert.equal(actions.items[2].enabled,false,'group is not bindable');
   assert(first.items[0].text.startsWith('  '),'disclosure has internal padding');
   first.selection=first.items[0];
   assert.equal(first.items.length,2,'expanding reveals child');
   first.selection=first.items[0];
   assert.equal(first.items.length,1,'clicking disclosure again collapses child');
   first.selection=first.items[0];
   const leaf=first.items[1];
   assert.equal(leaf.entry.label,'路径');
   first.selection=leaf;
   assert.equal(actions.items[2].enabled,true,'leaf enables Select');
   assert.deepEqual(preview.preferredSize,[440,120],'preview stays at a fixed size');
   assert.equal(canvas.drawn.join(' ').includes('vertices'),true);
   const page=canvas.drawn.join('');
   first.selection=leaf;
   assert.equal(canvas.drawn.join(''),page,'reselecting the same property does not reset scroll position');
   path.value.vertices=Array.from({length:80},(_,i)=>[i,i*2]);
   first.selection=null;
   first.selection=leaf;
   assert.equal(actions.items[2].enabled,true,'leaf enables Select');
   assert.deepEqual(preview.preferredSize,[440,120],'long content does not resize preview');
   assert(scroll.maxvalue>0,'long content enables scrolling');
   const firstPage=canvas.drawn.slice(-6).join('');
   scroll.value=scroll.maxvalue;scroll.onChanging();
   assert.notEqual(canvas.drawn.slice(-6).join(''),firstPage,'scrolling paints later text');
   assert.equal(canvas.drawn[canvas.drawn.length-1].trim().slice(-1),'}','full value reaches the bottom');
   const offset=scroll.value;
   canvas.listeners.mouseout();
   assert.equal(scroll.value,offset,'mouse exit never changes the scroll offset');
   canvas.listeners.wheel({deltaY:-1});
   assert.equal(scroll.value,offset-1,'wheel input moves by pixels rather than whole lines');
   scroll.value=offset/2+0.5;scroll.onChanging();
   assert.equal(scroll.value,offset/2+0.5,'fractional scrollbar motion stays smooth');
   nativeWheelValue='1.5';canvas.notify('onDraw');
   assert.equal(scroll.value,offset/2+2,'native pixel delta updates the preview');
   first.selection=null;
   assert.deepEqual(preview.preferredSize,[440,120],'empty selection retains fixed preview');
   assert.equal(scroll.value,0);
   first.selection=leaf;
   actions.items[2].onClick();
 }
}
function Window(type,title){return new Control(type,title);}
var picker=(${source});
`,context);
const binding=JSON.parse(vm.runInContext(`picker('','mock-wheel')`,context));
assert.equal(binding.type,'path');assert.equal(binding.compId,1);assert.equal(binding.layerId,11);
assert.equal(vm.runInContext(`clearNext=true; picker('','mock-wheel')`,context),'clear');
context.savedBinding = binding;
assert.equal(JSON.parse(vm.runInContext("clearNext=false;checkRestored=true;picker(savedBinding,'mock-wheel',['ADBE Structural',1,1])",context)).propertyPath,binding.propertyPath);
assert.equal(vm.runInContext("cancelNext=true;picker(savedBinding,'mock-wheel')",context),'cancel');
console.log('Picker checks passed: source selection and clearing, equal buttons, preview scrolling and nested path binding.');
