const assert=require('node:assert/strict'),vm=require('node:vm'),fs=require('node:fs'),path=require('node:path');
const assetDir=process.env.COMPANION_ASSET_DIR;
let selected=0,clock=0,wake=-1,timer=null;
const pet={select(n){if(n!==undefined)selected=n;return selected;},now:()=>clock,
  clock:()=>({wakeMinute:wake,utc:123456,minute:600}),wake(h,m){wake=h<0?-1:h*60+m;},
  usage:()=>({stale:false,windows:[{usedPercent:30,resetsAt:125000},{usedPercent:70,resetsAt:129000}]}),
  rewards:()=>4,timer:()=>timer,alarm(id,seconds,label){assert.equal(id,'companion.timer');assert.equal(label,'TIMER FINISHED');timer=seconds||null;}};

let onAction, physical=null, inputClosed=false, framesClosed=false;
const input={onAction(fn){onAction=fn;return{close(){inputClosed=true;}};},
  keys:{pressed(name){return name===physical;}}};
const images=[],texts=[];
const bundledAssets=new Map([
  ['assets:/cardputer-adv.aynm','cardputer_adv.aynm'],
  ['assets:/stackchan.aynm','stackchan.aynm']
]);
let screen, mounts=0, modelOpens=0, actorsClosed=0, modelsClosed=0, submits=0,
  framesCommitted=0, beginError, badModel, brightness, cameraX, cameraZ, openedAsset;
let meshResources=0, foxOpen=false, foxOpens=0, foxCloses=0, characterAsset, missingFox=false;
const foxPoses=[],trackViews=[];
const characterAssets=new Map([
  ['assets:/companion-fox.aytrack','companion_fox.aytrack'],
  ['assets:/companion-owl.aytrack','companion_owl.aytrack'],
  ['assets:/companion-robot.aytrack','companion_robot.aytrack'],
  ['assets:/companion-cloud.aytrack','companion_cloud.aytrack'],
  ['assets:/companion-human.aytrack','companion_human.aytrack']
]);
const shiki={resource(options){assert.equal(options.bufferMesh,true);assert.equal(options.fastMesh,true);assert.equal(Object.hasOwn(options,'indexMeshBands'),false);meshResources++;return {};},beginMeshFrame(){
  if(beginError){const error=beginError;beginError=null;throw Object.assign(new Error(error),{code:error});}
},commit(){framesCommitted++;}};
const ayatsuri={
  trackOpen(asset){
    assert(characterAssets.has(asset));
    const filename=characterAssets.get(asset);
    const isFox=filename==='companion_fox.aytrack';
    if(missingFox&&isFox)throw Object.assign(new Error('Missing asset'),{code:'NOT_FOUND'});
    characterAsset=asset;
    assert(!foxOpen);foxOpen=true;++foxOpens;
    if(assetDir){
      const bytes=fs.readFileSync(path.join(assetDir,filename));
      assert.equal(bytes.subarray(0,4).toString(),'AYTR');
      return {poses:bytes.readUInt16LE(18),loopStart:bytes.readUInt16LE(20),periodMs:bytes.readUInt16LE(22)};
    }
    return {poses:isFox?174:67,loopStart:isFox?6:3,periodMs:48};
  },
  trackFrame(pose,...view){
    assert(foxOpen);assert(Number.isInteger(pose)&&pose>=0&&pose<174);
    foxPoses.push(pose);trackViews.push(view);return true;
  },
  trackClose(){assert(foxOpen);foxOpen=false;++foxCloses;},
  modelOpen(asset){
  assert(bundledAssets.has(asset));
  assert.equal(modelOpens,modelsClosed,'the previous model has already been closed');
  if(assetDir){
    const bytes=fs.readFileSync(path.join(assetDir,bundledAssets.get(asset)));
    assert.equal(bytes.subarray(0,4).toString(),'AYNM');
    assert(bytes.length<=22*1024);
  }
  if(badModel)throw new Error('test asset rejected');
  openedAsset=asset;
  ++modelOpens;
  return{dispose(){++modelsClosed;},instance(){return{
    evaluate(camera,light){cameraX=camera[0];cameraZ=camera[2];brightness=light[0];},
    submit(){++submits;},dispose(){++actorsClosed;}
  };}};
}};
const view={resource(id){assert.equal(id,'pets');return {};},mount(id){assert.equal(id,'companion');return{set(values){
  screen={...screen,...values};
  images.push(screen.petLive===true);
  for(const key of ['head','line0','line1','line2','line3','foot','hint'])if(typeof values[key]==="string")texts.push(values[key]);
}};},shiki};
// kobako.app as the host has it: the frame listener is what ctx.frame() runs,
// and the resume hook is kept to check that a wake repaints.
let hooks={},onFrame=()=>{};
const files={'ayatsuri-sample':'ayatsuri_sample.js','companion-pet':'companion_pet.js'};
const load=name=>vm.runInContext(fs.readFileSync(path.join(__dirname,'../apps/companion',name),'utf8'),ctx);
const chunks=new Set();
const app={start(h){hooks=h;},onFrame(fn){onFrame=fn;return{close(){framesClosed=true;}};},
  load(name){if(!chunks.has(name)){load(files[name]);chunks.add(name);}}};
const ctx={kobako:{pet,kasane:view,input,app,ayatsuri},console:{log(){}},
  frame:(deltaMs=40)=>onFrame({deltaMs})};
vm.createContext(ctx);
const mount=view.mount;view.mount=(id)=>{++mounts;return mount(id);};
load('companion.js');
function key(action){clock+=1100;onAction({action,phase:'press'});ctx.frame();}
assert.equal(images.at(-1),false);
ctx.frame();
assert.equal(screen.petLive,true);
assert.equal(foxPoses.at(-1),6);
ctx.frame(100);assert(foxPoses.at(-1)>6,'the source timeline advances the character');
key('up');assert.equal(foxPoses.at(-1),0);
key('down');assert.equal(foxPoses.at(-1),2);
assert.equal(selected,0,'Companion expression does not modify POCKET PET selection');
function select(action){onAction({action,phase:'press'});ctx.frame(0);}
select('accept');assert.equal(screen.line1,'FULL BODY');
select('right');assert.equal(screen.line1,'BUST UP');
assert.equal(foxPoses.at(-1),2,'changing the crop does not reset the motion or expression');
assert.deepEqual(trackViews.at(-1),[180,88,36]);
select('down');assert.equal(screen.line0,'OWL');assert.match(characterAsset,/owl/);
assert.equal(foxPoses.at(-1),3);assert.deepEqual(trackViews.at(-1),[155,67,35]);
select('down');assert.equal(screen.line0,'ROBOT');assert.match(characterAsset,/robot/);
select('down');assert.equal(screen.line0,'CLOUD');assert.match(characterAsset,/cloud/);
assert.deepEqual(trackViews.at(-1),[130,67,36]);
select('down');assert.equal(screen.line0,'HUMAN');assert.match(characterAsset,/human/);
assert.deepEqual(trackViews.at(-1),[180,67,27]);
select('left');assert.equal(screen.line1,'FULL BODY');assert.deepEqual(trackViews.at(-1),[]);
select('down');assert.equal(screen.line0,'FOX');assert.match(characterAsset,/fox/);
select('accept');key('down');
ctx.frame(740);assert(foxPoses.at(-1)>=6,'a reaction returns to the original motion');
key('right');assert(texts.some(t=>t.includes('CLAUDE')));
key('right');key('accept');assert.equal(wake,420);key('accept');assert.equal(wake,-1);
key('right');key('accept');assert.equal(timer,300);key('accept');assert.equal(timer,null);
const painted=images.length;hooks.resume({suspendedMs:5000});assert(images.length>painted,'resume repaints');
key('right');assert(screen.head.includes('AYATSURI 3D'));assert(chunks.has('companion-pet'));assert.equal(screen.petLive,false);assert(!foxOpen);
assert.equal(screen.line0,'CARDPUTER ADV');assert(screen.line1.endsWith('1/2'));
const beforeCAD=submits, commitsBeforeCAD=framesCommitted;
beginError='BUSY';key('accept');assert.equal(screen.sample,0);assert.equal(submits,beforeCAD);
ctx.frame();assert.equal(screen.sample,1);assert.equal(framesCommitted,commitsBeforeCAD+1);assert(screen.head.includes('CARDPUTER ADV'));
const homeX=cameraX;key('right');assert(cameraX>homeX);
const press=name=>{physical=name;ctx.frame();physical=null;};
press('space');assert(screen.head.includes('SPIN'));
const angle=()=>Math.atan2(cameraX,cameraZ)*180/Math.PI;
const beforeSpin=angle();
ctx.frame(18);assert(Math.abs(angle()-(beforeSpin+.648))<1e-4);
ctx.frame(32);assert(Math.abs(angle()-(beforeSpin+1.8))<1e-4);
ctx.frame(600);assert(Math.abs(angle()-(beforeSpin+5.04))<1e-4);
const beforePause=angle();press('space');assert(screen.head.includes('STILL'));assert.equal(angle(),beforePause);
const stable=framesCommitted;ctx.frame();assert.equal(framesCommitted,stable);
press('l');assert(brightness>0);
press('j');assert.equal(cameraX,0);assert.equal(cameraZ,400);
press('j');assert(cameraX>300);press('j');assert(cameraZ<0);
press('r');assert.equal(cameraX,homeX);assert(brightness<0);assert(screen.head.includes('STILL'));
key('accept');assert.equal(screen.sample,0);assert.equal(actorsClosed,modelOpens);assert.equal(modelsClosed,modelOpens);
key('down');assert.equal(screen.line0,'STACKCHAN');assert(screen.line1.endsWith('2/2'));
badModel=true;key('accept');assert.equal(screen.foot,'3D MODEL ERROR');badModel=false;
beginError='LIMIT_EXCEEDED';key('accept');assert.equal(screen.foot,'3D DRAW ERROR');
key('accept');assert.equal(screen.sample,1);assert(screen.head.includes('STACKCHAN'));
assert.equal(openedAsset,'assets:/stackchan.aynm');assert(cameraX>homeX);
hooks.suspend();hooks.resume();assert.equal(screen.sample,0);assert.equal(screen.line0,'STACKCHAN');
key('accept');assert.equal(screen.sample,1);assert.equal(openedAsset,'assets:/stackchan.aynm');
key('accept');key('up');key('accept');assert.equal(openedAsset,'assets:/cardputer-adv.aynm');
assert.equal(mounts,1);assert.equal(meshResources,1);
hooks.stop();assert(inputClosed&&framesClosed);assert.equal(actorsClosed,modelOpens);assert.equal(modelsClosed,modelOpens);assert.equal(foxCloses,foxOpens);
missingFox=true;
load('companion.js');ctx.frame();
assert.equal(screen.petLive,true,'a firmware without the private track starts with a bundled character');
assert(screen.head.includes('OWL'));assert.match(characterAsset,/owl/);
hooks.stop();assert.equal(foxCloses,foxOpens);
console.log('PASS: Companion character switching, crop, motion and expression, CAD controls and lifecycle');
