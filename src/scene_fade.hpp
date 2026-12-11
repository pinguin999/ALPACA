#pragma once

#include <jngl.hpp>

class SceneFade : public jngl::Work {
public:
    SceneFade(std::shared_ptr<jngl::Work> game, std::function<void()> loadScene, std::optional<std::string> backgroundMusic, std::optional<std::string> ambientSound);
    ~SceneFade() override;

    void step() override;
    void draw() const override;

private:
    std::function<void()> loadScene;
    std::shared_ptr<jngl::Work> game;
    std::optional<std::string> backgroundMusic;
    std::optional<std::string> ambientSound;
    float alpha = 0;
};
