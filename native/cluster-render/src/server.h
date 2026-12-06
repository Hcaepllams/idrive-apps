/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Robert Nisipeanu */
/* The service's socket: any number of clients (apps, native producers), each
 * owning the layers it makes, which go when it disconnects (PROTOCOL.md).
 *
 * A client names its layers with its own refs; the service tells it each
 * layer's state (shown, waiting and why, suspended, stalled, hidden, error)
 * and each target's (slots.h) whenever they change. Frames are taken as
 * they arrive and each replaces the layer's frame not yet written, so a
 * producer faster than the display skips ahead; a client that stops
 * reading its events is disconnected rather than buffered without bound. */
#ifndef CRS_SERVER_H
#define CRS_SERVER_H

#include <poll.h>

#include <functional>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "cluster_render/protocol.h"
#include "compositor.h"
#include "loss_guard.h"
#include "recv_buffer.h"
#include "slots.h"

namespace crs {

class Server {
public:
    static const size_t kMaxClients = 16;
    static const size_t kMaxOutput = 1 << 20;

    Server(Compositor *comp, SlotManager *slots, const std::string &backend);
    ~Server();

    /* The systemd-passed socket (fd 3) if there is one, else path. */
    bool listen(const std::string &path, unsigned mode, const std::string &group, std::string *err);

    /* Appends the listening socket and every client to fds (POLLOUT where
     * output waits); handle() takes the same entries back from first on. */
    void poll_fds(std::vector<pollfd> *fds) const;
    void handle(const std::vector<pollfd> &fds, size_t first, int64_t now_ms);
    /* Sends what changed since the last call. */
    void report(int64_t now_ms);

    size_t clients() const { return clients_.size(); }
    /* Closes every client with anything on target (Compositor::uses), or
     * with nothing at all after its hello: the target moved to its alternate
     * slot and size (SlotManager::on_retarget), and the client connects
     * again with the new size in its hello. */
    void close_clients_on(int target);
    std::string status_text(int64_t now_ms) const;
    /* Stable state signature of status_text() (no ticking ages or routine
     * periodic counts), used to avoid rewriting status.txt when unchanged. */
    std::string status_key(int64_t now_ms) const;
    uint64_t status_generation() const { return status_gen_ + guard_.generation(); }
    /* Where the scene files clients name may come from (scene_file.h). */
    void set_scene_files(const SceneFiles &where) { scene_files_ = where; }
    /* The drop-ins' lines for the status (ServiceConfig::drop_ins). */
    void set_drop_ins(const std::vector<std::string> &lines)
    {
        drop_ins_ = lines;
        status_gen_++;
    }
    /* The remembered ceiling's line for the status (CeilingMemory). */
    std::function<std::string()> ceiling_text;

    /* The loss guard (loss_guard.h, README.md "Loss guard"). */
    void set_loss_guard(const LossGuardConfig &cfg) { guard_ = LossGuard(cfg); }
    /* The display service going away or coming back (SlotManager::on_display). */
    void on_display(bool up, int64_t now_ms);
    /* Lets the next app in while the apps come back one at a time; after
     * the slot manager's tick. */
    void tick(int64_t now_ms);
    /* Milliseconds until tick() has work; -1: none. */
    int64_t wake_in_ms(int64_t now_ms) const;
    /* A layer of the client owner that waited for its shaders' turn is on
     * target now (Compositor::on_admitted). */
    void admitted(uint64_t owner, int target, int64_t now_ms);
    /* CLOCK_BOOTTIME in ms (-1: none); host tests set their own. */
    std::function<int64_t()> boot_clock;

private:
    struct Client {
        int fd = -1;
        uint64_t id = 0;
        std::string app;
        RecvBuffer in;
        std::string out;
        size_t out_off = 0;
        std::map<uint32_t, uint32_t> refs;            /* the client's ref -> layer or scene content id */
        std::map<uint32_t, uint32_t> assets;          /* the client's ref -> asset id */
        struct LayerSent {
            bool valid = false;
            LayerState state = LayerState::Hidden;
            std::string reason;
        };
        struct TargetSent {
            bool valid = false;
            TargetState state = TargetState::Idle;
            Holder holder = Holder::None;
            Rendering rendering = Rendering::None;
            int64_t retry_ms = -1;
            std::string reason;
        };
        std::map<uint32_t, LayerSent> layer_sent;       /* by ref: the state last sent */
        std::vector<TargetSent> target_sent;            /* by target index: the status last sent */
        std::map<std::string, std::string> host_sent;   /* by hosted target: its host event last sent */
        uint64_t host_gen = 0;                          /* the Server's hosts_gen_ it was compared with */
        std::map<std::string, std::string> hosting_sent;   /* by target: its last hosting event (its host from layers) */
        std::map<uint32_t, std::string> frame_error;  /* by ref: the last frame error sent */
        bool budget_sent_valid = false;
        uint64_t budget_cap_sent = 0;
        std::string budget_reason_sent;
        uint32_t fps_cap_sent = 0;   /* the fps of its last fps_cap event; 0: none or none sent */
        bool closing = false;
        /* Its first op other than status came (the hello, or anything
         * else from a client that sends none). */
        bool greeted = false;
        /* Its app waits its turn or is quarantined (the loss guard): its
         * hello is not answered and everything it sends is dropped. */
        bool parked = false;
        /* By target: when it last made or showed something there. */
        std::map<int, int64_t> events;
        /* Descriptors it passed, not taken by an op yet (oldest first). */
        std::deque<int> fds;
        /* By video layer ref: its shared frames (PROTOCOL.md "Shared frames"). */
        struct Shm {
            uint8_t *map = nullptr;
            size_t size = 0, slot_bytes = 0;
            unsigned slots = 0;
            uint64_t frames = 0;   /* taken from it */
        };
        std::map<uint32_t, Shm> shm;
    };
    /* A shared frame buffer for video layer ref, from the oldest descriptor
     * c passed ("shm"); and its slot k as the layer's next frame ("slot" or S). */
    void op_shm(Client &c, uint32_t ref, Layer *l, const cr::Json &j);
    void op_slot(Client &c, uint32_t ref, Layer *l, const cr::Json &j, int64_t now_ms);
    void on_slot(Client &c, const char *body, size_t n, int64_t now_ms);
    void handle_slot(Client &c, uint32_t ref, Layer *l, unsigned k, int64_t now_ms);
    static void unmap(Client::Shm *m);

    void accept_client(int64_t now_ms);
    void read_client(Client &c, int64_t now_ms);
    void write_client(Client &c);
    void drop_client(size_t i);
    void on_json(Client &c, const std::string &body, int64_t now_ms);
    void on_frame(Client &c, const char *body, size_t n, int64_t now_ms);
    void on_mesh(Client &c, const char *body, size_t n, int64_t now_ms);
    void send(Client &c, const std::string &json);
    void error(Client &c, const std::string &op, uint32_t ref, const std::string &why);
    /* With the edit line it is about. */
    void error(Client &c, const std::string &op, uint32_t ref, const std::string &why, const std::string &line);
    /* A layer of c waiting for the scene file on its target ("scene"): the
     * scene's ref when it is c's, else its client's app. */
    std::string scene_reason(const Client &c, uint32_t layer) const;
    void op_layer(Client &c, const cr::Json &j, int64_t now_ms);
    void op_asset(Client &c, const cr::Json &j);
    void op_canvas(Client &c, const cr::Json &j);
    void op_value(Client &c, const cr::Json &j);
    void op_font(Client &c, const cr::Json &j);
    /* A layer in a canvas with a depth-stencil buffer may test the stencil. */
    bool stencil_ok(const LayerParams &p) const;
    /* A scene file on a target (PROTOCOL.md "Scene files"), and its edits. */
    void op_scene(Client &c, const cr::Json &j);
    void op_cutout(Client &c, const cr::Json &j);
    void op_edit(Client &c, uint32_t ref, const cr::Json &j);
    /* The scene ref, or with into the client's layers there, hosts a target
     * (PROTOCOL.md "host", "Hosting from layers"). */
    void op_host(Client &c, uint32_t ref, const cr::Json &j);
    void op_unhost(Client &c, uint32_t ref, const cr::Json &j);
    /* For the status and the log: owner's host from layers of target
     * hosted, and whether it is live or why not. */
    std::string layer_host_text(int hosted, uint64_t owner) const;
    /* set, uniform, bind, part, transform, animate and stop. */
    void op_on_layer(Client &c, const std::string &op, uint32_t ref, Layer *l, const cr::Json &j);
    void op_uniform(Client &c, uint32_t ref, Layer *l, const cr::Json &j);
    bool apply(Layer *l, const cr::Json &j, std::string *err);
    /* The loss guard's name for c's app: its hello's, "?" for none. */
    static std::string app_key(const Client &c) { return c.app.empty() ? std::string("?") : c.app; }
    /* The targets c draws on: a visible layer or scene content there. */
    std::vector<int> targets_drawn(const Client &c) const;
    /* c made or showed something on target now. */
    void note(Client &c, int target, int64_t now_ms);
    /* At c's first op: parks it while its app waits its turn or is
     * quarantined; true when it did. */
    bool park_if_held(Client &c);
    /* Every client of app closes; it reconnects and makes everything again. */
    void close_app(const std::string &app);
    /* Starts letting the apps back one at a time. */
    void stagger(int64_t now_ms);
    void end_stagger();
    /* The app let in last is back with its content on the display; the
     * latest mapping of its targets since the display service came back
     * raised into *last_mapping. */
    bool turn_ready(int64_t *last_mapping) const;
    /* Every quarantine in released ends and every app is let back at once
     * (an ignition cycle). */
    void let_all_back(const std::vector<std::string> &released);
    /* The head unit slept since the last call (CLOCK_BOOTTIME went on, the
     * loop's clock did not): events before it are not counted, and a sleep
     * of ignition_ms or more is an ignition cycle. */
    bool slept(int64_t now_ms);
    /* The app name of the client with this id; "?" for none. */
    std::string app_of(uint64_t id) const;
    std::string format_status(int64_t now_ms, bool live) const;

    Compositor *comp_;
    SlotManager *slots_;
    std::string backend_;
    SceneFiles scene_files_;
    std::vector<std::string> drop_ins_;
    int listen_fd_ = -1;
    bool own_path_ = false;
    std::string path_;
    std::vector<Client> clients_;
    uint64_t next_client_ = 1;
    /* The host events as of the compositor's host_serial(); hosts_gen_
     * counts each time they were made again (report()). */
    std::map<std::string, std::string> hosts_;
    uint64_t hosts_serial_ = 0, hosts_gen_ = 0;
    /* The others_fps requests as last logged (report()). */
    std::vector<Compositor::FpsRequest> fps_requests_last_;
    std::string fps_requests_;
    uint64_t status_gen_ = 0;

    LossGuard guard_;
    /* When the display service went away (the loop's clock and
     * CLOCK_BOOTTIME, which counts a suspend), and when it came back last;
     * -1: not since the start. */
    int64_t gone_ms_ = -1, gone_boot_ms_ = -1, back_ms_ = -1;
    /* The last tick() on both clocks. */
    int64_t tick_ms_ = -1, tick_boot_ms_ = -1;
    /* When the head unit last woke from a suspend; -1: not since the start. */
    int64_t woke_ms_ = -1;
    /* The apps let back one at a time: those still waiting, in order, the
     * one let in last and when, and those let in. */
    bool staggering_ = false;
    std::deque<std::string> turns_;
    std::string turn_;
    int64_t turn_ms_ = -1;
    int64_t turn_ready_ms_ = -1;   /* since when its content has been on the display; -1: not */
    std::vector<std::string> let_in_;
    std::vector<std::string> unsettled_;   /* let in when their turn's cap ran out, not settled */
};

}  // namespace crs

#endif
