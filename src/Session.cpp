#include "Session.hpp"
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/GameObject.hpp>
#include <chrono>

using namespace geode::prelude;

namespace collab {

static std::string stripSemi(std::string s) {
    while (!s.empty() && s.back() == ';') s.pop_back();
    return s;
}
static bool validObj(std::string const& s) {
    return !s.empty() && s.size() < 20000 && s.find(';') == std::string::npos;
}
static ccColor3B parseColor(std::string const& hex) {
    if (hex.size() == 7 && hex[0] == '#') {
        auto c = std::strtoul(hex.c_str() + 1, nullptr, 16);
        return { (GLubyte)((c >> 16) & 255), (GLubyte)((c >> 8) & 255), (GLubyte)(c & 255) };
    }
    return { 255, 255, 255 };
}
static matjson::Value J(matjson::Value const& v, char const* k) {
    if (v.isObject() && v.contains(k)) return v[k];
    return matjson::Value();
}
static std::string S(matjson::Value const& v, char const* k) { return J(v, k).asString().unwrapOr(""); }
static long long I(matjson::Value const& v, char const* k) { return (long long)J(v, k).asInt().unwrapOr(0); }
static bool B(matjson::Value const& v, char const* k, bool def = false) { return J(v, k).asBool().unwrapOr(def); }

Session& Session::get() {
    static Session s;
    return s;
}

// ---------------- SyncNode ----------------
SyncNode* SyncNode::create() {
    auto ret = new SyncNode();
    if (ret->init()) {
        ret->autorelease();
        ret->scheduleUpdate();
        return ret;
    }
    delete ret;
    return nullptr;
}
void SyncNode::update(float dt) { Session::get().tick(dt); }
SyncNode::~SyncNode() { Session::get().onNodeGone(this); }

// ---------------- utilidades ----------------
LevelEditorLayer* Session::layer() const {
    auto ref = m_layer.lock();
    return ref.data();
}

std::string Session::saveString(GameObject* obj) const {
    auto l = this->layer();
    if (!obj || !l) return "";
    return stripSemi(obj->getSaveString(l));
}

std::string Session::newId() {
    return fmt::format("{}-{}", m_clientId, m_idCounter++);
}

std::string Session::url(std::string const& endpoint) const {
    auto base = m_serverUrl;
    while (!base.empty() && base.back() == '/') base.pop_back();
    return base + "/" + endpoint;
}

void Session::notify(std::string const& text, NotificationIcon icon) {
    Notification::create(text, icon, 2.5f)->show();
}

std::string Session::statusText() const {
    if (!m_active) return "Sin conexión a una sala";
    if (m_loading) return "Cargando el nivel de la sala...";
    if (!m_connected) return "Reconectando...";
    return "Conectado (sala " + m_code + ")";
}

size_t Session::pendingCount() const {
    return m_pendingAdd.size() + m_pendingDel.size() + m_retry.size() + m_applyQueue.size() + m_loadQueue.size();
}

bool Session::hasSavedRoom() const {
    return !Mod::get()->getSavedValue<std::string>("last-room", "").empty();
}

void Session::saveCredentials() {
    auto v = matjson::makeObject({{"code", m_code}, {"clientId", m_clientId}, {"token", m_token}});
    Mod::get()->setSavedValue<std::string>("last-room", v.dump(matjson::NO_INDENTATION));
}

void Session::reset() {
    for (auto& [id, c] : m_cursors) {
        if (c.node) c.node->removeFromParent();
    }
    m_cursors.clear();
    m_active = m_connected = m_loading = m_inflight = m_resyncing = false;
    m_pollGen++;
    m_byId.clear();
    m_idOf.clear();
    m_pendingAdd.clear();
    m_pendingDel.clear();
    m_retry.clear();
    m_scanList.clear();
    m_scanPos = 0;
    m_applyQueue.clear();
    m_loadQueue.clear();
    m_users.clear();
    m_eid = 0;
    m_backoff = 1;
    m_role.clear();
}

// ---------------- HTTP ----------------
void Session::post(std::string const& endpoint, matjson::Value body, Reply cb, bool auth) {
    if (auth) {
        body["code"] = m_code;
        body["clientId"] = m_clientId;
        body["token"] = m_token;
    }
    web::WebRequest req;
    req.header("Content-Type", "application/json");
    req.bodyJSON(body);
    auto target = this->url(endpoint);
    async::spawn(
        [req = std::move(req), target]() mutable -> arc::Future<web::WebResponse> {
            co_return co_await req.post(target);
        },
        [cb = std::move(cb)](web::WebResponse res) {
            auto parsed = res.json();
            if (parsed.isErr()) {
                cb(false, matjson::Value());
                return;
            }
            auto value = std::move(parsed).unwrap();
            bool ok = value.isObject() && value.contains("ok") && value["ok"].asBool().unwrapOr(false);
            cb(ok, value);
        }
    );
}

// ---------------- crear / unirse ----------------
void Session::attach(LevelEditorLayer* l) {
    if (!l) return;
    m_layer = l;
    if (m_node) return;
    auto node = SyncNode::create();
    l->addChild(node);
    m_node = node;
    if (m_active) {
        // el editor se reabrió con una sesión activa (p. ej. tras jugar el nivel): recuperar estado
        this->resync();
    }
}

void Session::onNodeGone(SyncNode* node) {
    if (node != m_node) return;
    m_node = nullptr;
    // El editor se cerró: la sesión queda guardada para reconectar con "rejoinLast".
    if (m_active) {
        this->post("room/leave", matjson::Value(matjson::makeObject({})), [](bool, matjson::Value const&) {});
        this->reset();
        this->changed();
    }
}

void Session::begin(matjson::Value const& j, bool rejoin, Done done) {
    m_code = S(j, "code");
    m_clientId = S(j, "clientId");
    m_token = S(j, "token");
    m_role = S(j, "role");
    m_active = true;
    m_connected = true;
    m_chat.clear();
    if (j.contains("chat") && j["chat"].isArray()) {
        for (auto const& m : j["chat"]) {
            m_chat.push_back({ S(m, "name"), S(m, "text"), S(m, "id") == m_clientId });
        }
    }
    this->saveCredentials();
    auto snap = J(j, "snapshot");
    this->loadSnapshot(snap, true);
    done(true, "");
    this->changed();
}

void Session::createRoom(std::string roomName, Done done) {
    auto l = this->layer();
    if (!l) return done(false, "Abre el editor de un nivel primero");
    if (m_active) return done(false, "Ya estás en una sala");
    m_serverUrl = Mod::get()->getSettingValue<std::string>("server-url");
    m_name = Mod::get()->getSettingValue<std::string>("player-name");
    if (m_name.empty()) m_name = "Jugador";
    auto body = matjson::makeObject({{"name", m_name}, {"roomName", roomName}, {"levelName", ""}});
    this->post("room/create", body, [this, done](bool ok, matjson::Value const& j) {
        if (!ok) return done(false, j.isNull() ? "No se pudo conectar con el servidor" : S(j, "error"));
        auto l = this->layer();
        if (!l) return done(false, "El editor se cerró");
        m_code = S(j, "code");
        m_clientId = S(j, "clientId");
        m_token = S(j, "token");
        m_role = "host";
        m_active = true;
        m_connected = true;
        m_eid = I(J(j, "snapshot"), "eid");
        this->saveCredentials();
        // Registrar todos los objetos del nivel como altas pendientes (se suben por lotes).
        CCArrayExt<GameObject*> objs(l->m_objects);
        for (auto obj : objs) {
            if (obj && !m_idOf.count(obj)) m_pendingAdd.insert(obj);
        }
        this->startPoll();
        done(true, m_code);
        this->changed();
    }, false);
}

void Session::joinRoom(std::string code, Done done) {
    if (!this->layer()) return done(false, "Abre el editor de un nivel primero");
    if (m_active) return done(false, "Ya estás en una sala");
    m_serverUrl = Mod::get()->getSettingValue<std::string>("server-url");
    m_name = Mod::get()->getSettingValue<std::string>("player-name");
    if (m_name.empty()) m_name = "Jugador";
    for (auto& c : code) c = (char)std::toupper((unsigned char)c);
    auto body = matjson::makeObject({{"name", m_name}, {"code", code}});
    this->post("room/join", body, [this, done](bool ok, matjson::Value const& j) {
        if (!ok) return done(false, j.isNull() ? "No se pudo conectar con el servidor" : S(j, "error"));
        this->begin(j, false, done);
    }, false);
}

void Session::rejoinLast(Done done) {
    if (!this->layer()) return done(false, "Abre el editor de un nivel primero");
    if (m_active) return done(false, "Ya estás en una sala");
    auto raw = Mod::get()->getSavedValue<std::string>("last-room", "");
    auto parsed = matjson::Value::parse(raw);
    if (parsed.isErr()) return done(false, "No hay ninguna sala guardada");
    auto saved = std::move(parsed).unwrap();
    m_serverUrl = Mod::get()->getSettingValue<std::string>("server-url");
    m_name = Mod::get()->getSettingValue<std::string>("player-name");
    if (m_name.empty()) m_name = "Jugador";
    auto body = matjson::makeObject({{"code", S(saved, "code")}, {"clientId", S(saved, "clientId")}, {"token", S(saved, "token")}, {"name", m_name}});
    this->post("room/join", body, [this, done](bool ok, matjson::Value const& j) {
        if (!ok) {
            Mod::get()->setSavedValue<std::string>("last-room", "");
            return done(false, j.isNull() ? "No se pudo conectar con el servidor" : S(j, "error"));
        }
        this->begin(j, true, done);
    }, false);
}

void Session::leave(std::string const& reason) {
    if (!m_active) return;
    this->post("room/leave", matjson::makeObject({}), [](bool, matjson::Value const&) {});
    this->reset();
    Mod::get()->setSavedValue<std::string>("last-room", "");
    if (!reason.empty()) this->notify(reason, NotificationIcon::Warning);
    this->changed();
}

void Session::closeRoom() {
    if (!m_active || !this->isHost()) return;
    this->post("room/close", matjson::makeObject({}), [this](bool, matjson::Value const&) {
        this->reset();
        Mod::get()->setSavedValue<std::string>("last-room", "");
        this->changed();
    });
}

// ---------------- snapshot ----------------
void Session::clearLevel() {
    auto l = this->layer();
    if (!l) return;
    m_applying = true;
    if (l->m_editorUI) l->m_editorUI->deselectAll();
    std::vector<Ref<GameObject>> all;
    CCArrayExt<GameObject*> objs(l->m_objects);
    for (auto obj : objs) all.push_back(obj);
    for (auto& obj : all) l->removeObject(obj, true);
    m_applying = false;
    m_byId.clear();
    m_idOf.clear();
    m_pendingAdd.clear();
}

void Session::loadSnapshot(matjson::Value const& snap, bool replaceAll) {
    if (replaceAll) this->clearLevel();
    m_loadQueue.clear();
    m_pendingDel.clear();
    m_retry.clear();
    m_eid = I(snap, "eid");
    auto objs = J(snap, "objects");
    if (objs.isArray()) {
        for (auto const& o : objs) {
            if (!o.isArray() || o.size() < 3) continue;
            m_loadQueue.push_back({ o[0].asString().unwrapOr(""), (int)o[1].asInt().unwrapOr(1), o[2].asString().unwrapOr("") });
        }
    }
    m_users.clear();
    auto users = J(snap, "users");
    if (users.isArray()) {
        for (auto const& u : users) {
            m_users.push_back({ S(u, "id"), S(u, "name"), S(u, "role"), S(u, "color"), B(u, "online") });
        }
    }
    m_loading = true;
    this->changed();
}

void Session::reconcile(matjson::Value const& snap) {
    // Recuperación tras una desconexión: se aplica solo la diferencia, sin recargar el nivel.
    std::unordered_set<std::string> seen;
    auto objs = J(snap, "objects");
    if (objs.isArray()) {
        for (auto const& o : objs) {
            if (!o.isArray() || o.size() < 3) continue;
            auto id = o[0].asString().unwrapOr("");
            int v = (int)o[1].asInt().unwrapOr(1);
            auto s = o[2].asString().unwrapOr("");
            seen.insert(id);
            auto it = m_byId.find(id);
            if (it == m_byId.end()) m_applyQueue.push_back({ 'a', id, v, s });
            else if (it->second.ver < v) m_applyQueue.push_back({ 's', id, v, s });
        }
    }
    std::vector<std::string> gone;
    for (auto& [id, t] : m_byId) {
        if (!seen.count(id) && t.ver > 0) gone.push_back(id);
    }
    for (auto& id : gone) m_applyQueue.push_back({ 'd', id, 0, "" });
    m_eid = I(snap, "eid");
    m_users.clear();
    auto users = J(snap, "users");
    if (users.isArray()) {
        for (auto const& u : users) m_users.push_back({ S(u, "id"), S(u, "name"), S(u, "role"), S(u, "color"), B(u, "online") });
    }
    this->changed();
}

void Session::resync() {
    if (!m_active || m_resyncing) return;
    m_resyncing = true;
    m_connected = false;
    m_pollGen++;
    auto body = matjson::makeObject({{"name", m_name}});
    this->post("room/join", body, [this](bool ok, matjson::Value const& j) {
        m_resyncing = false;
        if (!m_active) return;
        if (!ok) {
            if (!j.isNull()) { // el servidor respondió: credenciales inválidas, sala cerrada o expulsión
                this->leave("Se perdió el acceso a la sala");
                return;
            }
            m_retryAt = m_time + m_backoff;
            m_backoff = std::min(m_backoff * 2, 10);
            return;
        }
        m_backoff = 1;
        m_role = S(j, "role");
        m_connected = true;
        this->reconcile(J(j, "snapshot"));
        this->startPoll();
        this->notify("Reconectado a la sala", NotificationIcon::Success);
        this->changed();
    });
}

// ---------------- polling y eventos ----------------
void Session::startPoll() {
    if (!m_active) return;
    auto gen = ++m_pollGen;
    m_pollSentAt = m_time;
    this->post("room/poll", matjson::makeObject({{"since", (int64_t)m_eid}, {"timeout", 20000}}),
        [this, gen](bool ok, matjson::Value const& j) {
            if (gen != m_pollGen || !m_active) return;
            if (!ok) {
                this->handleDown(j);
                return;
            }
            m_connected = true;
            m_backoff = 1;
            this->processPoll(j);
            this->startPoll();
        });
}

void Session::handleDown(matjson::Value const& j) {
    if (!j.isNull() && S(j, "code") == "unauthorized") {
        this->leave("Ya no tienes acceso a la sala");
        return;
    }
    m_connected = false;
    m_retryAt = m_time + m_backoff;
    m_backoff = std::min(m_backoff * 2, 10);
    this->changed();
}

void Session::processPoll(matjson::Value const& j) {
    if (B(j, "resync")) {
        this->resync();
        return;
    }
    auto evs = J(j, "events");
    if (evs.isArray()) {
        for (auto const& ev : evs) this->handleEvent(ev);
    }
    auto eid = I(j, "eid");
    if (eid > m_eid) m_eid = eid;
}

void Session::handleEvent(matjson::Value const& ev) {
    auto type = S(ev, "type");
    auto eid = I(ev, "eid");
    if (eid > m_eid) m_eid = eid;
    if (type == "ops") {
        if (S(ev, "from") == m_clientId) return;
        auto ops = J(ev, "ops");
        if (!ops.isArray()) return;
        for (auto const& op : ops) {
            auto t = S(op, "t");
            RemoteOp r;
            r.t = t == "add" ? 'a' : t == "set" ? 's' : 'd';
            r.id = S(op, "id");
            r.v = (int)I(op, "v");
            r.s = S(op, "s");
            m_applyQueue.push_back(std::move(r));
        }
    } else if (type == "presence") {
        m_users.clear();
        auto users = J(ev, "users");
        if (users.isArray()) {
            for (auto const& u : users) {
                m_users.push_back({ S(u, "id"), S(u, "name"), S(u, "role"), S(u, "color"), B(u, "online") });
                if (S(u, "id") == m_clientId) m_role = S(u, "role");
            }
        }
        if (ev.contains("allowJoin")) m_allowJoin = B(ev, "allowJoin", true);
        if (ev.contains("defaultRole")) m_defaultRole = S(ev, "defaultRole");
        for (auto it = m_cursors.begin(); it != m_cursors.end();) {
            bool still = false;
            for (auto& u : m_users) if (u.id == it->first) still = true;
            if (!still) {
                if (it->second.node) it->second.node->removeFromParent();
                it = m_cursors.erase(it);
            } else ++it;
        }
        this->changed();
    } else if (type == "cursor") {
        auto id = S(ev, "id");
        if (id == m_clientId) return;
        auto& c = m_cursors[id];
        c.name = S(ev, "name");
        c.color = parseColor(S(ev, "color"));
        c.pos = CCPoint((float)J(ev, "x").asDouble().unwrapOr(0), (float)J(ev, "y").asDouble().unwrapOr(0));
        c.seen = m_time;
    } else if (type == "chat") {
        bool mine = S(ev, "id") == m_clientId;
        m_chat.push_back({ S(ev, "name"), S(ev, "text"), mine });
        if (m_chat.size() > 200) m_chat.erase(m_chat.begin());
        if (!mine) this->notify(S(ev, "name") + ": " + S(ev, "text"), NotificationIcon::None);
        this->changed();
    } else if (type == "kicked") {
        if (S(ev, "target") == m_clientId) this->leave("El host te ha expulsado de la sala");
    } else if (type == "saved") {
        this->notify(S(ev, "by") + " ha guardado el nivel", NotificationIcon::Success);
    } else if (type == "closed") {
        this->leave("El host cerró la sala");
    }
}

// ---------------- aplicar cambios remotos ----------------
void Session::addRemote(std::string const& id, int v, std::string const& s) {
    auto l = this->layer();
    if (!l || !validObj(s)) return;
    if (m_byId.count(id)) this->removeRemote(id);
    auto arr = l->createObjectsFromString(s + ";", true, true);
    if (!arr || arr->count() < 1) return;
    auto obj = static_cast<GameObject*>(arr->objectAtIndex(0));
    if (!obj) return;
    Tracked t;
    t.obj = obj;
    t.ver = v;
    t.last = this->saveString(obj);
    m_byId[id] = std::move(t);
    m_idOf[obj] = id;
    m_pendingAdd.erase(obj);
}

void Session::removeRemote(std::string const& id) {
    auto it = m_byId.find(id);
    if (it == m_byId.end()) return;
    auto l = this->layer();
    Ref<GameObject> obj = it->second.obj;
    m_idOf.erase(obj.data());
    m_byId.erase(it);
    if (l && obj) {
        if (l->m_editorUI) l->m_editorUI->deselectObject(obj);
        l->removeObject(obj, true);
    }
}

void Session::applyRemote(RemoteOp const& op) {
    auto l = this->layer();
    if (!l) return;
    if (op.t == 'a') {
        this->addRemote(op.id, op.v, op.s);
    } else if (op.t == 's') {
        auto it = m_byId.find(op.id);
        bool wasSelected = false;
        if (it != m_byId.end() && l->m_editorUI && l->m_editorUI->m_selectedObjects) {
            wasSelected = l->m_editorUI->m_selectedObjects->containsObject(it->second.obj);
        }
        this->addRemote(op.id, op.v, op.s);
        if (wasSelected) {
            auto n = m_byId.find(op.id);
            if (n != m_byId.end() && l->m_editorUI) l->m_editorUI->selectObject(n->second.obj, true);
        }
    } else if (op.t == 'd') {
        this->removeRemote(op.id);
    }
}

// ---------------- cambios locales ----------------
void Session::onObjectCreated(GameObject* obj) {
    if (!m_active || m_applying || !obj) return;
    if (m_idOf.count(obj)) return;
    m_pendingAdd.insert(obj);
}

void Session::onObjectRemoving(GameObject* obj) {
    if (!m_active || m_applying || !obj) return;
    m_pendingAdd.erase(obj);
    auto it = m_idOf.find(obj);
    if (it == m_idOf.end()) return;
    auto id = it->second;
    auto tr = m_byId.find(id);
    int bv = tr != m_byId.end() ? tr->second.ver : 0;
    std::string last = tr != m_byId.end() ? tr->second.last : std::string();
    m_idOf.erase(it);
    if (tr != m_byId.end()) m_byId.erase(tr);
    m_pendingDel.push_back({ 'd', id, bv, last });
}

void Session::scanDirty() {
    auto l = this->layer();
    if (!l) return;
    // 1) objetos seleccionados: son los que el usuario está editando ahora mismo
    std::vector<GameObject*> candidates;
    if (l->m_editorUI) {
        if (l->m_editorUI->m_selectedObjects) {
            CCArrayExt<GameObject*> sel(l->m_editorUI->m_selectedObjects);
            for (auto o : sel) candidates.push_back(o);
        }
        if (l->m_editorUI->m_selectedObject) candidates.push_back(l->m_editorUI->m_selectedObject);
    }
    // 2) recorrido rotatorio del resto (detecta cambios hechos desde popups, triggers, etc.)
    if (m_scanPos >= m_scanList.size()) {
        m_scanList.clear();
        m_scanList.reserve(m_byId.size());
        for (auto& [id, t] : m_byId) m_scanList.push_back(id);
        m_scanPos = 0;
    }
    size_t budget = 400;
    while (budget-- && m_scanPos < m_scanList.size()) {
        auto it = m_byId.find(m_scanList[m_scanPos++]);
        if (it != m_byId.end()) candidates.push_back(it->second.obj);
    }
    std::unordered_set<GameObject*> done;
    for (auto obj : candidates) {
        if (!obj || !done.insert(obj).second) continue;
        auto idIt = m_idOf.find(obj);
        if (idIt == m_idOf.end()) continue;
        auto tr = m_byId.find(idIt->second);
        if (tr == m_byId.end()) continue;
        auto cur = this->saveString(obj);
        if (cur != tr->second.last && validObj(cur)) {
            m_retry.push_back({ 's', idIt->second, tr->second.ver, cur });
            tr->second.last = cur;
        }
    }
}

void Session::revertViewer() {
    // Un espectador no puede editar: se deshace cualquier cambio local para que el nivel no diverja.
    auto l = this->layer();
    if (!l) return;
    bool touched = false;
    m_applying = true;
    for (auto obj : std::vector<GameObject*>(m_pendingAdd.begin(), m_pendingAdd.end())) {
        if (l->m_editorUI) l->m_editorUI->deselectObject(obj);
        l->removeObject(obj, true);
        touched = true;
    }
    m_pendingAdd.clear();
    for (auto const& d : m_pendingDel) {
        this->addRemote(d.id, d.bv, d.s);
        touched = true;
    }
    m_pendingDel.clear();
    if (l->m_editorUI && l->m_editorUI->m_selectedObjects) {
        std::vector<GameObject*> sel;
        CCArrayExt<GameObject*> arr(l->m_editorUI->m_selectedObjects);
        for (auto o : arr) sel.push_back(o);
        for (auto o : sel) {
            auto idIt = m_idOf.find(o);
            if (idIt == m_idOf.end()) continue;
            auto tr = m_byId.find(idIt->second);
            if (tr == m_byId.end()) continue;
            if (this->saveString(o) != tr->second.last) {
                this->addRemote(idIt->second, tr->second.ver, std::string(tr->second.last));
                touched = true;
            }
        }
    }
    m_applying = false;
    if (touched) this->notify("Eres espectador: no puedes editar este nivel", NotificationIcon::Warning);
}

void Session::flush() {
    if (m_inflight || !m_connected || m_loading || !this->canEdit()) return;
    std::vector<LocalOp> ops;
    const size_t kMax = 1200;
    // reintentos y cambios (sets) acumulados
    // se fusionan los sets repetidos del mismo objeto conservando solo el último
    std::vector<LocalOp> retry;
    retry.swap(m_retry);
    std::unordered_map<std::string, size_t> lastSet;
    for (size_t i = 0; i < retry.size(); i++) {
        if (retry[i].t == 's') lastSet[retry[i].id] = i;
    }
    for (size_t i = 0; i < retry.size() && ops.size() < kMax; i++) {
        auto const& r = retry[i];
        if (r.t == 's' && lastSet[r.id] != i) continue;
        ops.push_back(r);
    }
    if (ops.size() >= kMax) {
        // devolver lo que no cupo
        for (size_t i = 0; i < retry.size(); i++) {
            bool sent = false;
            for (auto const& o : ops) if (o.id == retry[i].id && o.t == retry[i].t) { sent = true; break; }
            if (!sent) m_retry.push_back(retry[i]);
        }
    }
    while (!m_pendingDel.empty() && ops.size() < kMax) {
        ops.push_back(m_pendingDel.back());
        m_pendingDel.pop_back();
    }
    std::vector<GameObject*> added;
    for (auto obj : m_pendingAdd) {
        if (ops.size() >= kMax) break;
        auto s = this->saveString(obj);
        added.push_back(obj);
        if (!validObj(s)) continue;
        auto id = this->newId();
        Tracked t;
        t.obj = obj;
        t.ver = 0;
        t.last = s;
        m_byId[id] = std::move(t);
        m_idOf[obj] = id;
        ops.push_back({ 'a', id, 0, s });
    }
    for (auto o : added) m_pendingAdd.erase(o);
    if (ops.empty()) return;

    std::vector<matjson::Value> arr;
    arr.reserve(ops.size());
    for (auto const& o : ops) {
        auto v = matjson::makeObject({{"t", o.t == 'a' ? "add" : o.t == 's' ? "set" : "del"}, {"id", o.id}});
        if (o.t != 'd') v["s"] = o.s;
        if (o.t != 'a') v["bv"] = o.bv;
        arr.push_back(std::move(v));
    }
    m_inflight = true;
    auto sent = ops;
    this->post("room/ops", matjson::makeObject({{"ops", matjson::Value(arr)}}), [this, sent](bool ok, matjson::Value const& j) {
        m_inflight = false;
        if (!m_active) return;
        if (!ok) {
            if (!j.isNull() && S(j, "code") == "unauthorized") return this->leave("Ya no tienes acceso a la sala");
            if (!j.isNull() && S(j, "error").find("permiso") != std::string::npos) {
                this->notify("No tienes permiso de edición en esta sala", NotificationIcon::Warning);
                return;
            }
            // fallo de red: reintentar el lote completo
            for (auto const& o : sent) m_retry.push_back(o);
            m_connected = false;
            m_retryAt = m_time + m_backoff;
            return;
        }
        this->onAck(sent, j);
    });
}

void Session::onAck(std::vector<LocalOp> const& sent, matjson::Value const& j) {
    auto applied = J(j, "applied");
    if (applied.isArray()) {
        for (auto const& a : applied) {
            auto it = m_byId.find(S(a, "id"));
            if (it != m_byId.end() && a.contains("v")) it->second.ver = (int)I(a, "v");
        }
    }
    auto rejected = J(j, "rejected");
    if (rejected.isArray()) {
        bool conflict = false;
        for (auto const& r : rejected) {
            auto id = S(r, "id");
            auto reason = S(r, "reason");
            auto cur = J(r, "cur");
            if ((reason == "conflict" || reason == "exists") && cur.isArray() && cur.size() >= 3) {
                // Protección contra conflictos: gana el estado del servidor.
                m_applyQueue.push_front({ 's', id, (int)cur[1].asInt().unwrapOr(1), cur[2].asString().unwrapOr("") });
                conflict = true;
            } else if (reason == "deleted") {
                m_applyQueue.push_front({ 'd', id, 0, "" });
            }
        }
        if (conflict) this->notify("Conflicto: otro jugador editó el mismo objeto; se aplicó su versión", NotificationIcon::Warning);
    }
}

void Session::sendChat(std::string text) {
    if (!m_active || text.empty()) return;
    this->post("room/chat", matjson::makeObject({{"text", text}}), [this](bool ok, matjson::Value const&) {
        if (!ok) this->notify("No se pudo enviar el mensaje", NotificationIcon::Error);
    });
}

void Session::setRole(std::string const& id, std::string const& role) {
    this->post("room/perm", matjson::makeObject({{"target", id}, {"role", role}}), [this](bool ok, matjson::Value const& j) {
        if (!ok) this->notify(S(j, "error"), NotificationIcon::Error);
    });
}

void Session::kick(std::string const& id, bool ban) {
    this->post("room/perm", matjson::makeObject({{"target", id}, {"action", ban ? "ban" : "kick"}}), [this](bool ok, matjson::Value const& j) {
        if (!ok) this->notify(S(j, "error"), NotificationIcon::Error);
    });
}

void Session::setRoomOptions(bool allow, std::string const& defRole) {
    this->post("room/perm", matjson::makeObject({{"allowJoin", allow}, {"defaultRole", defRole}}), [this](bool ok, matjson::Value const& j) {
        if (!ok) this->notify(S(j, "error"), NotificationIcon::Error);
    });
}

void Session::onLocalSave() {
    if (!m_active) return;
    // 1) se sube todo lo pendiente antes de registrar el guardado
    this->scanDirty();
    bool unsynced = this->pendingCount() > 0 || m_inflight || !m_connected;
    if (!this->canEdit()) return;
    this->post("room/save", matjson::makeObject({{"phase", "begin"}}), [this, unsynced](bool ok, matjson::Value const& j) {
        if (!ok) {
            auto msg = S(j, "error");
            this->notify(msg.empty() ? "Guardado local hecho; no se pudo registrar en la sala" : msg, NotificationIcon::Warning);
            return;
        }
        this->post("room/save", matjson::makeObject({{"phase", "commit"}}), [this, unsynced](bool ok2, matjson::Value const&) {
            if (unsynced) this->notify("Guardado local hecho, pero aún hay cambios sin sincronizar", NotificationIcon::Warning);
            else if (ok2) this->notify("Nivel guardado y sincronizado", NotificationIcon::Success);
        });
    });
}

// ---------------- cursores ----------------
void Session::sendCursor() {
    auto l = this->layer();
    if (!l || !l->m_objectLayer || !m_connected) return;
    auto mouse = geode::cocos::getMousePos();
    auto local = l->m_objectLayer->convertToNodeSpace(mouse);
    if (std::abs(local.x - m_lastCursor.x) < 1.f && std::abs(local.y - m_lastCursor.y) < 1.f) return;
    m_lastCursor = local;
    this->post("room/cursor", matjson::makeObject({{"x", (double)local.x}, {"y", (double)local.y}}), [](bool, matjson::Value const&) {});
}

void Session::updateCursors(float) {
    auto l = this->layer();
    if (!l || !l->m_objectLayer) return;
    bool show = Mod::get()->getSettingValue<bool>("show-cursors");
    float zoom = l->m_objectLayer->getScale();
    if (zoom < 0.05f) zoom = 1.f;
    for (auto it = m_cursors.begin(); it != m_cursors.end();) {
        auto& c = it->second;
        if (m_time - c.seen > 8.0) {
            if (c.node) c.node->removeFromParent();
            it = m_cursors.erase(it);
            continue;
        }
        if (!c.node) {
            auto root = CCNode::create();
            auto draw = CCDrawNode::create();
            CCPoint tri[3] = { {0, 0}, {10, -22}, {20, -12} };
            ccColor4F fill { c.color.r / 255.f, c.color.g / 255.f, c.color.b / 255.f, 0.95f };
            draw->drawPolygon(tri, 3, fill, 1.f, ccColor4F { 0, 0, 0, 1 });
            root->addChild(draw);
            auto label = CCLabelBMFont::create(c.name.c_str(), "chatFont.fnt");
            label->setColor(c.color);
            label->setAnchorPoint({ 0.f, 1.f });
            label->setPosition({ 18.f, -14.f });
            label->setScale(0.8f);
            root->addChild(label);
            l->m_objectLayer->addChild(root, 100000);
            c.node = root;
        }
        c.node->setVisible(show);
        c.node->setScale(1.f / zoom);
        c.node->setPosition(c.pos);
        ++it;
    }
}

// ---------------- bucle principal ----------------
void Session::tick(float dt) {
    m_time += dt;
    if (!m_active) return;
    auto l = this->layer();
    if (!l) return;

    // vigilancia del long-poll: si se queda colgado, se reinicia
    if (m_connected && !m_loading && m_time - m_pollSentAt > 40.0) this->startPoll();
    if (!m_connected && !m_resyncing && m_time >= m_retryAt) this->resync();

    // carga del snapshot repartida en varios frames (el nivel no se recarga entero de golpe)
    if (m_loading) {
        m_applying = true;
        int budget = 250;
        while (budget-- > 0 && !m_loadQueue.empty()) {
            auto it = std::move(m_loadQueue.front());
            m_loadQueue.pop_front();
            this->addRemote(it.id, it.v, it.s);
        }
        m_applying = false;
        if (m_loadQueue.empty()) {
            m_loading = false;
            this->startPoll();
            this->changed();
        }
        return;
    }

    // aplicar cambios remotos (limitado por frame)
    if (!m_applyQueue.empty()) {
        m_applying = true;
        int budget = 200;
        while (budget-- > 0 && !m_applyQueue.empty()) {
            auto op = std::move(m_applyQueue.front());
            m_applyQueue.pop_front();
            this->applyRemote(op);
        }
        m_applying = false;
    }

    m_flushAt += dt;
    m_scanAt += dt;
    m_cursorAt += dt;
    if (m_scanAt >= 0.1) {
        m_scanAt = 0;
        if (this->canEdit()) this->scanDirty();
        else this->revertViewer();
    }
    if (m_flushAt >= 0.12) {
        m_flushAt = 0;
        this->flush();
    }
    if (m_cursorAt >= 0.125) {
        m_cursorAt = 0;
        this->sendCursor();
    }
    this->updateCursors(dt);
}

}
