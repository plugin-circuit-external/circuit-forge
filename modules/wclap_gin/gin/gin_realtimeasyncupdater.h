#pragma once

/** In place of Gin's, which wakes a thread of its own from the audio thread. Triggering only sets a flag here. In the editor a
    timer looks at the flags; nothing in the module listens to a parameter. */
class RealtimeAsyncUpdater
{
public:
    RealtimeAsyncUpdater()
    {
       #if ! GIN_HEADLESS
        timer->updaters.add (this);
       #endif
    }

    virtual ~RealtimeAsyncUpdater()
    {
       #if ! GIN_HEADLESS
        timer->updaters.removeFirstMatchingValue (this);
       #endif
    }

    void triggerAsyncUpdate()               { triggered.store (true, std::memory_order_relaxed); }
    void cancelPendingUpdate() noexcept     { triggered.store (false, std::memory_order_relaxed); }
    bool isUpdatePending() const noexcept   { return triggered.load (std::memory_order_relaxed); }

    void handleUpdateNowIfNeeded()
    {
        if (triggered.exchange (false, std::memory_order_relaxed))
            handleAsyncUpdate();
    }

    virtual void handleAsyncUpdate() = 0;

private:
   #if ! GIN_HEADLESS
    struct Updates : private juce::Timer
    {
        Updates() { startTimerHz (60); }

        void timerCallback() override
        {
            for (int i = updaters.size(); --i >= 0;)
                if (i < updaters.size())
                    updaters.getUnchecked (i)->handleUpdateNowIfNeeded();
        }

        juce::Array<RealtimeAsyncUpdater*> updaters;
    };

    juce::SharedResourcePointer<Updates> timer;
   #endif
    std::atomic<bool> triggered { false };

    JUCE_DECLARE_NON_COPYABLE (RealtimeAsyncUpdater)
};
