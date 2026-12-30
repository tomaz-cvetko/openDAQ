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
#include <opendaq/function_block_impl.h>
#include <opendaq/processing_fb_settings.h>
#include <opendaq/search_filter_factory.h>

#include <atomic>
#include <string>

BEGIN_NAMESPACE_OPENDAQ

// Experimental: the API may change between releases
//
// Holds the common settings of every nested `Child` and pushes them down; reads no signal itself. Its status warns while a
// nested block is in error. `Child` is a BaseFb or ProcessingFb with `CreateType(moduleInfo)` and `CreateParentType(moduleInfo)`
template <typename Child, typename... Interfaces>
class CommonSettingsFb : public FunctionBlockImpl<IFunctionBlock, Interfaces...>
{
public:
    explicit CommonSettingsFb(const FbArgs& args)
        : FunctionBlockImpl<IFunctionBlock, Interfaces...>(Child::CreateParentType(args.moduleInfo), args.context, args.parent, args.localId)
        , moduleInfo(args.moduleInfo)
        , childType(Child::CreateType(args.moduleInfo))
    {
        this->initComponentStatus();
        settings.declare(SettingsBinder(this->objPtr, [this] { pushSettings(); }));
    }

private:
    DictPtr<IString, IFunctionBlockType> onGetAvailableFunctionBlockTypes() override
    {
        return Dict<IString, IFunctionBlockType>({{childType.getId(), childType}});
    }

    FunctionBlockPtr onAddFunctionBlock(const StringPtr& typeId, const PropertyObjectPtr& config) override
    {
        if (typeId != childType.getId())
            DAQ_THROW_EXCEPTION(InvalidParameterException, "{} nests only {}", this->type.getId(), childType.getId());

        auto lock = this->getRecursiveConfigLock2();
        const FunctionBlockPtr fb =
            createWithImplementation<IFunctionBlock, Child>(FbArgs{moduleInfo, this->context, this->functionBlocks, nextLocalId(config), true});
        auto* child = static_cast<Child*>(fb.getObject());
        child->setOnErrorChanged(
            [this, thisWeakRef = this->template getWeakRefInternal<IFunctionBlock>()](bool inError)
            {
                const auto thisFb = thisWeakRef.getRef();
                if (thisFb.assigned())
                    updateStatus(inError);
            });
        child->applyCommonSettings(settings);
        this->addNestedFunctionBlock(fb);
        return fb;
    }

    void pushSettings()
    {
        auto lock = this->getRecursiveConfigLock2();
        // Any(): the default filter skips invisible instances, which would keep the old settings
        for (const FunctionBlockPtr fb : this->functionBlocks.getItems(search::Any()))
            static_cast<Child*>(fb.getObject())->applyCommonSettings(settings);
    }

    // Runs under a nested block's lock, so it must not take the group's. Two blocks can change at once: whoever sets the
    // status last has seen the final count
    void updateStatus(bool inError)
    {
        blocksInError += inError ? 1 : -1;
        int count = 0;
        do
        {
            count = blocksInError;
            if (count == 0)
                this->setComponentStatusWithMessage(ComponentStatus::Ok, "");
            else
                this->setComponentStatusWithMessage(ComponentStatus::Warning, fmt::format("Nested function blocks in error: {}", count));
        } while (count != blocksInError);
    }

    // Loading a configuration passes the saved ID as LocalId; ignoring it breaks the saved connections
    StringPtr nextLocalId(const PropertyObjectPtr& config) const
    {
        if (config.assigned() && config.hasProperty("LocalId"))
            return config.getPropertyValue("LocalId");
        for (int i = 1;; ++i)
            if (const auto id = fmt::format("{}_{}", childType.getId(), i); !this->functionBlocks.hasItem(id))
                return id;
    }

    ModuleInfoPtr moduleInfo;
    FunctionBlockTypePtr childType;
    typename Child::Settings settings{};
    std::atomic<int> blocksInError{0};
};

END_NAMESPACE_OPENDAQ
