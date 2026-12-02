'use strict';

globalThis.openCompanionSample = function (shiki, modelBytes) {
  const model = pocket.ayatsuri.modelOpen(modelBytes());
  let actor;
  try {
    const head = model.node('head');
    const mask = new Uint8Array(model.count);
    const poses = new Float32Array(model.count * 9);
    const colors = new Uint32Array(model.count);
    const opacity = new Float64Array(model.count);
    const camera = new Float32Array([0,0,400, 0,0,0, 1.62,120,63]);
    const light = new Float32Array([-1,-.65,.75, 1,1,1]);
    const keys = pocket.input.keys;
    const rad = Math.PI / 180;
    actor = model.instance();
    let yaw = 0, pitch = 15, time = 0, playing = true, dirty = true;

    function action(name) {
      if (name === 'left') yaw = (yaw + 345) % 360;
      if (name === 'right') yaw = (yaw + 15) % 360;
      if (name === 'up') pitch = Math.min(45, pitch + 15);
      if (name === 'down') pitch = Math.max(-45, pitch - 15);
      dirty = true;
    }

    function frame(deltaMs) {
      if (playing) { time = (time + deltaMs) % 2400; dirty = true; }
      if (keys.pressed('space')) playing = !playing;
      if (keys.pressed('l')) { light[0] = -light[0]; dirty = true; }
      if (keys.pressed('j')) {
        time = time < 600 ? 600 : time < 1800 ? 1800 : 0;
        playing = false;
        dirty = true;
      }
      if (keys.pressed('r')) {
        yaw = time = 0;
        pitch = 15;
        light[0] = -1;
        playing = dirty = true;
      }
      if (dirty) {
        const angle = time < 600 ? time / 20 : time < 1800 ? (1200 - time) / 20 : (time - 2400) / 20;
        const horizontal = 400 * Math.cos(pitch * rad);
        camera[0] = horizontal * Math.sin(yaw * rad);
        camera[1] = -400 * Math.sin(pitch * rad);
        camera[2] = horizontal * Math.cos(yaw * rad);
        mask[head] = 2;
        poses[head * 9 + 4] = angle * rad;
        actor.targets(mask, poses, colors, opacity);
        actor.evaluate(camera, light);
        shiki.beginMeshFrame(0x0882, 4096, 200000, 1);
        actor.submit();
        shiki.commit();
        dirty = false;
      }
      return playing ? 'PLAYING' : 'PAUSED';
    }

    return {action, frame, close() { actor.dispose(); model.dispose(); }};
  } catch (error) {
    if (actor) actor.dispose();
    model.dispose();
    throw error;
  }
};
