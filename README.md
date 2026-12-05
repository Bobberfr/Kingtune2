# KING TUNE (the I is a crown)

Hard, noticeable autotune for FL Studio. Black / white / red, big crown in the middle.

## Controls
- **RETUNE** - how fast the voice snaps to the note. 0 ms = instant, robotic, full Che-style snap. Raise it for a more natural slide.
- **AMOUNT** - how much of the correction is applied (100% = fully on the note).
- **KEY / SCALE** - fills the keyboard with the notes of that scale.
- **Keyboard** - click any key to turn that note on/off (red = allowed). The note you are being tuned to lights up bright red with a white outline.
- The crown glows harder the more correction is happening; the red arc on the ring shows which way it is pulling you.

## Get the plugin (no coding): GitHub builds it for you
1. Make a free GitHub account, create a new repository, and upload everything in this folder (keep the `.github` folder).
2. Open the **Actions** tab, wait for "Build King Tune" to finish (about 5-10 min), open the run, download **KingTune-VST3**.
3. Unzip it and copy the **King Tune.vst3** folder into `C:\Program Files\Common Files\VST3\`.
4. FL Studio: Options > Manage plugins > Find installed plugins. Then load **King Tune** on a mixer insert, vocal in, done.

## Or build it yourself (Windows)
Install Visual Studio 2022 (Desktop development with C++) and CMake, then in this folder:
    cmake -B build
    cmake --build build --config Release --target KingTune_VST3
The plugin ends up in `build/KingTune_artefacts/Release/VST3/`.
The `_Standalone` target gives you a little app to test with a mic.

## DSP self-test (no JUCE needed)
    g++ -O2 -std=c++17 tests/test_dsp.cpp -o test_dsp && ./test_dsp
