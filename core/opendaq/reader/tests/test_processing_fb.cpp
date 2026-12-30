#include <coreobjects/unit_factory.h>
#include <gtest/gtest.h>
#include <opendaq/exceptions.h>
#include <opendaq/common_settings_fb_impl.h>
#include <opendaq/context_factory.h>
#include <opendaq/dimension_factory.h>
#include <opendaq/input_port_factory.h>
#include <opendaq/logger_factory.h>
#include <opendaq/processing_fb_impl.h>
#include <opendaq/range_factory.h>
#include <opendaq/scheduler_factory.h>
#include <opendaq/signal_factory.h>
#include <opendaq/work_factory.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <future>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

namespace processing_fb_tests
{

using namespace daq;

struct ScaleSettings
{
    double scale;
    double offset;

    void declare(const SettingsBinder& bind)
    {
        bind(scale, FloatProperty("Scale", 1.0));
        bind(offset, FloatProperty("Offset", 0.0));
    }
};

class ScaleFb final : public ProcessingFb<ScaleSettings>
{
public:
    explicit ScaleFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Output"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestScaleInstance", "Scale", "", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestScale", "Scale group", "", FunctionBlockInputPolicy::Fixed, moduleInfo, "TestScaleInstance");
    }

private:
    void configure(FbSetup& setup) override
    {
        const auto range = setup.inputs()[0].descriptor.getValueRange();
        const auto scaled = [this](const NumberPtr& value) { return settings.scale * value.getFloatValue() + settings.offset; };
        setup.setOutput(0,
                        DataDescriptorBuilder()
                            .setSampleType(SampleType::Float64)
                            .setValueRange(daq::Range(scaled(range.getLowValue()), scaled(range.getHighValue())))
                            .build());
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT i = 0; i < samples.count(); ++i)
            samples.output()[i] = settings.scale * samples.input()[i] + settings.offset;
    }
};

using ScaleParentFb = CommonSettingsFb<ScaleFb>;

// Inputs in another unit than the first one read are left out of the sum
class SumFb final : public ProcessingFb<>
{
public:
    explicit SumFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"SumPort"}, {"Sum"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestSum", "Sum", "Sums equal-rate signals", FunctionBlockInputPolicy::OneAlwaysEmpty, moduleInfo);
    }

private:
    void configure(FbSetup& setup) override
    {
        DataDescriptorPtr first;
        double low = 0;
        double high = 0;
        for (SizeT i = 0; i < setup.inputs().size(); ++i)
        {
            const auto descriptor = setup.inputs()[i].descriptor;
            if (!descriptor.assigned())
                continue;
            if (!first.assigned())
                first = descriptor;
            if (descriptor.getUnit() != first.getUnit())
            {
                setup.reject(i, "another unit than the first input");
                continue;
            }
            if (const auto range = descriptor.getValueRange(); range.assigned())
            {
                low += range.getLowValue().getFloatValue();
                high += range.getHighValue().getFloatValue();
            }
        }
        setup.setOutput(0,
                        DataDescriptorBuilder()
                            .setSampleType(SampleType::Float64)
                            .setUnit(first.getUnit())
                            .setValueRange(low < high ? daq::Range(low, high) : daq::Range(-10, 10))
                            .build());
    }

    void process(const FbSamples& samples) override
    {
        double* sum = samples.output();
        std::fill_n(sum, samples.count(), 0.0);
        for (SizeT slot = 0; slot < samples.inputCount(); ++slot)
            if (const double* in = samples.input(slot))
                for (SizeT i = 0; i < samples.count(); ++i)
                    sum[i] += in[i];
    }
};

struct StatisticsSettings
{
    SizeT blockSize;
    SizeT overlap;

    void declare(const SettingsBinder& bind)
    {
        bind(blockSize, IntPropertyBuilder("BlockSize", 10).setMinValue(1).build());
        bind(overlap, IntPropertyBuilder("Overlap", 0).setMinValue(0).setMaxValue(99).setUnit(Unit("%")).build());
    }
};

class StatisticsFb final : public ProcessingFb<StatisticsSettings>
{
public:
    explicit StatisticsFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Avg", "Rms"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestStatisticsInstance", "Statistics instance", "Average and RMS per block", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestStatistics", "Statistics", "Common settings of nested statistics instances", FunctionBlockInputPolicy::Fixed,
                          moduleInfo, "TestStatisticsInstance");
    }

private:
    void configure(FbSetup& setup) override
    {
        const auto input = setup.inputs()[0].descriptor;
        const auto statistic = [&](const char* suffix)
        {
            return DataDescriptorBuilder()
                .setSampleType(SampleType::Float64)
                .setName(input.getName() + suffix)
                .setUnit(input.getUnit())
                .setValueRange(input.getValueRange())
                .build();
        };
        setup.setOutput(0, statistic("/Avg"));
        setup.setOutput(1, statistic("/Rms"));
        setup.setWindow(settings.blockSize, settings.blockSize - settings.blockSize * settings.overlap / 100);
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT row = 0; row < samples.count(); ++row)
        {
            const double* in = samples.window(row);
            double sum = 0;
            double squares = 0;
            for (SizeT i = 0; i < settings.blockSize; ++i)
            {
                sum += in[i];
                squares += in[i] * in[i];
            }
            samples.output(0)[row] = sum / static_cast<double>(settings.blockSize);
            samples.output(1)[row] = std::sqrt(squares / static_cast<double>(settings.blockSize));
        }
    }
};

using StatisticsParentFb = CommonSettingsFb<StatisticsFb>;

struct LimitSettings
{
    double limit;
    void declare(const SettingsBinder& bind) { bind(limit, FloatProperty("Limit", 5.0)); }
};

class LimitFb final : public ProcessingFb<LimitSettings>
{
public:
    explicit LimitFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Limit", "Limit", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, setup.inputs()[0].descriptor);
        setup.setWindow(3, 1);
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT i = 0; i < samples.count(); ++i)
        {
            if (samples.window(i)[2] > settings.limit)
                throw std::runtime_error("over the limit");
            samples.output()[i] = samples.window(i)[2];
        }
    }
};

DataDescriptorPtr float64()
{
    return DataDescriptorBuilder().setSampleType(SampleType::Float64).build();
}

// The sum of two samples, for each element
class ArrayFb final : public ProcessingFb<>
{
public:
    explicit ArrayFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Array", "Array", "", FunctionBlockInputPolicy::Fixed, nullptr),
                       args,
                       {"Input"},
                       {"Output"},
                       FbReading{SampleType::Float64, true})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, DataDescriptorBuilderCopy(setup.inputs()[0].descriptor).setSampleType(SampleType::Float64).build());
        setup.setWindow(2, 1);
    }

    void process(const FbSamples& samples) override
    {
        const SizeT elements = samples.elements();
        double* out = samples.output();
        for (SizeT row = 0; row < samples.count(); ++row)
            for (SizeT i = 0; i < elements; ++i)
                *out++ = samples.window(row)[i] + samples.window(row)[elements + i];
    }
};

struct Point
{
    std::int32_t x;
    std::int32_t y;
    std::int32_t z;
};

// Reads a struct or a complex number as it is
class OwnTypeFb final : public ProcessingFb<>
{
public:
    explicit OwnTypeFb(const FbArgs& args)
        : ProcessingFb(makeFbType("OwnType", "OwnType", "", FunctionBlockInputPolicy::Fixed, nullptr),
                       args,
                       {"Input"},
                       {"Output"},
                       FbReading{SampleType::Undefined})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        type = setup.inputs()[0].descriptor.getSampleType();
        if (type == SampleType::Int8)
            return setup.reject(0, "8-bit integers are not supported");
        setup.setOutput(type == SampleType::Int16 ? 1 : 0, float64());
        setup.setWindow(2, 1);
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT row = 0; row < samples.count(); ++row)
        {
            if (type == SampleType::Struct)
                samples.output()[row] = samples.window<Point>(row)[0].x + samples.window<Point>(row)[1].z;
            else
                samples.output()[row] = samples.window<std::complex<float>>(row)[1].imag();
        }
    }

    SampleType type = SampleType::Undefined;
};

struct BufferSettings
{
    SizeT buffer;
    SizeT window;

    void declare(const SettingsBinder& bind)
    {
        bind(buffer, IntProperty("Buffer", 4));
        bind(window, IntProperty("Window", 2));
    }
};

// The last sample of each window; notes the calls it gets
class FixedBufferFb final : public ProcessingFb<BufferSettings>
{
public:
    explicit FixedBufferFb(const FbArgs& args)
        : ProcessingFb(makeFbType("FixedBuffer", "FixedBuffer", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

    SizeT largestCall = 0;
    std::vector<const double*> buffers;

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, float64());
        setup.setWindow(settings.window, 1);
        setup.setBuffer(settings.buffer);
    }

    void process(const FbSamples& samples) override
    {
        largestCall = std::max(largestCall, samples.count() + settings.window - 1);
        if (std::find(buffers.begin(), buffers.end(), samples.input()) == buffers.end())
            buffers.push_back(samples.input());
        for (SizeT row = 0; row < samples.count(); ++row)
            samples.output()[row] = samples.window(row)[settings.window - 1];
    }
};

struct RingSettings
{
    SizeT size;
    SizeT window;

    void declare(const SettingsBinder& bind)
    {
        bind(size, IntProperty("Size", 5));
        bind(window, IntProperty("Window", 1));
    }
};

// Per input a circular buffer the base reads into. The output is the sum over the inputs of their last three samples
class RingFb final : public ProcessingFb<RingSettings>
{
public:
    explicit RingFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Ring", "Ring", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"A", "B"}, {"Sum"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, float64());
        setup.setWindow(settings.window);
        setup.useOwnBuffers();
        for (auto& ring : rings)
            ring.assign(settings.size, 0);
        next = 0;
        filled = 0;
    }

    SizeT provideBuffers(SizeT, std::vector<void*>& targets) override
    {
        if (settings.size == 0)
            return 0;
        for (SizeT i = 0; i < rings.size(); ++i)
            targets[i] = &rings[i][next];
        // Leaves the two samples before the new ones, which the first new sample still needs
        return std::min(settings.size - next, settings.size - 2);
    }

    void process(const FbSamples& samples) override
    {
        if (samples.restarted())
            filled = 0;
        for (SizeT row = 0; row < samples.count(); ++row)
        {
            filled = std::min<SizeT>(filled + 1, 3);
            double sum = 0;
            for (const auto& ring : rings)
                for (SizeT back = 0; back < filled; ++back)
                    sum += ring[(next + row + settings.size - back) % settings.size];
            samples.output()[row] = sum;
        }
        next = (next + samples.count()) % settings.size;
    }

    std::array<std::vector<double>, 2> rings;
    SizeT next = 0;
    SizeT filled = 0;
};

// Copies the only input in volts through its own buffer
class OwnBufferSumFb final : public ProcessingFb<>
{
public:
    explicit OwnBufferSumFb(const FbArgs& args)
        : ProcessingFb(makeFbType("OwnSum", "OwnSum", "", FunctionBlockInputPolicy::OneAlwaysEmpty, nullptr), args, {"In"}, {"Output"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        for (SizeT i = 0; i < setup.inputs().size(); ++i)
        {
            if (const auto descriptor = setup.inputs()[i].descriptor; descriptor.assigned() && descriptor.getUnit() != Unit("V"))
                setup.reject(i, "not in volts");
            else
                volts = i;
        }
        setup.setOutput(0, float64());
        setup.useOwnBuffers();
    }

    SizeT provideBuffers(SizeT, std::vector<void*>& targets) override
    {
        targets[volts] = memory.data();
        return memory.size();
    }

    void process(const FbSamples& samples) override
    {
        std::copy_n(memory.data(), samples.count(), samples.output());
    }

    std::array<double, 3> memory{};
    SizeT volts = 0;
};

class ForgetfulFb final : public ProcessingFb<>
{
public:
    explicit ForgetfulFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Forgetful", "Forgetful", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, float64());
        setup.useOwnBuffers();
    }

    void process(const FbSamples&) override
    {
    }
};

struct TimedSettings
{
    SizeT window;
    SizeT hop;
    SizeT time;
    bool atOnce;

    void declare(const SettingsBinder& bind)
    {
        bind(window, IntProperty("Window", 4));
        bind(hop, IntProperty("Hop", 4));
        bind(time, IntProperty("Time", 0));
        bind(atOnce, BoolProperty("AtOnce", False));
    }
};

// The first sample of each window
class TimedFb final : public ProcessingFb<TimedSettings>
{
public:
    explicit TimedFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Timed", "Timed", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

    std::vector<Int> windowTicks;

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, setup.inputs()[0].descriptor);
        setup.setOutputTime(settings.time);
        setup.setWindow(settings.window, settings.hop);
        if (settings.atOnce)
            setup.startAtOnce();
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT row = 0; row < samples.count(); ++row)
        {
            windowTicks.push_back(samples.tick(row));
            samples.output()[row] = samples.window(row)[0];
        }
    }
};

// One output per field of a struct of integers, all of them delayed
struct FieldSettings
{
    Int delay;
    void declare(const SettingsBinder& bind) { bind(delay, IntProperty("Delay", 0)); }
};

class FieldsFb final : public ProcessingFb<FieldSettings>
{
public:
    explicit FieldsFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Fields", "Fields", "", FunctionBlockInputPolicy::Fixed, nullptr),
                       args,
                       {"Input"},
                       {},
                       FbReading{SampleType::Undefined})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        fields = 0;
        setup.shiftOutputTime(settings.delay);
        for (const auto& field : setup.inputs()[0].descriptor.getStructFields())
        {
            setup.addOutput(field.getName(), float64());
            ++fields;
        }
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT i = 0; i < fields; ++i)
            for (SizeT row = 0; row < samples.count(); ++row)
                samples.output(i)[row] = samples.input<std::int32_t>()[row * fields + i];
    }

    SizeT fields = 0;
};

struct RootSettings
{
    bool handles;
    void declare(const SettingsBinder& bind) { bind(handles, BoolProperty("Handles", True)); }
};

// Square root; handles its own exception for negative numbers. 100 clears the warning
class RootFb final : public ProcessingFb<RootSettings>
{
public:
    explicit RootFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Root", "Root", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, float64());
        if (!setup.inputs()[0].descriptor.getValueRange().assigned())
            setup.warn("no value range");
    }

    static double root(double value)
    {
        if (value < 0)
            throw std::domain_error("negative");
        return std::sqrt(value);
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT i = 0; i < samples.count(); ++i)
        {
            const double in = samples.input()[i];
            if (in == 100)
                samples.clearWarning();
            try
            {
                samples.output()[i] = root(in);
            }
            catch (const std::domain_error& e)
            {
                if (!settings.handles)
                    throw;
                samples.output()[i] = std::nan("");
                samples.warn(fmt::format("{}: {}", e.what(), in));
            }
        }
    }
};

struct ModeSettings
{
    enum Mode
    {
        Rms,
        Peak
    } mode;
    double limit;

    void declare(const SettingsBinder& bind)
    {
        bind(mode, SelectionProperty("Mode", List<IString>("Rms", "Peak"), 0));
        bind(limit, FloatPropertyBuilder("Limit", 5.0).setVisible(EvalValue("$Mode == 1")).build());
    }
};

struct ModeOwnSettings
{
    std::string name;

    void declare(const SettingsBinder& bind)
    {
        bind(name, StringProperty("Name", "out"));
        bind.object().addProperty(IntPropertyBuilder("Mode", 0).setVisible(False).setReadOnly(True).build());
        bind.object().addProperty(FloatPropertyBuilder("RmsValue", 0.0).setReadOnly(True).setVisible(EvalValue("$Mode == 0")).build());
        bind.object().addProperty(FloatPropertyBuilder("PeakValue", 0.0).setReadOnly(True).setVisible(EvalValue("$Mode == 1")).build());
    }
};

// The group's mode decides which result an instance shows
class ModeFb final : public ProcessingFb<ModeSettings, ModeOwnSettings>
{
public:
    explicit ModeFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args, {"Input"}, {"Output"})
    {
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestModeInstance", "Mode", "", FunctionBlockInputPolicy::Fixed, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestMode", "Mode group", "", FunctionBlockInputPolicy::Fixed, moduleInfo, "TestModeInstance");
    }

private:
    void settingsChanged() override
    {
        if (own.name.empty())
            throw std::runtime_error("no name");
        setReadOnlyValue("Mode", static_cast<Int>(settings.mode));
    }

    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, DataDescriptorBuilderCopy(setup.inputs()[0].descriptor).setName(own.name).build());
    }

    void process(const FbSamples& samples) override
    {
        double result = 0;
        for (SizeT i = 0; i < samples.count(); ++i)
        {
            const double in = samples.input()[i];
            samples.output()[i] = in;
            result = settings.mode == ModeSettings::Peak ? std::max(result, std::abs(in)) : result + in * in;
        }
        if (settings.mode == ModeSettings::Peak)
            setReadOnlyValue("PeakValue", result);
        else
            setReadOnlyValue("RmsValue", std::sqrt(result / static_cast<double>(samples.count())));
    }
};

using ModeParentFb = CommonSettingsFb<ModeFb>;

struct PhaseSettings
{
    bool threePhase;
    void declare(const SettingsBinder& bind) { bind(threePhase, BoolProperty("ThreePhase", False)); }
};

// Power of one or three phases: the setting decides the ports and the outputs
class PhasePowerFb final : public ProcessingFb<PhaseSettings>
{
public:
    explicit PhasePowerFb(const FbArgs& args)
        : ProcessingFb(CreateType(args.moduleInfo), args)
    {
        updatePorts();
    }

    static FunctionBlockTypePtr CreateType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestPhasePowerInstance", "Power", "", FunctionBlockInputPolicy::SettingsDriven, moduleInfo);
    }

    static FunctionBlockTypePtr CreateParentType(const ModuleInfoPtr& moduleInfo)
    {
        return makeFbType("TestPhasePower", "Power group", "", FunctionBlockInputPolicy::Fixed, moduleInfo, "TestPhasePowerInstance");
    }

private:
    void updatePorts()
    {
        if (settings.threePhase)
        {
            setInputs({"U1", "I1", "U2", "I2", "U3", "I3"});
            setOutputs({"P1", "P2", "P3"});
        }
        else
        {
            setInputs({"U1", "I1"});
            setOutputs({"P1"});
        }
    }

    void settingsChanged() override { updatePorts(); }

    void configure(FbSetup& setup) override
    {
        for (SizeT phase = 0; phase < setup.inputs().size() / 2; ++phase)
            setup.setOutput(phase, float64());
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT phase = 0; phase < samples.inputCount() / 2; ++phase)
            for (SizeT i = 0; i < samples.count(); ++i)
                samples.output(phase)[i] = samples.input(2 * phase)[i] * samples.input(2 * phase + 1)[i];
    }
};

// A copy of the input, and a free output with a sample only where the limit is crossed
class CrossingFb final : public ProcessingFb<LimitSettings>
{
public:
    explicit CrossingFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Crossing", "Crossing", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Copy", "Crossing"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, float64());
        setup.setOutput(1, DataDescriptorBuilder().setSampleType(SampleType::UInt8).build(), setup.eventDomain());
    }

    void process(const FbSamples& samples) override
    {
        if (samples.restarted())
            above = false;
        for (SizeT i = 0; i < samples.count(); ++i)
        {
            samples.output()[i] = samples.input()[i];
            if ((samples.input()[i] > settings.limit) == above)
                continue;
            above = !above;
            send<std::uint8_t>(1, samples.time(i), above);
        }
    }

    bool above = false;
};

// Stands for an external module: takes a job at once and finishes it when the test says so, on another thread
struct Engine
{
    struct Job
    {
        std::vector<double> data;
        std::function<void(double)> done;
        std::atomic<bool> cancelled{false};
    };

    std::vector<std::shared_ptr<Job>> jobs;

    void finishAll()
    {
        std::thread([jobs = std::exchange(jobs, {})]
        {
            for (const auto& job : jobs)
                if (!job->cancelled)
                    job->done(*std::max_element(job->data.begin(), job->data.end()));
        }).join();
    }
};

// The engine calculates the maximum of each window. A new window cancels the job before it if CancelOlder is set
struct AsyncSettings
{
    bool cancelOlder;
    bool immediate;  // the engine finishes a job before it returns
    double scale;

    void declare(const SettingsBinder& bind)
    {
        bind(cancelOlder, BoolProperty("CancelOlder", False));
        bind(immediate, BoolProperty("Immediate", False));
        bind(scale, FloatProperty("Scale", 1.0));
    }
};

class AsyncMaxFb final : public ProcessingFb<AsyncSettings>
{
public:
    explicit AsyncMaxFb(const FbArgs& args)
        : ProcessingFb(makeFbType("AsyncMax", "AsyncMax", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Max"})
    {
    }

    std::shared_ptr<Engine> engine = std::make_shared<Engine>();

private:
    void configure(FbSetup& setup) override
    {
        setup.setOutput(0, float64(), setup.eventDomain());
        setup.setWindow(2);
    }

    void process(const FbSamples& samples) override
    {
        for (SizeT row = 0; row < samples.count(); ++row)
        {
            if (settings.cancelOlder && !engine->jobs.empty())
                engine->jobs.back()->cancelled = true;
            auto job = std::make_shared<Engine::Job>();
            job->data.assign(samples.window(row), samples.window(row) + 2);
            job->done = [this, run = currentRun(), time = samples.time(row)](double max)
            {
                run.commit([&]
                {
                    if (max < 0)
                        throw std::runtime_error("negative maximum");
                    send(0, time, settings.scale * max);
                });
            };
            if (settings.immediate)
                job->done(std::max(job->data[0], job->data[1]));
            else
                engine->jobs.push_back(std::move(job));
        }
    }
};

struct CounterSettings
{
    bool on;
    void declare(const SettingsBinder& bind) { bind(on, BoolProperty("On", False)); }
};

// No reader and no input: another thread produces the samples
class CounterFb final : public BaseFb<CounterSettings>
{
public:
    explicit CounterFb(const FbArgs& args)
        : BaseFb(makeFbType("Counter", "Counter", "", FunctionBlockInputPolicy::Fixed, nullptr), args)
    {
        setOutputs({"Count"});
    }

private:
    bool configureRun() override
    {
        if (!settings.on)
            return false;
        FbOutputSetup setup(outputCount());
        setup.setOutput(0,
                        float64(),
                        DataDescriptorBuilder()
                            .setSampleType(SampleType::Int64)
                            .setTickResolution(Ratio(1, 1000))
                            .setUnit(Unit("s", -1, "seconds", "time"))
                            .setRule(ExplicitDataRule())
                            .build());
        applyOutputs(setup);
        context.getScheduler().scheduleWork(Work([this, run = currentRun()]
        {
            for (Int i = 0; i < 3; ++i)
                run.commit([&] { send(0, 10 * i, static_cast<double>(i)); });
        }));
        return true;
    }
};

// What a company adds once to all its blocks: an interface with its implementation
DECLARE_OPENDAQ_INTERFACE(ITestLogin, IBaseObject)
{
    virtual ErrCode INTERFACE_FUNC login(IString* key) = 0;
};

template <typename TFb>
class LoginLayer : public TFb
{
public:
    using TFb::TFb;

    ErrCode INTERFACE_FUNC login(IString* key) override
    {
        return daqTry([&]
        {
            loggedIn = StringPtr::Borrow(key) == "key";
            loginChanged();
        });
    }

protected:
    virtual void loginChanged()
    {
    }

    std::atomic<bool> loggedIn{false};
};

template <typename TSettings = NoFbSettings, typename TOwnSettings = NoFbSettings>
class CompanyFb : public LoginLayer<ProcessingFb<TSettings, TOwnSettings, ITestLogin>>
{
protected:
    using LoginLayer<ProcessingFb<TSettings, TOwnSettings, ITestLogin>>::LoginLayer;

    void loginChanged() override { this->reconfigure(); }

    void beforeConfigure() override
    {
        if (!this->loggedIn)
            throw std::runtime_error("not logged in");
    }
};

class CompanyGainFb final : public CompanyFb<ScaleSettings>
{
public:
    explicit CompanyGainFb(const FbArgs& args)
        : CompanyFb(makeFbType("CompanyGain", "Gain", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
    {
    }

private:
    void configure(FbSetup& setup) override { setup.setOutput(0, float64()); }

    void process(const FbSamples& samples) override
    {
        for (SizeT i = 0; i < samples.count(); ++i)
            samples.output()[i] = settings.scale * samples.input()[i];
    }
};

using CompanyScaleGroup = LoginLayer<CommonSettingsFb<ScaleFb, ITestLogin>>;

// One output per volt of the input's range, free or not, and the mistakes a block can make with them
struct RangeSettings
{
    bool free;
    SizeT mistake;

    void declare(const SettingsBinder& bind)
    {
        bind(free, BoolProperty("Free", False));
        bind(mistake, IntProperty("Mistake", 0));
    }
};

class RangeFb final : public ProcessingFb<RangeSettings>
{
public:
    explicit RangeFb(const FbArgs& args)
        : ProcessingFb(makeFbType("Range", "Range", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"})
    {
    }

private:
    void configure(FbSetup& setup) override
    {
        const Int volts = setup.inputs()[0].descriptor.getValueRange().getHighValue();
        for (Int i = 0; i < volts; ++i)
            setup.addOutput("Volt" + std::to_string(i), float64(), settings.free ? setup.eventDomain() : nullptr);
        if (settings.mistake == 1)
            setup.addOutput("Volt0", float64());
    }

    void process(const FbSamples& samples) override
    {
        if (settings.mistake == 2)
            send(9, 0, 1.0);
        if (settings.mistake == 3)
            send(0, 0, 1);
        if (settings.mistake == 5)
            reconfigure();
        for (SizeT row = 0; row < samples.count(); ++row)
            for (SizeT i = 0; i < outputCount(); ++i)
            {
                const double value = samples.input()[row] + static_cast<double>(i);
                if (settings.free || settings.mistake == 4)
                    send(i, samples.time(row), value);
                else
                    samples.output(i)[row] = value;
            }
    }
};

struct Source
{
    SignalConfigPtr value;
    SignalConfigPtr domain;
    DataDescriptorPtr domainDescriptor;

    Source(const ContextPtr& context,
           const std::string& id,
           const DataDescriptorPtr& valueDescriptor,
           Int ticksPerSecond = 1000,
           const DataRulePtr& rule = LinearDataRule(1, 0))
    {
        domainDescriptor = DataDescriptorBuilder()
                               .setSampleType(SampleType::Int64)
                               .setTickResolution(Ratio(1, ticksPerSecond))
                               .setOrigin("1970-01-01T00:00:00")
                               .setRule(rule)
                               .setUnit(Unit("s", -1, "seconds", "time"))
                               .build();
        domain = SignalWithDescriptor(context, domainDescriptor, nullptr, id + "_time");
        value = SignalWithDescriptor(context, valueDescriptor, nullptr, id);
        value.setDomainSignal(domain);
    }

    template <typename T>
    void send(Int offset, const std::vector<T>& samples)
    {
        const SizeT count = samples.size() * sizeof(T) / value.getDescriptor().getRawSampleSize();
        const auto domainPacket = DataPacket(domain.getDescriptor(), count, offset);
        const auto packet = DataPacketWithDomain(domainPacket, value.getDescriptor(), count);
        std::copy(samples.begin(), samples.end(), static_cast<T*>(packet.getRawData()));
        domain.sendPacket(domainPacket);
        value.sendPacket(packet);
    }
};

struct Sink
{
    InputPortConfigPtr port;

    Sink(const ContextPtr& context, const SignalPtr& signal)
    {
        port = InputPort(context, nullptr, "sink");
        port.connect(signal);
    }

    std::vector<double> values;
    std::vector<Int> ticks;

    void take()
    {
        for (PacketPtr packet = port.getConnection().dequeue(); packet.assigned(); packet = port.getConnection().dequeue())
        {
            const auto data = packet.asPtrOrNull<IDataPacket>();
            if (!data.assigned())
                continue;
            const SizeT size = data.getRawDataSize();
            if (data.getDataDescriptor().getSampleType() == SampleType::UInt8)
                for (SizeT i = 0; i < size; ++i)
                    values.push_back(static_cast<std::uint8_t*>(data.getRawData())[i]);
            else
                values.insert(values.end(), static_cast<double*>(data.getRawData()), static_cast<double*>(data.getRawData()) + size / sizeof(double));
            auto* tick = static_cast<Int*>(data.getDomainPacket().getData());
            ticks.insert(ticks.end(), tick, tick + data.getSampleCount());
        }
    }
};

class ProcessingFbTest : public testing::Test
{
protected:
    ContextPtr context = [] { const auto logger = Logger(); return Context(Scheduler(logger, 2), logger, TypeManager(), nullptr, nullptr); }();

    template <typename Fb>
    FunctionBlockPtr create()
    {
        return createWithImplementation<IFunctionBlock, Fb>(FbArgs{nullptr, context, nullptr, "fb"});
    }

    static DataDescriptorBuilderPtr number(SampleType type = SampleType::Float64)
    {
        return DataDescriptorBuilder().setSampleType(type).setName("x").setUnit(Unit("V")).setValueRange(daq::Range(-1, 2));
    }

    static std::vector<std::string> visible(const FunctionBlockPtr& fb)
    {
        std::vector<std::string> names;
        for (const auto& property : fb.getVisibleProperties())
            names.push_back(property.getName());
        return names;
    }

    static std::string status(const FunctionBlockPtr& fb) { return fb.getStatusContainer().getStatus("ComponentStatus").getValue(); }
    static std::string message(const FunctionBlockPtr& fb) { return fb.getStatusContainer().getStatusMessage("ComponentStatus"); }

    template <typename TList>
    static std::vector<std::string> ids(const TList& components)
    {
        std::vector<std::string> names;
        for (const auto& component : components)
            names.push_back(component.getLocalId());
        return names;
    }

    void wait() { context.getScheduler().waitAll(); }
    void TearDown() override { wait(); }
};

using V = std::vector<double>;
using Ticks = std::vector<Int>;
using Names = std::vector<std::string>;

TEST_F(ProcessingFbTest, ScalingInstancesFollowTheirParent)
{
    const auto parent = create<ScaleParentFb>();
    parent.setPropertyValue("Scale", 2.0);
    const auto a = parent.addFunctionBlock("TestScaleInstance");
    const auto b = parent.addFunctionBlock("TestScaleInstance");
    ASSERT_EQ(a.getLocalId(), "TestScaleInstance_1");
    ASSERT_EQ(b.getLocalId(), "TestScaleInstance_2");
    ASSERT_FALSE(a.hasProperty("Scale"));
    ASSERT_EQ(status(a), "Warning");

    Source sa(context, "a", number(SampleType::Int16).build());
    Source sb(context, "b", number().build());
    a.getInputPorts()[0].connect(sa.value);
    b.getInputPorts()[0].connect(sb.value);
    wait();
    ASSERT_EQ(status(a), "Ok");
    Sink oa(context, a.getSignals()[0]);
    Sink ob(context, b.getSignals()[0]);

    sa.send<std::int16_t>(0, {1, 2, 3});
    sb.send<double>(100, {0.5});
    wait();
    parent.setPropertyValue("Offset", 10.0);
    sa.send<std::int16_t>(3, {4});
    wait();
    oa.take();
    ob.take();
    EXPECT_EQ(oa.values, (V{2, 4, 6, 18}));
    EXPECT_EQ(oa.ticks, (Ticks{0, 1, 2, 3}));
    EXPECT_EQ(ob.values, V{1});
    EXPECT_EQ(ob.ticks, Ticks{100});
    const DataDescriptorPtr output = a.getSignals()[0].getDescriptor();
    EXPECT_EQ(output.getValueRange(), daq::Range(8, 14));
}

TEST_F(ProcessingFbTest, InvisibleInstanceFollowsToo)
{
    const auto parent = create<ScaleParentFb>();
    const auto fb = parent.addFunctionBlock("TestScaleInstance");
    fb.setVisible(false);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    parent.setPropertyValue("Scale", 3.0);
    source.send<double>(0, {1});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, V{3});
}

TEST_F(ProcessingFbTest, SavedIdIsKept)
{
    const auto parent = create<ScaleParentFb>();
    const auto config = PropertyObject();
    config.addProperty(StringProperty("LocalId", "saved"));
    EXPECT_EQ(parent.addFunctionBlock("TestScaleInstance", config).getLocalId(), "saved");
    EXPECT_THROW(parent.addFunctionBlock("Other"), InvalidParameterException);
}

TEST_F(ProcessingFbTest, BatchUpdateConfiguresOnce)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    const auto port = InputPort(context, nullptr, "events");
    port.connect(fb.getSignals()[0]);
    while (port.getConnection().dequeue().assigned())
    {
    }
    fb.beginUpdate();
    fb.setPropertyValue("Scale", 2.0);
    fb.setPropertyValue("Offset", 1.0);
    fb.endUpdate();
    EXPECT_EQ(port.getConnection().getPacketCount(), 1u);
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-1, 5));
}

TEST_F(ProcessingFbTest, ScalingRejectsArraysAndRecovers)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 4)))).build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Error");
    EXPECT_EQ(message(fb), "Input: arrays are not supported");
    source.value.setDescriptor(number().build());
    wait();
    EXPECT_EQ(status(fb), "Ok");
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {7});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, V{7});
}

TEST_F(ProcessingFbTest, SumLeavesOutAnotherUnitAndRemovesPorts)
{
    const auto fb = create<SumFb>();
    ASSERT_EQ(fb.getInputPorts().getCount(), 1u);
    Source a(context, "a", number().build());
    Source b(context, "b", number(SampleType::Int32).build());
    Source amps(context, "c", number().setUnit(Unit("A")).build());
    fb.getInputPorts()[0].connect(a.value);
    fb.getInputPorts()[1].connect(b.value);
    fb.getInputPorts()[2].connect(amps.value);
    wait();
    ASSERT_EQ(fb.getInputPorts().getCount(), 4u);
    EXPECT_EQ(status(fb), "Warning");
    EXPECT_NE(message(fb).find("SumPort_3"), std::string::npos) << message(fb);
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-2, 4));

    Sink sink(context, fb.getSignals()[0]);
    a.send<double>(0, {1, 2, 3});
    b.send<std::int32_t>(1, {10, 20});
    amps.send<double>(0, {100, 100, 100});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{12, 23}));
    EXPECT_EQ(sink.ticks, (Ticks{1, 2}));

    // The unit follows the first input that is left: no input has to be judged again
    for (int i = 0; i < 2; ++i)
    {
        fb.getInputPorts()[0].disconnect();
        wait();  // the port leaves on the scheduler
    }
    EXPECT_EQ(fb.getInputPorts().getCount(), 2u);
    EXPECT_EQ(status(fb), "Ok");
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getUnit(), Unit("A"));
}

TEST_F(ProcessingFbTest, StatisticsOverlapsAcrossPacketsAndRestartsAtAGap)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 4);
    fb.setPropertyValue("Overlap", 50);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(0, {0, 1, 2});
    wait();
    source.send<double>(3, {3, 4, 5, 6});
    wait();
    source.send<double>(100, {10, 10});
    wait();
    source.send<double>(102, {20, 20, 30, 30});
    wait();
    avg.take();
    EXPECT_EQ(avg.values, (V{1.5, 3.5, 15, 25}));
    EXPECT_EQ(avg.ticks, (Ticks{0, 2, 100, 102}));
}

TEST_F(ProcessingFbTest, StatisticsWindowChangesWhileRunning)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 4);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink rms(context, fb.getSignals()[1]);
    source.send<double>(0, {1, 1, 1});
    wait();
    fb.setPropertyValue("BlockSize", 2);
    source.send<double>(3, {9, 3, 3, 5, 5});
    wait();
    rms.take();
    EXPECT_EQ(rms.values, (V{3, 5}));
    EXPECT_EQ(rms.ticks, (Ticks{4, 6}));
}

TEST_F(ProcessingFbTest, WindowsOfInstancesStartedAtDifferentTimesAlign)
{
    const auto parent = create<StatisticsParentFb>();
    parent.setPropertyValue("BlockSize", 4);
    const auto a = parent.addFunctionBlock("TestStatisticsInstance");
    const auto b = parent.addFunctionBlock("TestStatisticsInstance");
    Source sa(context, "a", number().build());
    Source sb(context, "b", number().build());
    a.getInputPorts()[0].connect(sa.value);
    b.getInputPorts()[0].connect(sb.value);
    const auto sum = createWithImplementation<IFunctionBlock, SumFb>(FbArgs{nullptr, context, nullptr, "sum"});
    wait();
    sum.getInputPorts()[0].connect(a.getSignals()[0]);
    sum.getInputPorts()[1].connect(b.getSignals()[0]);
    wait();
    Sink sink(context, sum.getSignals()[0]);
    sa.send<double>(0, V(16, 1.0));
    sb.send<double>(3, V(13, 2.0));
    wait();
    sink.take();
    EXPECT_EQ(status(sum), "Ok") << message(sum);
    EXPECT_EQ(sink.values, (V{3, 3, 3}));
    EXPECT_EQ(sink.ticks, (Ticks{4, 8, 12}));
}

TEST_F(ProcessingFbTest, SavedParentRestoresItsInstances)
{
    const auto saved = create<StatisticsParentFb>();
    saved.setPropertyValue("BlockSize", 3);
    saved.addFunctionBlock("TestStatisticsInstance");
    saved.removeFunctionBlock(saved.addFunctionBlock("TestStatisticsInstance"));
    saved.addFunctionBlock("TestStatisticsInstance");
    const auto config = PropertyObject();
    config.addProperty(StringProperty("LocalId", "named"));
    saved.addFunctionBlock("TestStatisticsInstance", config);
    const auto serializer = JsonSerializer();
    saved.asPtr<IUpdatable>().serializeForUpdate(serializer);

    const auto loaded = create<StatisticsParentFb>();
    JsonDeserializer().update(loaded.asPtr<IUpdatable>(), serializer.getOutput());
    ASSERT_EQ(loaded.getFunctionBlocks().getCount(), 3u);
    const auto fb = loaded.getFunctionBlocks()[2];
    EXPECT_EQ(fb.getLocalId(), "named");

    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 3});
    wait();
    avg.take();
    EXPECT_EQ(avg.values, V{2});
}

TEST_F(ProcessingFbTest, SettingsChangeWhileDataFlows)
{
    const auto parent = create<ScaleParentFb>();
    std::vector<std::unique_ptr<Source>> sources;
    std::vector<std::unique_ptr<Sink>> sinks;
    for (int i = 0; i < 4; ++i)
    {
        const auto fb = parent.addFunctionBlock("TestScaleInstance");
        sources.push_back(std::make_unique<Source>(context, fmt::format("s{}", i), number().build()));
        fb.getInputPorts()[0].connect(sources.back()->value);
        wait();
        sinks.push_back(std::make_unique<Sink>(context, fb.getSignals()[0]));
    }

    static constexpr int packets = 2000;
    std::vector<std::thread> writers;
    for (auto& source : sources)
        writers.emplace_back([&source] { for (int i = 0; i < packets; ++i) source->send<double>(10 * i, V(10, 1.0)); });
    for (int i = 1; i <= 200; ++i)
        parent.setPropertyValue("Scale", static_cast<double>(i));
    for (auto& writer : writers)
        writer.join();
    wait();

    for (auto& sink : sinks)
    {
        sink->take();
        ASSERT_EQ(sink->values.size(), 10u * packets);
        for (SizeT i = 1; i < sink->values.size(); ++i)
        {
            ASSERT_GE(sink->values[i], sink->values[i - 1]);
            ASSERT_EQ(sink->ticks[i], sink->ticks[i - 1] + 1);
        }
    }
}

TEST_F(ProcessingFbTest, WindowLongerThanOneRead)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 150000);
    Source source(context, "s", number().build(), 1000000);
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(0, V(400000, 2.0));
    wait();
    avg.take();
    EXPECT_EQ(avg.values, (V{2, 2}));
    EXPECT_EQ(avg.ticks, (Ticks{0, 150000}));
}

TEST_F(ProcessingFbTest, ThrowingProcessStopsUntilASettingChanges)
{
    const auto fb = create<LimitFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 3, 4});
    wait();
    source.send<double>(4, {6, 7});
    wait();
    EXPECT_EQ(message(fb), "over the limit");
    source.send<double>(6, {8});
    wait();
    fb.setPropertyValue("Limit", 100.0);
    EXPECT_EQ(status(fb), "Ok");
    source.send<double>(7, {9, 10, 11, 12});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{3, 4, 11, 12}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 7, 8}));
}

TEST_F(ProcessingFbTest, ClearedSettingReturnsToItsDefault)
{
    const auto parent = create<ScaleParentFb>();
    const auto fb = parent.addFunctionBlock("TestScaleInstance");
    parent.setPropertyValue("Scale", 5.0);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-5, 10));
    parent.clearPropertyValue("Scale");
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(-1, 2));
}

TEST_F(ProcessingFbTest, OneInputKeepsMoreThanFiveSecondsQueued)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());  // 1 kHz
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);

    std::promise<void> release;
    const auto blocked = release.get_future().share();
    for (int i = 0; i < 2; ++i)
        context.getScheduler().scheduleWork(Work([blocked] { blocked.wait(); }));
    for (int i = 0; i < 100; ++i)
        source.send<double>(1000 * i, V(1000, 1.0));
    release.set_value();
    wait();
    sink.take();
    EXPECT_EQ(sink.values.size(), 100000u);
}

TEST_F(ProcessingFbTest, ExplicitDomainIsAnErrorUntilItIsLinear)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build(), 1000, ExplicitDataRule());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Error");
    source.domain.setDescriptor(DataDescriptorBuilderCopy(source.domainDescriptor).setRule(LinearDataRule(1, 0)).build());
    wait();
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {7});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, V{7});
}

TEST_F(ProcessingFbTest, WindowsCountFromTheRuleStart)
{
    const auto fb = create<StatisticsFb>();
    fb.setPropertyValue("BlockSize", 4);
    Source source(context, "s", number().build(), 1000, LinearDataRule(10, 30));
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink avg(context, fb.getSignals()[0]);
    source.send<double>(20, {0, 0, 0, 1, 1, 1, 1});  // ticks 50 to 110; windows start on multiples of 40
    wait();
    avg.take();
    EXPECT_EQ(avg.values, V{1});
    EXPECT_EQ(avg.ticks, Ticks{80});
}

TEST_F(ProcessingFbTest, NewInputDescriptorAppliesFromItsPacketOn)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2});
    source.value.setDescriptor(number(SampleType::Int16).setValueRange(daq::Range(0, 9)).build());
    source.send<std::int16_t>(2, {3, 4});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{1, 2, 3, 4}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 2, 3}));
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getValueRange(), daq::Range(0, 9));
}

TEST_F(ProcessingFbTest, ReconnectsAfterADisconnect)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number().build());
    for (Int i = 0; i < 3; ++i)
    {
        fb.getInputPorts()[0].connect(source.value);
        wait();
        EXPECT_EQ(status(fb), "Ok") << message(fb);
        Sink sink(context, fb.getSignals()[0]);
        source.send<double>(10 * i, {static_cast<double>(i)});
        wait();
        sink.take();
        EXPECT_EQ(sink.values, V{static_cast<double>(i)});
        fb.getInputPorts()[0].disconnect();
        wait();
        EXPECT_EQ(status(fb), "Warning");
    }
}

TEST_F(ProcessingFbTest, ArraysAreConvertedAndWindowed)
{
    const auto fb = create<ArrayFb>();
    Source source(context, "s",
                  number(SampleType::Int16).setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 3)))).build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    ASSERT_EQ(status(fb), "Ok");
    Sink sink(context, fb.getSignals()[0]);

    using Row = std::array<std::int16_t, 3>;
    source.send<Row>(0, {Row{1, 2, 3}, Row{10, 20, 30}, Row{100, 200, 300}});
    source.send<Row>(3, {Row{1000, 2000, 3000}});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{11, 22, 33, 110, 220, 330, 1100, 2200, 3300}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 2}));

    source.value.setDescriptor(number().build());
    source.send<double>(4, {1, 2});
    wait();
    sink.values.clear();
    sink.take();
    EXPECT_EQ(sink.values, V{3});
}

TEST_F(ProcessingFbTest, StructsAndComplexNumbersAreReadAsTheyAre)
{
    const auto fb = create<OwnTypeFb>();
    const auto field = [](const char* name) { return DataDescriptorBuilder().setSampleType(SampleType::Int32).setName(name).build(); };
    const auto point = DataDescriptorBuilder()
                           .setSampleType(SampleType::Struct)
                           .setName("Point")
                           .setStructFields(List<IDataDescriptor>(field("x"), field("y"), field("z")))
                           .build();
    Source source(context, "s", point);
    fb.getInputPorts()[0].connect(source.value);
    wait();
    ASSERT_EQ(status(fb), "Ok") << message(fb);
    Sink sink(context, fb.getSignals()[0]);
    source.send<Point>(0, {{1, 2, 3}, {4, 5, 6}, {7, 8, 9}});
    wait();
    source.value.setDescriptor(number(SampleType::ComplexFloat32).build());
    source.send<std::complex<float>>(3, {{1, 2}, {3, 4}});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{7, 13, 4}));

    source.value.setDescriptor(number(SampleType::Int8).build());
    wait();
    EXPECT_EQ(status(fb), "Error");
    source.value.setDescriptor(DataDescriptorBuilder().setSampleType(SampleType::Binary).build());
    wait();
    EXPECT_EQ(status(fb), "Error");
}

TEST_F(ProcessingFbTest, StructsNeedTheirOwnReadType)
{
    const auto fb = create<ScaleFb>();
    Source source(context, "s", number(SampleType::ComplexFloat64).build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Error");
}

TEST_F(ProcessingFbTest, FixedBufferIsNeitherGrownNorMoved)
{
    const auto fb = create<FixedBufferFb>();
    auto* impl = static_cast<FixedBufferFb*>(fb.getObject());
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
    source.send<double>(10, {10});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{1, 2, 3, 4, 5, 6, 7, 8, 9, 10}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
    EXPECT_EQ(impl->largestCall, 4u);
    EXPECT_EQ(impl->buffers.size(), 1u);
}

TEST_F(ProcessingFbTest, AnotherBufferSizeKeepsTheOverlap)
{
    const auto fb = create<FixedBufferFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {0, 1, 2});
    wait();
    fb.setPropertyValue("Buffer", 100);
    source.send<double>(3, {3, 4});
    wait();
    sink.take();
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 2, 3}));

    fb.setPropertyValue("Window", 200);
    EXPECT_EQ(status(fb), "Error");
    EXPECT_EQ(message(fb), "The buffer (100) must hold at least the window (200)");
    fb.setPropertyValue("Window", 100);
    EXPECT_EQ(status(fb), "Ok");
}

TEST_F(ProcessingFbTest, ReadsIntoTheBlocksCircularBuffers)
{
    const auto fb = create<RingFb>();
    Source a(context, "a", number().build());
    Source b(context, "b", number(SampleType::Int32).build());
    fb.getInputPorts()[0].connect(a.value);
    fb.getInputPorts()[1].connect(b.value);
    wait();
    ASSERT_EQ(status(fb), "Ok") << message(fb);
    Sink sink(context, fb.getSignals()[0]);

    V expected;
    V sent;
    Ticks ticks;
    for (int packet = 0, tick = 0; packet < 40; ++packet)
    {
        V va;
        std::vector<std::int32_t> vb;
        for (int i = 0; i < 1 + packet % 13; ++i, ++tick)
        {
            va.push_back(tick * tick);
            vb.push_back(-7 * tick);
            sent.push_back(va.back() + vb.back());
            ticks.push_back(tick);
            const SizeT n = sent.size();
            expected.push_back(sent[n - 1] + (n > 1 ? sent[n - 2] : 0) + (n > 2 ? sent[n - 3] : 0));
        }
        a.send<double>(tick - static_cast<Int>(va.size()), va);
        b.send<std::int32_t>(tick - static_cast<Int>(vb.size()), vb);
        if (packet % 3 == 0)
            wait();
    }
    wait();
    sink.take();
    EXPECT_EQ(sink.values, expected);
    EXPECT_EQ(sink.ticks, ticks);
}

TEST_F(ProcessingFbTest, OwnBuffersNeedNoneForAnInputLeftOut)
{
    const auto fb = create<OwnBufferSumFb>();
    Source amps(context, "a", number().setUnit(Unit("A")).build());
    Source volts(context, "v", number().build());
    fb.getInputPorts()[0].connect(amps.value);
    fb.getInputPorts()[1].connect(volts.value);
    wait();
    ASSERT_EQ(status(fb), "Warning");
    Sink sink(context, fb.getSignals()[0]);
    amps.send<double>(0, {9, 9, 9, 9, 9});
    volts.send<double>(0, {1, 2, 3, 4, 5});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{1, 2, 3, 4, 5}));
}

TEST_F(ProcessingFbTest, OwnBufferMistakesAreReported)
{
    const auto fb = create<RingFb>();
    Source a(context, "a", number().build());
    Source b(context, "b", number().build());
    fb.getInputPorts()[0].connect(a.value);
    fb.getInputPorts()[1].connect(b.value);
    wait();
    fb.setPropertyValue("Window", 3);
    EXPECT_EQ(message(fb), "A block with its own buffers cuts its own windows");
    fb.setPropertyValue("Window", 1);
    fb.setPropertyValue("Size", 0);
    a.send<double>(0, {1});
    b.send<double>(0, {1});
    wait();
    EXPECT_EQ(message(fb), "The block's own buffers have no room");
    fb.setPropertyValue("Size", 5);
    EXPECT_EQ(status(fb), "Ok");

    const auto forgetful = create<ForgetfulFb>();
    forgetful.getInputPorts()[0].connect(a.value);
    wait();
    a.send<double>(1, {1});
    wait();
    EXPECT_EQ(message(forgetful), "A block that uses its own buffers must override provideBuffers");
}

TEST_F(ProcessingFbTest, AParserMakesTheMemberFromAnObject)
{
    const PropertyObjectPtr object = PropertyObject();
    std::vector<double> weights;
    int calls = 0;
    const SettingsBinder bind(object, [&calls] { ++calls; });
    bind(weights, ListProperty("Weights", List<IFloat>(1.0, 2.0)), [](const BaseObjectPtr& value)
    {
        std::vector<double> parsed;
        for (const FloatPtr weight : value.asPtr<IList>())
            parsed.push_back(weight);
        return parsed;
    });
    ASSERT_EQ(weights, (V{1, 2}));
    object.setPropertyValue("Weights", List<IFloat>(3.0));
    ASSERT_EQ(weights, V{3});
    ASSERT_EQ(calls, 1);
}

TEST_F(ProcessingFbTest, SelectionsAndEnumerationsBindToAnEnum)
{
    enum class Mode { Peak, Rms, Mean };
    const auto typeManager = TypeManager();
    typeManager.addType(EnumerationType("Mode", List<IString>("Peak", "Rms", "Mean")));

    const PropertyObjectPtr object = PropertyObject();
    Mode selected{};
    Mode enumerated{};
    int calls = 0;
    const SettingsBinder bind(object, [&calls] { ++calls; });
    bind(selected, SelectionProperty("Selected", List<IString>("Peak", "Rms", "Mean"), 1));
    bind(enumerated, EnumerationProperty("Enumerated", Enumeration("Mode", "Rms", typeManager)));
    ASSERT_EQ(selected, Mode::Rms);
    ASSERT_EQ(enumerated, Mode::Rms);

    object.setPropertyValue("Selected", 2);
    object.setPropertyValue("Enumerated", Enumeration("Mode", "Mean", typeManager));
    ASSERT_EQ(selected, Mode::Mean);
    ASSERT_EQ(enumerated, Mode::Mean);
    ASSERT_EQ(calls, 2);
}

TEST_F(ProcessingFbTest, OutputTimeIsTheChosenSampleOfTheWindow)
{
    const auto fb = create<TimedFb>();
    fb.setPropertyValue("Hop", 1);
    fb.setPropertyValue("Time", 3);
    Source source(context, "s", number().build(), 1000, LinearDataRule(10, 5));
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(100, {0, 1, 2, 3, 4});
    wait();
    source.send<double>(150, {5});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{0, 1, 2}));
    EXPECT_EQ(sink.ticks, (Ticks{135, 145, 155}));
    EXPECT_EQ(static_cast<TimedFb*>(fb.getObject())->windowTicks, (Ticks{100, 110, 120}));
}

TEST_F(ProcessingFbTest, OutputTimeOutsideTheWindowIsAnError)
{
    const auto fb = create<TimedFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    fb.setPropertyValue("Time", 4);
    wait();
    EXPECT_EQ(message(fb), "The output time (sample 4) must be inside the window (4)");
    fb.setPropertyValue("Time", 3);
    EXPECT_EQ(status(fb), "Ok") << message(fb);
}

TEST_F(ProcessingFbTest, OutputsTimedByDifferentSamplesAlign)
{
    const auto first = create<TimedFb>();
    const auto newest = create<TimedFb>();
    newest.setPropertyValue("Time", 3);
    Source source(context, "s", number().build());
    first.getInputPorts()[0].connect(source.value);
    newest.getInputPorts()[0].connect(source.value);
    const auto sum = create<SumFb>();
    wait();
    sum.getInputPorts()[0].connect(first.getSignals()[0]);
    sum.getInputPorts()[1].connect(newest.getSignals()[0]);
    wait();
    Sink sink(context, sum.getSignals()[0]);
    source.send<double>(0, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    wait();
    sink.take();
    EXPECT_EQ(status(sum), "Ok") << message(sum);
    EXPECT_EQ(sink.values, (V{5, 13}));  // the windows from 4 and 1, and from 8 and 5
    EXPECT_EQ(sink.ticks, (Ticks{4, 8}));
}

TEST_F(ProcessingFbTest, StartsAtTheFirstSampleWhenAsked)
{
    const auto fb = create<TimedFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    const auto next = create<ScaleFb>();
    fb.setPropertyValue("AtOnce", True);
    next.getInputPorts()[0].connect(fb.getSignals()[0]);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    Sink nextSink(context, next.getSignals()[0]);
    source.send<double>(3, {3, 4, 5, 6, 7, 8, 9, 10});
    wait();
    source.send<double>(101, {101, 102, 103, 104});  // a gap, to another remainder of the hop
    wait();
    fb.setPropertyValue("AtOnce", False);
    source.send<double>(105, {105, 106, 107, 108, 109, 110, 111});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{3, 7, 101, 108}));
    EXPECT_EQ(sink.ticks, (Ticks{3, 7, 101, 108}));
    nextSink.take();
    EXPECT_EQ(status(next), "Ok") << message(next);
    EXPECT_EQ(nextSink.values, sink.values);
    EXPECT_EQ(nextSink.ticks, sink.ticks);
}

TEST_F(ProcessingFbTest, WarningsLeaveTheBlockRunning)
{
    const auto fb = create<RootFb>();
    Source source(context, "s", float64());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Warning");
    EXPECT_EQ(message(fb), "no value range");
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {4, -1, -2});
    wait();
    EXPECT_EQ(status(fb), "Warning");
    EXPECT_EQ(message(fb), "no value range; negative: -2");
    source.send<double>(3, {-3});
    wait();
    EXPECT_EQ(message(fb), "no value range; negative: -3");
    source.send<double>(4, {9});
    wait();
    EXPECT_EQ(message(fb), "no value range; negative: -3");
    source.send<double>(5, {100});
    wait();
    EXPECT_EQ(message(fb), "no value range");

    source.value.setDescriptor(number().build());
    wait();
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    sink.take();
    ASSERT_EQ(sink.values.size(), 6u);
    EXPECT_EQ(sink.values[0], 2);
    EXPECT_TRUE(std::isnan(sink.values[1]) && std::isnan(sink.values[2]) && std::isnan(sink.values[3]));
    EXPECT_EQ(sink.values[4], 3);
}

TEST_F(ProcessingFbTest, AProcessWarningEndsWithConfigureAndAnErrorReplacesIt)
{
    const auto fb = create<RootFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    source.send<double>(0, {-1});
    wait();
    EXPECT_EQ(message(fb), "negative: -1");
    fb.setPropertyValue("Handles", False);
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    source.send<double>(1, {-1});
    wait();
    EXPECT_EQ(status(fb), "Error");
    EXPECT_EQ(message(fb), "negative");
}

TEST_F(ProcessingFbTest, TheGroupsModeDecidesWhatAnInstanceShows)
{
    const auto group = create<ModeParentFb>();
    const auto fb = group.addFunctionBlock("TestModeInstance");
    EXPECT_EQ(visible(group), Names{"Mode"});
    EXPECT_EQ(visible(fb), (Names{"Name", "RmsValue"}));
    group.setPropertyValue("Mode", 1);  // no input is connected
    EXPECT_EQ(visible(group), (Names{"Mode", "Limit"}));
    EXPECT_EQ(visible(fb), (Names{"Name", "PeakValue"}));
    EXPECT_EQ(visible(group.addFunctionBlock("TestModeInstance")), (Names{"Name", "PeakValue"}));

    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    source.send<double>(0, {1, -7, 2});
    wait();
    EXPECT_EQ(fb.getPropertyValue("PeakValue"), 7.0);
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    EXPECT_THROW(fb.setPropertyValue("PeakValue", 1.0), AccessDeniedException);
}

TEST_F(ProcessingFbTest, OwnSettingsStayWhenTheCommonOnesChange)
{
    const auto group = create<ModeParentFb>();
    const auto a = group.addFunctionBlock("TestModeInstance");
    const auto b = group.addFunctionBlock("TestModeInstance");
    Source source(context, "s", number().build());
    a.getInputPorts()[0].connect(source.value);
    b.getInputPorts()[0].connect(source.value);
    wait();
    a.setPropertyValue("Name", "mine");
    EXPECT_EQ(a.getSignals()[0].getDescriptor().getName(), "mine");
    group.setPropertyValue("Mode", 1);
    EXPECT_EQ(a.getSignals()[0].getDescriptor().getName(), "mine");
    EXPECT_EQ(b.getSignals()[0].getDescriptor().getName(), "out");
    EXPECT_FALSE(group.hasProperty("Name"));
    a.clearPropertyValue("Name");
    EXPECT_EQ(a.getSignals()[0].getDescriptor().getName(), "out");
}

TEST_F(ProcessingFbTest, ABlockWithoutAGroupHasBothKindsOfSettings)
{
    struct BothFb final : ProcessingFb<ScaleSettings, LimitSettings>
    {
        explicit BothFb(const FbArgs& args)
            : ProcessingFb(makeFbType("Both", "Both", "", FunctionBlockInputPolicy::Fixed, nullptr), args, {"Input"}, {"Output"})
        {
        }
        void settingsChanged() override { ++changes; }
        void configure(FbSetup& setup) override { setup.setOutput(0, float64()); }
        void process(const FbSamples&) override {}
        int changes = 0;
    };
    const auto both = create<BothFb>();
    EXPECT_EQ(visible(both), (Names{"Scale", "Offset", "Limit"}));
    both.beginUpdate();
    both.setPropertyValue("Scale", 2.0);
    both.setPropertyValue("Limit", 1.0);
    both.endUpdate();
    EXPECT_EQ(static_cast<BothFb*>(both.getObject())->changes, 1);
}

TEST_F(ProcessingFbTest, SavedOwnSettingsAndRulesAreRestored)
{
    const auto saved = create<ModeParentFb>();
    saved.addFunctionBlock("TestModeInstance");
    saved.addFunctionBlock("TestModeInstance").setPropertyValue("Name", "mine");
    saved.setPropertyValue("Mode", 1);
    const auto serializer = JsonSerializer();
    saved.asPtr<IUpdatable>().serializeForUpdate(serializer);

    const auto loaded = create<ModeParentFb>();
    JsonDeserializer().update(loaded.asPtr<IUpdatable>(), serializer.getOutput());
    ASSERT_EQ(loaded.getFunctionBlocks().getCount(), 2u);
    const auto fb = loaded.getFunctionBlocks()[1];
    EXPECT_EQ(loaded.getFunctionBlocks()[0].getPropertyValue("Name"), "out");
    EXPECT_EQ(fb.getPropertyValue("Name"), "mine");
    EXPECT_EQ(visible(fb), (Names{"Name", "PeakValue"}));
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(fb.getSignals()[0].getDescriptor().getName(), "mine");
}

TEST_F(ProcessingFbTest, ThrowingSettingsChangedIsAnErrorUntilFixed)
{
    const auto group = create<ModeParentFb>();
    const auto fb = group.addFunctionBlock("TestModeInstance");
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    fb.setPropertyValue("Name", "");
    EXPECT_EQ(status(fb), "Error");
    EXPECT_EQ(message(fb), "no name");
    fb.setPropertyValue("Name", "x");
    EXPECT_EQ(status(fb), "Ok") << message(fb);
}

TEST_F(ProcessingFbTest, TheGroupWarnsWhileAnInstanceIsInError)
{
    const auto group = create<ScaleParentFb>();
    const auto a = group.addFunctionBlock("TestScaleInstance");
    const auto b = group.addFunctionBlock("TestScaleInstance");
    EXPECT_EQ(status(group), "Ok");  // not connected is no error
    Source good(context, "good", number().build());
    Source text(context, "text", DataDescriptorBuilder().setSampleType(SampleType::String).build());
    Source array(context, "array", number().setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 4)))).build());
    a.getInputPorts()[0].connect(text.value);
    wait();
    EXPECT_EQ(status(group), "Warning");
    EXPECT_EQ(message(group), "Nested function blocks in error: 1");
    b.getInputPorts()[0].connect(array.value);
    wait();
    EXPECT_EQ(message(group), "Nested function blocks in error: 2");
    a.getInputPorts()[0].connect(good.value);
    wait();
    EXPECT_EQ(message(group), "Nested function blocks in error: 1");
    group.removeFunctionBlock(b);
    EXPECT_EQ(status(group), "Ok") << message(group);
}

TEST_F(ProcessingFbTest, TheGroupStatusEndsRightWhenInstancesChangeAtOnce)
{
    const auto group = create<ScaleParentFb>();
    std::vector<std::unique_ptr<Source>> sources;
    for (int i = 0; i < 4; ++i)
    {
        sources.push_back(std::make_unique<Source>(context, "s" + std::to_string(i), number().build()));
        group.addFunctionBlock("TestScaleInstance").getInputPorts()[0].connect(sources.back()->value);
    }
    const auto bad = number().setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 4)))).build();
    const auto toggle = [&](int rounds, bool endBad)
    {
        std::vector<std::thread> threads;
        for (auto& source : sources)
            threads.emplace_back([&, value = source->value]
            {
                for (int i = 0; i < rounds; ++i)
                {
                    value.setDescriptor(bad);
                    value.setDescriptor(number().build());
                }
                if (endBad)
                    value.setDescriptor(bad);
            });
        for (auto& thread : threads)
            thread.join();
        wait();
    };
    for (int i = 0; i < 10; ++i)
    {
        toggle(5, true);
        ASSERT_EQ(message(group), "Nested function blocks in error: 4");
        toggle(5, false);
        ASSERT_EQ(status(group), "Ok") << message(group);
    }
}

TEST_F(ProcessingFbTest, RefusedInputsSayWhy)
{
    const auto fb = create<OwnTypeFb>();
    Source text(context, "text", DataDescriptorBuilder().setSampleType(SampleType::String).build());
    fb.getInputPorts()[0].connect(text.value);
    wait();
    EXPECT_EQ(message(fb), "Input: String samples are not supported");
    Source small(context, "small", number(SampleType::Int8).build());
    fb.getInputPorts()[0].connect(small.value);
    wait();
    EXPECT_EQ(message(fb), "Input: 8-bit integers are not supported");
    Source array(context, "array", number(SampleType::Float32).setDimensions(List<IDimension>(Dimension(LinearDimensionRule(1, 0, 2)))).build());
    fb.getInputPorts()[0].connect(array.value);
    wait();
    EXPECT_EQ(message(fb), "Input: arrays are not supported");
}

TEST_F(ProcessingFbTest, WrongOutputIndexNamesTheOutput)
{
    const auto fb = create<OwnTypeFb>();
    Source source(context, "s", number(SampleType::Int16).build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(message(fb), "configure set output index 1; number of outputs: 1");
}

// The reader, not the block, listens to the ports
TEST_F(ProcessingFbTest, ConnectionsCannotFormACycle)
{
    const auto parent = create<ScaleParentFb>();
    const auto first = parent.addFunctionBlock("TestScaleInstance");
    const auto second = parent.addFunctionBlock("TestScaleInstance");
    EXPECT_THROW(first.getInputPorts()[0].connect(first.getSignals()[0]), CyclicReferenceException);
    second.getInputPorts()[0].connect(first.getSignals()[0]);
    EXPECT_THROW(first.getInputPorts()[0].connect(second.getSignals()[0]), CyclicReferenceException);
    EXPECT_FALSE(first.getInputPorts()[0].getSignal().assigned());
}

TEST_F(ProcessingFbTest, AddedOutputKeepsItsConnectionInAnotherPlace)
{
    const auto record = [](const std::vector<std::string>& names)
    {
        auto fields = List<IDataDescriptor>();
        for (const auto& name : names)
            fields.pushBack(DataDescriptorBuilder().setSampleType(SampleType::Int32).setName(name).build());
        return DataDescriptorBuilder().setSampleType(SampleType::Struct).setName("Record").setStructFields(fields).build();
    };
    const auto fb = create<FieldsFb>();
    Source source(context, "s", record({"a", "b"}));
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(ids(fb.getSignals()), (Names{"a", "b"}));

    Sink sink(context, fb.getSignals()[1]);
    source.send<std::int32_t>(0, {1, 2});
    source.value.setDescriptor(record({"b", "c", "d"}));
    source.send<std::int32_t>(2, {3, 4, 5});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 3}));

    fb.getInputPorts()[0].disconnect();
    wait();
    EXPECT_EQ(ids(fb.getSignals()), (Names{"b", "c", "d"}));
}

TEST_F(ProcessingFbTest, OutputTimeIsShifted)
{
    const auto fb = create<FieldsFb>();
    Source source(context,
                  "s",
                  DataDescriptorBuilder()
                      .setSampleType(SampleType::Struct)
                      .setName("Record")
                      .setStructFields(List<IDataDescriptor>(DataDescriptorBuilder().setSampleType(SampleType::Int32).setName("a").build()))
                      .build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<std::int32_t>(5, {1, 2});
    wait();
    fb.setPropertyValue("Delay", -100);
    source.send<std::int32_t>(7, {3});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{1, 2, 3}));
    EXPECT_EQ(sink.ticks, (Ticks{5, 6, -93}));
}

TEST_F(ProcessingFbTest, RemovedWhileDataFlows)
{
    const auto parent = create<ScaleParentFb>();
    Source source(context, "s", number().build());
    std::atomic<bool> stop{false};
    std::thread writer([&]
    {
        for (Int i = 0; !stop; ++i)
            source.send<double>(10 * i, V(10, 1.0));
    });
    for (int i = 0; i < 100; ++i)
    {
        const auto fb = parent.addFunctionBlock("TestScaleInstance");
        fb.getInputPorts()[0].connect(source.value);
        parent.setPropertyValue("Scale", static_cast<double>(i));
        parent.removeFunctionBlock(fb);
        EXPECT_TRUE(fb.isRemoved());
    }
    stop = true;
    writer.join();
    EXPECT_EQ(parent.getFunctionBlocks().getCount(), 0u);
}

TEST_F(ProcessingFbTest, ASettingChangesThePortsAndOutputs)
{
    const auto fb = create<PhasePowerFb>();
    EXPECT_EQ(ids(fb.getInputPorts()), (Names{"U1", "I1"}));
    EXPECT_EQ(ids(fb.getSignals()), (Names{"P1"}));
    std::vector<std::unique_ptr<Source>> sources;
    for (int i = 0; i < 6; ++i)
        sources.push_back(std::make_unique<Source>(context, "s" + std::to_string(i), number().build()));
    const auto send = [&](Int offset, SizeT count)
    {
        for (SizeT i = 0; i < count; ++i)
            sources[i]->send<double>(offset, {static_cast<double>(i + 1), 10});
        wait();
    };
    for (SizeT i = 0; i < 2; ++i)
        fb.getInputPorts()[i].connect(sources[i]->value);
    wait();
    Sink p1(context, fb.getSignals()[0]);
    send(0, 2);

    fb.setPropertyValue("ThreePhase", True);
    EXPECT_EQ(ids(fb.getInputPorts()), (Names{"U1", "I1", "U2", "I2", "U3", "I3"}));
    EXPECT_EQ(ids(fb.getSignals()), (Names{"P1", "P2", "P3"}));
    EXPECT_EQ(fb.getInputPorts()[0].getSignal(), sources[0]->value);
    EXPECT_EQ(status(fb), "Warning");
    for (SizeT i = 2; i < 6; ++i)
        fb.getInputPorts()[i].connect(sources[i]->value);
    wait();
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    Sink p3(context, fb.getSignals()[2]);
    send(10, 6);
    p3.take();
    EXPECT_EQ(p3.values, (V{30, 100}));

    fb.setPropertyValue("ThreePhase", False);
    EXPECT_EQ(ids(fb.getInputPorts()), (Names{"U1", "I1"}));
    EXPECT_EQ(ids(fb.getSignals()), (Names{"P1"}));
    EXPECT_EQ(sources[2]->value.getConnections().getCount(), 0u);
    wait();
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    send(20, 2);
    p1.take();
    EXPECT_EQ(p1.values, (V{2, 100, 2, 100, 2, 100}));
    EXPECT_EQ(p1.ticks, (Ticks{0, 1, 10, 11, 20, 21}));
}

TEST_F(ProcessingFbTest, SavedConnectionsFindPortsAndOutputsOfASetting)
{
    using Group = CommonSettingsFb<PhasePowerFb>;
    const auto saved = create<Group>();
    saved.setPropertyValue("ThreePhase", True);
    const auto first = saved.addFunctionBlock("TestPhasePowerInstance");
    const auto second = saved.addFunctionBlock("TestPhasePowerInstance");
    second.getInputPorts()[5].connect(first.getSignals()[2]);
    const auto serializer = JsonSerializer();
    saved.asPtr<IUpdatable>().serializeForUpdate(serializer);

    const auto loaded = create<Group>();
    JsonDeserializer().update(loaded.asPtr<IUpdatable>(), serializer.getOutput());
    ASSERT_EQ(loaded.getFunctionBlocks().getCount(), 2u);
    const auto port = loaded.getFunctionBlocks()[1].getInputPorts()[5];
    EXPECT_EQ(port.getLocalId(), "I3");
    ASSERT_TRUE(port.getSignal().assigned());
    EXPECT_EQ(port.getSignal(), loaded.getFunctionBlocks()[0].getSignals()[2]);
}

TEST_F(ProcessingFbTest, PortsChangeWhileDataFlows)
{
    const auto fb = create<PhasePowerFb>();
    Source u(context, "u", number().build());
    Source i(context, "i", number().build());
    fb.getInputPorts()[0].connect(u.value);
    fb.getInputPorts()[1].connect(i.value);
    std::atomic<bool> stop{false};
    Int next = 0;
    std::thread writer([&]
    {
        for (; !stop; next += 10)
        {
            u.send<double>(next, V(10, 2.0));
            i.send<double>(next, V(10, 3.0));
        }
    });
    for (int n = 0; n < 200; ++n)
        fb.setPropertyValue("ThreePhase", n % 2 == 0);
    stop = true;
    writer.join();
    wait();
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    Sink sink(context, fb.getSignals()[0]);
    u.send<double>(next, {2});
    i.send<double>(next, {3});
    wait();
    sink.take();
    ASSERT_FALSE(sink.values.empty());
    EXPECT_EQ(sink.values.back(), 6);
}

TEST_F(ProcessingFbTest, AFreeOutputSendsOnlyWhenTheBlockDoes)
{
    const auto fb = create<CrossingFb>();
    Source source(context, "s", number().build(), 1000, LinearDataRule(2, 100));
    fb.getInputPorts()[0].connect(source.value);
    wait();
    ASSERT_EQ(status(fb), "Ok") << message(fb);
    Sink copy(context, fb.getSignals()[0]);
    Sink crossing(context, fb.getSignals()[1]);
    source.send<double>(0, {1, 9, 9, 1});
    source.send<double>(8, {1, 1});
    source.send<double>(12, {1, 9});
    wait();
    copy.take();
    crossing.take();
    EXPECT_EQ(copy.values, (V{1, 9, 9, 1, 1, 1, 1, 9}));
    EXPECT_EQ(copy.ticks, (Ticks{100, 102, 104, 106, 108, 110, 112, 114}));
    EXPECT_EQ(crossing.values, (V{1, 0, 1}));
    EXPECT_EQ(crossing.ticks, (Ticks{102, 106, 114}));
}

TEST_F(ProcessingFbTest, ResultsArriveLaterFromAnotherThread)
{
    const auto fb = create<AsyncMaxFb>();
    const auto engine = static_cast<AsyncMaxFb*>(fb.getObject())->engine;
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 4, 3});
    wait();
    sink.take();
    EXPECT_TRUE(sink.values.empty());
    engine->finishAll();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 4}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 2}));

    // From before a configure
    source.send<double>(4, {5, 6});
    wait();
    fb.setPropertyValue("Scale", 10.0);
    engine->finishAll();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 4}));

    fb.setPropertyValue("CancelOlder", True);
    source.send<double>(6, {7, 8, 9, 1});
    wait();
    engine->finishAll();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 4, 90}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 2, 8}));

    source.send<double>(10, {-1, -1});
    wait();
    engine->finishAll();
    EXPECT_EQ(status(fb), "Error");
    EXPECT_EQ(message(fb), "negative maximum");
    fb.setPropertyValue("Scale", 1.0);
    EXPECT_EQ(status(fb), "Ok") << message(fb);
}

TEST_F(ProcessingFbTest, ResultsCanBeReadyBeforeProcessReturns)
{
    const auto fb = create<AsyncMaxFb>();
    fb.setPropertyValue("Immediate", True);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 4, 3});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 4}));
    source.send<double>(4, {-1, -1, 5, 6});
    wait();
    EXPECT_EQ(message(fb), "negative maximum");
    fb.setPropertyValue("Scale", 2.0);
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    source.send<double>(8, {7, 8});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 4, 16}));
}

TEST_F(ProcessingFbTest, ResultsAfterTheBlockIsGoneAreDropped)
{
    auto fb = create<AsyncMaxFb>();
    const auto engine = static_cast<AsyncMaxFb*>(fb.getObject())->engine;
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2, 3, 4});
    wait();
    const auto jobs = engine->jobs;
    ASSERT_EQ(jobs.size(), 2u);
    fb.remove();
    jobs[0]->done(1);
    fb.release();
    wait();
    jobs[1]->done(1);
    EXPECT_FALSE(sink.port.getSignal().assigned());
}

TEST_F(ProcessingFbTest, ABlockWithoutAReaderSendsFromAnotherThread)
{
    const auto fb = create<CounterFb>();
    EXPECT_EQ(status(fb), "Ok");
    Sink sink(context, fb.getSignals()[0]);
    fb.setPropertyValue("On", True);
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{0, 1, 2}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 10, 20}));
    EXPECT_EQ(fb.getSignals(search::Any()).getCount(), 2u);  // Count and its domain
}

TEST_F(ProcessingFbTest, ACompanyLayerAddsAnInterface)
{
    const auto fb = create<CompanyGainFb>();
    fb.setPropertyValue("Scale", 3.0);
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(status(fb), "Error");
    EXPECT_EQ(message(fb), "not logged in");
    checkErrorInfo(fb.asPtr<ITestLogin>()->login(String("key")));
    EXPECT_EQ(status(fb), "Ok") << message(fb);
    Sink sink(context, fb.getSignals()[0]);
    source.send<double>(0, {1, 2});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{3, 6}));
    checkErrorInfo(fb.asPtr<ITestLogin>()->login(String("wrong")));
    EXPECT_EQ(message(fb), "not logged in");

    const auto group = create<CompanyScaleGroup>();
    EXPECT_TRUE(group.supportsInterface<ITestLogin>());
    group.addFunctionBlock("TestScaleInstance");
    EXPECT_EQ(group.getFunctionBlocks().getCount(), 1u);
}

TEST_F(ProcessingFbTest, AddedOutputsFollowTheDescriptorAndCanBeFree)
{
    const auto fb = create<RangeFb>();
    const auto volts = [](Int high) { return number().setValueRange(daq::Range(0, high)).build(); };
    const auto all = [&] { return fb.getSignals(search::Any()).getCount(); };
    Source source(context, "s", volts(2));
    fb.getInputPorts()[0].connect(source.value);
    wait();
    EXPECT_EQ(ids(fb.getSignals()), (Names{"Volt0", "Volt1"}));
    EXPECT_EQ(all(), 3u);
    Sink sink(context, fb.getSignals()[1]);
    source.send<double>(0, {1});
    wait();
    fb.setPropertyValue("Free", True);
    EXPECT_EQ(all(), 4u);
    source.send<double>(1, {2});
    source.value.setDescriptor(volts(3));
    source.send<double>(2, {3});
    wait();
    EXPECT_EQ(ids(fb.getSignals()), (Names{"Volt0", "Volt1", "Volt2"}));
    fb.setPropertyValue("Free", False);
    EXPECT_EQ(all(), 4u);
    source.send<double>(3, {4});
    wait();
    sink.take();
    EXPECT_EQ(sink.values, (V{2, 3, 4, 5}));
    EXPECT_EQ(sink.ticks, (Ticks{0, 1, 2, 3}));
    source.value.setDescriptor(volts(1));
    wait();
    EXPECT_EQ(ids(fb.getSignals()), (Names{"Volt0"}));
}

TEST_F(ProcessingFbTest, OutputMistakesAreReported)
{
    const auto fb = create<RangeFb>();
    Source source(context, "s", number().build());
    fb.getInputPorts()[0].connect(source.value);
    wait();
    fb.setPropertyValue("Mistake", 1);
    EXPECT_EQ(message(fb), "Two outputs are named Volt0");
    auto afterASample = [&, offset = Int(0)](Int mistake, bool free) mutable
    {
        fb.setPropertyValue("Mistake", mistake);
        fb.setPropertyValue("Free", free);
        source.send<double>(offset++, {1});
        wait();
        return message(fb);
    };
    EXPECT_EQ(afterASample(2, true), "send to output index 9; number of outputs: 2");
    EXPECT_EQ(afterASample(3, true), "Output Volt0: send was called with another sample type");
    EXPECT_EQ(afterASample(4, false), "Output Volt0 is sent by the base");
    EXPECT_EQ(afterASample(5, false), "reconfigure was called from a function that the base calls");
    afterASample(0, true);
    EXPECT_EQ(status(fb), "Ok") << message(fb);
}

}
