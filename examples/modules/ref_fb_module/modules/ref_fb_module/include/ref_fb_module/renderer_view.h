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
#include <opendaq/data_packet_ptr.h>
#include <opendaq/signal_ptr.h>
#include <ref_fb_module/common.h>
#include <ref_fb_module/polyline.h>
#include <ref_fb_module/renderer_settings.h>

#if defined(_MSC_VER)
    #pragma warning(push)
    #pragma warning(disable : 4242)
#endif

#include "SFML/Graphics.hpp"
#include "SFML/Window.hpp"

#if defined(_MSC_VER)
    #pragma warning(pop)
#endif

#include <memory>
#include <string>
#include <vector>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Renderer
{

// One packet with the times of its samples, in domain units from the trace's base
struct Chunk
{
    DataPacketPtr packet;
    double start = 0;
    double step = 0;
    std::vector<double> times;  // only when the domain is not linear; replaces start and step
    bool joins = false;         // no gap to the chunk before

    double timeOf(SizeT i) const { return times.empty() ? start + step * static_cast<double>(i) : times[i]; }
};

using ChunkPtr = std::shared_ptr<const Chunk>;

// What one input shows in one frame
struct TraceFrame
{
    SizeT index = 0;
    SignalPtr signal;
    std::string caption;
    double low = 0;
    double high = 1;
    double base = 0;   // seconds since the epoch, or domain units when there is no origin
    double end = 0;    // of the newest sample, from the base
    bool hasOrigin = false;
    DimensionPtr dimension;  // assigned when every sample is an array: its elements are drawn over the labels
    std::vector<ChunkPtr> chunks;
};

struct Frame
{
    RendererSettings settings;
    bool sharedX = false;
    std::vector<TraceFrame> traces;
};

// The window. Used on the thread that created it, which also has to destroy it
class RendererView
{
public:
    explicit RendererView(int resolution);
    ~RendererView();

    bool closedByUser();
    void draw(const Frame& frame);

private:
    struct Plot
    {
        sf::Vector2f topLeft;
        sf::Vector2f bottomRight;
        double low = 0;
        double high = 1;

        float width() const { return bottomRight.x - topLeft.x; }
        float height() const { return bottomRight.y - topLeft.y; }
        float yOf(double value) const;
    };

    void resize(int resolution);
    Plot plotOf(const Frame& frame, SizeT trace) const;
    void drawGrid(const Frame& frame, const Plot& plot, const std::vector<std::string>& labels, bool drawLabels);
    void drawSamples(const Frame& frame, const TraceFrame& trace, const Plot& plot, double end, SizeT row);
    void drawElements(const Frame& frame, const TraceFrame& trace, const Plot& plot, SizeT row);
    void drawLastValue(const Frame& frame, const TraceFrame& trace, const Plot& plot, double value, SizeT row);
    void drawTitles(const Frame& frame, const Plot& plot, SizeT trace);
    void drawLine(const Frame& frame, const sf::Color& color, LineStyle style, sf::Vector2f from, sf::Vector2f to);
    sf::Text makeText(const std::string& text, const sf::Color& color) const;

    sf::Font font;
    sf::RenderWindow window;
    int shownResolution;
};

}

END_NAMESPACE_REF_FB_MODULE
