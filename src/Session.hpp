#pragma once
#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/ui/Notification.hpp>
#include <matjson.hpp>
#include <deque>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <map>

namespace collab {
using namespace geode::prelude;

struct User {
    std::string id, name, role, color;
    bool online = false;
};

struct ChatMsg {
    std::string name, text;
    bool mine = false;
};

class SyncNode;

class Session {
public:
    using Done = std::function<void(bool ok, std::string const& message)>;
    static Session& get();

    // --- estado ---
    bool active() const { return m_active; }
    bool connected() const { return m_connected; }
    bool isHost() const { return m_role == "host"; }
    bool canEdit() const { return m_role == "host" || m_role == "editor"; }
    bool hasEditor() const { return m_layer.lock() != nullptr; }
    std::string const& code() const { return m_code; }
    std::string const& role() const { return m_role; }
    std::string const& myId() const { return m_clientId; }
    std::vector<User> const& users() const { return m_users; }
    std::vector<ChatMsg> const& chat() const { return m_chat; }
    bool allowJoin() const { return m_allowJoin; }
    std::string const& defaultRole() const { return m_defaultRole; }
    std::string statusText() const;
    bool hasSavedRoom() const;
    size_t pendingCount() const;

    // --- acciones ---
    void createRoom(std::string roomName, Done done);
    void joinRoom(std::string code, Done done);
    void rejoinLast(Done done);
    void leave(std::string const& reason = "");
    void closeRoom();
    void sendChat(std::string text);
    void setRole(std::string const& id, std::string const& role);
    void kick(std::string const& id, bool ban);
    void setRoomOptions(bool allowJoin, std::string const& defaultRole);
    // Se llama al guardar el nivel en el editor (flush + registro en el servidor)
    void onLocalSave();

    // --- integración con el editor ---
    void attach(LevelEditorLayer* layer);
    void onNodeGone(SyncNode* node);
    void onObjectCreated(GameObject* obj);
    void onObjectRemoving(GameObject* obj);
    bool applying() const { return m_applying; }
    void tick(float dt);

    std::function<void()> onChanged;

private:
    Session() = default;

    struct Tracked {
        Ref<GameObject> obj;
        int ver = 0;
        std::string last;
    };
    struct RemoteOp {
        char t; // 'a' add, 's' set, 'd' del
        std::string id;
        int v = 0;
        std::string s;
    };
    struct LocalOp {
        char t;
        std::string id;
        int bv = 0;
        std::string s;
    };

    using Reply = std::function<void(bool ok, matjson::Value const& json)>;
    void post(std::string const& endpoint, matjson::Value body, Reply cb, bool auth = true);
    std::string url(std::string const& endpoint) const;

    void begin(matjson::Value const& json, bool rejoin, Done done);
    void startPoll();
    void processPoll(matjson::Value const& json);
    void handleEvent(matjson::Value const& ev);
    void handleDown(matjson::Value const& json);
    void resync();
    void loadSnapshot(matjson::Value const& snap, bool replaceAll);
    void reconcile(matjson::Value const& snap);

    void flush();
    void scanDirty();
    void revertViewer();
    void onAck(std::vector<LocalOp> const& sent, matjson::Value const& json);

    void applyRemote(RemoteOp const& op);
    void addRemote(std::string const& id, int v, std::string const& s);
    void removeRemote(std::string const& id);
    void clearLevel();
    void updateCursors(float dt);
    void sendCursor();
    void changed() { if (onChanged) onChanged(); }
    void notify(std::string const& text, NotificationIcon icon = NotificationIcon::Info);
    void saveCredentials();
    void reset();

    LevelEditorLayer* layer() const;
    std::string saveString(GameObject* obj) const;
    std::string newId();

    // conexión
    std::string m_serverUrl;
    bool m_active = false, m_connected = false, m_loading = false, m_inflight = false;
    std::string m_code, m_clientId, m_token, m_role, m_name;
    bool m_allowJoin = true;
    std::string m_defaultRole = "editor";
    std::vector<User> m_users;
    std::vector<ChatMsg> m_chat;
    long long m_eid = 0;
    uint64_t m_pollGen = 0;
    double m_time = 0, m_retryAt = 0, m_flushAt = 0, m_scanAt = 0, m_cursorAt = 0, m_pollSentAt = 0;
    int m_backoff = 1;
    bool m_resyncing = false;
    uint64_t m_idCounter = 0;

    // editor
    WeakRef<LevelEditorLayer> m_layer;
    SyncNode* m_node = nullptr;
    bool m_applying = false;

    // objetos
    std::unordered_map<std::string, Tracked> m_byId;
    std::unordered_map<GameObject*, std::string> m_idOf;
    std::unordered_set<GameObject*> m_pendingAdd;
    std::vector<LocalOp> m_pendingDel;
    std::vector<LocalOp> m_retry;
    std::vector<std::string> m_scanList;
    size_t m_scanPos = 0;
    std::deque<RemoteOp> m_applyQueue;
    struct LoadItem { std::string id; int v; std::string s; };
    std::deque<LoadItem> m_loadQueue;

    // cursores
    struct CursorState {
        std::string name;
        ccColor3B color { 255, 255, 255 };
        CCPoint pos;
        double seen = 0;
        Ref<CCNode> node;
    };
    std::map<std::string, CursorState> m_cursors;
    CCPoint m_lastCursor { -1e9f, -1e9f };
};

class SyncNode : public CCNode {
public:
    static SyncNode* create();
    void update(float dt) override;
    ~SyncNode() override;
};

}
