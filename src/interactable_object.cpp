#include "interactable_object.hpp"

#include "game.hpp"
#include "jngl/Mat3.hpp"
#include "skeleton_drawable.hpp"

#include <cmath>

InteractableObject::InteractableObject(const std::shared_ptr<Game>& game, const std::string& spine_file, const std::string& id, float scale)
: SpineObject(game, spine_file, id, scale), luaIndex(id) {
}

bool InteractableObject::step(bool force) {
    if (auto _game = game.lock()) {
        skeleton->step();
        bounds->update(*skeleton->skeleton, true);

#ifndef NDEBUG
        if (_game->editMode && !abs_position) {
            const float DEBUG_GRAP_DISTANCE = (*_game->lua_state)["config"]["debug_grap_distance"];
            mouseOver = false;
            for (auto cursor : jngl::input().cursors()) {
                mouseOver = std::sqrt((cursor.pos().x - position.x) * (cursor.pos().x - position.x) +
                                      (cursor.pos().y - position.y) * (cursor.pos().y - position.y)) <
                            DEBUG_GRAP_DISTANCE;
                if (mouseOver) {
                    mouseDown = cursor.pressed(position);
                    break;
                }
            }
        }
        if (mouseDown) {
            position = mouseDown->newPos();
            jngl::debug("{} \"{}\"", position, luaIndex);
            _game->currentScene->updateObjectPosition(id, position);
            if (mouseDown->released()) {
                mouseDown = std::nullopt;
            }
        }
#endif

        if (!force && _game->getDialogManager()->isActive()) {
            return false;
        }

        if (!force && _game->getInactivLayerBorder() > layer) {
            return false;
        }

        if (!force && _game->player && !_game->player->interruptible) {
            return false;
        }

        if (_game->pointer && (_game->pointer->primaryPressed()
#ifndef NDEBUG
                               || _game->pointer->secondaryPressed())
#else
                                   )
#endif
            && visible && !_game->pointer->isPrimaryAlreadyHandled() && !parent) { // assumes that parent is the pointer
            jngl::Vec2 click_position = _game->pointer->getWorldPosition();
            if (abs_position) {
                click_position = _game->pointer->getPosition();
            }

            auto* collision = bounds->containsPoint(static_cast<float>(click_position.x) - static_cast<float>(position.x), static_cast<float>(click_position.y) - static_cast<float>(position.y));
            if (collision) {
                collision_script = collision->getName().buffer();
                if (collision_script != "non_walkable_area") {
                    jngl::debug("clicked interactable item {}", collision_script);
#ifndef NDEBUG
                    if (_game->pointer->secondaryPressed()) {
                        std::system(("code ./../data-src/scripts/" + collision_script + ".lua").c_str());
                        return deleted;
                    }
#endif
                    _game->pointer->setPrimaryHandled();
                    _game->runAction(collision_script, getptr());
                }
            }
        }

        if (parent) {
            position = parent->getPosition();
        }
    }

    return deleted;
}

void InteractableObject::registerToDelete() {
    deleted = true;

    if (auto _game = game.lock()) {
        _game->getObjectTable(luaIndex) = sol::lua_nil;
    }
}

void InteractableObject::draw() const {
    auto mv = jngl::modelview();
    if (abs_position) {
        mv = jngl::Mat3();
        if (auto _game = game.lock()) {
            mv.scale(_game->getCameraZoom());
        }
    } else {
        mv.translate(position);
    }
    mv.rotate(getRotation());

    if (visible) {
        if (auto _game = game.lock()) {
#ifndef NDEBUG
            skeleton->debugdraw = _game->enableDebugDraw;
#endif
            skeleton->hotspot_highlight = _game->enableHotspotHighlight;

            skeleton->draw(mv);

            if (_game->enableHotspotHighlight && _game->getInactivLayerBorder() <= layer) {
                for (auto hotspot : skeleton->hotspots) {
                    auto pos = mv;
                    pos.translate(hotspot);

                    if (_game->hotspot) {
                        _game->hotspot->draw(pos);
                    } else {
                        jngl::drawCircle(pos, 5);
                    }
                }
            }
        }
    }

#ifndef NDEBUG
    if (auto _game = game.lock()) {
        if (_game->editMode && !abs_position) {
            const float DEBUG_GRAP_DISTANCE = (*_game->lua_state)["config"]["debug_grap_distance"];
            jngl::drawCircle(mv, DEBUG_GRAP_DISTANCE,
                             jngl::Rgba(0, mouseOver ? 0.7 : (mouseDown ? 0.4 : 0.9), 0, 0.9));
            jngl::Text pposition;
            pposition.setText("x: " + std::to_string(std::lround(position.x)) +
                              "\ny: " + std::to_string(std::lround(position.y)) +
                              "\n" + id);
            jngl::setFontColor(jngl::Rgba(1.0, 0, 0, 1.0));
            pposition.setAlign(jngl::Alignment::CENTER);
            pposition.setCenter(0, 0);
            pposition.draw(mv);
        }
    }
#endif
}
