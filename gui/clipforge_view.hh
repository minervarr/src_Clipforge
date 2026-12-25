#pragma once
#include <memory>
#include "app_view.hh"
class Host;
class ClipforgeView : public AppView {
public:
    ClipforgeView();
    ~ClipforgeView() override;
    bool create(std::unique_ptr<Host> host);
    void run();
    void onHostResized() override;
    void onHostLayoutInvalidated() override;
    void onHostExposed() override;
    void shutdown() override;
    void onHostFocusGained() override;
    void onSurfaceLost() override;
    bool onSurfaceRecreated() override;
    void onAppEvent(int id, intptr_t p1, intptr_t p2) override;
    void onMouseMove(int x, int y) override;
    void onLButtonUp(int x, int y) override;
    void onMouseWheel(int x, int y, int delta) override;
    void onKeyDownPortable(int key) override;
    void onCharPortable(uint32_t ch) override;
    void onTimer(int id) override;
private:
    struct Impl;
    std::unique_ptr<Impl> self_;
    std::unique_ptr<Host> host_;
    bool running_ = true;
};
