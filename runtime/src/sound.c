// sound.c - implementation of iigs/sound.h.  Thin wrappers around
// the SoundManager toolset.  See header for what's intentionally not
// here.
#include "iigs/sound.h"
#include "iigs/toolbox.h"


void iigsBeep(void) {
    SysBeep();
}


void iigsPlayDocSample(uint8_t docPage, uint8_t pages,
                       uint8_t pitch, uint8_t volume, uint8_t channel) {
    static IigsSoundParmT parm;
    parm.waveStart  = docPage;
    parm.waveSize   = pages;
    parm.freqOffset = 0;
    parm.volume     = volume;
    parm.channel    = channel;
    // FFStartSound's arg0 packs (pitch << 8) | volume.
    FFStartSound((uint16_t)((uint16_t)pitch << 8) | (uint16_t)volume, &parm);
}


void iigsSoundStop(uint8_t generator) {
    FFStopSound((uint16_t)generator);
}


void iigsSoundWait(void) {
    while (FFSoundDoneStatus(0) == 0) {
        // spin until generator 0 reports idle
    }
}
