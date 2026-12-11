#include "game.hpp"

#include "jngl/input.hpp"
#include "shader_cache.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <optional>
#include <sol/types.hpp>
#include <string>
#include <thread>
#include <yaml-cpp/yaml.h>

#include "audio_manager.hpp"
#include "scene_fade.hpp"
#include "spine_object.hpp"
#include <spine/spine.h>

#if (!defined(NDEBUG) && !defined(ANDROID) && (!defined(TARGET_OS_IOS) || TARGET_OS_IOS == 0) && !defined(__EMSCRIPTEN__))
#include "FileWatch.hpp"
#include <filesystem>
#endif

using jngl::Vec2;
using namespace std::string_literals;

Game::Game(const YAML::Node& config)
: config(config),
  cameraPosition(jngl::Vec2(0, 0)),
  targetCameraPosition(jngl::Vec2(0, 0)) {

    auto screensize = jngl::getScreenSize();
    auto zoomx = this->config["screenSize"]["x"].as<int>() / screensize.x;
    auto zoomy = this->config["screenSize"]["y"].as<int>() / screensize.y;
    cameraZoom = 1.0 / std::max(zoomx, zoomy);

#ifndef NDEBUG
    debug_info.setFont(jngl::OutlinedFont(config["default_font"].as<std::string>(), 12, 9.f)
                           .bake(0x000000ff_rgba, 0xccccccff_rgba));
    debug_info.setText(debug_text);

    debug_info.setPos(jngl::Vec2(-screensize.x / 2, -screensize.y / 2) + jngl::Vec2(5, 10));
#endif

    bool language_supportet = false;
    language = jngl::getPreferredLanguage();

    YAML::Node languages = this->config["supportedLanguages"];
    for (auto supported_language : languages) {
        if (language == supported_language.as<std::string>()) {
            language_supportet = true;
            break;
        }
    }

    if (!language_supportet) {
        if (languages.size() >= 1) {
            language = languages[0].as<std::string>();
        } else {
            language = "en";
        }
    }

    // open some common libraries
    lua_state = std::make_shared<sol::state>();
    lua_state->open_libraries(sol::lib::base, sol::lib::package, sol::lib::string, sol::lib::math);
    (*lua_state)["print"] = [this](sol::variadic_args args) {
        sol::function tostring = (*lua_state)["tostring"];

        // Get source file and line from debug info
        std::string source = "?";
        int line = 0;
        lua_Debug info;
        if (lua_getstack(lua_state->lua_state(), 1, &info)) {
            lua_getinfo(lua_state->lua_state(), "Sl", &info);
            source = info.source;
            if (!source.empty() && source[0] == '@') {
                source = source.substr(1);
            }
            line = info.currentline;
        }

        std::string output;
        for (auto arg : args) {
            if (!output.empty()) {
                output += "\t";
            }
            output += tostring(arg).get<std::string>();
        }

        // OSC 8 hyperlink
        jngl::log("lua", "\033]8;;file://{}/data-src/{}:{}\033\\{}\033]8;;\033\\", std::filesystem::current_path().parent_path().string(), source, line, output);
    };

#if (!defined(NDEBUG) && !defined(ANDROID) && (!defined(TARGET_OS_IOS) || TARGET_OS_IOS == 0) && !defined(__EMSCRIPTEN__))
#ifdef _WIN32
#define TYPE std::wstring
#else
#define TYPE std::string
#endif
    const static filewatch::FileWatch<TYPE> watch(
#ifdef _WIN32
        L"."s,
#else
        "."s,
#endif
        [this](const TYPE& path [[maybe_unused]], const filewatch::Event change_type) {
        switch (change_type) {
        case filewatch::Event::modified:
        case filewatch::Event::added:
#ifdef _WIN32
            if (path.find(L"webp") != TYPE::npos)
#elif __unix__
            if (true)
#else // Mac has no file extension here
            if (true)
#endif
            {
                reload = true;
            }
            break;
        default:
            break;
        }
    });
#endif
}

void Game::init(bool game_start) {
    configToLua();
    setupLuaFunctions();
    dialogManager = std::make_shared<DialogManager>(shared_from_this());
    Channels::handle().music.stopAll();
    Channels::handle().voice.stopAll();
    Channels::handle().sounds.stopAll();
    Channels::handle().ambient.stopAll();
    if (!game_start || config["auto_load_savegame"].as<bool>(true)) {
        loadLuaState();
    } else {
        loadLuaState(std::nullopt);
    }
    jngl::resetFrameLimiter();
}

void Game::configToLua() {
    (*lua_state)["config"] = (*lua_state).create_table();
    (*lua_state)["config"]["name"] = config["name"].as<std::string>();
    (*lua_state)["config"]["screenSize"] = (*lua_state).create_table();
    (*lua_state)["config"]["screenSize"]["x"] = config["screenSize"]["x"].as<int>();
    (*lua_state)["config"]["screenSize"]["y"] = config["screenSize"]["y"].as<int>();
    (*lua_state)["config"]["minAspectRatio"] = (*lua_state).create_table();
    (*lua_state)["config"]["minAspectRatio"]["x"] = config["minAspectRatio"]["x"].as<int>();
    (*lua_state)["config"]["minAspectRatio"]["y"] = config["minAspectRatio"]["y"].as<int>();
    (*lua_state)["config"]["maxAspectRatio"] = (*lua_state).create_table();
    (*lua_state)["config"]["maxAspectRatio"]["x"] = config["maxAspectRatio"]["x"].as<int>();
    (*lua_state)["config"]["maxAspectRatio"]["y"] = config["maxAspectRatio"]["y"].as<int>();
    (*lua_state)["config"]["default_font"] = config["default_font"].as<std::string>();
    (*lua_state)["config"]["default_font_color"] = config["default_font_color"].as<std::string>();
    (*lua_state)["config"]["default_font_selected_color"] = config["default_font_selected_color"].as<std::string>();
    (*lua_state)["config"]["default_font_not_selected_color"] = config["default_font_not_selected_color"].as<std::string>();
    (*lua_state)["config"]["player"] = config["player"].as<std::string>("");
    (*lua_state)["config"]["pointer"] = config["pointer"].as<std::string>();
    (*lua_state)["config"]["dialog"] = config["dialog"].as<std::string>();
    (*lua_state)["config"]["antiAliasing"] = config["antiAliasing"].as<bool>();
    (*lua_state)["config"]["icon"] = config["icon"].as<std::string>();
    (*lua_state)["config"]["start_scene"] = config["start_scene"].as<std::string>();
    (*lua_state)["config"]["double_click_time"] = config["double_click_time"].as<float>();
    (*lua_state)["config"]["max_click_distance"] = config["max_click_distance"].as<int>();
#ifndef NDEBUG
    (*lua_state)["config"]["debug_grap_distance"] = config["debug_grap_distance"].as<float>();
#endif
    (*lua_state)["config"]["gamepad_speed_multiplier"] = config["gamepad_speed_multiplier"].as<float>();
    (*lua_state)["config"]["inventory_default_skin"] = config["inventory_default_skin"].as<std::string>();
    (*lua_state)["config"]["player_default_skin"] = config["player_default_skin"].as<std::string>();
    (*lua_state)["config"]["player_walk_animation"] = config["player_walk_animation"].as<std::string>();
    (*lua_state)["config"]["player_beam_animation"] = config["player_beam_animation"].as<std::string>();
    (*lua_state)["config"]["player_idle_animation"] = config["player_idle_animation"].as<std::string>();
    (*lua_state)["config"]["player_start_animation"] = config["player_start_animation"].as<std::string>();
    (*lua_state)["config"]["spine_default_animation"] = config["spine_default_animation"].as<std::string>();
    (*lua_state)["config"]["pointer_idle_animation"] = config["pointer_idle_animation"].as<std::string>();
    (*lua_state)["config"]["pointer_over_animation"] = config["pointer_over_animation"].as<std::string>();
    (*lua_state)["config"]["background_default_animation"] = config["background_default_animation"].as<std::string>();
    (*lua_state)["config"]["pointer_max_speed"] = config["pointer_max_speed"].as<float>();
    (*lua_state)["config"]["player_max_speed"] = config["player_max_speed"].as<float>();
    (*lua_state)["config"]["player_start_position"] = (*lua_state).create_table();
    (*lua_state)["config"]["player_start_position"]["x"] = config["player_start_position"]["x"].as<int>();
    (*lua_state)["config"]["player_start_position"]["y"] = config["player_start_position"]["y"].as<int>();
    (*lua_state)["config"]["border"] = (*lua_state).create_table();
    (*lua_state)["config"]["border"]["x"] = config["border"]["x"].as<int>();
    (*lua_state)["config"]["border"]["y"] = config["border"]["y"].as<int>();
    (*lua_state)["config"]["supportedLanguages"] = sol::as_table(config["supportedLanguages"].as<std::vector<std::string>>());
    (*lua_state)["config"]["test_max_steps"] = config["test_max_steps"].as<int>(1000);
}

void Game::loadSceneWithFade(const std::string& level) {
    if (enable_fade) {
        // Dirty way to get the background audio for the next scene
        std::optional<std::string> backgroundMusic;
        auto nextSceneJson = YAML::Node(YAML::Load(jngl::readAsset("scenes/" + level + ".json").str()));
        if (nextSceneJson["backgroundMusic"].IsDefined() && !nextSceneJson["backgroundMusic"].IsNull()) {
            backgroundMusic = nextSceneJson["backgroundMusic"].as<std::string>();
        }

        // Dirty way to get the background audio for the next scene
        std::optional<std::string> ambientSound;
        if (nextSceneJson["ambientSound"].IsDefined() && !nextSceneJson["ambientSound"].IsNull()) {
            ambientSound = nextSceneJson["ambientSound"].as<std::string>();
        }

        jngl::setScene<SceneFade>(shared_from_this(), [this, level]() {
            loadScene(level);
        }, backgroundMusic, ambientSound);
    } else {
        loadScene(level);
    }
#ifndef NDEBUG
    // Run tests to get a savegame at the start of each scene
    auto old_savegame = jngl::readConfig(level);
    if (old_savegame.empty()) {
        saveLuaState(level);
    }
#endif
}

void Game::loadScene(const std::string& level) {
    nextScene = level;
}

void Game::loadScene_internal() {
    jngl::debug("loadScene scenes/{}.json", nextScene);
    std::string old_scene;
    if (currentScene) {
        old_scene = currentScene->getSceneName();
    }
    dialogManager->cancelDialog();

    // Clear the level if there is already a level loaded, but keep the pointer
    for (auto it = gameObjects.rbegin(); it != gameObjects.rend();) {
        if ((*it) == pointer) {
            std::advance(it, 1);
            continue;
        }
        remove(*it);
        std::advance(it, 1);
    }
    player = nullptr;
    removeObjects();

    auto newScene = std::make_shared<Scene>(nextScene, shared_from_this());
    if (!newScene->background) {
        jngl::error("There is no scene with the name: " + nextScene);
        newScene = std::make_shared<Scene>(old_scene, shared_from_this());
    }

    currentScene = newScene;
    currentScene->background->step();
    currentScene->playMusic();

    // Pointer should be last in gameObjects so it's on top
    if (pointer == nullptr) {
        pointer = std::make_shared<Pointer>(shared_from_this(), (*lua_state)["config"]["pointer"]);
        pointer->setCrossScene(true);
        pointer->setPosition(Vec2(0, 0));
        add(pointer);
    }

    if (hotspot == nullptr) {
        auto atlas = std::make_unique<spine::Atlas>("hotspot/hotspot.atlas",
                                                    &SkeletonDrawable::textureLoader);
        if (atlas->getPages().size() != 0u) {
            hotspot = std::make_shared<Hotspot>(shared_from_this(), "hotspot");
            hotspot->setCrossScene(true);
            hotspot->setPosition(Vec2(0, 0));
            hotspot->playAnimation(0, "idle", true);
        }
    }

    if (player) {
        auto position = currentScene->background->getPoint(old_scene);
        if (position) {
            player->setPosition(position.value());
        }
        player->stop_walking();
        setCameraPositionImmediately(player->calcCamPos());
    }

    runAction(nextScene, newScene->background);
    nextScene = "";
}

Game::~Game() {
    saveLuaState();
    reset();
}

void Game::reset() {
    gameObjects.clear();
    needToAdd.clear();
    needToRemove.clear();
    lua_state = {};
    currentScene = nullptr;
    player = nullptr;
    pointer = nullptr;
}

void Game::step() {
    if (!nextScene.empty()) {
        loadScene_internal();
    }

    addObjects();
    stepCamera();

    pointer->step();
#ifndef NDEBUG
    if (editMode) {
        jngl::Mat3 worldToScreen;
        worldToScreen.translate(-cameraPosition);
        worldToScreen.scale(static_cast<float>(1. / cameraZoom));
        jngl::input().transform(worldToScreen);
    }
#endif

    for (auto it = gameObjects.rbegin(); it != gameObjects.rend();) {
        if ((*it) == pointer) {
            std::advance(it, 1);
            continue;
        }
        if ((*it) == nullptr) {
            jngl::error("nullptr in obj");
        }
        if ((*it)->step()) {
            remove(*it);
        }
        std::advance(it, 1);
    }

    dialogManager->step();
    if (hotspot) {
        hotspot->step();
    }

    // Sort game objects depending on each object's z value (layer):
    sort(gameObjects.begin(), gameObjects.end(), [](const auto& lhs, const auto& rhs) { return lhs->getZ() < rhs->getZ(); });

    enableHotspotHighlight = jngl::keyDown(jngl::key::Space) || jngl::mouseDown(jngl::mouse::Button::Right);
#ifndef NDEBUG
    debugStep();
#endif
    if (pointer) {
        pointer->resetHandledFlags();
    }
    removeObjects();
}

// Get current date/time, format is YYYY-MM-DD.HH:mm:ss
static std::string currentDateTime() {
    const time_t now = time(nullptr);
    struct tm tstruct;
    char buf[80];
    tstruct = *localtime(&now);
    // Visit http://en.cppreference.com/w/cpp/chrono/c/strftime
    // for more information about date/time format
    strftime(buf, sizeof(buf), "%Y-%m-%d-%H-%M-%S", &tstruct);

    return buf;
}

#ifndef NDEBUG
void Game::debugStep() {
    // Reload Scene
    if (jngl::keyPressed("r") || reload) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        ShaderCache::handle().clear();
        for (auto& obj : gameObjects) {
            obj->setShader(obj->shader);
        }
        auto dialogFilePath = (*lua_state)["config"]["dialog"];
        getDialogManager()->loadDialogsFromFile(dialogFilePath, false);
        loadScene(currentScene->getSceneName());
        reload = false;
        jngl::resetFrameLimiter();
    }

    if (jngl::keyPressed(jngl::key::F10)) {
        enableDebugDraw = !enableDebugDraw;
    }

    if (jngl::keyPressed('m')) {
        if (jngl::getVolume() > 0.0) {
            jngl::setVolume(0);
        } else {
            jngl::setVolume(1.0);
        }
    }
    if (jngl::keyPressed('z')) {
        enablezMapDebugDraw = !enablezMapDebugDraw;
    }
    if (jngl::keyPressed(jngl::key::Tab)) {
        editMode = !editMode;
    }
    if (editMode && jngl::keyPressed("s")) {
        currentScene->writeToFile();
    }

    if (jngl::keyPressed("x")) {
        show_debug_info = !show_debug_info;
    }

    // Quick Save
    if (jngl::keyPressed("c")) {
        saveLuaState();
    }

    // Quick Load
    if (jngl::keyPressed("v")) {
        reset();
        lua_state = std::make_shared<sol::state>();
        lua_state->open_libraries(sol::lib::base, sol::lib::package, sol::lib::string, sol::lib::math);
        init();
    }

    // Restart Game
    if (jngl::keyPressed("l")) {
        jngl::writeConfig("savegame.bak", jngl::readConfig("savegame"));
        jngl::writeConfig("savegame", "");
        reset();
        lua_state = std::make_shared<sol::state>();
        lua_state->open_libraries(sol::lib::base, sol::lib::package, sol::lib::string, sol::lib::math);
        init();
    }

#ifdef JNGL_RECORD
    // Record movie
    if (jngl::keyPressed("b")) {
        if (auto v = jngl::getJob<jngl::VideoRecorder>()) {
            jngl::removeJob(v.get());
            show_debug_info = true;
        } else {
            show_debug_info = false;
            std::string filename = "./../";
            filename += currentDateTime() + ".mp4";
            jngl::debug("start recording {}", filename);
            jngl::addJob<jngl::VideoRecorder>(filename);
        }
    }
#endif

    // Record movie
    if (jngl::keyPressed(jngl::key::F12)) {
        std::string filename = "./../";
        filename += currentDateTime() + ".tga";

        // Take the screenshot and exit
        const int width = jngl::getWindowWidth();
        const int height = jngl::getWindowHeight();

        std::vector<uint8_t> pixels(static_cast<size_t>(width * height * 3));
        jngl::readPixels(pixels.data());

        writeTGA(filename, width, height, pixels.data());
    }

    // execute cheat
    if (jngl::keyPressed(jngl::key::F9)) {
        if (!dialogManager->isActive()) {
            std::optional<sol::function> callback;
            dialogManager->play("_cheats", std::move(callback));
        }
    }

    // Jump to a room
    if (jngl::keyPressed("j")) {
        int i = 0;
        std::string files;

        const std::string path = jngl::internal::getConfigPath();
        for (const auto& entry : std::filesystem::directory_iterator(path)) {
#ifdef _WIN32
            std::wstring wide = std::wstring(entry.path().filename());
            std::string str(wide.begin(), wide.end());
            files += std::to_string(i) + " " + str + "\n";
#else
            files += std::to_string(i) + " " + std::string(entry.path().filename()) + "\n";
#endif
            i++;
        }

        debug_info.setText(files);
        room_select_mode = true;
    }

    if (!room_select_mode) {
        // Save with Control + 1-9 and Load with 1-9
        for (const auto& number : { "1", "2", "3", "4", "5", "6", "7", "8", "9" }) {
            if (jngl::keyDown(jngl::key::ControlL) && jngl::keyPressed(number)) {
                jngl::debug("Save to Save " + std::string(number));
                saveLuaState("savegame" + std::string(number));
            } else if (jngl::keyPressed(number)) {
                reset();
                lua_state = std::make_shared<sol::state>();
                lua_state->open_libraries(sol::lib::base, sol::lib::package, sol::lib::string, sol::lib::math);

                configToLua();
                setupLuaFunctions();
                loadLuaState("savegame" + std::string(number));
                dialogManager = std::make_shared<DialogManager>(shared_from_this());
            }
        }
    }

#if (!defined(NDEBUG) && !defined(ANDROID) && (!defined(TARGET_OS_IOS) || TARGET_OS_IOS == 0) && !defined(__EMSCRIPTEN__))
    for (const auto& number : { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" }) {
        int x = static_cast<int>(number[0]) - static_cast<int>('0');
        if (room_select_mode && jngl::keyPressed(number) && tens.has_value()) {
            const std::string path = jngl::internal::getConfigPath();
            const int target = tens.value() * 10 + x;

            int i = 0;
            for (const auto& entry [[maybe_unused]] : std::filesystem::directory_iterator(path)) {
                i++;
            }
            if (target < i) {
                reset();
                lua_state = std::make_shared<sol::state>();
                lua_state->open_libraries(sol::lib::base, sol::lib::package, sol::lib::string, sol::lib::math);

                configToLua();
                setupLuaFunctions();

                i = 0;
                for (const auto& entry : std::filesystem::directory_iterator(path)) {
                    if (i == target) {
#ifdef _WIN32
                        std::wstring wide = std::wstring(entry.path().filename());
                        std::string str(wide.begin(), wide.end());
                        loadLuaState(str);
#else
                        loadLuaState(std::string(entry.path().filename()));
#endif
                        dialogManager = std::make_shared<DialogManager>(shared_from_this());
                        const std::string dialogFilePath = (*lua_state)["config"]["dialog"];
                        dialogManager->loadDialogsFromFile(dialogFilePath, false);
#ifdef _WIN32
                        runAction(std::string(str), std::static_pointer_cast<SpineObject>(currentScene->background));
#else
                        runAction(std::string(entry.path().filename()), std::static_pointer_cast<SpineObject>(currentScene->background));
#endif
                    }
                    i++;
                }
                room_select_mode = false;
                tens.reset();
                debug_info.setText(debug_text);
            } else {
                room_select_mode = false;
                tens.reset();
                debug_info.setText(debug_text);
            }
        } else if (room_select_mode && jngl::keyPressed(number) && !tens.has_value()) {
            tens = x;
        }
    }
#endif
}
#endif

void Game::draw() const {
    auto originalMv = jngl::modelview();
    const jngl::FrameBuffer* fb1 = &frameBuffer1;
    const jngl::FrameBuffer* fb2 = &frameBuffer2;
    std::optional<jngl::FrameBuffer::Context> context = frameBuffer1.use();
    jngl::pushMatrix();
    jngl::setBackgroundColor(jngl::Color(0, 0, 0));
    applyCamera();
    jngl::setColor(30, 200, 30, 255);

    for (auto& obj : gameObjects) {
        if ((obj) == pointer) {
            continue;
        }
        if (const auto* shader = obj->getShaderProgram()) {
            auto disableBlending = jngl::disableBlending();
            {
                auto _1 = jngl::drawOnlyIntoAlphaChannel();
                obj->draw();
            }
            const auto passLocation = obj->getShaderTwoPassUniform();
            // E.g. two-pass separable blur: pass 0 = vertical, pass 1 = horizontal
            for (int pass = 0; pass < (passLocation ? 2 : 1); ++pass) {
                context = std::nullopt; // end the current framebuffer context to draw to the other one

                context = fb2->use(); // start a new framebuffer context to draw the next objects to the framebuffer

                {
                    auto shaderContext = shader->use();
                    if (passLocation) {
                        jngl::ShaderProgram::Context::setUniform(*passLocation, pass);
                    }
                    fb1->draw(originalMv, jngl::TextureFilter::NearestNeighbor, shader);
                }

                // we are now drawing to fb2 and have overdrawn all its content with fb1. Next time we need to do that the other way around, i.e. fb2 is now the canvas and fb1 is unused. Therefore swap them:
                std::swap(fb1, fb2);
            }
        }
        obj->draw();
    }
    jngl::popMatrix();
    context = std::nullopt;
    fb1->draw(originalMv);

    jngl::pushMatrix();
    dialogManager->draw();
    // Der Pointer wird doppelt gedrawed, damit der immer vorne ist.
    if (pointer) {
        pointer->draw();
    }

#ifndef NDEBUG
    if (show_debug_info || room_select_mode) {
        jngl::setFontColor(0, 0, 0, 255);
        debug_info.draw();
    }
#endif

    jngl::popMatrix();
}

void Game::applyCamera() const {
    jngl::scale(cameraZoom);
    jngl::translate(-1 * cameraPosition / cameraZoom);
}

double Game::getCameraZoom() const {
    return cameraZoom;
}

Vec2 Game::getCameraSpeed() const {
    return targetCameraPosition - cameraPosition;
}

Vec2 Game::getCameraPosition() const {
    return cameraPosition;
}

template <typename T>
int sgn(T val) {
    return (T(0) < val) - (val < T(0));
}

void Game::setCameraPosition(Vec2 position, const double deadzoneFactorX,
                             const double deadzoneFactorY) {
    if (position.x < currentScene->left_border) {
        position.x = currentScene->left_border;
    }
    if (position.x > currentScene->right_border) {
        position.x = currentScene->right_border;
    }
    if (position.y < currentScene->top_border) {
        position.y = currentScene->top_border;
    }
    if (position.y > currentScene->bottom_border) {
        position.y = currentScene->bottom_border;
    }

    cameraDeadzone = position - targetCameraPosition;
    const double x = 160 * deadzoneFactorX;
    const double y = 90 * deadzoneFactorY;
    if (std::abs(cameraDeadzone.x) > x) {
        cameraDeadzone.x =
            sgn(cameraDeadzone.x) *
            (x + (std::abs(cameraDeadzone.x) - x) / std::exp(std::abs(cameraDeadzone.x) - x));
    }
    if (std::abs(cameraDeadzone.y) > y) {
        cameraDeadzone.y =
            sgn(cameraDeadzone.y) *
            (y + (std::abs(cameraDeadzone.y) - y) / std::exp(std::abs(cameraDeadzone.y) - y));
    }
    targetCameraPosition = position - cameraDeadzone;
}

void Game::setCameraPositionImmediately(Vec2 position) {
    if (position.x < currentScene->left_border) {
        position.x = currentScene->left_border;
    }
    if (position.x > currentScene->right_border) {
        position.x = currentScene->right_border;
    }
    if (position.y < currentScene->top_border) {
        position.y = currentScene->top_border;
    }
    if (position.y > currentScene->bottom_border) {
        position.y = currentScene->bottom_border;
    }
    targetCameraPosition = cameraPosition = position;
}

void Game::stepCamera() {
    const auto speed = getCameraSpeed();
    cameraPosition += speed / 36.0;
}

void Game::add(const std::shared_ptr<SpineObject>& obj) {
    needToAdd.emplace_back(obj);
}

void Game::remove(const std::shared_ptr<SpineObject>& object) {
    needToRemove.push_back(object);
}

void Game::addObjects() {
    std::copy(needToAdd.begin(), needToAdd.end(), std::back_inserter(gameObjects));
    needToAdd.clear();
}

void Game::removeObjects() {
    for (const auto& toRemove : needToRemove) {
        for (auto it = gameObjects.begin(); it != gameObjects.end(); ++it) {
            if (*it == toRemove) {
                gameObjects.erase(it);
                break;
            }
        }
    }
    needToRemove.clear();
}

std::shared_ptr<DialogManager> Game::getDialogManager() {
    return dialogManager;
}

void Game::runAction(const std::string& actionName, std::shared_ptr<SpineObject> thisObject) {
    if (actionName.empty()) {
        return;
    }

    std::string script;
    lua_state->set("this", thisObject);

    if (!pointer->attachedObjects.empty()) {
        const std::string file = "scripts/" + actionName + "_item.lua";
        const std::stringstream scriptstream = jngl::readAsset(file);

        if (scriptstream) {

            script = scriptstream.str();
            jngl::log("lua", file);
            std::vector<std::string> attached_object_ids;
            std::transform(pointer->attachedObjects.begin(), pointer->attachedObjects.end(), std::back_inserter(attached_object_ids), [](const auto& attached_object) { return attached_object->getId(); });
            std::ranges::sort(attached_object_ids);
            std::string attached_object_ids_string;
            for (std::size_t i = 0; i < attached_object_ids.size(); ++i) {
                if (i != 0) {
                    attached_object_ids_string += "_";
                }
                attached_object_ids_string += attached_object_ids[i];
            }

            // Only runs the function if it is defined in the Lua file
            sol::environment env((*lua_state), sol::create);
            sol::load_result load_res = (*lua_state).load(script);
            if (!load_res.valid()) {
                jngl::error("Can not parse lua script " + file);
                return;
            }
            sol::protected_function script_func = load_res;
            env.set_on(script_func);

            sol::protected_function_result result = script_func();
            if (!result.valid()) {
                const sol::error err = result;
                jngl::error(err.what());
            }

            sol::optional<sol::function> funcOpt = env[attached_object_ids_string];
            if (funcOpt && funcOpt->valid()) {
                auto result = lua_state->safe_script(script, sol::script_pass_on_error, "@" + file);
                if (!result.valid()) {
                    const sol::error err = result;
                    jngl::error(err.what());
                }
                (*lua_state)[attached_object_ids_string]();
                return;
            }
            jngl::error("No function with name " + attached_object_ids_string + " in " + file);

            // Call all_items if exist
            sol::optional<sol::function> funcOptAll = env["all_items"];
            if (funcOptAll && funcOptAll->valid()) {
                auto result = lua_state->safe_script(script, sol::script_pass_on_error, "@" + file);
                if (!result.valid()) {
                    const sol::error err = result;
                    jngl::error(err.what());
                }
                (*lua_state)["all_items"]();
                return;
            }
            jngl::error("No function all_items in " + file);

        } else {
            jngl::error("Can not load items lua script " + file);
        }

        sol::protected_function fn = (*lua_state)["PlayDialog"];
        sol::protected_function_result result = fn("item_interaction_does_not_exist");
        if (!result.valid()) {
            const sol::error err = result;
            jngl::error("Failed to play dialog {}: {}", "item_interaction_does_not_exist", err.what());
        }

        return;
    }
    // if the name starts with "dlg:", play the dialog,
    // no need for a separate Lua file
    if (actionName.substr(0, 4) == "dlg:") {
        const std::string dialogName = actionName.substr(4);
        sol::protected_function fn = (*lua_state)["PlayDialog"];
        auto result = fn(dialogName);
        if (!result.valid()) {
            const sol::error err = result;
            jngl::error("Failed to play dialog {}: {}", dialogName, err.what());
        }
        return;
    }
    if (actionName.substr(0, 5) == "anim:") {
        const std::string animName = actionName.substr(5);
        sol::protected_function fn = (*lua_state)["PlayAnimationOn"];
        auto result = fn(thisObject->getId(), 0, animName, false);
        if (!result.valid()) {
            const sol::error err = result;
            jngl::error("Failed to play animation {}: {}", animName, err.what());
        }
        return;
    }
    // if there is no specific prefix, just load the according Lua file
    const std::string file = "scripts/" + actionName + ".lua";
    const std::stringstream scriptstream = jngl::readAsset(file);

    if (!scriptstream) {
        jngl::error("Can not load lua script " + file);
        return;
    }
    script = scriptstream.str();
    jngl::log("lua", file);
    auto result = lua_state->safe_script(script, sol::script_pass_on_error, "@" + file);
    if (!result.valid()) {
        const sol::error err = result;
        jngl::error(err.what());
    }
}

void Game::saveLuaState(const std::string& savefile) {
    if (savefile.empty()) {
        return;
    }
    if (!player->interruptible) {
        jngl::debug("Game can not be saved in this state.");
        return;
    }
    // jngl::debug("Backup all globals start");
    const sol::table& globals = lua_state->globals();

    const std::string backup = backupLuaTable(globals, "");

    jngl::writeConfig(savefile, backup);
}

void Game::loadLuaState(const std::optional<std::string>& savefile) {
    if (savefile) {
        const std::string state = jngl::readConfig(savefile.value());
        jngl::debug("Load lua state with savefile ({} KB)", state.size() / 1024);
        auto result = lua_state->safe_script(state, sol::script_pass_on_error, savefile.value());

        if (!result.valid()) {
            const sol::error err = result;
            jngl::error("Failed to load savgame {}\n{}", savefile.value(),
                        err.what());
        }
    } else {
        jngl::debug("Load lua state");
    }

    const std::string dialogFilePath = (*lua_state)["config"]["dialog"];
    if ((*lua_state)["game"].valid() && (*lua_state)["game"]["scene"].valid()) {
        getDialogManager()->loadDialogsFromFile(dialogFilePath, false);
        const std::string scene = (*lua_state)["game"]["scene"];
        nextScene = scene;
        loadScene_internal();
    } else {
        getDialogManager()->loadDialogsFromFile(dialogFilePath, true);
        const std::string startscene = (*lua_state)["config"]["start_scene"];
        nextScene = startscene;
        loadScene_internal();
    }
    // TODO Error handling
    jngl::debug("Loaded all globals");
}

const std::string Game::cleanLuaString(std::string variable) {
    // The following strings denote other tokens:

    //  +     -     *     /     %     ^     #
    //  ==    ~=    <=    >=    <     >     =
    //  (     )     {     }     [     ]
    //  ;     :     ,     .     ..    ...
    for (const char* const& invalidChar : { "+", "-", "*", "/", "%", "^", "#", "<", ">", "=", "(", ")", "{", "}", "[", "]", ";", ":", ",", "." }) {
        while (variable.find(invalidChar) != std::string::npos) {
            variable.replace(variable.find(invalidChar), 1, "_");
        }
    }

    return variable;
}

std::string Game::backupLuaTable(const sol::table table, const std::string& parent) {
    std::string result;
    for (const auto& key_value_pair : table) {
        const sol::object key = key_value_pair.first;
        const sol::object value = key_value_pair.second;

        std::string k;
        if (key.get_type() == sol::type::string) {
            k = key.as<std::string>();
        } else if (key.get_type() == sol::type::number) {
            k = std::to_string(key.as<int>());
        }

        if (!parent.empty()) {
            if (key.get_type() == sol::type::string) {
                k = "[\"" + k + "\"]";
            } else if (key.get_type() == sol::type::number) {
                k = "[" + k + "]";
            }
        }

        if (k != "_entry_node" &&
            k != "_VERSION" &&
            k.substr(0, 4) != "sol." &&
            k != "_G" &&
            k != "base" &&
            k != "package" &&
            k != "math" &&
            k != "string" &&
            k != "searches") {
            std::string v;
            switch (value.get_type()) {
                // All this types are not saved in our savegame file.
            case sol::type::none:
            case sol::type::lua_nil:
            case sol::type::thread:
            case sol::type::function:
            case sol::type::userdata:
            case sol::type::poly:
            case sol::type::lightuserdata:
                break;

            case sol::type::string:
                v = value.as<std::string>();
                result += parent + k + " = \"" + v + "\"\n";
                break;
            case sol::type::number:
                if (value.is<int>()) {
                    v = std::to_string(value.as<int>());
                } else {
                    v = std::to_string(value.as<double>());
                }
                result += parent + k + " = " + v + "\n";
                break;
            case sol::type::boolean:

                if (value.as<bool>()) {
                    v = "true";
                } else {
                    v = "false";
                }

                result += parent + k + " = " + v + "\n";
                break;
            case sol::type::table:
                result += parent + k + " = {}\n";
                result += backupLuaTable(value.as<sol::table>(), parent + k);
                break;
            }
        }
    }

    return result;
}

const std::shared_ptr<SpineObject> Game::getObjectById(const std::string& objectId) {
    if (objectId == "Player" || objectId == "player" || player->getName() == objectId) {
        return (*this->lua_state)["scenes"]["cross_scene"]["items"]["player"]["object"];
    }
    if (objectId == "Background") {
        return currentScene->background;
    }

    std::shared_ptr<SpineObject> obj = nullptr;
    // if ((*this->lua_state)[objectId].valid())
    // {
    // 	obj = (*this->lua_state)[objectId];
    // }
    // else
    if ((*this->lua_state)["inventory_items"][objectId].valid()) {
        obj = (*this->lua_state)["inventory_items"][objectId]["object"];
    } else {
        std::string scene = (*this->lua_state)["game"]["scene"];
        if ((*this->lua_state)["scenes"][scene]["items"][objectId].valid()) {
            obj = (*this->lua_state)["scenes"][scene]["items"][objectId]["object"];
        }
    }
    if (obj == nullptr) {
        if ((*this->lua_state)["scenes"]["cross_scene"]["items"][objectId].valid()) {
            obj = (*this->lua_state)["scenes"]["cross_scene"]["items"][objectId]["object"];
        }
    }
    return obj;
}

sol::table_proxy<sol::table, std::tuple<std::string>> Game::getObjectTable(const std::string& objectId) {
    if (objectId == "Player" || objectId == "player") {
        sol::table items = (*lua_state)["scenes"]["cross_scene"]["items"];
        return std::move(items)[std::string("player")];
    }

    const std::string scene = (*lua_state)["game"]["scene"];
    if (objectId == "Background") {
        sol::table scene_table = (*lua_state)["scenes"][scene];
        return std::move(scene_table)[std::string("background")];
    }

    if (sol::table items = (*lua_state)["inventory_items"]; items[objectId].valid()) {
        return std::move(items)[objectId];
    }

    if (sol::table items = (*lua_state)["scenes"][scene]["items"]; items[objectId].valid()) {
        return std::move(items)[objectId];
    }

    if (sol::table items = (*lua_state)["scenes"]["cross_scene"]["items"]; items[objectId].valid()) {
        return std::move(items)[objectId];
    }

    jngl::error(objectId + " does not exist!");
    sol::table empty{};
    return std::move(empty)[objectId];
}

#if (!defined(NDEBUG) && !defined(ANDROID) && (!defined(TARGET_OS_IOS) || TARGET_OS_IOS == 0) && !defined(__EMSCRIPTEN__))
void Game::onFileDrop(const std::filesystem::path& path) {
    std::string spine_file = path.stem().string();

    auto atlas = std::make_unique<spine::Atlas>((spine_file + "/" + spine_file + ".atlas").c_str(), &SkeletonDrawable::textureLoader);
    assert(atlas);
    auto json = std::make_unique<spine::SkeletonJson>(*atlas);
    std::unique_ptr<spine::SkeletonData> skeletonData;
    skeletonData.reset((json->readSkeletonDataFile((spine_file + "/" + spine_file + ".json").c_str())));

    if (!skeletonData) {
        jngl::error("Error loading " + spine_file + " Spine project. Make sure it is saved in data-src and prepare_assets is running.");
        return;
    }
    currentScene->addToFile(spine_file);
    currentScene->writeToFile();
    reload = true;
}
#endif

#ifndef NDEBUG
void Game::writeTGA(const std::filesystem::path& filename, int width, int height,
                    const uint8_t* pixels) {
    std::ofstream file(filename, std::ios::binary);
    if (!file) {
        throw std::runtime_error("Failed to open file for writing: " + filename.string());
    }

    // TGA header (18 bytes)
    uint8_t header[18] = {
        0, // ID length
        0, // Color map type
        2, // Image type (2 = uncompressed RGB)
        0,
        0,
        0,
        0,
        0, // Color map specification (not used)
        0,
        0, // X origin
        0,
        0, // Y origin
        static_cast<uint8_t>(width & 0xFF),
        static_cast<uint8_t>((width >> 8) & 0xFF), // Width
        static_cast<uint8_t>(height & 0xFF),
        static_cast<uint8_t>((height >> 8) & 0xFF), // Height
        24,                                         // Bits per pixel (RGB = 24)
        0                                           // Image descriptor
    };

    file.write(reinterpret_cast<const char*>(header), sizeof(header));

    // TGA stores images in BGR format and from bottom to top
    // OpenGL's glReadPixels returns RGB from bottom to top by default
    // So we need to convert RGB to BGR
    std::vector<uint8_t> bgrPixels(static_cast<size_t>(width * height * 3));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            int idx = (y * width + x) * 3;
            bgrPixels[idx + 0] = pixels[idx + 2]; // B
            bgrPixels[idx + 1] = pixels[idx + 1]; // G
            bgrPixels[idx + 2] = pixels[idx + 0]; // R
        }
    }

    file.write(reinterpret_cast<const char*>(bgrPixels.data()),
               static_cast<std::streamsize>(bgrPixels.size()));

    if (!file) {
        throw std::runtime_error("Failed to write TGA data");
    }

    jngl::debug("TGA file written successfully: {}", filename.string());
}
#endif
