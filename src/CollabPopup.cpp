#include "CollabPopup.hpp"
#include "Session.hpp"
#include <Geode/binding/ButtonSprite.hpp>

using namespace geode::prelude;
using collab::Session;

static Button* makeBtn(char const* text, float scale, std::function<void()> cb) {
    auto btn = Button::createWithNode(
        ButtonSprite::create(text, "goldFont.fnt", "GJ_button_01.png", 0.8f),
        [cb = std::move(cb)](Button*) { cb(); }
    );
    btn->setScale(scale);
    btn->setScaleMultiplier(1.1f);
    return btn;
}

static CCLabelBMFont* makeLabel(std::string const& text, char const* font, float scale, ccColor3B color = { 255, 255, 255 }) {
    auto l = CCLabelBMFont::create(text.c_str(), font);
    l->setScale(scale);
    l->setColor(color);
    return l;
}

CollabPopup* CollabPopup::create() {
    auto ret = new CollabPopup();
    if (ret->init()) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

CollabPopup::~CollabPopup() {
    Session::get().onChanged = nullptr;
}

bool CollabPopup::init() {
    if (!Popup::init(380.f, 270.f, "GJ_square01.png")) return false;
    this->setTitle("Collab Editor");

    m_content = CCNode::create();
    m_content->setContentSize(m_size);
    m_content->setPosition({ 0, 0 });
    m_mainLayer->addChild(m_content);

    m_input = TextInput::create(110.f, "Código", "bigFont.fnt");
    m_input->setCommonFilter(CommonFilter::Alphanumeric);
    m_input->setMaxCharCount(6);
    m_input->setPosition({ m_size.width / 2 - 60.f, m_size.height / 2 + 20.f });
    m_mainLayer->addChild(m_input);

    m_chatInput = TextInput::create(250.f, "Escribe un mensaje...", "chatFont.fnt");
    m_chatInput->setMaxCharCount(200);
    m_chatInput->setPosition({ m_size.width / 2 - 40.f, 28.f });
    m_chatInput->setCallback([](std::string const&) {});
    m_mainLayer->addChild(m_chatInput);

    auto sendBtn = makeBtn("Enviar", 0.55f, [this] { this->sendChat(); });
    sendBtn->setID("send-chat");
    sendBtn->setPosition({ m_size.width - 48.f, 28.f });
    m_mainLayer->addChild(sendBtn);

    Session::get().onChanged = [this] { this->refresh(); };
    this->refresh();
    return true;
}

void CollabPopup::sendChat() {
    auto text = m_chatInput->getString();
    if (text.empty() || !Session::get().active()) return;
    Session::get().sendChat(text);
    m_chatInput->setString("");
}

void CollabPopup::refresh() {
    auto& s = Session::get();
    m_content->removeAllChildren();
    float cx = m_size.width / 2;
    float top = m_size.height;

    bool active = s.active();
    m_input->setVisible(!active);
    m_input->setEnabled(!active);
    m_chatInput->setVisible(active);
    m_chatInput->setEnabled(active);
    if (auto b = m_mainLayer->getChildByID("send-chat")) b->setVisible(active);

    if (!active) {
        auto st = makeLabel(m_status.empty() ? s.statusText() : m_status, "chatFont.fnt", 0.7f);
        st->setPosition({ cx, top - 52.f });
        m_content->addChild(st);

        auto create = makeBtn("Crear sala", 0.8f, [this] {
            m_status = "Creando sala...";
            this->refresh();
            Session::get().createRoom("Sala", [this](bool ok, std::string const& msg) {
                m_status = ok ? "" : msg;
                this->refresh();
            });
        });
        create->setPosition({ cx - 95.f, top - 105.f });
        m_content->addChild(create);

        auto join = makeBtn("Unirse", 0.8f, [this] {
            auto code = m_input->getString();
            if (code.size() != 6) {
                m_status = "El código tiene 6 caracteres";
                this->refresh();
                return;
            }
            createQuickPopup(
                "Unirse a la sala",
                "El nivel abierto en el editor se <cr>reemplazará</c> por el de la sala. Guarda tu nivel antes si lo necesitas.",
                "Cancelar", "Unirme",
                [this, code](FLAlertLayer*, bool btn2) {
                    if (!btn2) return;
                    m_status = "Uniéndose...";
                    this->refresh();
                    Session::get().joinRoom(code, [this](bool ok, std::string const& msg) {
                        m_status = ok ? "" : msg;
                        this->refresh();
                    });
                }
            );
        });
        join->setPosition({ cx + 70.f, top - 105.f });
        m_content->addChild(join);

        if (s.hasSavedRoom()) {
            auto re = makeBtn("Reconectar a la última sala", 0.7f, [this] {
                m_status = "Reconectando...";
                this->refresh();
                Session::get().rejoinLast([this](bool ok, std::string const& msg) {
                    m_status = ok ? "" : msg;
                    this->refresh();
                });
            });
            re->setPosition({ cx, top - 175.f });
            m_content->addChild(re);
        }
        auto hint = makeLabel("Servidor: ajustes del mod", "chatFont.fnt", 0.5f, { 200, 200, 200 });
        hint->setPosition({ cx, 62.f });
        m_content->addChild(hint);
        return;
    }

    // --- sala activa ---
    auto head = makeLabel("Sala: " + s.code() + "   [" + s.role() + "]", "goldFont.fnt", 0.6f);
    head->setPosition({ cx, top - 44.f });
    m_content->addChild(head);
    auto st = makeLabel(s.statusText(), "chatFont.fnt", 0.5f, s.connected() ? ccColor3B { 120, 255, 120 } : ccColor3B { 255, 200, 90 });
    st->setPosition({ cx, top - 60.f });
    m_content->addChild(st);

    float y = top - 80.f;
    for (auto const& u : s.users()) {
        if (y < 140.f) break;
        std::string line = u.name + (u.id == s.myId() ? " (tú)" : "") + "  -  " + u.role + (u.online ? "" : "  (desconectado)");
        auto l = makeLabel(line, "chatFont.fnt", 0.6f, u.online ? ccColor3B { 255, 255, 255 } : ccColor3B { 150, 150, 150 });
        l->setAnchorPoint({ 0.f, 0.5f });
        l->setPosition({ 24.f, y });
        m_content->addChild(l);
        if (s.isHost() && u.role != "host") {
            std::string id = u.id;
            bool toViewer = u.role == "editor";
            auto b1 = makeBtn(toViewer ? "Solo ver" : "Editor", 0.4f, [id, toViewer] { Session::get().setRole(id, toViewer ? "viewer" : "editor"); });
            b1->setPosition({ m_size.width - 120.f, y });
            m_content->addChild(b1);
            auto b2 = makeBtn("Echar", 0.4f, [id] { Session::get().kick(id, false); });
            b2->setPosition({ m_size.width - 52.f, y });
            m_content->addChild(b2);
        }
        y -= 17.f;
    }

    // chat reciente
    auto const& chat = s.chat();
    float cy = 78.f + 12.f * 4;
    size_t start = chat.size() > 5 ? chat.size() - 5 : 0;
    for (size_t i = start; i < chat.size(); i++) {
        auto l = makeLabel(chat[i].name + ": " + chat[i].text, "chatFont.fnt", 0.5f, chat[i].mine ? ccColor3B { 150, 220, 255 } : ccColor3B { 230, 230, 230 });
        l->setAnchorPoint({ 0.f, 0.5f });
        l->setPosition({ 24.f, cy });
        l->limitLabelWidth(m_size.width - 48.f, 0.5f, 0.2f);
        m_content->addChild(l);
        cy -= 12.f;
    }

    auto leave = makeBtn("Salir", 0.5f, [] { Session::get().leave(); });
    leave->setPosition({ 40.f, 56.f });
    m_content->addChild(leave);
    if (s.isHost()) {
        auto close = makeBtn("Cerrar sala", 0.5f, [] { Session::get().closeRoom(); });
        close->setPosition({ 110.f, 56.f });
        m_content->addChild(close);
        bool allow = s.allowJoin();
        auto lock = makeBtn(allow ? "Cerrar entrada" : "Abrir entrada", 0.5f, [allow] { Session::get().setRoomOptions(!allow, Session::get().defaultRole()); });
        lock->setPosition({ 200.f, 56.f });
        m_content->addChild(lock);
        bool defEditor = s.defaultRole() == "editor";
        auto def = makeBtn(defEditor ? "Nuevos: editor" : "Nuevos: ver", 0.5f, [defEditor] { Session::get().setRoomOptions(Session::get().allowJoin(), defEditor ? "viewer" : "editor"); });
        def->setPosition({ 300.f, 56.f });
        m_content->addChild(def);
    }
}
