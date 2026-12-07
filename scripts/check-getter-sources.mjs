import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const read = p => fs.readFileSync(new URL('../' + p, import.meta.url), 'utf8');
const host = vm.createContext({ assert });
vm.runInContext(`
var PropertyType={PROPERTY:1,INDEXED_GROUP:2,NAMED_GROUP:3};
var PropertyValueType={OneD:1,SHAPE:2,COLOR:3};
function node(name, matchName, children, valueType) {
 var n={name:name,matchName:matchName,propertyType:children?2:1,propertyValueType:valueType};
 n.children=children||[]; n.numProperties=n.children.length;
 n.property=function(key){return typeof key==='number'?this.children[key-1]:this.children.filter(function(p){return p.matchName===key;})[0];};
 n.children.forEach(function(p,i){p.parentProperty=n;p.propertyIndex=i+1;});return n;
}
var leaf=node('路径','ADBE Vector Shape',null,2);
var path=node('路径 1','ADBE Vector Shape - Group',[leaf]);
var fill=node('填充 1','ADBE Vector Graphic - Fill',[node('颜色','ADBE Vector Fill Color',null,3),node('不透明度','ADBE Vector Fill Opacity',null,1)]);
var inner=node('内容','ADBE Vectors Group',[path,fill]);
var shape=node('形状 1','ADBE Vector Group',[inner]);
var content=node('内容','ADBE Root Vectors Group',[shape]);
var layer=node('图层','layer',[content]);layer.id=12;
function CompItem(name,id){this.name=name;this.id=id;this.numLayers=1;this.layer=function(){return layer;};}
var comp=new CompItem('主合成',1), projectItems=[comp];
var app={project:{get numItems(){return projectItems.length;},item:function(i){return projectItems[i-1];}}};
`,host);
vm.runInContext(read('jsx/plugin/getterSources.jsx'), host);
vm.runInContext(`
var api=MomentumGetterSources;
var pixel=api.binding('pixelGetter',['主合成']);assert.equal(pixel.layerId,0);assert.equal(pixel.type,'pixels');
assert.equal(api.binding('pixelGetter',['主合成','图层']).layerId,12);
var short=api.binding('propertyGetter',['主合成','图层','形状 1/路径 1']);
var full=api.binding('propertyGetter',['主合成','图层','内容/形状 1/内容/路径 1/路径']);
assert.equal(JSON.stringify(short),JSON.stringify(full));assert.equal(short.path.length,5);
assert.equal(api.binding('propertyGetter',['主合成','图层','形状 1/填充 1/颜色']).type,'color');
assert.throws(function(){api.binding('propertyGetter',['主合成','图层','路径']);},/not found/);
assert.throws(function(){api.binding('propertyGetter',['主合成','图层','形状 1/填充 1']);},/no default/);
assert.throws(function(){api.binding('propertyGetter',['主合成','图层']);},/expects/);
assert.throws(function(){api.binding('pixelGetter',['missing']);},/not found/);
projectItems.push(new CompItem('主合成',2));
assert.throws(function(){api.binding('pixelGetter',['主合成']);},/ambiguous/);projectItems.pop();
inner.children.push(node('路径 1','ADBE Vector Shape - Group',[node('路径','ADBE Vector Shape',null,2)]));inner.numProperties++;
assert.throws(function(){api.binding('propertyGetter',['主合成','图层','形状 1/路径 1']);},/ambiguous/);
inner.children.pop();inner.numProperties--;
shape.name='A/B';
var encoded=api.catalog(['主合成','图层'])[0].name;
assert.equal(api.binding('propertyGetter',['主合成','图层',encoded]).type,'path');
assert.equal(api.binding('propertyGetter',['主合成','图层',['A/B','路径 1']]).type,'path');
shape.name='形状 1';
var bundle={controller:{configs:[{type:'pixelGetter',sourceArgs:['主合成']},{type:'propertyGetter'}]}};
api.prepare(bundle);assert.equal(JSON.parse(bundle.controller.configs[0].getterBinding).compId,1);
assert.equal(bundle.controller.configs[1].getterBinding,undefined);
`,host);

class Range { constructor(a,b,c,d){Object.assign(this,{startLineNumber:a,startColumn:b,endLineNumber:c,endColumn:d});} }
const context = { window: {}, monaco: {Range,languages:{CompletionItemKind:{Value:1}}}, Promise, Map, Set };
vm.runInNewContext(read('js/ui/editor/autocompleteSources.js'),context);
const api = context.window.momentumEditorSourceCompletions;
function model(marked) {
 const cursor=marked.indexOf('|'), source=marked.replace('|','');
 const positionAt=i=>{const lines=source.slice(0,i).split('\n');return {lineNumber:lines.length,column:lines.at(-1).length+1};};
 return {getValue:()=>source,getOffsetAt:p=>source.split('\n').slice(0,p.lineNumber-1).reduce((n,s)=>n+s.length+1,0)+p.column-1,
 getPositionAt:positionAt,position:positionAt(cursor)};
}
function at(s){const m=model(s);return api.context(m,m.position);}
assert.equal(at('getPixels(|)').args.length,0);
assert.equal(at('function setup() {\n createCanvas(960,540);\n source=getProperty();\n getPixels("")\n getProperty(|)\n}').args.length,0,'screenshot call site recognizes the composition argument');
assert.deepEqual(Array.from(at('getPixels(\n "主合成",\n "图|层")').args),['主合成']);
assert.equal(at('getProperty("主合成", "图层", "形状| 1/路径 1")').query,'形状');
assert.equal(at('// getPixels(|)'),null);
assert.equal(at('const s="getPixels(|";'),null);
assert.equal(at('getPixels("主合成", "图层", |)'),null);
assert.equal(at('textFont(\n "Int|er")').name,'textFont');
assert.equal(at('textFont("Inter", |)'),null);
assert.equal(at('getPixels(getComp(|))'),null);
assert.equal(at('getPixels("C,()", |)').args[0],'C,()');
assert.equal(at('getPixels("C\\\\D", |)').args[0],'C\\D');
let calls=0, finish;
context.window.momentumPluginBridge={evaluateHostScript:()=>{calls++;return new Promise(r=>finish=r);}};
const service=api.createService({createSuggestion:(range,data)=>({...data,range})});
const ctx=at('getPixels("|")');
const p=service.suggestions(ctx), q=service.suggestions(ctx);
await Promise.resolve(); assert.equal(calls,1,'deduplicate in-flight host requests');
finish(JSON.stringify({entries:[{name:'A"B\\C'}]}));
const results=await p;await q;
assert.equal(JSON.parse(results[0].insertText),'A"B\\C');
assert.equal(results[0].range.startColumn,11,'replace opening quote, not only its contents');
console.log('Getter source checks passed: exact semantic paths, ambiguity, escaping, complete binding, multiline completions and in-flight deduplication.');
// Exercise the actual compiler collector and bundle merge, not a hand-built payload.
const compiler = {console};compiler.window=compiler;
for (const file of ['js/vendor/acorn.min.js','bundle/includes/registry.js','js/compiler/core/ast.js','js/compiler/collectors/controllerCollection.js'])
 vm.runInNewContext(read(file),compiler,{filename:file});
const collection=compiler.compilerControllerCollectionPass;
const code='const a=getPixels("主合成"); const b=getProperty("主合成","图层","形状 1/路径 1");';
const collected=collection.analyze(compiler.compilerAst.parse(code,{ecmaVersion:2020,locations:true}));
assert.equal(JSON.stringify(collected.configs.map(c=>c.sourceArgs)),JSON.stringify([['主合成'],['主合成','图层','形状 1/路径 1']]));
compiler.momentumPluginBitmap={getCompConfig:()=>({}),RUNTIME_TARGET:'test'};
vm.runInNewContext(read('js/compiler/analyzers/codeCueSafety.js'),compiler);
vm.runInNewContext(read('js/ui/codeBundle.js'),compiler);
const bundle=compiler.momentumCodeBundle.buildRuntimeBundle(code,{controllers:collected},'test');
host.bundleJSON=JSON.stringify(bundle);
vm.runInContext('var compiledBundle=JSON.parse(bundleJSON);MomentumGetterSources.prepare(compiledBundle);assert.equal(JSON.parse(compiledBundle.controller.configs[1].getterBinding).path.length,5);',host);
// The shared argument detector also supplies multiline font completions.
context.window.FontAnalyzer=class {init(){} getAllFontEntries(){return [{family:'A"B',displayName:'A"B',style:'',postScriptName:'AB'}];}};
vm.runInNewContext(read('js/ui/editor/autocompleteFonts.js'),context);
const fonts=context.window.momentumEditorFontCompletions.createService({createSuggestion:(range,data)=>({...data,range})});
const fontModel=model('textFont(\n "A|B")');
const fontContext=fonts.getTextFontFirstArgumentContext(fontModel,fontModel.position);
assert.equal(fontContext.query,'A');
const fontSuggestions=await fonts.buildFontSuggestions(fontContext);
assert.equal(JSON.parse(fontSuggestions[0].insertText),'A"B');
console.log('Compiler-to-host source transport and shared font completions passed.');
// Empty projects and failed reads are visible, non-destructive status rows.
context.window.momentumPluginBridge={evaluateHostScript:async()=>JSON.stringify({entries:[]})};
const emptyService=api.createService({createSuggestion:(range,data)=>({...data,range})});
const emptyCtx=at('getPixels("Not found|")');
const emptySuggestions=await emptyService.suggestions(emptyCtx);
assert.equal(emptySuggestions.length,1);
assert.equal(emptySuggestions[0].label,'No available comps');
assert.equal(emptySuggestions[0].insertText,emptyCtx.originalText,'status acceptance preserves code');
assert.equal((await emptyService.suggestions(at('getProperty(|)'))).length,0);
context.window.momentumPluginBridge={evaluateHostScript:async()=>JSON.stringify({entries:[],error:'Host unavailable'})};
const errorService=api.createService({createSuggestion:(range,data)=>({...data,range})});
const errorSuggestions=await errorService.suggestions(at('getPixels(|)'));
assert.equal(errorSuggestions.length,0,'failed reads are logged, not inserted as candidates');
console.log('Empty pixel catalogs show an English status; failed reads and property catalogs stay empty.');

const legacy=collection.analyze(compiler.compilerAst.parse('const old=createPixelGetter("C");const prop=createPropertyGetter();',{ecmaVersion:2020,locations:true}));
assert.equal(legacy.configs.length,0);
assert.equal(at('createPixelGetter("C", |)'),null);

vm.runInContext(`
var owner={comp:comp,layer:layer};
assert.equal(api.catalog([], 'getPixels', owner).length,0,'own composition excluded');
assert.equal(api.catalog(['主合成'], 'getPixels', owner).length,0,'own layer excluded');
var nested=new CompItem('Nested',3);nested.layer=function(){return {id:55,source:comp};};projectItems.push(nested);
assert.equal(api.catalog([], 'getPixels', owner).length,0,'nested composition containing owner excluded');
projectItems.pop();
var sourceLayer={id:13,name:'Footage'}, oldLayer=comp.layer;
comp.numLayers=2;comp.layer=function(i){return i===1?layer:sourceLayer;};
assert.equal(api.catalog([], 'getPixels', owner)[0].name,comp.name);
assert.equal(api.catalog([comp.name], 'getPixels', owner)[0].name,'Footage');
sourceLayer.comment='Momentum pixel source v1/1/13';
assert.equal(api.catalog([], 'getPixels', owner).length,0);
comp.layer=oldLayer;comp.numLayers=1;
assert(api.catalog(['主合成','图层'],'getProperty',owner).length>0,'safe own-layer paths remain available');
var effect=node('Momentum','Momentum',[node('Amount','amount',null,1)]);
layer.children.push(effect);layer.numProperties++;
assert.equal(api.catalog(['主合成','图层'],'getProperty',owner).some(function(e){return e.name.indexOf('Momentum')>=0;}),false,'own Momentum properties excluded');
layer.children.pop();layer.numProperties--;
`,host);

vm.runInContext(`
var excluded=node('Renamed effect','Momentum',[node('Amount','amount',null,1)]);
var styles=node('Styles','ADBE Layer Styles',[node('Opacity','opacity',null,1)]);
layer.children.push(excluded,styles);layer.numProperties+=2;
var visible=api.catalog(['主合成','图层'],'getProperty',null);
assert.equal(visible.some(function(e){return e.name.indexOf('Renamed effect')>=0||e.name.indexOf('Styles')>=0;}),false);
layer.children.splice(-2);layer.numProperties-=2;
var _momentumResolveStoredCodeEditTarget=function(){return {comp:comp,layer:layer};};
assert.equal(JSON.parse(getMomentumGetterSources(encodeURIComponent(JSON.stringify({args:[],kind:'getPixels',owner:{sessionToken:'test'}})))).entries.length,0);
`,host);
assert.match(read('js/ui/editor/autocompleteSources.js'), /MomentumGetterSourcesVersion!==5/);
