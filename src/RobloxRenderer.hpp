#pragma once

#include "RobloxModel.hpp"

#include <functional>
#include <memory>
#include <string>

namespace roblox
{
struct RendererEvent
{
    std::shared_ptr<Instance> instance;
    std::string signal;
    double x = 0.0;
    double y = 0.0;
};

class DirectXRenderer
{
public:
    using EventSink = std::function<void(const RendererEvent&)>;
    using FrameSink = std::function<void(double)>;

    explicit DirectXRenderer(DataModel& dataModel);
    ~DirectXRenderer();

    DirectXRenderer(const DirectXRenderer&) = delete;
    DirectXRenderer& operator=(const DirectXRenderer&) = delete;

    void setEventSink(EventSink sink);
    void setFrameSink(FrameSink sink);

    [[nodiscard]] bool initialize(std::string& error);
    [[nodiscard]] bool initialized() const noexcept;
    void run();
    void pumpOnce();
    void requestClose();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
