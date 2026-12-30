/*
 * Copyright 2022-2026 openDAQ d.o.o.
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
#include <opendaq/time_reader.h>
#include <ref_fb_module/common.h>

#include "SFML/Graphics.hpp"
#include "SFML/Window.hpp"

#include <memory>
#include <string>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace VideoPlayer
{

// Shows the newest image of a binary signal, whose unit names the format, in a window with the image's time
class VideoPlayerFbImpl final : public PacketSinkFb<>
{
public:
    explicit VideoPlayerFbImpl(const FbArgs& args);

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo);

private:
    void configure(PacketSinkSetup& setup) override;
    void receive(const PacketInput& input, const DataPacketPtr& packet) override;

    void openWindow();
    bool drawFrame();
    void draw(const DataPacketPtr& packet);
    void closeWindow();
    std::string timeOf(const DataPacketPtr& packet);

    // Guarded by the block's lock
    DataPacketPtr newest;  // not drawn yet
    bool open = false;
    bool openedOnce = false;

    // Used only on the main loop
    TimeReaderBase timeReader;
    std::unique_ptr<sf::RenderWindow> window;
    sf::Texture texture;
    sf::Sprite sprite;
    sf::Font font;
    sf::Text timestampText;
};

}

END_NAMESPACE_REF_FB_MODULE
