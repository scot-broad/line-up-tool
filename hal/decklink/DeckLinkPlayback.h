// DeckLink implementation of scheduled 1080i50 playback with timestamped 16-channel audio.
#pragma once

#include "hal/IPlaybackDevice.h"

#include <memory>

namespace avsync::hal::decklink {

class DeckLinkPlayback final : public IPlaybackDevice {
public:
    explicit DeckLinkPlayback(int deviceIndex = 0);
    ~DeckLinkPlayback() override;

    bool start(IPlaybackSource& source, std::string& error) override;
    void stop() override;
    PlaybackStats stats() const override;
    std::string name() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace avsync::hal::decklink
