#pragma once

#include <juce_core/juce_core.h>

namespace ce::runtime
{
// What a game says about its own loading screen (the game document's <LoadingScreen .../> element, stored in the
// project's engine/games.xml). The Engine owns the screen; the game supplies art, logo, text and bar settings.
// Image fields are game asset references resolved the way the game's UI images are (under the game's asset root, for
// example "ui/loading/background.png"). Colours are RRGGBB hex.
struct LoadingScreenSettings
{
    bool enabled = true;
    juce::String background;      // full-window artwork; empty = plain backdrop colour only
    juce::String logo;            // logo image drawn over the artwork; empty = the title text below is used instead
    juce::String title;           // wordmark text shown when there is no logo image (empty = nothing)
    juce::String status = "Loading...";
    juce::String fit = "contain"; // "contain": the whole artwork, aspect ratio kept, bars in the backdrop colour
                                  // "cover":   fills the window, aspect ratio kept, overflow cropped
    bool showProgress = true;
    bool showPercent = true;
    float logoWidth = 0.34f;      // of the artwork's width on screen, 0.05..0.9
    float logoTop = 0.10f;        // top of the logo, as a fraction of the artwork's height, 0..0.8
    juce::String backdropColour = "0b0e12";
    juce::String accentColour = "f2b84b";   // progress bar fill
    juce::String textColour = "f4efe6";
    // How long the headset may take to answer before the game falls back to the desktop (seconds, 1..120).
    // Not a loading-screen look setting, but it lives with the startup presentation a game configures.
    float headsetTimeoutSeconds = 8.0f;
};
} // namespace ce::runtime
