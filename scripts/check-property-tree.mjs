import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const read=p=>fs.readFileSync(new URL('../'+p,import.meta.url),'utf8');
class Element {
 constructor(){this.style={};this.children=[];this.scrollTop=0;this.listeners={};}
 set textContent(v){this.text=v;this.children=[];} get textContent(){return this.text;}
 appendChild(c){this.children.push(c);} setAttribute(){} addEventListener(n,f){this.listeners[n]=f;}
 contains(target){return this===target||this.children.some(c=>c.contains(target));} scrollIntoView(){}
}
class Range {constructor(a,b,c,d){Object.assign(this,{startLineNumber:a,startColumn:b,endLineNumber:c,endColumn:d});}}
const ctx={window:{},monaco:{Range},document:{createElement:()=>new Element(),addEventListener(){},removeEventListener(){}},console};
const model={text:'const p = getProperty();',getValue(){return this.text;},getOffsetAt:p=>p.column-1,
 getPositionAt:i=>({lineNumber:1,column:i+1})};
let cursor=model.text.indexOf(')')+1, undoStops=0, edits=0, widget, events={};
const editor={getModel:()=>model,getPosition:()=>({lineNumber:1,column:cursor}),
 addContentWidget:w=>widget=w,removeContentWidget(){},layoutContentWidget(){},trigger(){},
 onDidChangeCursorPosition:f=>(events.cursor=f,{dispose(){}}),onDidChangeModelContent:f=>(events.content=f,{dispose(){}}),
 onDidChangeModel:f=>(events.model=f,{dispose(){}}),onKeyDown:f=>(events.key=f,{dispose(){}}),
 getDomNode:()=>new Element(),pushUndoStop:()=>undoStops++,focus(){},setPosition:p=>cursor=p.column,
 executeEdits:(name,changes)=>{edits++;const c=changes[0];model.text=model.text.slice(0,c.range.startColumn-1)+c.text+model.text.slice(c.range.endColumn-1);}
};
vm.runInNewContext(read('js/ui/editor/autocompleteSources.js'),ctx);
const requests=[];
ctx.window.momentumPluginBridge={evaluateHostScript:async script=>{
 // The request is encoded as a JSON string inside the read-only JSX call.
 const match=script.match(/return getMomentumGetterSources\((".*?")\)/);
 const request=JSON.parse(decodeURIComponent(JSON.parse(match[1])));requests.push(request);
 const names=request.args.length===0?['Comp']:request.args.length===1?['Layer']:['Shape/Path 1','Shape/Fill/Color'];
 return JSON.stringify({entries:names.map(name=>({name}))});
}};
vm.runInNewContext(read('js/ui/editor/propertyTree.js'),ctx);
const api=ctx.window.momentumPropertyTree;
assert.equal(api.argumentEnd('getProperty("a)b", "L", "P") + 2',12),27);
const nodes=api.propertyNodes([{name:'A\\/B/Path'},{name:'A\\/B/Fill/Color'}],'C','L');
assert.equal(nodes[0].name,'A/B');assert.equal(nodes[0].children.length,2);
const controller=api.attach(editor);
const settle=async()=>{for(let i=0;i<20;i++)await Promise.resolve();};
await controller.open();await settle();
let root=widget.getDomNode();assert.equal(root.children.length,1);assert.equal(root.style.display,'block');
assert.equal(root.children[0].children[1].textContent,'Composition');
assert.equal(root.style.fontSize,'13px');
assert.equal(root.children[0].style.height,'18px');
root.children[0].onclick();await settle();assert.equal(root.children.length,2);
assert.equal(root.children[1].children[1].textContent,'Layer');
root.children[1].onclick();await settle();assert.equal(root.children.length,3);
root.children[2].onclick();await settle();assert.equal(root.children.length,5);
assert.equal(edits,0,'navigation never edits code');
root.children[3].onclick();await settle();
assert.equal(model.text,'const p = getProperty("Comp", "Layer", "Shape/Path 1");');
assert.equal(edits,1);assert.equal(undoStops,2,'one undoable edit bounded by stops');
assert.equal(root.style.display,'none');
// Reopen an existing call; Escape leaves every byte unchanged.
cursor=model.text.indexOf('"Comp"')+2;await controller.open();await settle();
const before=model.text;
events.key({browserEvent:{key:'Escape'},preventDefault(){},stopPropagation(){}});
assert.equal(model.text,before);assert.equal(root.style.display,'none');

// Missing ')' must never consume the next function or its body.
for (const tail of [';\n}\nfunction draw() {\n  background(28);\n}', '\n}\nfunction draw() {}', '', '\nconst next = other();']) {
  model.text = 'const p = getProperty(' + tail;
  cursor = 'const p = getProperty('.length + 1;
  await controller.open(); await settle();
  root.children[0].onclick(); await settle();
  root.children[1].onclick(); await settle();
  root.children[2].onclick(); await settle();
  root.children[3].onclick(); await settle();
  assert.equal(model.text, 'const p = getProperty("Comp", "Layer", "Shape/Path 1")' + tail);
}
assert.equal(api.argumentEnd('getProperty(\n"C",\n"L"\n);',12),22);
controller.dispose();
console.log('Property tree: hierarchical navigation, three-argument insertion, undo boundaries and Escape passed.');
