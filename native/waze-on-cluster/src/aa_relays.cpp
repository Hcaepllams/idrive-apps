// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
/* woc-aa-relays: frees aapd's input relays at the HMI, so the next aapd can
 * create them again (PATCH.md "Input after a restart"). Run as aapd's user
 * and group (the unit's vsomeip security lets them request the service),
 * only while aapd is down: it calls destroyInputRelay for each of aapd's
 * UUIDs through the unit's vsomeipd and /etc/vsomeip, as aapd does.
 *
 * Prints a line "relay <uuid>: ..." per relay, and exits
 *   0  each relay destroyed, or there was none
 *   2  the vsomeip application did not initialise
 *   3  the service was not available within kAvailableMs
 *   4  a reply did not come within kReplyMs
 *   5  another reply: an error, or another InputRelayError */
#include <unistd.h>
#include <vsomeip/vsomeip.hpp>

#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

#include "aa_relays.h"

namespace {

const long kAvailableMs = 3000;
const long kReplyMs = 2000;

std::shared_ptr<vsomeip::application> app;
std::mutex lock;
bool available;
std::shared_ptr<vsomeip::message> reply;
vsomeip::session_t waiting;

/* Polls: a condition variable's timed wait hangs on the unit's libstdc++. */
template <typename F> bool poll(F done, long ms)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    for (;;) {
        {
            std::lock_guard<std::mutex> g(lock);
            if (done()) return true;
        }
        if (std::chrono::steady_clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

/* destroyInputRelay for uuid: 0 when it is gone, else the exit status. */
int destroy(const char *uuid)
{
    auto rt = vsomeip::runtime::get();
    auto m = rt->create_request(true);
    m->set_service(aa_relays::kService);
    m->set_instance(aa_relays::kInstance);
    m->set_method(aa_relays::kDestroyInputRelay);
    m->set_interface_version(aa_relays::kMajor);
    auto body = rt->create_payload();
    body->set_data(aa_relays::string_arg(uuid));
    m->set_payload(body);
    {
        std::lock_guard<std::mutex> g(lock);
        reply.reset();
        waiting = 0;
    }
    app->send(m);
    {
        std::lock_guard<std::mutex> g(lock);
        waiting = m->get_session();
    }
    if (!poll([] { return !!reply; }, kReplyMs)) {
        std::printf("relay %s: no reply within %ld ms\n", uuid, kReplyMs);
        return 4;
    }
    std::shared_ptr<vsomeip::message> r;
    {
        std::lock_guard<std::mutex> g(lock);
        r = reply;
    }
    uint32_t error = 0;
    const auto p = r->get_payload();
    const size_t n = p ? p->get_length() : 0;
    if (r->get_message_type() != vsomeip::message_type_e::MT_RESPONSE || r->get_return_code() != vsomeip::return_code_e::E_OK ||
        !aa_relays::reply_error(p ? p->get_data() : nullptr, n, &error)) {
        std::printf("relay %s: refused (message type 0x%02x, return code 0x%02x, %u bytes)\n", uuid,
                    unsigned(r->get_message_type()), unsigned(r->get_return_code()), unsigned(n));
        return 5;
    }
    std::printf("relay %s: %s\n", uuid,
                error == aa_relays::kOk ? "destroyed" : error == aa_relays::kNotFound ? "none" : "error");
    if (!aa_relays::freed(error)) {
        std::printf("relay %s: InputRelayError %u\n", uuid, error);
        return 5;
    }
    return 0;
}

}  // namespace

int main()
{
    /* A line at a time: the watcher logs what came before a kill at its timeout. */
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    app = vsomeip::runtime::get()->create_application("woc-aa-relays");
    if (!app || !app->init()) {
        std::printf("relays: the vsomeip application did not initialise\n");
        std::fflush(stdout);
        _exit(2);
    }
    app->register_availability_handler(aa_relays::kService, aa_relays::kInstance,
                                       [](vsomeip::service_t, vsomeip::instance_t, bool up) {
                                           std::lock_guard<std::mutex> g(lock);
                                           available = up;
                                       },
                                       aa_relays::kMajor, vsomeip::ANY_MINOR);
    app->register_message_handler(aa_relays::kService, aa_relays::kInstance, aa_relays::kDestroyInputRelay,
                                  [](const std::shared_ptr<vsomeip::message> &m) {
                                      std::lock_guard<std::mutex> g(lock);
                                      if (!reply && (!waiting || m->get_session() == waiting)) reply = m;
                                  });
    app->request_service(aa_relays::kService, aa_relays::kInstance, aa_relays::kMajor, vsomeip::ANY_MINOR);
    int status = 0;
    std::thread worker([&status] {
        if (!poll([] { return available; }, kAvailableMs)) {
            std::printf("relays: InputRelayManager %04x.%04x not available within %ld ms\n", aa_relays::kService,
                        aa_relays::kInstance, kAvailableMs);
            status = 3;
        } else {
            /* After a missing reply the HMI is not answering: no more requests. */
            for (const char *uuid : aa_relays::kUuids) {
                const int s = destroy(uuid);
                if (s && !status) status = s;
                if (s == 4) break;
            }
        }
        std::fflush(stdout);
        app->stop();
    });
    app->start();
    worker.join();
    /* Without the libraries' exit handlers: libdlt's waits about 10 s for a
     * DLT daemon FIFO that a process without aapd's supplementary groups
     * cannot open. */
    std::fflush(stdout);
    _exit(status);
}
