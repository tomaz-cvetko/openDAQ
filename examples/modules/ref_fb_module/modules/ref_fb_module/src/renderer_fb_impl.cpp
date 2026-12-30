#include <coreobjects/callable_info_factory.h>
#include <opendaq/custom_log.h>
#include <opendaq/range_type.h>
#include <opendaq/reader_utils.h>
#include <opendaq/thread_name.h>
#include <opendaq/work_factory.h>
#include <ref_fb_module/renderer_fb_impl.h>

#include <algorithm>
#include <chrono>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace Renderer
{

using Clock = std::chrono::steady_clock;
static constexpr std::chrono::milliseconds FramePeriod{20};

RendererFbImpl::RendererFbImpl(const FbArgs& args, const PropertyObjectPtr& config)
    : PacketSinkFb(CreateType(args.moduleInfo), args, {"Input"})
{
    if (context.getScheduler().isMainLoopSet() && config.assigned() && config.hasProperty("UseMainLoopForRenderer"))
        useMainLoop = config.getPropertyValue("UseMainLoopForRenderer");

#ifdef __APPLE__
    if (!useMainLoop)
        DAQ_THROW_EXCEPTION(InvalidParameterException, "Renderer function block requires the main loop to be set on scheduler for macOS.");
#endif

    objPtr.addProperty(FunctionPropertyBuilder("OpenWindow", ProcedureInfo()).setReadOnly(true).build());
    objPtr.asPtr<IPropertyObjectProtected>(true).setProtectedPropertyValue("OpenWindow", Procedure([this] { openWindow(); }));
    openWindow();
}

RendererFbImpl::~RendererFbImpl()
{
    stopping = true;
    if (renderThread.joinable())
        renderThread.join();
}

void RendererFbImpl::removed()
{
    stopping = true;
    PacketSinkFb::removed();
}

FunctionBlockTypePtr RendererFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    const auto defaultConfig = PropertyObject();
#ifdef __APPLE__
    defaultConfig.addProperty(BoolProperty("UseMainLoopForRenderer", true));
#else
    defaultConfig.addProperty(BoolProperty("UseMainLoopForRenderer", false));
#endif
    return makeFbType("RefFBModuleRenderer",
                      "Renderer",
                      "Signal visualization",
                      FunctionBlockInputPolicy::OneAlwaysEmpty,
                      moduleInfo,
                      nullptr,
                      defaultConfig);
}

static bool isNumber(SampleType type)
{
    return type >= SampleType::Float32 && type <= SampleType::Int64;
}

void RendererFbImpl::configure(PacketSinkSetup& setup)
{
    if (settings.duration <= 0)
        throw std::runtime_error("Duration must be above 0");

    std::vector<Trace> updated;
    for (SizeT i = 0; i < setup.inputs().size(); ++i)
    {
        const auto input = setup.inputs()[i];
        if (!input.descriptor.assigned())
            continue;
        if (!isNumber(input.descriptor.getSampleType()))
        {
            setup.reject(i, "the samples must be real numbers");
            continue;
        }
        if (input.descriptor.getDimensions().getCount() > 1)
        {
            setup.reject(i, "matrices are not supported");
            continue;
        }
        const auto domain = input.domainDescriptor;
        if (!domain.assigned() || !domain.getTickResolution().assigned())
        {
            setup.reject(i, "the signal needs a domain with a tick resolution");
            continue;
        }
        if (!isNumber(domain.getSampleType()) && domain.getSampleType() != SampleType::RangeInt64)
        {
            setup.reject(i, "the domain must be real numbers");
            continue;
        }
        updated.push_back(makeTrace(setup, input));
    }
    traces = std::move(updated);

    if (!settings.freeze)
        for (auto& trace : traces)
        {
            trace.chunks.insert(trace.chunks.end(), trace.arrivedWhileFrozen.begin(), trace.arrivedWhileFrozen.end());
            trace.arrivedWhileFrozen.clear();
            dropOld(trace.chunks, trace.descriptor.getDimensions().getCount() == 1);
        }

    sharedX = settings.singleXAxis;
    if (const auto reason = reasonAgainstSharedX(); sharedX && !reason.empty())
    {
        sharedX = false;
        setup.warn("The inputs can't share an X axis: " + reason);
    }
    if (settings.useCustom2dRange && settings.custom2dMinRange >= settings.custom2dMaxRange)
        setup.warn("Custom2dMaxRange must be above Custom2dMinRange; the whole range is drawn");
}

// Goes on with the history while the input keeps its signal and domain
RendererFbImpl::Trace RendererFbImpl::makeTrace(PacketSinkSetup& setup, const PacketInput& input)
{
    Trace trace;
    trace.port = input.port;
    trace.signal = input.port.getSignal();
    trace.descriptor = input.descriptor;
    trace.domainDescriptor = input.domainDescriptor;

    const auto& domain = input.domainDescriptor;
    const auto resolution = domain.getTickResolution();
    trace.unitsPerTick = static_cast<double>(resolution.getNumerator()) / static_cast<double>(resolution.getDenominator());

    const auto unit = domain.getUnit();
    if (unit.assigned())
        trace.unit = fmt::format("{} {}", unit.getQuantity(), unit.getSymbol());
    const auto origin = domain.getOrigin();
    if (origin.assigned() && origin.getLength() > 0 && unit.assigned() && unit.getSymbol() == "s" && unit.getQuantity() == "time")
    {
        bool parsed = false;
        const auto epoch = reader::parseEpoch(origin, &parsed);
        if (parsed)
            trace.origin = std::chrono::duration<double>(epoch.time_since_epoch()).count();
        else
            setup.warn(fmt::format("{}: the origin \"{}\" is not a time and is ignored", input.port.getLocalId(), origin));
    }

    const auto before = std::find_if(traces.begin(), traces.end(), [&input](const Trace& other) { return other.port == input.port; });
    if (before == traces.end() || before->signal != trace.signal || before->domainDescriptor != trace.domainDescriptor ||
        before->descriptor.getDimensions() != trace.descriptor.getDimensions())
        return trace;
    trace.started = before->started;
    trace.base = before->base;
    trace.firstTick = before->firstTick;
    trace.firstValue = before->firstValue;
    trace.nextTick = before->nextTick;
    trace.chunks = std::move(before->chunks);
    trace.arrivedWhileFrozen = std::move(before->arrivedWhileFrozen);
    return trace;
}

std::string RendererFbImpl::reasonAgainstSharedX() const
{
    for (SizeT i = 1; i < traces.size(); ++i)
    {
        const auto& first = traces.front();
        const auto& other = traces[i];
        if (first.descriptor.getDimensions().getCount() != other.descriptor.getDimensions().getCount())
            return "some have arrays";
        if (first.origin.has_value() != other.origin.has_value())
            return "only some have a time origin";
        if (first.unit != other.unit)
            return "their domains have different units";
    }
    return "";
}

void RendererFbImpl::receive(const PacketInput& input, const DataPacketPtr& packet)
{
    const auto domainPacket = packet.getDomainPacket();
    if (!open || packet.getSampleCount() == 0 || !domainPacket.assigned() || domainPacket.getSampleCount() < packet.getSampleCount())
        return;
    const auto trace = std::find_if(traces.begin(), traces.end(), [&input](const Trace& trace) { return trace.port == input.port; });
    if (trace == traces.end())
        return;

    auto& chunks = settings.freeze ? trace->arrivedWhileFrozen : trace->chunks;
    chunks.push_back(makeChunk(*trace, packet));
    dropOld(chunks, trace->descriptor.getDimensions().getCount() == 1);
}

template <typename Visitor>
static void visitTicks(const DataPacketPtr& packet, Visitor&& visit)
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
        case SampleType::RangeInt64: return visit(static_cast<const RangeType64*>(data));
        default: return;
    }
}

ChunkPtr RendererFbImpl::makeChunk(Trace& trace, const DataPacketPtr& packet) const
{
    auto chunk = std::make_shared<Chunk>();
    chunk->packet = packet;

    const auto domainPacket = packet.getDomainPacket();
    const auto descriptor = domainPacket.getDataDescriptor();
    Int offset = 0;
    if (const auto info = descriptor.getReferenceDomainInfo(); info.assigned() && info.getReferenceDomainOffset().assigned())
        offset = info.getReferenceDomainOffset();

    const auto start = [&trace, offset](Int tick, double value)
    {
        if (trace.started)
            return;
        trace.started = true;
        trace.firstTick = tick;
        trace.firstValue = value;
        trace.base = trace.origin.value_or(0.0) + (static_cast<double>(offset) + value) * trace.unitsPerTick;
    };

    const auto rule = descriptor.getRule();
    if (rule.getType() == DataRuleType::Linear && descriptor.getSampleType() != SampleType::Float32 &&
        descriptor.getSampleType() != SampleType::Float64)
    {
        const Int delta = rule.getParameters().get("delta");
        const Int ruleStart = rule.getParameters().get("start");
        const auto packetOffset = domainPacket.getOffset();
        const Int first = ruleStart + (packetOffset.assigned() ? packetOffset.getIntValue() : 0);
        start(first, static_cast<double>(first));
        chunk->joins = first == trace.nextTick;
        chunk->start = static_cast<double>(first - trace.firstTick) * trace.unitsPerTick;
        chunk->step = static_cast<double>(delta) * trace.unitsPerTick;
        trace.nextTick = first + delta * static_cast<Int>(packet.getSampleCount());
        return chunk;
    }

    chunk->joins = true;
    chunk->times.resize(packet.getSampleCount());
    visitTicks(domainPacket,
               [&](const auto* ticks)
               {
                   using Tick = std::decay_t<decltype(*ticks)>;
                   for (SizeT i = 0; i < chunk->times.size(); ++i)
                   {
                       double fromFirst;
                       if constexpr (std::is_floating_point_v<Tick>)
                       {
                           start(0, static_cast<double>(ticks[i]));
                           fromFirst = static_cast<double>(ticks[i]) - trace.firstValue;
                       }
                       else
                       {
                           Int tick;
                           if constexpr (std::is_same_v<Tick, RangeType64>)
                               tick = ticks[i].start;
                           else
                               tick = static_cast<Int>(ticks[i]);
                           start(tick, static_cast<double>(tick));
                           fromFirst = static_cast<double>(tick - trace.firstTick);
                       }
                       chunk->times[i] = fromFirst * trace.unitsPerTick;
                   }
               });
    return chunk;
}

static double endOf(const Chunk& chunk)
{
    return chunk.timeOf(chunk.packet.getSampleCount() - 1);
}

void RendererFbImpl::dropOld(std::deque<ChunkPtr>& chunks, bool isArray) const
{
    if (chunks.empty())
        return;
    const double oldest = endOf(*chunks.back()) - settings.duration;
    while (chunks.size() > 1 && (isArray || endOf(*chunks.front()) < oldest))
        chunks.pop_front();
}

void RendererFbImpl::openWindow()
{
    auto lock = getRecursiveConfigLock2();
    if (open || stopping)
        return;
    open = true;
    if (useMainLoop)
        return runOnMainLoop();

    // The thread of a window that was closed takes no lock after it cleared `open`
    if (renderThread.joinable())
        renderThread.join();
    renderThread = std::thread([this] { runOnThread(); });
}

void RendererFbImpl::windowClosed(const std::string& error)
{
    if (!error.empty())
        LOG_E("Rendering stopped: {}", error)
    auto lock = getRecursiveConfigLock2();
    if (!error.empty())
        showWarning("Rendering stopped: " + error);
    open = false;
    for (auto& trace : traces)
    {
        trace.chunks.clear();
        trace.arrivedWhileFrozen.clear();
    }
}

// The window lives on the thread that created it, which gets its events
void RendererFbImpl::runOnThread()
{
    daqNameThread("Renderer");
    std::string error;
    try
    {
        RendererView view(makeFrame().settings.resolution);
        for (auto next = Clock::now(); !stopping && !view.closedByUser(); std::this_thread::sleep_until(next))
        {
            drawFrame(view);
            next = std::max(next + FramePeriod, Clock::now());
        }
    }
    catch (const std::exception& e)
    {
        error = e.what();
    }
    windowClosed(error);
}

void RendererFbImpl::runOnMainLoop()
{
    struct State
    {
        std::unique_ptr<RendererView> view;
        Clock::time_point next = Clock::now();
    };
    context.getScheduler().scheduleWorkOnMainLoop(
        WorkRepetitive([this, thisWeakRef = this->template getWeakRefInternal<IFunctionBlock>(), state = std::make_shared<State>()]
    {
        const auto thisFb = thisWeakRef.getRef();
        if (!thisFb.assigned() || stopping)
        {
            state->view.reset();
            return false;
        }
        if (Clock::now() < state->next)
            return true;
        state->next = Clock::now() + FramePeriod;

        std::string error;
        try
        {
            if (!state->view)
                state->view = std::make_unique<RendererView>(makeFrame().settings.resolution);
            if (!state->view->closedByUser())
            {
                drawFrame(*state->view);
                return true;
            }
        }
        catch (const std::exception& e)
        {
            error = e.what();
        }
        state->view.reset();
        windowClosed(error);
        return false;
    }));
}

// Neither the names nor the drawing need the block's lock, which would hold up the packets
void RendererFbImpl::drawFrame(RendererView& view)
{
    auto frame = makeFrame();
    for (auto& trace : frame.traces)
        trace.caption = trace.signal.getName().toStdString() + trace.caption;
    view.draw(frame);
}

Frame RendererFbImpl::makeFrame()
{
    auto lock = getAcquisitionLock2();
    Frame frame{settings, sharedX, {}};
    frame.settings.lineThickness = std::max(settings.lineThickness, 0.1f);  // a dashed line without a thickness never ends
    for (SizeT i = 0; i < traces.size(); ++i)
    {
        const auto& trace = traces[i];
        if (trace.port.getSignal() != trace.signal)
            continue;

        TraceFrame shown;
        shown.index = i;
        shown.signal = trace.signal;
        if (const auto unit = trace.descriptor.getUnit(); unit.assigned() && unit.getSymbol().getLength() > 0)
            shown.caption = fmt::format(" [{}]", unit.getSymbol());
        if (const auto range = trace.descriptor.getValueRange(); range.assigned())
        {
            shown.low = range.getLowValue();
            shown.high = range.getHighValue();
        }
        shown.base = trace.base;
        shown.hasOrigin = trace.origin.has_value();
        if (const auto dimensions = trace.descriptor.getDimensions(); dimensions.getCount() == 1)
            shown.dimension = dimensions[0];
        shown.chunks.assign(trace.chunks.begin(), trace.chunks.end());
        if (!shown.chunks.empty())
            shown.end = endOf(*shown.chunks.back());
        frame.traces.push_back(std::move(shown));
    }
    return frame;
}

}

END_NAMESPACE_REF_FB_MODULE
