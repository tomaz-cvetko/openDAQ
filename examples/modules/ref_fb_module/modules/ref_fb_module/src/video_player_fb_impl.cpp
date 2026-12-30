#include <coreobjects/callable_info_factory.h>
#include <opendaq/work_factory.h>
#include <ref_fb_module/arial.ttf.h>
#include <ref_fb_module/video_player_fb_impl.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <sstream>

BEGIN_NAMESPACE_REF_FB_MODULE

namespace VideoPlayer
{

VideoPlayerFbImpl::VideoPlayerFbImpl(const FbArgs& args)
    : PacketSinkFb(CreateType(args.moduleInfo), args, {"VideoIp"})
    , sprite(texture)
    , font(ARIAL_TTF, sizeof(ARIAL_TTF))
    , timestampText(font)
{
    if (!context.getScheduler().isMainLoopSet())
        DAQ_THROW_EXCEPTION(InvalidStateException, "Main loop is not set in the scheduler. Video player requires main loop for rendering.");

    objPtr.addProperty(FunctionPropertyBuilder("OpenWindow", ProcedureInfo()).setReadOnly(true).build());
    objPtr.asPtr<IPropertyObjectProtected>(true).setProtectedPropertyValue("OpenWindow", Procedure([this]
    {
        auto lock = getRecursiveConfigLock2();
        openWindow();
    }));

    timestampText.setCharacterSize(24);
    timestampText.setFillColor(sf::Color::White);
    timestampText.setOutlineColor(sf::Color::Black);
    timestampText.setOutlineThickness(2);
    timestampText.setPosition({5.0f, 5.0f});
}

FunctionBlockTypePtr VideoPlayerFbImpl::CreateType(const ModuleInfoPtr& moduleInfo)
{
    return makeFbType("RefFBModuleVideoPlayer",
                      "Video Player",
                      "Video playback and visualization",
                      FunctionBlockInputPolicy::Fixed,
                      moduleInfo);
}

void VideoPlayerFbImpl::configure(PacketSinkSetup& setup)
{
    const auto input = setup.inputs()[0].descriptor;
    if (input.getSampleType() != SampleType::Binary)
        return setup.reject(0, "the samples must be binary");

    static constexpr std::array formats{"jpeg", "png", "bmp", "targa", "hdr"};
    std::string format = input.getUnit().assigned() ? input.getUnit().getSymbol() : String("");
    std::transform(format.begin(), format.end(), format.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (std::find(formats.begin(), formats.end(), format) == formats.end())
        return setup.reject(0, fmt::format("the unit \"{}\" is not a supported image format", format));

    if (!openedOnce)
        openWindow();
}

void VideoPlayerFbImpl::receive(const PacketInput& /*input*/, const DataPacketPtr& packet)
{
    if (open)
        newest = packet;
}

void VideoPlayerFbImpl::openWindow()
{
    if (open)
        return;
    open = true;
    openedOnce = true;
    context.getScheduler().scheduleWorkOnMainLoop(WorkRepetitive([this, thisWeakRef = this->template getWeakRefInternal<IFunctionBlock>()]
    {
        const auto thisFb = thisWeakRef.getRef();
        return thisFb.assigned() && drawFrame();
    }));
}

// The window opens with the first image, in its size
bool VideoPlayerFbImpl::drawFrame()
{
    if (window)
        while (const auto event = window->pollEvent())
            if (event->is<sf::Event::Closed>())
            {
                closeWindow();
                return false;
            }

    DataPacketPtr packet;
    {
        auto lock = getAcquisitionLock2();
        std::swap(packet, newest);
    }
    if (packet.assigned())
        draw(packet);
    return true;
}

void VideoPlayerFbImpl::draw(const DataPacketPtr& packet)
{
    const bool loaded = texture.loadFromMemory(packet.getData(), packet.getDataSize());
    {
        auto lock = getRecursiveConfigLock2();
        showWarning(loaded ? "" : "An image could not be decoded");
    }
    if (!loaded)
        return;

    if (!window)
        window = std::make_unique<sf::RenderWindow>(sf::VideoMode(texture.getSize()), "Video Playback");
    sprite.setTexture(texture, true);
    timestampText.setString(timeOf(packet));
    window->clear(sf::Color::Black);
    window->draw(sprite);
    window->draw(timestampText);
    window->display();
}

void VideoPlayerFbImpl::closeWindow()
{
    window.reset();
    auto lock = getAcquisitionLock2();
    open = false;
    newest.release();
}

std::string VideoPlayerFbImpl::timeOf(const DataPacketPtr& packet)
{
    const auto domainPacket = packet.getDomainPacket();
    std::chrono::system_clock::time_point timePoint;
    if (!domainPacket.assigned() || domainPacket.getSampleCount() == 0 ||
        !timeReader.transform(domainPacket.getData(), &timePoint, 1, domainPacket.getDataDescriptor()))
        return "No timestamp available";

    const std::time_t time = std::chrono::system_clock::to_time_t(timePoint);
    std::ostringstream text;
    text << std::put_time(std::localtime(&time), "%Y-%m-%d %H:%M:%S");
    return text.str();
}

}

END_NAMESPACE_REF_FB_MODULE
