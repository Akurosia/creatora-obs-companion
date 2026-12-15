#pragma once

#include <QWidget>
#include <memory>

class MultistreamDock : public QWidget {
public:
    MultistreamDock();
    ~MultistreamDock() override;
    void shutdown();

private:
    struct State;
    std::unique_ptr<State> state_;
};
