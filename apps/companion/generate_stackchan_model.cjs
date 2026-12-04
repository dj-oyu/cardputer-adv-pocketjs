'use strict';

const {createHash} = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const {MeshoptSimplifier, MeshoptClusterizer} = require('meshoptimizer');
const {compile} = require('../../tools/ayatsuri/model/pack_model.cjs');
const {readStl, reducedMesh, addSurface, pose} = require('./generate_ayatsuri_model.cjs');

// The official STLs are in the same Y/Z coordinates and laid out along X.
// Centers put the housings back on their shared assembly axis.
const parts = [
  {file:'StackChan-MainBody.stl', centerX:475.732, name:'housing', triangles:198, color:0xded9,
    sha256:'5495cd313847c2c135fa0309ee64747b93794e3d464a08e76d518b73b13a3107'},
  {file:'StackChan-Base.stl', centerX:106.732, name:'base', triangles:112, color:0x8495,
    sha256:'46990c8941eca02082eca9b11b7dfdefd03d435142c52daee3dc95e1196271c8'},
  {file:'StackChan-ServoBody.stl', centerX:229.732, name:'servo', triangles:56, color:0x630e,
    sha256:'c21e35ad812b71aa44933055d3873090ae8c184479edf8e66e1fe595df598e1b'},
];

function load(directory, file, sha256) {
  const stl = fs.readFileSync(path.join(directory, file));
  if (createHash('sha256').update(stl).digest('hex') !== sha256) {
    throw Error('Unexpected revision of ' + file);
  }
  return stl;
}

function addDisplay(nodes, directory) {
  const stl = load(directory, 'CoreS3.stl',
    'e113f76db8d829b8737cfcc79c1835fa98274a9fc828ef5df5173b1c9c58e585');
  // Use the display side of the centered assembly, beside the exploded copies.
  const {points, faces} = readStl(stl, triangle =>
    triangle.every(([x,y,z]) => Math.abs(x) <= 27000 && y >= 5700 && Math.abs(z) <= 27000));
  const toView = ([x,y,z]) => [-.71*x, .71*(1.85-9.3-z), .71*(27.8+y-11.2)];
  addSurface(nodes, 'display-rim', 0x6b91, reducedMesh(faces, points, 48, .2), toView);

  // The glass has a broad, flat backing at Y=9.7 in the CAD. Simplify its extent to a quad.
  const glass = faces.filter(face => face.every(i => points[i][1] === 9.7)).flat().map(i => points[i]);
  if (!glass.length) throw Error('Missing CoreS3 display plane');
  const x = Math.max(...glass.map(p => Math.abs(p[0])));
  const z = Math.max(...glass.map(p => Math.abs(p[2])));
  const y = 9.71;
  addSurface(nodes, 'display-glass', 0x21ce,
    {vertices:[[-x,y,-z],[-x,y,z],[x,y,z],[x,y,-z]], indices:[0,1,2,0,2,3]}, toView);
}

async function main() {
  const [directory, option] = process.argv.slice(2);
  if (!directory || (option && option !== '--check')) {
    throw Error('Usage: node generate_stackchan_model.cjs <STL directory> [--check]');
  }
  await Promise.all([MeshoptSimplifier.ready, MeshoptClusterizer.ready]);
  const nodes = [{index:0, name:'root', parent:-1, enabled:true, kind:'group', pose}];
  for (const part of parts) {
    const stl = load(directory, part.file, part.sha256);
    const {points, faces} = readStl(stl);
    addSurface(nodes, part.name, part.color, reducedMesh(faces, points, part.triangles, .2),
      ([x,y,z]) => [.71*(x-part.centerX), .71*(1.85-z), .71*(-324.5-y)]);
  }
  addDisplay(nodes, directory);
  const data = compile({schema:'ayatsuri-native-model-design-v1', nodes});
  if (nodes.length > 15 || data.length > 22 * 1024) throw Error('StackChan exceeds the asset budget');
  const assetDir = process.env.COMPANION_ASSET_DIR;
  if (!assetDir) throw Error('Set COMPANION_ASSET_DIR to the model repository’s companion-models directory');
  const output = path.join(assetDir, 'stackchan.aynm');
  if (option) {
    if (!data.equals(fs.readFileSync(output))) throw Error('Stale stackchan.aynm');
  } else fs.writeFileSync(output, data);
  console.log(data.length, 'bytes');
}

main().catch(error => {console.error(error.message); process.exitCode=1;});
