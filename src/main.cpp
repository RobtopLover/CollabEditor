#include <Geode/Geode.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/EditorPauseLayer.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/ui/Button.hpp>
#include "Session.hpp"
#include "CollabPopup.hpp"

using namespace geode::prelude;
using collab::Session;

class $modify(CELevelEditorLayer, LevelEditorLayer) {
    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        Session::get().attach(this);
        return true;
    }

    GameObject* createObject(int key, CCPoint position, bool noUndo) {
        auto obj = LevelEditorLayer::createObject(key, position, noUndo);
        if (obj) Session::get().onObjectCreated(obj);
        return obj;
    }

    CCArray* createObjectsFromString(std::string const& str, bool noUndo, bool noLimit) {
        auto arr = LevelEditorLayer::createObjectsFromString(str, noUndo, noLimit);
        if (arr && !Session::get().applying()) {
            for (auto obj : CCArrayExt<GameObject*>(arr)) Session::get().onObjectCreated(obj);
        }
        return arr;
    }

    void removeObject(GameObject* object, bool noUndo) {
        Session::get().onObjectRemoving(object);
        LevelEditorLayer::removeObject(object, noUndo);
    }
};

class $modify(CEEditorPauseLayer, EditorPauseLayer) {
    bool init(LevelEditorLayer* layer) {
        if (!EditorPauseLayer::init(layer)) return false;
        auto size = CCDirector::get()->getWinSize();
        auto btn = Button::createWithNode(
            ButtonSprite::create("Collab", "goldFont.fnt", "GJ_button_01.png", 0.7f),
            [](Button*) { CollabPopup::create()->show(); }
        );
        btn->setScale(0.7f);
        btn->setPosition({ 70.f, size.height - 30.f });
        this->addChild(btn, 10);
        return true;
    }

    void saveLevel() {
        EditorPauseLayer::saveLevel();
        Session::get().onLocalSave();
    }
};
