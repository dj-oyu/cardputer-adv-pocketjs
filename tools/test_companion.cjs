const assert=require('node:assert/strict'),vm=require('node:vm'),fs=require('node:fs'),path=require('node:path');
let selected=0,clock=0,wake=-1,timer=null;
const pet={select(n){if(n!==undefined)selected=n;return selected;},now:()=>clock,
  clock:()=>({wakeMinute:wake,utc:123456,minute:600}),wake(h,m){wake=h<0?-1:h*60+m;},
  usage:()=>({stale:false,windows:[{usedPercent:30,resetsAt:125000},{usedPercent:70,resetsAt:129000}]}),
  rewards:()=>4,timer:()=>timer,alarm(id,seconds,label){assert.equal(id,'companion.timer');assert.equal(label,'TIMER FINISHED');timer=seconds||null;}};

let onAction, physical=null, inputClosed=false, framesClosed=false;
const input={onAction(fn){onAction=fn;return{close(){inputClosed=true;}};},
  keys:{pressed(name){return name===physical;}}};
const images=[],texts=[];
let screen, mounts=0, modelOpens=0, actorsClosed=0, modelsClosed=0, submits=0,
  framesCommitted=0, resourceCount=0, beginError, badModel, brightness, cameraX, cameraZ;
const shiki={resource(options){assert.equal(options.bufferMesh,true);++resourceCount;return {};},beginMeshFrame(){
  if(beginError){const error=beginError;beginError=null;throw Object.assign(new Error(error),{code:error});}
},commit(){framesCommitted++;}};
const ayatsuri={modelOpen(asset){
  assert.equal(asset,'assets:/cardputer-adv.aynm');
  const bytes=fs.readFileSync(path.join(__dirname,'../apps/companion/cardputer_adv.aynm'));
  assert.equal(bytes.subarray(0,4).toString(),'AYNM');
  assert(bytes.length<=22*1024);
  if(badModel)throw new Error('test asset rejected');
  ++modelOpens;
  return{dispose(){++modelsClosed;},instance(){return{
    evaluate(camera,light){cameraX=camera[0];cameraZ=camera[2];brightness=light[0];},
    submit(){++submits;},dispose(){++actorsClosed;}
  };}};
}};
const view={resource(id){assert.equal(id,'pets');return {};},mount(id){assert.equal(id,'companion');return{set(values){
  screen=values;
  images.push(values.variant);
  for(const key of ['head','line0','line1','line2','line3','foot','hint'])texts.push(values[key]);
}};},shiki};
// pocket.app as the host has it: the frame listener is what ctx.frame() runs,
// and the resume hook is kept to check that a wake repaints.
let hooks={},onFrame=()=>{};
const files={'ayatsuri-sample':'ayatsuri_sample.js'};
const load=name=>vm.runInContext(fs.readFileSync(path.join(__dirname,'../apps/companion',name),'utf8'),ctx);
const chunks=new Set();
const app={start(h){hooks=h;},onFrame(fn){onFrame=fn;return{close(){framesClosed=true;}};},
  load(name){if(!chunks.has(name)){load(files[name]);chunks.add(name);}}};
const ctx={pocket:{pet,kasane:view,input,app,ayatsuri},console:{log(){}},frame:()=>onFrame({deltaMs:40})};
vm.createContext(ctx);
const mount=view.mount;view.mount=(id)=>{++mounts;return mount(id);};
load('companion.js');
function key(action){clock+=1100;onAction({action,phase:'press'});ctx.frame();}
assert.equal(images.at(-1),0);key('up');assert.equal(selected,1);assert.equal(images.at(-1),1);
key('right');assert(texts.some(t=>t.includes('CLAUDE')));
key('right');key('accept');assert.equal(wake,420);key('accept');assert.equal(wake,-1);
key('right');key('accept');assert.equal(timer,300);key('accept');assert.equal(timer,null);
const painted=images.length;hooks.resume({suspendedMs:5000});assert(images.length>painted,'resume repaints');
key('right');assert(screen.head.includes('AYATSURI 3D'));assert.equal(chunks.size,0);
beginError='BUSY';key('accept');assert.equal(screen.sample,0);assert.equal(submits,0);
ctx.frame();assert.equal(screen.sample,1);assert.equal(framesCommitted,1);assert(screen.head.includes('CARDPUTER ADV'));
const homeX=cameraX;key('right');assert(cameraX>homeX);
const press=name=>{physical=name;ctx.frame();physical=null;};
press('space');assert(screen.head.includes('SPIN'));
const beforeSpin=cameraX;for(let i=0;i<7;i++)ctx.frame();assert(cameraX>beforeSpin);
press('space');assert(screen.head.includes('STILL'));
const stable=framesCommitted;ctx.frame();assert.equal(framesCommitted,stable);
press('l');assert(brightness>0);
press('j');assert.equal(cameraX,0);assert.equal(cameraZ,400);
press('j');assert(cameraX>300);press('j');assert(cameraZ<0);
press('r');assert.equal(cameraX,homeX);assert(brightness<0);assert(screen.head.includes('STILL'));
key('accept');assert.equal(screen.sample,0);assert.equal(actorsClosed,1);assert.equal(modelsClosed,1);
badModel=true;key('accept');assert.equal(screen.foot,'3D MODEL ERROR');badModel=false;
beginError='LIMIT_EXCEEDED';key('accept');assert.equal(screen.foot,'3D DRAW ERROR');
key('accept');assert.equal(screen.sample,1);
hooks.suspend();hooks.resume();assert.equal(screen.sample,0);
key('accept');assert.equal(screen.sample,1);assert.equal(mounts,1);assert.equal(resourceCount,1);
hooks.stop();assert(inputClosed&&framesClosed);assert.equal(actorsClosed,modelOpens);assert.equal(modelsClosed,modelOpens);
console.log('PASS: companion pages, 3D controls, BUSY/error recovery, suspend and source disposal');
