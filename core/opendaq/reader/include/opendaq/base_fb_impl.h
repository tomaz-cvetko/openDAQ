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
#include <opendaq/data_descriptor_factory.h>
#include <opendaq/data_rule_factory.h>
#include <opendaq/function_block_impl.h>
#include <opendaq/packet_factory.h>
#include <opendaq/processing_fb_settings.h>
#include <opendaq/sample_type_traits.h>
#include <opendaq/search_filter_factory.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

BEGIN_NAMESPACE_OPENDAQ

// The outputs of a block, declared anew by every configure
class FbOutputSetup
{
public:
    explicit FbOutputSetup(SizeT outputCount)
        : outputs(outputCount)
    {
    }

    // One of the outputs named in setOutputs. With `ownDomain` the output is free: the block sends it itself, with its own times
    void setOutput(SizeT index, const DataDescriptorPtr& descriptor, const DataDescriptorPtr& ownDomain = nullptr)
    {
        if (index >= outputs.size())
            throw std::out_of_range(fmt::format("configure set output index {}; number of outputs: {}", index, outputs.size()));
        outputs[index].descriptor = descriptor;
        outputs[index].ownDomain = ownDomain;
    }

    // An output that depends on the inputs' descriptors, after the ones named in setOutputs. An id added again by the next
    // configure keeps its signal and its connections; one that is not is removed. While no input is read, all stay. Outputs
    // that depend only on settings belong in setOutputs: a saved connection finds them before the first descriptor arrives
    void addOutput(const std::string& id, const DataDescriptorPtr& descriptor, const DataDescriptorPtr& ownDomain = nullptr)
    {
        const auto sameId = [&id](const Output& output) { return output.id == id; };
        if (std::any_of(addedOutputs.begin(), addedOutputs.end(), sameId))
            throw std::invalid_argument(fmt::format("Two outputs are named {}", id));
        addedOutputs.push_back({id, descriptor, ownDomain});
    }

    // The block runs, with this text in its status until the next configure
    void warn(const std::string& text) { warnings.push_back(text); }

private:
    template <typename, typename, typename...>
    friend class BaseFb;

    struct Output
    {
        std::string id;
        DataDescriptorPtr descriptor;
        DataDescriptorPtr ownDomain;
    };

    std::vector<Output> outputs;
    std::vector<Output> addedOutputs;
    std::vector<std::string> warnings;
};

// With the inputs of a class that adds a way to read. `TInput` has at least a `port` and a `descriptor`
template <typename TInput>
class FbInputSetup : public FbOutputSetup
{
public:
    using FbOutputSetup::FbOutputSetup;

    // The `descriptor` of an input that is not read is null
    const std::vector<TInput>& inputs() const { return inputList; }

    // Leaves one input out. With fixed inputs, which the block needs, it is an error
    void reject(SizeT slot, const std::string& reason)
    {
        inputList.at(slot).descriptor = nullptr;
        rejected.push_back(fmt::format("{}: {}", inputList[slot].port.getLocalId(), reason));
    }

    void addInput(const TInput& input) { inputList.push_back(input); }

    bool anyInput() const
    {
        return std::any_of(inputList.begin(), inputList.end(), [](const TInput& input) { return input.descriptor.assigned(); });
    }

private:
    template <typename, typename, typename...>
    friend class BaseFb;

    std::vector<TInput> inputList;
    std::vector<std::string> rejected;
};

// The time between two configures of a block, for results that are ready later. Can be copied to and used from any thread
class FbRun
{
public:
    // The block was configured again, stopped or removed: a result of this run is no longer wanted
    bool ended() const { return !state || state->ended; }

    // Calls `function` under the block's lock, where it can send; false without the call if the run has ended. Throwing stops
    // the block as in process. From a function the base calls, which holds the lock already, it runs at once
    bool commit(const std::function<void()>& function) const { return !ended() && state->commit(function); }

private:
    template <typename, typename, typename...>
    friend class BaseFb;

    struct State
    {
        std::atomic<bool> ended{false};
        std::function<bool(const std::function<void()>&)> commit;
    };

    std::shared_ptr<State> state;
};

// Experimental: the API may change between releases
//
// What every block needs, without a way to read: settings, ports and outputs that can follow them, a status and results from
// other threads. ProcessingFb adds aligned windows. A block with its own reader or thread derives from this class
//
// `settings` are common to the blocks of a CommonSettingsFb, which then holds their properties; `own` are always declared on
// the block itself. Properties without a member are added in `declare` or the constructor
template <typename TSettings = NoFbSettings, typename TOwnSettings = NoFbSettings, typename... Interfaces>
class BaseFb : public FunctionBlockImpl<IFunctionBlock, Interfaces...>
{
public:
    using Settings = TSettings;

    void applyCommonSettings(const Settings& common)
    {
        auto lock = this->getRecursiveConfigLock2();
        settings = common;
        settingsApplied();
    }

    // For CommonSettingsFb: called with true when the block goes into error, with false when it leaves it or is removed
    void setOnErrorChanged(std::function<void(bool)> callback) { onErrorChanged = std::move(callback); }

protected:
    using Impl = FunctionBlockImpl<IFunctionBlock, Interfaces...>;

    // `notification` is how the ports report packets; None for a reader, which sets its own
    BaseFb(const FunctionBlockTypePtr& type, const FbArgs& args, PacketReadyNotification notification = PacketReadyNotification::None)
        : Impl(type, args.context, args.parent, args.localId)
        , notification(notification)
    {
        this->initComponentStatus();
        const SettingsBinder bind(this->objPtr,
                                  [this]
                                  {
                                      auto lock = this->getRecursiveConfigLock2();
                                      settingsApplied();
                                  });
        if (!args.commonSettings)
            settings.declare(bind);
        own.declare(bind);
    }

    // ---- for the block to override

    // Runs after `settings` or `own` changed, before configure and also while no input is read. For ports, outputs and
    // properties that depend on the settings. The constructor does not call it
    virtual void settingsChanged()
    {
    }

    // Runs before every configure. Throwing keeps the block stopped, with the text as its error, until the next reconfigure
    virtual void beforeConfigure()
    {
    }

    // Prepares the block and calls applyOutputs. False if there is nothing to run on yet; throwing reports an error and stops
    // the block until the next call
    virtual bool configureRun() = 0;

    // The ports of setInputs, in its order, or the connected ones of OneAlwaysEmpty. The ones left out are removed after the
    // call, so the block can still get a disconnect of a port it no longer knows
    virtual void inputsChanged(const std::vector<InputPortConfigPtr>& /*ports*/)
    {
    }

    // What the inputs add to the status
    virtual std::pair<ComponentStatus, std::string> inputStatus()
    {
        return {ComponentStatus::Ok, ""};
    }

    // ---- for the block to call

    // An id that stays keeps its port and its connection. Only from the constructor and settingsChanged. OneAlwaysEmpty takes
    // one id, the prefix of its ports, once in the constructor; the connections decide the rest
    void setInputs(const std::vector<std::string>& ids)
    {
        if (this->type.getInputPolicy() == FunctionBlockInputPolicy::OneAlwaysEmpty)
        {
            if (freePort.assigned())
                throw std::logic_error("The connections decide the ports of a block with one always empty port");
            portPrefix = ids.at(0);
            addFreePort();
            return inputsChanged(inputs);
        }
        checkUnique(ids);
        std::vector<InputPortConfigPtr> wanted;
        for (const auto& id : ids)
        {
            const auto existing = findById(inputs, id, [](const InputPortConfigPtr& port) { return port; });
            wanted.push_back(existing != inputs.end() ? *existing : this->createAndAddInputPort(id, notification));
        }
        if (wanted == inputs)
            return;
        std::vector<InputPortConfigPtr> left;
        for (const auto& port : inputs)
            if (std::find(wanted.begin(), wanted.end(), port) == wanted.end())
                left.push_back(port);
        replaceInputs(std::move(wanted), left);
    }

    // An id that stays keeps its signal and its connections. Only from the constructor and settingsChanged
    void setOutputs(const std::vector<std::string>& ids)
    {
        checkUnique(ids);
        if (sharedDomainId.empty() && !ids.empty())
            sharedDomainId = ids[0] + "Domain";
        std::vector<Output> wanted;
        for (const auto& id : ids)
            wanted.push_back(findOrCreateOutput(id));
        fixedOutputs = wanted.size();
        for (const auto& output : outputs)
            if (output.added && !containsId(ids, output.signal.getLocalId()))
                wanted.push_back(output);
        for (SizeT i = 0; i < wanted.size(); ++i)
            wanted[i].added = i >= fixedOutputs;
        replaceOutputs(std::move(wanted));
    }

    // For a change the base does not see, such as a login. From outside the functions the base calls
    void reconfigure()
    {
        if (callbackThread == std::this_thread::get_id())
            throw std::logic_error("reconfigure was called from a function that the base calls");
        auto lock = this->getRecursiveConfigLock2();
        reconfigureNoLock();
    }

    // The outputs lose their descriptors and the block stops until the next configure. Under the block's lock
    void fail(const std::string& reason)
    {
        endRun();
        for (const auto& output : outputs)
            setDescriptor(output.signal, nullptr);
        setStatus(ComponentStatus::Error, reason);
    }

    // In the status until it is replaced, also by an empty text, or until the next configure. Under the block's lock
    void showWarning(const std::string& text)
    {
        if (!running || text == runtimeWarning)
            return;
        runtimeWarning = text;
        report();
    }

    // Writes a read-only property. Only from the functions the base calls and from commit: they hold the block's lock, which
    // setProtectedPropertyValue would wait for
    void setReadOnlyValue(const StringPtr& name, const BaseObjectPtr& value)
    {
        checkErrorInfo(this->objPtr.template asPtr<IPropertyObjectInternal>(true)->setProtectedPropertyValueNoLock(name, value));
    }

    // From configure, process or commit
    FbRun currentRun() const { return run; }

    // One sample of a free output with an explicit Int64 domain. `time` includes the start of the input's domain rule, as
    // FbSamples::time does. From process or commit
    template <typename T>
    void send(SizeT index, Int time, const T& value)
    {
        send(index, &time, &value, 1);
    }

    template <typename T>
    void send(SizeT index, const Int* times, const T* values, SizeT count)
    {
        const auto& output = freeOutput(index);
        const DataDescriptorPtr domain = output.ownDomain.getDescriptor();
        if (domain.getSampleType() != SampleType::Int64 || domain.getRule().getType() != DataRuleType::Explicit)
            throw std::logic_error(fmt::format("Output {}: send needs an explicit Int64 domain", output.signal.getLocalId()));
        const DataDescriptorPtr descriptor = output.signal.getDescriptor();
        if (descriptor.getRawSampleSize() != sizeof(T) || descriptor.getSampleType() != SampleTypeFromType<T>::SampleType)
            throw std::logic_error(fmt::format("Output {}: send was called with another sample type", output.signal.getLocalId()));
        const auto domainPacket = DataPacket(domain, count);
        std::copy_n(times, count, static_cast<Int*>(domainPacket.getRawData()));
        const auto packet = DataPacketWithDomain(domainPacket, descriptor, count);
        std::copy_n(values, count, static_cast<T*>(packet.getRawData()));
        sendPacket(index, packet);
    }

    // A packet of a free output, with its domain packet, for any type and domain. From process or commit
    void sendPacket(SizeT index, const DataPacketPtr& packet)
    {
        const auto& output = freeOutput(index);
        const auto domainPacket = packet.getDomainPacket();
        if (!domainPacket.assigned())
            throw std::logic_error(fmt::format("Output {}: the packet has no domain packet", output.signal.getLocalId()));
        output.ownDomain.sendPacket(domainPacket);
        output.signal.sendPacket(packet);
    }

    Settings settings{};
    TOwnSettings own{};

    // ---- for a class that adds a way to read

    // Held together with the block's lock around every call into the block, so that commit knows its own thread has the lock
    class CallbackScope
    {
    public:
        explicit CallbackScope(BaseFb& fb)
            : thread(fb.callbackThread)
            , before(thread.exchange(std::this_thread::get_id()))
        {
        }

        ~CallbackScope() { thread = before; }

        CallbackScope(const CallbackScope&) = delete;
        CallbackScope& operator=(const CallbackScope&) = delete;

    private:
        std::atomic<std::thread::id>& thread;
        const std::thread::id before;
    };

    void onConnected(const InputPortPtr& port) override
    {
        auto lock = this->getRecursiveConfigLock2();
        if (removedAlready || !freePort.assigned() || port != freePort)
            return;
        addFreePort();
        syncPorts();
        reconfigureNoLock();
    }

    // Of OneAlwaysEmpty: takes over the ports connected since the last call and removes the ones whose signal left. The
    // caller reconfigures
    void syncPorts()
    {
        while (freePort.assigned())
        {
            std::vector<InputPortConfigPtr> connected;
            std::vector<InputPortConfigPtr> left;
            for (const InputPortConfigPtr port : this->inputPorts.getItems(search::Any()))
            {
                if (port == freePort)
                    continue;
                (port.getSignal().assigned() ? connected : left).push_back(port);
            }
            if (left.empty() && connected == inputs)
                return;
            replaceInputs(std::move(connected), left);
        }
    }

    bool isFreePort(const InputPortPtr& port) const { return freePort.assigned() && port == freePort; }
    const InputPortConfigPtr& emptyPort() const { return freePort; }  // null with any other policy than OneAlwaysEmpty

    // A block with fixed inputs needs every one, so a rejected input stops it. Otherwise the block runs on with the others
    template <typename TInput>
    void checkRejected(const FbInputSetup<TInput>& setup)
    {
        if (setup.rejected.empty())
            return;
        if (!freePort.assigned() || !setup.anyInput())
            throw std::runtime_error(joined(setup.rejected));
        warnings.insert(warnings.end(), setup.rejected.begin(), setup.rejected.end());
    }

    void reconfigureNoLock()
    {
        endRun();
        if (removedAlready)
            return;
        const CallbackScope scope(*this);
        warnings.clear();
        runtimeWarning.clear();
        try
        {
            beforeConfigure();
            beginRun();
            if (!configureRun())
            {
                endRun();
                return report();
            }
        }
        catch (const std::exception& e)
        {
            return fail(e.what());
        }
        if (!run.state)  // stopped by a commit in configure
            return;
        running = true;
        report();
    }

    // `sharedDomain` is the domain of the outputs that are not free
    void applyOutputs(const FbOutputSetup& setup, const DataDescriptorPtr& sharedDomain = nullptr)
    {
        std::vector<FbOutputSetup::Output> declared = setup.outputs;
        for (SizeT i = 0; i < declared.size(); ++i)
            declared[i].id = outputs[i].signal.getLocalId().toStdString();
        declared.insert(declared.end(), setup.addedOutputs.begin(), setup.addedOutputs.end());
        bool anyShared = false;
        for (const auto& output : declared)
        {
            if (!output.descriptor.assigned())
                throw std::logic_error(fmt::format("configure set no descriptor for output {}", output.id));
            if (!output.ownDomain.assigned() && !sharedDomain.assigned())
                throw std::logic_error(fmt::format("Output {} needs its own domain", output.id));
            anyShared = anyShared || !output.ownDomain.assigned();
        }

        std::vector<Output> wanted(outputs.begin(), outputs.begin() + static_cast<std::ptrdiff_t>(fixedOutputs));
        for (const auto& output : setup.addedOutputs)
        {
            if (std::any_of(wanted.begin(), wanted.end(), [&](const Output& other) { return other.signal.getLocalId() == output.id; }))
                throw std::invalid_argument(fmt::format("Two outputs are named {}", output.id));
            wanted.push_back(findOrCreateOutput(output.id));
        }
        replaceOutputs(std::move(wanted));

        if (anyShared)
        {
            createSharedDomain();
            setDescriptor(sharedDomainSignal, sharedDomain);
        }
        for (SizeT i = 0; i < outputs.size(); ++i)
        {
            setOwnDomain(outputs[i], declared[i].ownDomain);
            setDescriptor(outputs[i].signal, declared[i].descriptor);
        }
        if (!anyShared && sharedDomainSignal.assigned())
            this->removeSignal(std::exchange(sharedDomainSignal, nullptr));
        warnings.insert(warnings.end(), setup.warnings.begin(), setup.warnings.end());
    }

    void report()
    {
        auto [level, message] = inputStatus();
        for (const auto& warning : {joined(warnings), runtimeWarning})
        {
            if (warning.empty())
                continue;
            level = ComponentStatus::Warning;
            message += (message.empty() ? "" : "; ") + warning;
        }
        setStatus(level, message);
    }

    bool isRunning() const { return running; }
    bool isInError() const { return failing; }
    SizeT outputCount() const { return outputs.size(); }
    SizeT fixedOutputCount() const { return fixedOutputs; }
    bool isFree(SizeT index) const { return outputs[index].ownDomain.assigned(); }
    const SignalConfigPtr& outputSignal(SizeT index) const { return outputs[index].signal; }
    const SignalConfigPtr& sharedDomainOutput() const { return sharedDomainSignal; }  // null if every output is free

    static std::string joined(const std::vector<std::string>& parts)
    {
        std::string text;
        for (const auto& part : parts)
            text += (text.empty() ? "" : "; ") + part;
        return text;
    }

    void removed() override
    {
        removedAlready = true;
        endRun();
        setFailing(false);
        Impl::removed();
    }

private:
    struct Output
    {
        SignalConfigPtr signal;
        SignalConfigPtr ownDomain;  // of a free output
        bool added = false;         // by configure
    };

    void settingsApplied()
    {
        const CallbackScope scope(*this);
        try
        {
            settingsChanged();
        }
        catch (const std::exception& e)
        {
            return fail(e.what());
        }
        reconfigureNoLock();
    }

    void beginRun()
    {
        run.state = std::make_shared<FbRun::State>();
        run.state->commit = [this,
                             thisWeakRef = this->template getWeakRefInternal<IFunctionBlock>(),
                             ended = std::weak_ptr<FbRun::State>(run.state)](const std::function<void()>& function)
        {
            const auto thisFb = thisWeakRef.getRef();  // outlives the lock
            if (!thisFb.assigned())
                return false;
            if (callbackThread == std::this_thread::get_id())
                return runCommitted(function, ended);
            auto lock = this->getAcquisitionLock2();
            const CallbackScope scope(*this);
            return runCommitted(function, ended);
        };
    }

    bool runCommitted(const std::function<void()>& function, const std::weak_ptr<FbRun::State>& ended)
    {
        const auto state = ended.lock();
        if (!state || state->ended)
            return false;
        try
        {
            function();
        }
        catch (const std::exception& e)
        {
            fail(e.what());
        }
        return true;
    }

    void endRun()
    {
        running = false;
        if (run.state)
            run.state->ended = true;
        run.state.reset();
    }

    const Output& freeOutput(SizeT index) const
    {
        if (!running)
            throw std::logic_error("The block is not running");
        if (index >= outputs.size())
            throw std::out_of_range(fmt::format("send to output index {}; number of outputs: {}", index, outputs.size()));
        if (!isFree(index))
            throw std::logic_error(fmt::format("Output {} is sent by the base", outputs[index].signal.getLocalId()));
        return outputs[index];
    }

    void addFreePort()
    {
        freePort = this->createAndAddInputPort(fmt::format("{}_{}", portPrefix, nextPortId++), notification);
    }

    void replaceInputs(std::vector<InputPortConfigPtr> wanted, const std::vector<InputPortConfigPtr>& left)
    {
        inputs = std::move(wanted);
        inputsChanged(inputs);
        for (const auto& port : left)
            this->removeInputPort(port);
    }

    static void checkUnique(std::vector<std::string> ids)
    {
        std::sort(ids.begin(), ids.end());
        if (const auto twice = std::adjacent_find(ids.begin(), ids.end()); twice != ids.end())
            throw std::invalid_argument(fmt::format("The id {} is used twice", *twice));
    }

    static bool containsId(const std::vector<std::string>& ids, const StringPtr& id)
    {
        return std::find(ids.begin(), ids.end(), id.toStdString()) != ids.end();
    }

    template <typename TList, typename GetComponent>
    static auto findById(TList& list, const std::string& id, GetComponent component)
    {
        return std::find_if(list.begin(), list.end(), [&](const auto& item) { return component(item).getLocalId() == id; });
    }

    // `outputs` lists every existing signal at any point, so an id that can't be created leaves none behind
    Output findOrCreateOutput(const std::string& id)
    {
        if (const auto existing = findById(outputs, id, [](const Output& output) { return output.signal; }); existing != outputs.end())
            return *existing;
        createSharedDomain();
        outputs.push_back({this->createAndAddSignal(id), nullptr, true});
        outputs.back().signal.setDomainSignal(sharedDomainSignal);
        return outputs.back();
    }

    void replaceOutputs(std::vector<Output> wanted)
    {
        const auto before = std::exchange(outputs, std::move(wanted));
        for (const auto& output : before)
        {
            if (std::any_of(outputs.begin(), outputs.end(), [&](const Output& other) { return other.signal == output.signal; }))
                continue;
            this->removeSignal(output.signal);
            if (output.ownDomain.assigned())
                this->removeSignal(output.ownDomain);
        }
    }

    void createSharedDomain()
    {
        if (!sharedDomainSignal.assigned())
            sharedDomainSignal = this->createAndAddSignal(sharedDomainId.empty() ? "Domain" : sharedDomainId, nullptr, false);
    }

    void setOwnDomain(Output& output, const DataDescriptorPtr& descriptor)
    {
        if (descriptor.assigned())
        {
            const bool isNew = !output.ownDomain.assigned();
            if (isNew)
                output.ownDomain = this->createAndAddSignal(output.signal.getLocalId() + "OwnDomain", nullptr, false);
            setDescriptor(output.ownDomain, descriptor);
            if (isNew)
                output.signal.setDomainSignal(output.ownDomain);
        }
        else if (output.ownDomain.assigned())
        {
            output.signal.setDomainSignal(sharedDomainSignal);
            this->removeSignal(std::exchange(output.ownDomain, nullptr));
        }
    }

    static void setDescriptor(const SignalConfigPtr& signal, const DataDescriptorPtr& descriptor)
    {
        if (signal.getDescriptor() != descriptor)
            signal.setDescriptor(descriptor);
    }

    void setStatus(ComponentStatus level, const std::string& message)
    {
        this->setComponentStatusWithMessage(level, message);
        setFailing(level == ComponentStatus::Error);
    }

    void setFailing(bool value)
    {
        if (failing.exchange(value) != value && onErrorChanged)
            onErrorChanged(value);
    }

    const PacketReadyNotification notification;
    std::vector<InputPortConfigPtr> inputs;  // of setInputs, or the connected ones of OneAlwaysEmpty
    InputPortConfigPtr freePort;             // only with OneAlwaysEmpty
    std::string portPrefix;
    int nextPortId = 1;

    std::vector<Output> outputs;             // the ones of setOutputs first
    SizeT fixedOutputs = 0;
    std::string sharedDomainId;
    SignalConfigPtr sharedDomainSignal;

    bool running = false;  // the last configure succeeded
    bool removedAlready = false;
    FbRun run;
    std::atomic<std::thread::id> callbackThread{};  // the one that runs a function of the block under its lock

    std::vector<std::string> warnings;  // from configure
    std::string runtimeWarning;
    std::atomic<bool> failing{false};
    std::function<void(bool)> onErrorChanged;
};

END_NAMESPACE_OPENDAQ
