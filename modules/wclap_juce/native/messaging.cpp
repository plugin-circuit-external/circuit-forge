/*
    wclap_juce: JUCE's message queue for wasm.

    Any thread may post, the audio thread included, so posting takes no lock and allocates nothing: messages go
    through a fixed ring of atomic slots (Vyukov's bounded queue). A full ring refuses the message, and
    MessageManager reports that to the caller. One thread drains it: the main thread of a DSP module (plugin.cpp) or an editor's frame callback.

    Included at the end of juce_events_wclap.cpp, inside the juce_events translation unit.
*/

namespace juce
{

class WclapMessageQueue
{
public:
    static WclapMessageQueue& get()
    {
        static WclapMessageQueue instance;
        return instance;
    }

    WclapMessageQueue()
    {
        for (size_t i = 0; i < slots.size(); ++i)
            slots[i].sequence.store (i, std::memory_order_relaxed);
    }

    bool post (MessageManager::MessageBase* message) noexcept
    {
        auto position = tail.load (std::memory_order_relaxed);

        for (;;)
        {
            auto& slot = slots[position % slots.size()];
            const auto difference = (std::ptrdiff_t) slot.sequence.load (std::memory_order_acquire) - (std::ptrdiff_t) position;

            if (difference < 0)
                return false; // full

            if (difference == 0 && tail.compare_exchange_weak (position, position + 1, std::memory_order_relaxed))
            {
                slot.message = message;
                slot.sequence.store (position + 1, std::memory_order_release);

                return true;
            }

            if (difference > 0)
                position = tail.load (std::memory_order_relaxed);
        }
    }

    // Returns false if the queue was empty.
    bool dispatchNext()
    {
        MessageManager::MessageBase::Ptr message;

        if (! pop (message))
            return false;

        JUCE_TRY
        {
            message->messageCallback();
        }
        JUCE_CATCH_EXCEPTION

        return true;
    }

    // Dispatches what is queued now. Messages posted by these callbacks wait for the next call, so a message that
    // keeps re-posting itself cannot hang the caller.
    int dispatchPending()
    {
        auto count = tail.load (std::memory_order_acquire) - head;
        int dispatched = 0;

        while (count-- > 0 && dispatchNext())
            ++dispatched;

        return dispatched;
    }

    void clear()
    {
        MessageManager::MessageBase::Ptr message;

        while (pop (message))
            message = nullptr;
    }

    // Ever posted, for any thread: a changed number means there is something to dispatch.
    int getNumPosted() const noexcept { return (int) tail.load (std::memory_order_acquire); }

private:
    struct Slot
    {
        std::atomic<size_t> sequence { 0 };
        MessageManager::MessageBase* message = nullptr;
    };

    bool pop (MessageManager::MessageBase::Ptr& message)
    {
        auto& slot = slots[head % slots.size()];

        if (slot.sequence.load (std::memory_order_acquire) != head + 1)
            return false;

        message = slot.message;
        slot.message->decReferenceCount(); // the reference taken when posting
        slot.sequence.store (head + slots.size(), std::memory_order_release);
        ++head;
        return true;
    }

    std::array<Slot, 4096> slots;
    std::atomic<size_t> tail { 0 };
    size_t head = 0; // the draining thread's
};

void MessageManager::doPlatformSpecificInitialisation() {}
void MessageManager::doPlatformSpecificShutdown() { WclapMessageQueue::get().clear(); }

bool MessageManager::postMessageToSystemQueue (MessageManager::MessageBase* const message)
{
    message->incReferenceCount();

    if (WclapMessageQueue::get().post (message))
        return true;

    message->decReferenceCountWithoutDeleting();
    return false;
}

void MessageManager::broadcastMessage (const String&) {}

namespace detail
{
bool dispatchNextMessageOnSystemQueue (bool)
{
    // Never blocks: waiting for messages would freeze the host's main thread or the page.
    return WclapMessageQueue::get().dispatchNext();
}
} // namespace detail

namespace webclap
{
    int dispatchPendingMessages() { return WclapMessageQueue::get().dispatchPending(); }
    int getNumPostedMessages() { return WclapMessageQueue::get().getNumPosted(); }
}

} // namespace juce
