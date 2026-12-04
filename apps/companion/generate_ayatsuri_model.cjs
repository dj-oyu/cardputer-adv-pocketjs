'use strict';

const {createHash} = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const {MeshoptSimplifier, MeshoptClusterizer} = require('meshoptimizer');
const {compile} = require('../../tools/ayatsuri/model/pack_model.cjs');

const sourceHash = '50c2b2a72694dd7461125489d99a2f863630bb0c224f86f98f95dda15ae45c00';
const pose = [0, 0, 0, 0, 0, 0, 1, 1, 1];

function readStl(stl, keep = () => true) {
  if (stl.length < 84 || stl.length !== 84 + 50 * stl.readUInt32LE(80)) {
    throw Error('Expected a binary STL');
  }
  const points = [], faces = [], vertices = new Map();
  for (let start = 84; start < stl.length; start += 50) {
    const triangle = Array.from({length: 3}, (_, corner) => {
      const offset = start + 12 + corner * 12;
      return Array.from({length: 3}, (_, axis) => Math.round(stl.readFloatLE(offset + axis * 4) * 1000));
    });
    if (!keep(triangle)) continue;
    const indices = triangle.map(point => {
      const key = point.join(',');
      if (!vertices.has(key)) {
        vertices.set(key, points.length);
        points.push(point.map(value => value / 1000));
      }
      return vertices.get(key);
    });
    faces.push(indices);
  }
  return {points, faces};
}

function components(faces, pointCount) {
  const parents = Array.from({length: pointCount}, (_, i) => i);
  function root(i) {
    while (parents[i] !== i) {
      parents[i] = parents[parents[i]];
      i = parents[i];
    }
    return i;
  }
  for (const [a, b, c] of faces) {
    parents[root(b)] = root(a);
    parents[root(c)] = root(a);
  }
  const groups = new Map();
  for (const triangle of faces) {
    const id = root(triangle[0]);
    if (!groups.has(id)) groups.set(id, []);
    groups.get(id).push(triangle);
  }
  return [...groups.values()];
}

function keycaps(keyboard, points) {
  const tops = keyboard.filter(face => face.every(i => points[i][2] === 8));
  const keys = components(tops, points.length);
  if (keys.length !== 56) throw Error('Expected the 56 keycap tops from the official STL');
  const vertices = [], indices = [];
  for (const key of keys) {
    const corners = [...new Set(key.flat())].map(i => points[i]);
    const x = corners.map(p => p[0]), y = corners.map(p => p[1]);
    const x0 = Math.min(...x), x1 = Math.max(...x), y0 = Math.min(...y), y1 = Math.max(...y);
    const i = vertices.length;
    vertices.push([x0,y0,8], [x1,y0,8], [x1,y1,8], [x0,y1,8]);
    indices.push(i,i+1,i+2, i,i+2,i+3);
  }
  return {vertices, indices};
}

function bounds(faces, points) {
  const min = [Infinity, Infinity, Infinity], max = [-Infinity, -Infinity, -Infinity];
  for (const face of faces) for (const vertex of face) {
    const point = points[vertex];
    for (let axis = 0; axis < 3; axis++) {
      min[axis] = Math.min(min[axis], point[axis]);
      max[axis] = Math.max(max[axis], point[axis]);
    }
  }
  return {min, max};
}

function atHeight(faces, points, height) {
  return faces.filter(face => face.every(i => points[i][2] === height));
}

function caseSection({min:[x0,y0], max:[x1,y1]}, bottom, top, corner) {
  const outline = [[x0+corner,y0],[x1-corner,y0],[x1,y0+corner],[x1,y1-corner],
    [x1-corner,y1],[x0+corner,y1],[x0,y1-corner],[x0,y0+corner]];
  const vertices = [], indices = [];
  for (const z of [top,bottom]) for (const [x,y] of outline) vertices.push([x,y,z]);
  for (let i = 1; i < 7; i++) indices.push(0,i,i+1, 8,9+i,8+i);
  for (let i = 0; i < 8; i++) {
    const j = (i+1)%8;
    indices.push(i,8+i,8+j, i,8+j,j);
  }
  return {vertices, indices};
}

function reducedMesh(faces, points, limit, error) {
  const ids = [...new Set(faces.flat())];
  const index = new Map(ids.map((id, i) => [id, i]));
  const vertices = ids.map(id => points[id]);
  const original = Uint32Array.from(faces.filter(face => new Set(face).size === 3).flat(), id => index.get(id));
  const positions = Float32Array.from(vertices.flat());
  let [indices] = MeshoptSimplifier.simplify(original, positions, 3, limit * 3, .09, ['Prune', 'Permissive']);
  if (indices.length > (limit + 4) * 3) {
    [indices] = MeshoptSimplifier.simplifySloppy(original, positions, 3, null, limit * 3, error);
  }
  return {vertices, indices};
}

function cardputerPosition([x, y, z]) {
  // CAD is left-right along Y, bottom-top along -X and front along Z.
  return [.87*y, .87*x, .87*z];
}

// Both CAD-to-view transforms reflect the input axes, reversing face winding.
function addSurface(nodes, name, albedo, {vertices, indices}, toView = cardputerPosition) {
  const positions = Float32Array.from(vertices.flatMap(toView));
  const faces = [];
  const normals = new Float64Array(positions.length);
  for (let t = 0; t < indices.length; t += 3) {
    const [a, b, c] = [indices[t], indices[t + 2], indices[t + 1]];
    const u = [0,1,2].map(i => positions[b*3+i] - positions[a*3+i]);
    const v = [0,1,2].map(i => positions[c*3+i] - positions[a*3+i]);
    const n = [u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]];
    if (Math.hypot(...n) < 1e-6) continue;
    faces.push(a,b,c);
    for (const vertex of [a,b,c]) for (let axis = 0; axis < 3; axis++) normals[vertex*3+axis] += n[axis];
  }

  const buffers = MeshoptClusterizer.buildMeshlets(Uint32Array.from(faces), positions, 3, 32, 64);
  for (let i = 0; i < buffers.meshletCount; i++) {
    const part = MeshoptClusterizer.extractMeshlet(buffers, i);
    const xyz = [], unitNormals = [];
    for (const vertex of part.vertices) {
      xyz.push(...positions.subarray(vertex*3, vertex*3+3));
      const n = normals.subarray(vertex*3, vertex*3+3), length = Math.hypot(...n);
      unitNormals.push(...(length ? n.map(value => value / length) : [0,0,1]));
    }
    nodes.push({index:nodes.length, name:name+'-'+i, parent:0, enabled:true, kind:'gouraudMesh', pose,
      material:[.55,.45,0,4,0,0,0,0,0,0,0], color:0, thickness:1, opacity:1, edgeSoftness:0,
      mesh:{vertices:xyz, normals:unitNormals, indices:Array.from(part.triangles),
        mask:Array(part.vertices.length).fill(-1), albedoA:albedo, albedoB:albedo, thickness:255}});
  }
  console.log(name, faces.length / 3, 'triangles,', buffers.meshletCount, 'patches');
}

async function main() {
  const [input, option] = process.argv.slice(2);
  if (!input || (option && option !== '--check')) throw Error('Usage: node generate_ayatsuri_model.cjs Cardputer-Adv.stl [--check]');
  const assetDir = process.env.COMPANION_ASSET_DIR;
  if (!assetDir) throw Error('Set COMPANION_ASSET_DIR to the model repository’s companion-models directory');
  const output = path.join(assetDir, 'cardputer_adv.aynm');
  const stl = fs.readFileSync(input);
  if (createHash('sha256').update(stl).digest('hex') !== sourceHash) throw Error('Unexpected Cardputer ADV STL revision');
  await Promise.all([MeshoptSimplifier.ready, MeshoptClusterizer.ready]);

  // The official STL places a disassembled copy of each part beside the assembled device.
  const {points, faces} = readStl(stl, triangle => triangle.every(point => Math.abs(point[1]) < 45000));
  const parts = new Map(components(faces, points.length).map(part => [part.length, part]));
  if (parts.size !== 6) throw Error('Unexpected assembly layout');
  const nodes = [{index:0, name:'root', parent:-1, enabled:true, kind:'group', pose}];
  const upper = parts.get(17928);
  const back = parts.get(5600);
  const screen = parts.get(4206);
  addSurface(nodes, 'keyboard', 0xdedb, keycaps(parts.get(39168), points));

  // Close the broad planes at their CAD heights. Keep the separately reduced
  // underside, which carries the contours of the battery case.
  const deck = bounds(atHeight(upper, points, 0), points);
  addSurface(nodes, 'deck', 0x6370, caseSection(deck, -1.04, 7, 1.1));
  const bezel = bounds(atHeight(upper, points, 10.6), points);
  addSurface(nodes, 'bezel', 0x9cf6, caseSection(bezel, 6.98, 10.6, .7));
  const glass = bounds(atHeight(screen, points, 10.676), points);
  addSurface(nodes, 'glass', 0x2271, caseSection(glass, 10.59, 10.676, .4));
  addSurface(nodes, 'back-shell', 0x526d, reducedMesh(back, points, 70, .2));
  const data = compile({schema:'ayatsuri-native-model-design-v1', nodes});
  if (nodes.length > 24 || data.length > 22 * 1024) throw Error('Cardputer model exceeds the asset budget');
  if (option) {
    if (!data.equals(fs.readFileSync(output))) throw Error('Stale cardputer_adv.aynm');
  } else fs.writeFileSync(output, data);
  console.log(data.length, 'bytes');
}

if (require.main === module) main().catch(error => {console.error(error.message); process.exitCode = 1;});
module.exports = {readStl, reducedMesh, addSurface, pose};
