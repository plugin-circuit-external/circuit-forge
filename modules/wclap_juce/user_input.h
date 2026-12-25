#pragma once

#include <functional>

namespace juce::webclap
{
    /** Called before the windows get a mouse button, a wheel movement or a key. The ProcessorBridge listens: what changes
        from then on comes from the user, not from the state it has just loaded. A page whose controls aren't JUCE's calls it itself. */
    inline std::function<void()> onUserInput;

    inline void reportUserInput()
    {
        if (onUserInput)
            onUserInput();
    }
}
