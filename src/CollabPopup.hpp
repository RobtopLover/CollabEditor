#pragma once
#include <Geode/Geode.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>

class CollabPopup : public geode::Popup {
protected:
    cocos2d::CCNode* m_content = nullptr;
    geode::TextInput* m_input = nullptr;
    geode::TextInput* m_chatInput = nullptr;
    std::string m_status;
    bool init();
    void refresh();
    void sendChat();
    ~CollabPopup() override;

public:
    static CollabPopup* create();
};
