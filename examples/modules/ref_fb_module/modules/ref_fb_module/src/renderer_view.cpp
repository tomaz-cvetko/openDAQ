#include <date/date.h>
#include <ref_fb_module/arial.ttf.h>
#include <ref_fb_module/renderer_view.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <limits>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Renderer
{

static constexpr unsigned TextSize = 16;
static constexpr float LeftMargin = 75.0f;
static constexpr float RightMargin = 25.0f;
static constexpr float TextMargin = 40.0f;  // above a plot for its title, below it for the labels
static constexpr SizeT TimeLabels = 5;
static constexpr SizeT ValueLabels = 5;
static constexpr SizeT MaxElementLabels = 11;

static const sf::Color AxisColor(150, 150, 150);

static sf::Vector2u sizeOf(int resolution)
{
    static constexpr std::array<std::array<unsigned, 2>, 6> sizes{
        {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1920, 1080}, {2560, 1440}}};
    const auto& size = sizes.at(static_cast<SizeT>(resolution));
    return {size[0], size[1]};
}

static sf::Color colorOf(SizeT index)
{
    static const std::array colors{
        sf::Color::Red, sf::Color::Yellow, sf::Color::Green, sf::Color::Magenta, sf::Color::Cyan, sf::Color::Blue};
    return colors[index % colors.size()];
}

RendererView::RendererView(int resolution)
    : font(ARIAL_TTF, sizeof(ARIAL_TTF))
    , window(sf::VideoMode(sizeOf(resolution)), "Renderer", sf::Style::Close | sf::Style::Titlebar)
    , shownResolution(resolution)
{
}

RendererView::~RendererView()
{
    // The font's textures belong to the window's context
    (void) window.setActive(true);
}

bool RendererView::closedByUser()
{
    while (const auto event = window.pollEvent())
        if (event->is<sf::Event::Closed>())
            return true;
    return false;
}

void RendererView::resize(int resolution)
{
    if (resolution == shownResolution)
        return;
    shownResolution = resolution;
    window.setSize(sizeOf(resolution));
    window.setView(sf::View(sf::FloatRect({0.0f, 0.0f}, sf::Vector2f(sizeOf(resolution)))));
}

float RendererView::Plot::yOf(double value) const
{
    const auto y = bottomRight.y - static_cast<float>((value - low) / (high - low) * height());
    return std::clamp(y, topLeft.y, bottomRight.y);
}

// The elements of an array that are drawn: the first one and how many
static std::pair<SizeT, SizeT> elementRange(const Frame& frame, SizeT size)
{
    const auto& settings = frame.settings;
    if (!settings.useCustom2dRange || settings.custom2dMinRange >= settings.custom2dMaxRange)
        return {0, size};
    const auto limit = static_cast<Int>(size);
    const auto first = settings.custom2dMinRange >= 0 && settings.custom2dMinRange < limit ? settings.custom2dMinRange : 0;
    const auto last = std::min(settings.custom2dMaxRange + 1, limit);
    return {static_cast<SizeT>(first), static_cast<SizeT>(std::max<Int>(last - first, 0))};
}

static std::string numberText(double value, int decimals)
{
    return fmt::format("{:.{}f}", value, decimals);
}

static std::string labelText(const BaseObjectPtr& label)
{
    if (label.supportsInterface<IFloat>())
        return numberText(label, 2);
    return static_cast<std::string>(label);
}

static std::vector<std::string> timeLabels(const Frame& frame, const TraceFrame& trace, double end)
{
    std::vector<std::string> labels(TimeLabels);
    for (SizeT i = 0; i < TimeLabels; ++i)
    {
        const double part = static_cast<double>(i) / (TimeLabels - 1);
        if (!trace.hasOrigin)
            labels[i] = numberText(frame.settings.duration * part, 2);
        else if (i % 2 == 0 && !trace.chunks.empty())  // a date is too long for every line of the grid
        {
            const std::chrono::duration<double> time(trace.base + end - frame.settings.duration * (1 - part));
            labels[i] = date::format("%F %T", date::sys_time<std::chrono::milliseconds>(date::floor<std::chrono::milliseconds>(time)));
        }
    }
    return labels;
}

static std::vector<std::string> elementLabels(const Frame& frame, const TraceFrame& trace)
{
    const auto labels = trace.dimension.getLabels();
    const auto [first, count] = elementRange(frame, labels.getCount());
    const auto step = count > MaxElementLabels ? (count + MaxElementLabels - 1) / MaxElementLabels : 1;
    std::vector<std::string> texts(count);
    for (SizeT i = 0; i + step < count; i += step)
        texts[i] = labelText(labels[first + i]);
    if (count > 0)
        texts[count - 1] = labelText(labels[first + count - 1]);
    return texts;
}

RendererView::Plot RendererView::plotOf(const Frame& frame, SizeT trace) const
{
    const auto size = sf::Vector2f(sizeOf(shownResolution));
    const bool onePlot = frame.sharedX && frame.settings.singleYAxis;
    Plot plot;
    if (onePlot)
    {
        plot.topLeft = {LeftMargin, TextMargin};
        plot.bottomRight = {size.x - RightMargin, size.y - TextMargin};
        plot.low = std::numeric_limits<double>::max();
        plot.high = std::numeric_limits<double>::lowest();
        for (const auto& other : frame.traces)
        {
            plot.low = std::min(plot.low, other.low);
            plot.high = std::max(plot.high, other.high);
        }
    }
    else
    {
        // With a shared axis only the lowest plot has labels below it
        const float sharedLabels = frame.sharedX ? TextMargin : 0.0f;
        const float height = (size.y - sharedLabels) / static_cast<float>(frame.traces.size());
        const float top = height * static_cast<float>(trace);
        plot.topLeft = {LeftMargin, top + TextMargin};
        plot.bottomRight = {size.x - RightMargin, top + height - (frame.sharedX ? 0.0f : TextMargin)};
        plot.low = frame.traces[trace].low;
        plot.high = frame.traces[trace].high;
    }
    if (frame.settings.useCustomMinMaxValue)
    {
        plot.low = frame.settings.customMinValue;
        plot.high = frame.settings.customMaxValue;
    }
    if (!(plot.high > plot.low))
        plot.high = plot.low + 1;
    return plot;
}

void RendererView::draw(const Frame& frame)
{
    resize(frame.settings.resolution);
    window.clear();

    double sharedEnd = std::numeric_limits<double>::lowest();
    for (const auto& trace : frame.traces)
        if (!trace.chunks.empty())
            sharedEnd = std::max(sharedEnd, trace.base + trace.end);

    const bool onePlot = frame.sharedX && frame.settings.singleYAxis;
    for (SizeT i = 0; i < frame.traces.size(); ++i)
    {
        const auto& trace = frame.traces[i];
        const auto plot = plotOf(frame, i);
        const double end = frame.sharedX && !trace.chunks.empty() ? sharedEnd - trace.base : trace.end;
        const bool last = i + 1 == frame.traces.size();
        const SizeT row = onePlot ? i : 0;
        if (!onePlot || i == 0)
        {
            const auto labels = trace.dimension.assigned() ? elementLabels(frame, trace) : timeLabels(frame, trace, end);
            drawGrid(frame, plot, labels, !frame.sharedX || last || onePlot);
            drawTitles(frame, plot, i);
        }
        if (trace.dimension.assigned())
            drawElements(frame, trace, plot, row);
        else
            drawSamples(frame, trace, plot, end, row);
    }
    window.display();
}

void RendererView::drawLine(const Frame& frame, const sf::Color& color, LineStyle style, sf::Vector2f from, sf::Vector2f to)
{
    Polyline line(frame.settings.lineThickness, style);
    line.setColor(color);
    line.addPoint(from);
    line.addPoint(to);
    window.draw(line);
}

sf::Text RendererView::makeText(const std::string& text, const sf::Color& color) const
{
    sf::Text result(font, sf::String::fromUtf8(text.begin(), text.end()), TextSize);
    result.setFillColor(color);
    return result;
}

void RendererView::drawGrid(const Frame& frame, const Plot& plot, const std::vector<std::string>& labels, bool drawLabels)
{
    const auto [left, top] = plot.topLeft;
    const auto [right, bottom] = plot.bottomRight;
    drawLine(frame, AxisColor, LineStyle::solid, {left, top}, {left, bottom});
    drawLine(frame, AxisColor, LineStyle::solid, {left, bottom}, {right, bottom});

    for (SizeT i = 0; i < ValueLabels; ++i)
    {
        const double value = plot.low + (plot.high - plot.low) * static_cast<double>(i) / (ValueLabels - 1);
        const float y = plot.yOf(value);
        if (i > 0)
            drawLine(frame, AxisColor, LineStyle::dash, {left, y}, {right, y});
        auto text = makeText(numberText(value, 2), AxisColor);
        const auto size = text.getGlobalBounds().size;
        text.setPosition({left - size.x - TextSize / 2.0f, y - size.y / 2.0f - 5.0f});
        window.draw(text);
    }

    // An array has a line only at its labels, as it can have thousands of elements
    const bool allLines = labels.size() == TimeLabels;
    for (SizeT i = 0; i < labels.size(); ++i)
    {
        if (labels[i].empty() && !allLines)
            continue;
        const float x = labels.size() > 1 ? left + plot.width() * static_cast<float>(i) / static_cast<float>(labels.size() - 1) : left;
        if (i > 0)
            drawLine(frame, AxisColor, LineStyle::dash, {x, top}, {x, bottom});
        if (!drawLabels || labels[i].empty())
            continue;
        auto text = makeText(labels[i], AxisColor);
        const auto size = text.getGlobalBounds().size;
        const float shift = i == 0 ? 0.0f : i + 1 == labels.size() ? size.x : size.x / 2.0f;
        text.setPosition({x - shift, bottom + size.y - 5.0f});
        window.draw(text);
    }
}

void RendererView::drawTitles(const Frame& frame, const Plot& plot, SizeT trace)
{
    const bool all = frame.sharedX && frame.settings.singleYAxis;
    std::vector<sf::Text> titles;
    float width = 0;
    for (SizeT i = all ? 0 : trace; i < (all ? frame.traces.size() : trace + 1); ++i)
    {
        titles.push_back(makeText(frame.traces[i].caption + (all ? " " : ""), colorOf(frame.traces[i].index)));
        titles.back().setStyle(sf::Text::Style::Bold);
        width += titles.back().getGlobalBounds().size.x;
    }
    float x = (plot.topLeft.x + plot.bottomRight.x - width) / 2;
    for (auto& title : titles)
    {
        title.setPosition({x, all ? 0.0f : plot.topLeft.y - TextSize * 1.5f});
        x += title.getGlobalBounds().size.x;
        window.draw(title);
    }
}

template <typename Visitor>
static void visitValues(const DataPacketPtr& packet, Visitor&& visit)
{
    const void* data = packet.getData();
    switch (packet.getDataDescriptor().getSampleType())
    {
        case SampleType::Float32: return visit(static_cast<const float*>(data));
        case SampleType::Float64: return visit(static_cast<const double*>(data));
        case SampleType::UInt8: return visit(static_cast<const std::uint8_t*>(data));
        case SampleType::Int8: return visit(static_cast<const std::int8_t*>(data));
        case SampleType::UInt16: return visit(static_cast<const std::uint16_t*>(data));
        case SampleType::Int16: return visit(static_cast<const std::int16_t*>(data));
        case SampleType::UInt32: return visit(static_cast<const std::uint32_t*>(data));
        case SampleType::Int32: return visit(static_cast<const std::int32_t*>(data));
        case SampleType::UInt64: return visit(static_cast<const std::uint64_t*>(data));
        case SampleType::Int64: return visit(static_cast<const std::int64_t*>(data));
        default: return;
    }
}

void RendererView::drawSamples(const Frame& frame, const TraceFrame& trace, const Plot& plot, double end, SizeT row)
{
    if (trace.chunks.empty())
        return;
    const double begin = end - frame.settings.duration;
    const auto newLine = [&]
    {
        auto line = std::make_unique<Polyline>(frame.settings.lineThickness, LineStyle::solid);
        line->setColor(colorOf(trace.index));
        return line;
    };

    auto line = newLine();
    double lastValue = 0;
    for (const auto& chunk : trace.chunks)
    {
        const auto cut = [&]
        {
            window.draw(*line);
            line = newLine();
        };
        if (!chunk->joins)
            cut();
        visitValues(chunk->packet,
                    [&](const auto* values)
                    {
                        const SizeT count = chunk->packet.getSampleCount();
                        for (SizeT i = 0; i < count; ++i)
                        {
                            const double time = chunk->timeOf(i);
                            if (time < begin)
                                continue;
                            lastValue = static_cast<double>(values[i]);
                            if (!std::isfinite(lastValue))
                            {
                                cut();
                                continue;
                            }
                            const double x = plot.topLeft.x + (time - begin) / frame.settings.duration * plot.width();
                            line->addPoint(static_cast<float>(x), plot.yOf(lastValue));
                        }
                    });
    }
    window.draw(*line);
    drawLastValue(frame, trace, plot, lastValue, row);
}

void RendererView::drawElements(const Frame& frame, const TraceFrame& trace, const Plot& plot, SizeT row)
{
    if (trace.chunks.empty())
        return;
    const auto& packet = trace.chunks.back()->packet;
    const SizeT size = trace.dimension.getSize();
    const auto range = elementRange(frame, size);
    if (range.second < 2)
        return;

    Polyline line(frame.settings.lineThickness, LineStyle::solid);
    line.setColor(colorOf(trace.index));
    double lastValue = 0;
    visitValues(packet,
                [&](const auto* values)
                {
                    const auto* newest = values + (packet.getSampleCount() - 1) * size + range.first;
                    for (SizeT i = 0; i < range.second; ++i)
                    {
                        lastValue = static_cast<double>(newest[i]);
                        if (std::isfinite(lastValue))
                            line.addPoint(plot.topLeft.x + plot.width() * static_cast<float>(i) / static_cast<float>(range.second - 1),
                                          plot.yOf(lastValue));
                    }
                });
    window.draw(line);
}

void RendererView::drawLastValue(const Frame& frame, const TraceFrame& trace, const Plot& plot, double value, SizeT row)
{
    if (!frame.settings.showLastValue)
        return;
    const bool onePlot = frame.sharedX && frame.settings.singleYAxis;
    auto text = makeText(fmt::format("{} = {:.3f}", onePlot ? trace.caption : "Value", value), AxisColor);
    const auto size = text.getGlobalBounds().size;
    text.setPosition({plot.bottomRight.x - size.x, plot.topLeft.y - size.y * 2.0f + static_cast<float>(row) * size.y * 2.0f});
    window.draw(text);
}

}

END_NAMESPACE_REF_FB_MODULE
