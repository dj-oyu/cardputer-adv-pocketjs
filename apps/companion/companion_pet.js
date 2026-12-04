'use strict';

globalThis.openCompanionPet = function (character) {
  const ayatsuri=kobako.ayatsuri;
  const image=ayatsuri.trackOpen(character.asset);
  const loopLength=image.poses-image.loopStart;
  let elapsed=0,previous=-1,previousBust=false,expression=-1,expires=0;
  return {
    image,
    react(direction) {
      expression=direction>0 ? 0 : 2;
      expires=elapsed+620;
    },
    frame(deltaMs,bust) {
      elapsed+=Math.max(0,deltaMs);
      const pose=elapsed<expires ? expression :
        image.loopStart+Math.floor(elapsed/image.periodMs)%loopLength;
      if(pose===previous&&bust===previousBust)return false;
      if(!(bust?ayatsuri.trackFrame(pose,...character.bust):ayatsuri.trackFrame(pose)))return false;
      previous=pose;previousBust=bust;
      return true;
    },
    close(){ayatsuri.trackClose();}
  };
};
