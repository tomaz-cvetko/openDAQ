/*
 * Copyright 2022-2025 openDAQ d.o.o.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once
#include <opendaq/packet_sink_fb_impl.h>
#include <ref_fb_module/common.h>
#include <ref_fb_module/renderer_settings.h>
#include <ref_fb_module/renderer_view.h>

#include <atomic>
#include <deque>
#include <optional>
#include <thread>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Renderer
{

// Draws the newest samples of every input over time, or the elements of the newest array, in a window of its own
class RendererFbImpl final : public PacketSinkFb<RendererSettings>
{
public:
    explicit RendererFbImpl(const FbArgs& args, const PropertyObjectPtr& config);
    ~RendererFbImpl() override;

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo);

protected:
    void removed() override;

private:
    // The history of one input
    struct Trace
    {
        InputPortConfigPtr port;
        SignalPtr signal;
        DataDescriptorPtr descriptor;
        DataDescriptorPtr domainDescriptor;

        double unitsPerTick = 1;
        std::optional<double> origin;  // seconds since the epoch
        std::string unit;

        bool started = false;
        double base = 0;
        Int firstTick = 0;     // the ticks of integer domains are exact relative to it
        double firstValue = 0; // the same for floating-point domains
        Int nextTick = 0;

        std::deque<ChunkPtr> chunks;
        std::deque<ChunkPtr> arrivedWhileFrozen;
    };

    void configure(PacketSinkSetup& setup) override;
    void receive(const PacketInput& input, const DataPacketPtr& packet) override;

    Trace makeTrace(PacketSinkSetup& setup, const PacketInput& input);
    std::string reasonAgainstSharedX() const;
    ChunkPtr makeChunk(Trace& trace, const DataPacketPtr& packet) const;
    void dropOld(std::deque<ChunkPtr>& chunks, bool isArray) const;

    void openWindow();
    void windowClosed(const std::string& error = "");
    void runOnThread();
    void runOnMainLoop();
    void drawFrame(RendererView& view);
    Frame makeFrame();

    bool useMainLoop = false;
    std::thread renderThread;
    std::atomic<bool> stopping{false};

    // Guarded by the block's lock
    bool open = false;
    bool sharedX = false;
    std::vector<Trace> traces;
};

}

END_NAMESPACE_REF_FB_MODULE
