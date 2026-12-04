'use strict';

globalThis.openCompanionSample = function (shiki, {asset, startYaw}) {
  const model = kobako.ayatsuri.modelOpen(asset);
  let actor;
  try {
    actor = model.instance();
    const camera = new Float32Array([0,0,400, 0,0,0, 1.62,120,63]);
    const light = new Float32Array([-1,-.65,.75, 1,1,1]);
    const keys = kobako.input.keys;
    const radians = Math.PI / 180;
    const presets = [[0,0],[75,15],[180,15]];
    let yaw = startYaw, pitch = 15, preset = 0, spinning = false, dirty = true;

    function action(name) {
      if (name === 'left') yaw = (yaw + 345) % 360;
      else if (name === 'right') yaw = (yaw + 15) % 360;
      else if (name === 'up') pitch = Math.min(75, pitch + 15);
      else if (name === 'down') pitch = Math.max(-75, pitch - 15);
      else return;
      dirty = true;
    }

    function frame(deltaMs) {
      const toggleSpin = keys.pressed('space');
      if (toggleSpin) spinning = !spinning;
      if (keys.pressed('l')) { light[0] = -light[0]; dirty = true; }
      if (keys.pressed('j')) {
        const view = presets[preset];
        yaw = view[0];
        pitch = view[1];
        preset = (preset + 1) % presets.length;
        spinning = false;
        dirty = true;
      }
      if (keys.pressed('r')) {
        yaw = startYaw;
        pitch = 15;
        preset = 0;
        light[0] = -1;
        spinning = false;
        dirty = true;
      }
      if (spinning && !toggleSpin && deltaMs > 0) {
        // 36 degrees per second. Limit the step after a stalled frame.
        yaw = (yaw + Math.min(deltaMs, 90) * .036) % 360;
        dirty = true;
      }
      if (dirty) {
        const horizontal = 400 * Math.cos(pitch * radians);
        camera[0] = horizontal * Math.sin(yaw * radians);
        camera[1] = -400 * Math.sin(pitch * radians);
        camera[2] = horizontal * Math.cos(yaw * radians);
        // Both bundled models are checked against this packet budget.
        shiki.beginMeshFrame(0x0882, 5120, 800000, 8);
        actor.evaluate(camera, light);
        actor.submit();
        shiki.commit();
        dirty = false;
      }
      return spinning ? 'SPIN' : 'STILL';
    }

    return {action, frame, close() { actor.dispose(); model.dispose(); }};
  } catch (error) {
    if (actor) actor.dispose();
    model.dispose();
    throw error;
  }
};
