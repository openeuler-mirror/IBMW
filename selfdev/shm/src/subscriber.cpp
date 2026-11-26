/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <errno.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstring>

#include "impl.h"

namespace ibmw::selfdev::shm {

Subscriber::Subscriber(std::string_view url, const SubscriberOptions& options)
{
    auto r = detail::SubscriberImpl::Create(url, options);
    if (r) {
        impl_ = std::move(r.value());
        impl_->owner = this;
    } else {
        init_error_ = r.error();
    }
}

Subscriber::~Subscriber()
{
    if (!impl_) {
        return;
    }
    if (auto l = impl_->AttachedListener()) {
        l->Detach(impl_.get());
    }
    impl_->Shutdown();
}

bool Subscriber::Valid() const noexcept
{
    return impl_ != nullptr;
}
Error Subscriber::InitError() const noexcept
{
    return init_error_;
}
bool Subscriber::HasData() const noexcept
{
    return impl_ && impl_->HasData();
}

Result<const void*> Subscriber::Take() noexcept
{
    if (!impl_) {
        return Error::kNotConnected;
    }
    return impl_->Take();
}

void Subscriber::Release(const void* userPayload) noexcept
{
    if (impl_ && userPayload != nullptr) {
        impl_->Release(userPayload);
    }
}

size_t Subscriber::PayloadSize(const void* userPayload) const noexcept
{
    return impl_ ? impl_->PayloadSize(userPayload) : 0;
}

SubscriberStats Subscriber::Stats() const noexcept
{
    return impl_ ? impl_->Stats() : SubscriberStats{};
}

namespace detail {

namespace {

void Log(const char* what, const std::string& url)
{
    detail::Log("subscriber", what, url);
}

// A full listen backlog (connect: EAGAIN) is retried after 1, 2, 4 ... ms,
// at most 500 ms apart: about 4 s in all.
constexpr uint32_t kMaxConnectAttempts = 16;
uint32_t ConnectDelayMs(uint32_t attempt) noexcept
{
    return std::min<uint32_t>(1u << std::min<uint32_t>(attempt, 9), 500);
}

} // namespace

Result<std::shared_ptr<SubscriberImpl>> SubscriberImpl::Create(std::string_view url, const SubscriberOptions& options)
{
    if (url.empty() || url.size() > kMaxUrlLength) {
        return Error::kInvalidArg;
    }
    auto* rt = RuntimeImpl::Instance();
    if (rt == nullptr) {
        return RuntimeImpl::LastInitError();
    }
    std::shared_ptr<SubscriberImpl> self(new SubscriberImpl());
    self->rt_ = rt;
    self->url_ = std::string(url);
    self->hash_ = Hash64(url);
    self->options_ = options;
    self->options_.queue_capacity = std::clamp<uint32_t>(options.queue_capacity, 1, kMaxSubscriberQueueCapacity);
    self->options_.max_held = std::clamp<uint32_t>(options.max_held, 1, kMaxChunksHeldPerSubscriber);
    // Register before scanning so a publisher appearing in between is offered
    // through inotify; duplicates are filtered by known_paths_.
    rt->RegisterSubscriber(self->hash_, self);
    rt->Call([&rt, &self] { rt->ScanFor(self->hash_); });
    return self;
}

SubscriberImpl::~SubscriberImpl() = default;

void SubscriberImpl::Shutdown() noexcept
{
    rt_->UnregisterSubscriber(hash_, this);
    {
        std::lock_guard<std::mutex> lock(mu_);
        shutting_down_ = true;
    }
    if (auto pause = fault::subscriber_shutdown_pause.load()) {
        pause();
    }
    rt_->Call([this] {
        // On the control thread, where Welcome is handled: every connection
        // that has its header by now gets the flag, and none gets one later
        // (HandleMessage sees shutting_down_). In place: nothing here may
        // allocate, Shutdown() is noexcept.
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& c : conns_) {
            // Orderly close: `closed` is stored (release) before the socket goes
            // down, so the publisher sees it when it handles the hang-up and
            // reuses our chunks at once instead of quarantining them. Samples
            // still held are invalid from here on (see ~Subscriber).
            if (c->hdr != nullptr) {
                c->hdr->closed.store(1, std::memory_order_release);
            }
            rt_->RemoveFd(c->sock.Get());
            ::shutdown(c->sock.Get(), SHUT_RDWR);
        }
    });
    std::lock_guard<std::mutex> lock(mu_);
    held_.clear();
    conns_.clear();
}

namespace {

bool ValidWelcome(const WelcomeMsg& wm) noexcept
{
    return wm.queue_capacity != 0 && wm.queue_capacity <= kMaxSubscriberQueueCapacity &&
           wm.delivery_slots == wm.queue_capacity + 1 && wm.return_slots >= 2 &&
           wm.return_slots <= kMaxSubscriberQueueCapacity + kMaxChunksHeldPerSubscriber + 1 &&
           wm.segment_size == ConnSegmentSize(wm.delivery_slots, wm.return_slots);
}

bool ValidSegmentAdd(const SegmentAddMsg& sm) noexcept
{
    return sm.segment_id < kMaxSegmentsPerPublisher && sm.chunk_count != 0 && sm.chunk_count <= kMaxChunksPerSegment &&
           sm.chunk_stride >= kChunkHeaderSize && sm.chunk_stride % 64 == 0 &&
           sm.chunk_stride <= (1ull << kMaxClassShift) + kChunkHeaderSize &&
           sm.segment_size == sm.chunk_stride * sm.chunk_count;
}

} // namespace

// ------------------------------------------------------- control thread

// Claims `path` for this connect; false when there is nothing to do.
bool SubscriberImpl::ClaimPath(const std::string& path, uint32_t attempt) noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    if (shutting_down_) {
        if (attempt != 0) {
            known_paths_.erase(path);
        }
        return false;
    }
    // A retry already owns its entry; a first attempt claims one so that
    // rescans do not connect twice while a retry is pending.
    if (attempt != 0) {
        return true;
    }
    if (known_paths_.count(path) != 0) {
        return false;
    }
    try {
        known_paths_.insert(path);
    } catch (...) { // std::bad_alloc
        rt_->ScheduleRescan();
        return false;
    }
    return true;
}

void SubscriberImpl::GiveUpPath(const std::string& path) noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    known_paths_.erase(path);
}

// Out of memory or descriptors here, not a problem of the publisher.
void SubscriberImpl::RescanLater(const std::string& path) noexcept
{
    GiveUpPath(path);
    rt_->ScheduleRescan();
}

// Connects to the publisher socket and checks its credentials; an invalid
// descriptor means the failure was already handled.
UniqueFd SubscriberImpl::OpenPublisherSocket(const std::string& path, uint32_t attempt) noexcept
{
    struct sockaddr_un addr {};
    if (path.size() >= sizeof(addr.sun_path)) { // the runtime keeps names shorter
        Log("publisher socket path too long", url_);
        GiveUpPath(path);
        return UniqueFd();
    }
    addr.sun_family = AF_UNIX;
    std::copy_n(path.c_str(), path.size() + 1, addr.sun_path);
    struct stat before {};
    if (::lstat(path.c_str(), &before) != 0) {
        GiveUpPath(path);
        return UniqueFd();
    }

    UniqueFd sock(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!sock.Valid()) {
        RescanLater(path);
        return UniqueFd();
    }
    if (::connect(sock.Get(), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        HandleConnectError(path, attempt, before);
        return UniqueFd();
    }
    PeerCredentials peer;
    if (!GetPeerCredentials(sock.Get(), &peer) || !rt_->PeerAllowed(peer, sock.Get())) {
        Log("publisher credentials not allowed", url_);
        GiveUpPath(path);
        return UniqueFd();
    }
    return sock;
}

void SubscriberImpl::HandleConnectError(const std::string& path, uint32_t attempt, const struct stat& before) noexcept
{
    if (errno == EAGAIN) {
        // The publisher's listen backlog is full (it accepts on its control
        // thread): try again later without blocking ours.
        return RetryConnect(path, attempt);
    }
    if (errno == ECONNREFUSED) {
        // Publisher died without unlinking. The file name carries a random
        // nonce, so only remove it if it is still the same inode.
        struct stat now {};
        if (::lstat(path.c_str(), &now) == 0 && now.st_ino == before.st_ino && now.st_dev == before.st_dev) {
            ::unlink(path.c_str());
        }
    } else {
        Log("connect failed", url_);
    }
    GiveUpPath(path);
}

// Sends the Hello with the notify descriptor; false when the failure was handled.
bool SubscriberImpl::SendHello(const UniqueFd& sock, const std::string& path, uint32_t attempt) noexcept
{
    HelloMsg hello{};
    hello.h = {kMsgMagic, MsgType::kHello};
    hello.abi = kAbiVersion;
    hello.queue_capacity = options_.queue_capacity;
    hello.queue_full = static_cast<uint32_t>(options_.queue_full);
    hello.max_held = options_.max_held;
    hello.url_length = static_cast<uint32_t>(url_.size());
    std::copy_n(url_.data(), url_.size(), hello.url);
    int nfd = rt_->NotifyFd();
    if (SendMessage(sock.Get(), &hello, offsetof(HelloMsg, url) + url_.size(), &nfd, 1)) {
        return true;
    }
    // Nothing is shared yet: start over rather than queue the Hello.
    if (SendWouldBlock(errno)) {
        RetryConnect(path, attempt);
    } else {
        GiveUpPath(path);
    }
    return false;
}

void SubscriberImpl::ConnectTo(const std::string& path, uint32_t attempt) noexcept
{
    if (!ClaimPath(path, attempt)) {
        return;
    }
    UniqueFd sock = OpenPublisherSocket(path, attempt);
    if (!sock.Valid() || !SendHello(sock, path, attempt)) {
        return;
    }

    std::shared_ptr<SubConn> conn;
    try {
        conn = std::make_shared<SubConn>();
        conn->path = path;
    } catch (...) { // std::bad_alloc
        return RescanLater(path);
    }
    conn->sub = weak_from_this();
    conn->sock = std::move(sock);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (shutting_down_) {
            known_paths_.erase(path);
            return;
        }
        try {
            conns_.push_back(conn);
        } catch (...) { // std::bad_alloc
            known_paths_.erase(path);
            rt_->ScheduleRescan();
            return;
        }
    }
    if (!rt_->AddFd(conn->sock.Get(), EPOLLIN | EPOLLRDHUP, conn, &conn->epoll_tag)) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            known_paths_.erase(path);
            RemoveConnLocked(conn.get());
        }
        rt_->ScheduleRescan();
    }
}

void SubscriberImpl::RetryConnect(const std::string& path, uint32_t attempt) noexcept
{
    if (attempt + 1 < kMaxConnectAttempts) {
        try {
            if (rt_->RunAfter(ConnectDelayMs(attempt), [w = weak_from_this(), path, next = attempt + 1] {
                    if (auto s = w.lock()) {
                        s->ConnectTo(path, next);
                    }
                })) {
                std::lock_guard<std::mutex> lock(mu_);
                ++stats_.connect_retries;
                return;
            }
        } catch (...) { // std::bad_alloc
        }
        rt_->ScheduleRescan(); // no timer: find this publisher again later
    } else {
        Log("publisher did not accept the connection in time, giving up on it until it is announced again", url_);
    }
    std::lock_guard<std::mutex> lock(mu_);
    known_paths_.erase(path);
}

void SubConn::OnEvent(uint32_t events) noexcept
{
    auto self = shared_from_this();
    auto s = sub.lock();
    if (!s) {
        return;
    }
    if ((events & EPOLLOUT) != 0) {
        s->FlushOut(self);
    }
    if ((events & EPOLLIN) != 0) {
        alignas(8) uint8_t buf[kMaxMsgSize];
        for (;;) {
            std::vector<UniqueFd> fds;
            ssize_t n = ReceiveMessage(sock.Get(), buf, sizeof(buf), &fds);
            if (n < 0 && errno == EAGAIN) {
                break;
            }
            if (n <= 0) {
                s->HandleHangup(self);
                return;
            }
            s->HandleMessage(self, buf, static_cast<size_t>(n), fds);
        }
    }
    if ((events & (EPOLLHUP | EPOLLERR | EPOLLRDHUP)) != 0) {
        s->HandleHangup(self);
    }
}

void SubscriberImpl::HandleMessage(const std::shared_ptr<SubConn>& conn, const uint8_t* data, size_t len,
                                   std::vector<UniqueFd>& fds) noexcept
{
    MsgHeader mh{};
    if (len < sizeof(mh)) {
        return HandleHangup(conn);
    }
    std::copy_n(data, sizeof(mh), reinterpret_cast<uint8_t*>(&mh));
    if (mh.magic != kMsgMagic) {
        return HandleHangup(conn);
    }
    if (mh.type < MsgType::kHello || mh.type > MsgType::kReject) {
        // Forward compatibility: a newer publisher's message we do not know.
        // Ignored; fds that came with it are closed with `fds`.
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.unknown_messages;
        return;
    }
    if (mh.type == MsgType::kWelcome) {
        return HandleWelcome(conn, data, len, fds);
    }
    if (mh.type == MsgType::kSegmentAdd) {
        return HandleSegmentAdd(conn, data, len, fds);
    }
    if (mh.type == MsgType::kReject) {
        RejectMsg rm{};
        std::copy_n(data, std::min(len, sizeof(rm)), reinterpret_cast<uint8_t*>(&rm));
        // No allocation here (noexcept, see RG-40..42).
        const char* reason = len >= sizeof(rm) && rm.reason <= 0xff ? ErrorName(static_cast<Error>(rm.reason)) : "?";
        detail::Log("subscriber", "rejected by publisher", url_, reason);
    }
    HandleHangup(conn);
}

void SubscriberImpl::HandleWelcome(const std::shared_ptr<SubConn>& conn, const uint8_t* data, size_t len,
                                   std::vector<UniqueFd>& fds) noexcept
{
    WelcomeMsg wm{};
    if (len < sizeof(wm) || fds.size() != 1) {
        return HandleHangup(conn);
    }
    std::copy_n(data, sizeof(wm), reinterpret_cast<uint8_t*>(&wm));
    if (wm.abi != kAbiVersion) {
        Log("publisher ABI mismatch", url_);
        return HandleHangup(conn);
    }
    if (!ValidWelcome(wm)) {
        return HandleHangup(conn);
    }
    auto m = MapSegment(fds[0].Get(), wm.segment_size, true);
    if (!m) {
        return HandleHangup(conn);
    }
    auto* h = reinterpret_cast<ConnHeader*>(m->Data());
    if (h->magic != kConnMagic) {
        return HandleHangup(conn);
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (conn->state != SubConn::State::kAwaitWelcome) {
            return;
        }
        if (shutting_down_) {
            // Too late to join, and nothing is held: tell the publisher this
            // hang-up is an orderly one. No ConnAck, so it delivers nothing.
            h->closed.store(1, std::memory_order_release);
            return;
        }
        conn->conn_map = std::move(m.value());
        conn->hdr = h;
        conn->capacity = wm.queue_capacity;
        conn->delivery_slots = wm.delivery_slots;
        conn->return_slots = wm.return_slots;
        conn->return_write = h->return_write.load(std::memory_order_relaxed);
        h->notify_slot.store(notify_slot_.load(std::memory_order_relaxed), std::memory_order_seq_cst);
        conn->state = SubConn::State::kActive;
    }
    MsgHeader ack{kMsgMagic, MsgType::kConnAck};
    Send(conn, &ack, sizeof(ack));
}

void SubscriberImpl::HandleSegmentAdd(const std::shared_ptr<SubConn>& conn, const uint8_t* data, size_t len,
                                      std::vector<UniqueFd>& fds) noexcept
{
    SegmentAddMsg sm{};
    if (len < sizeof(sm) || fds.size() != 1) {
        return HandleHangup(conn);
    }
    std::copy_n(data, sizeof(sm), reinterpret_cast<uint8_t*>(&sm));
    if (!ValidSegmentAdd(sm)) {
        return HandleHangup(conn);
    }
    // Data segments are mapped read-only; with F_SEAL_FUTURE_WRITE the
    // kernel would refuse a writable mapping anyway.
    auto m = MapSegment(fds[0].Get(), sm.segment_size, false);
    if (!m) {
        return HandleHangup(conn);
    }
    bool duplicate = false;
    bool nomem = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Re-sending a segment id would unmap chunks the user may hold.
        duplicate = conn->segments.count(sm.segment_id) != 0;
        if (duplicate) {
            MarkCorruptLocked(*conn);
        } else {
            SubSegment seg;
            seg.map = std::move(m.value());
            seg.stride = sm.chunk_stride;
            seg.count = sm.chunk_count;
            try {
                conn->segments.emplace(sm.segment_id, std::move(seg));
            } catch (...) { // std::bad_alloc: cannot follow this publisher
                nomem = true;
            }
        }
    }
    if (nomem) {
        Log("out of memory: dropping publisher", url_);
    }
    if (duplicate || nomem) {
        return HandleHangup(conn);
    }
    SegmentAckMsg ack{{kMsgMagic, MsgType::kSegmentAck}, sm.segment_id};
    Send(conn, &ack, sizeof(ack));
}

void SubscriberImpl::HandleHangup(const std::shared_ptr<SubConn>& conn) noexcept
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        known_paths_.erase(conn->path);
        if (conn->state != SubConn::State::kOrphan) {
            // A publisher that shut down cleanly sets `closed` first and never
            // reuses its chunks again, so what is queued can still be taken.
            conn->draining = conn->state == SubConn::State::kActive && conn->hdr != nullptr &&
                             conn->hdr->closed.load(std::memory_order_acquire) != 0;
            conn->state = SubConn::State::kOrphan;
        }
        // Taken chunks stay readable (mappings live in the connection) until
        // released; then the connection goes away.
        PruneOrphansLocked();
    }
    rt_->RemoveFd(conn->sock.Get());
    // Also while samples are held: a publisher that does not see this keeps
    // delivering into a ring nobody reads and, if lossless, blocks on it. It
    // quarantines what we hold; `closed` stays clear until the last Release()
    // (RemoveConnLocked), so the chunks are not reused under the user.
    // `conn` keeps the descriptor open here even if it was just pruned.
    ::shutdown(conn->sock.Get(), SHUT_RDWR);
}

bool SubscriberImpl::Send(const std::shared_ptr<SubConn>& conn, const void* msg, size_t len) noexcept
{
    const bool wasEmpty = conn->out.Empty();
    switch (conn->out.Send(conn->sock.Get(), msg, len, -1)) {
        case SendQueue::Status::kSent:
            return true;
        case SendQueue::Status::kQueued: {
            // The publisher's socket is full: not a fault. EPOLLOUT sends the
            // rest in order (FlushOut).
            if (wasEmpty) {
                rt_->ModFd(conn->sock.Get(), conn->epoll_tag, EPOLLIN | EPOLLRDHUP | EPOLLOUT);
            }
            std::lock_guard<std::mutex> lock(mu_);
            ++stats_.deferred_sends;
            return true;
        }
        case SendQueue::Status::kOverflow: {
            Log("publisher stopped reading control messages (send queue full), giving it up", url_);
            std::lock_guard<std::mutex> lock(mu_);
            ++stats_.send_queue_overflows;
            break;
        }
        case SendQueue::Status::kFailed:
            break;
    }
    // Orphans the connection; it stays open while samples are held.
    HandleHangup(conn);
    return false;
}

void SubscriberImpl::FlushOut(const std::shared_ptr<SubConn>& conn) noexcept
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (conn->state == SubConn::State::kOrphan) {
            return; // the hang-up unregisters it
        }
    }
    if (!conn->out.Flush(conn->sock.Get())) {
        HandleHangup(conn);
        return;
    }
    if (conn->out.Empty()) {
        rt_->ModFd(conn->sock.Get(), conn->epoll_tag, EPOLLIN | EPOLLRDHUP);
        return;
    }
    if (!conn->out.NoBuffers()) {
        return; // full socket: EPOLLOUT reports space
    }
    // Out of socket memory: see PublisherImpl::FlushOut.
    bool timer = false;
    try {
        timer = rt_->RunAfter(kNoBuffersRetryMs, [c = std::weak_ptr<SubConn>(conn)] {
            auto sp = c.lock();
            auto s = sp ? sp->sub.lock() : nullptr;
            if (s) {
                s->FlushOut(sp);
            }
        });
    } catch (...) { // std::bad_alloc
    }
    if (timer) {
        rt_->ModFd(conn->sock.Get(), conn->epoll_tag, EPOLLIN | EPOLLRDHUP);
    }
}

void SubscriberImpl::RemoveConnLocked(const SubConn* conn) noexcept
{
    auto it = std::find_if(conns_.begin(), conns_.end(), [conn](auto& c) { return c.get() == conn; });
    if (it == conns_.end()) {
        return;
    }
    // Keeps Poll()'s version monotonic once the connection is gone.
    if (conn->hdr != nullptr) {
        removed_version_ += conn->hdr->delivery_write.load(std::memory_order_relaxed);
        // We hold nothing from this publisher any more: an orderly close, also
        // after it lost us (it may have quarantined our chunks and reads this).
        // Release: everything the user did with the chunks happens before.
        conn->hdr->closed.store(1, std::memory_order_release);
    }
    ::shutdown(conn->sock.Get(), SHUT_RDWR);
    conns_.erase(it);
}

void SubscriberImpl::PruneOrphansLocked() noexcept
{
    for (size_t i = conns_.size(); i-- > 0;) {
        SubConn& c = *conns_[i];
        if (c.state == SubConn::State::kOrphan && !c.draining && c.held == 0) {
            RemoveConnLocked(&c);
        }
    }
}

// Data-path counterpart of the publisher's MarkCorruptLocked: stop reading
// from the connection; the control thread sees the hang-up and cleans up.
void SubscriberImpl::MarkCorruptLocked(SubConn& conn) noexcept
{
    if (conn.state != SubConn::State::kOrphan) {
        Log("connection corrupted, dropping publisher", url_);
    }
    ++stats_.corrupted_connections;
    conn.state = SubConn::State::kOrphan;
    conn.draining = false;
    ::shutdown(conn.sock.Get(), SHUT_RDWR);
}

// --------------------------------------------------------------- data path

bool SubscriberImpl::HasData() const noexcept
{
    uint64_t v;
    return Poll(&v);
}

bool SubscriberImpl::Poll(uint64_t* version) const noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    bool has = false;
    uint64_t v = removed_version_;
    for (auto& c : conns_) {
        if (c->hdr == nullptr) {
            continue;
        }
        uint64_t w = c->hdr->delivery_write.load(std::memory_order_acquire);
        v += w;
        if (c->state == SubConn::State::kActive || c->draining) {
            has = has || c->hdr->delivery_read.load(std::memory_order_acquire) < w;
        }
    }
    *version = v;
    return has;
}

void SubscriberImpl::SignalSpace(SubConn& conn) noexcept
{
    // Pairs with the producer's fence before re-checking a full ring.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    ConnHeader* h = conn.hdr;
    if (h->space_sleeping.load(std::memory_order_relaxed) != 0 &&
        h->space_sleeping.exchange(0, std::memory_order_acq_rel) != 0) {
        h->space_epoch.fetch_add(1, std::memory_order_release);
        FutexWake(&h->space_epoch, INT_MAX);
    }
}

Result<const void*> SubscriberImpl::Take() noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    if (shutting_down_) {
        return Error::kShuttingDown;
    }
    if (held_.size() >= options_.max_held) {
        return Error::kTooManyHeld;
    }
    PruneOrphansLocked();
    const size_t n = conns_.size();
    for (size_t k = 0; k < n; ++k) {
        size_t ci = (round_robin_ + k) % n;
        SubConn& c = *conns_[ci];
        if (c.state != SubConn::State::kActive && !c.draining) {
            continue;
        }
        auto taken = TakeFromLocked(ci, n);
        if (taken || taken.error() != Error::kNoData) {
            return taken;
        }
    }
    return Error::kNoData;
}

// Takes the next sample of connection `ci`; kNoData moves on to the next one.
Result<const void*> SubscriberImpl::TakeFromLocked(size_t ci, size_t n) noexcept
{
    SubConn& c = *conns_[ci];
    const bool active = c.state == SubConn::State::kActive;
    ConnHeader* h = c.hdr;
    auto* slots = DeliverySlots(h);
    // Bounded: the ring indices are publisher-writable.
    for (uint32_t spin = 0; spin < 4 * c.capacity + 4; ++spin) {
        uint64_t r = h->delivery_read.load(std::memory_order_acquire);
        uint64_t w = h->delivery_write.load(std::memory_order_acquire);
        if (r >= w) {
            c.draining = false; // an orphan's ring never refills
            break;
        }
        if (w - r > c.capacity) {
            // r was loaded before w, and an evicting publisher may have advanced
            // both in between. Only a read index loaded after w is bounded by it.
            uint64_t r2 = h->delivery_read.load(std::memory_order_acquire);
            if (r2 >= w || w - r2 <= c.capacity) {
                continue;
            }
            MarkCorruptLocked(c);
            break;
        }
        uint64_t v = slots[r % c.delivery_slots].load(std::memory_order_acquire);
        // The CAS decides ownership against a concurrent eviction.
        if (!h->delivery_read.compare_exchange_strong(r, r + 1, std::memory_order_acq_rel)) {
            continue;
        }
        if (active && options_.queue_full == QueueFullPolicy::kBlockProducer) {
            SignalSpace(c);
        }
        uint32_t size = 0;
        const void* payload = CheckedPayloadLocked(c, v, &size);
        if (payload == nullptr) {
            continue;
        }
        try {
            held_.emplace(payload, Held{conns_[ci], v, size});
        } catch (...) { // std::bad_alloc: hand the chunk back
            PushReturnLocked(c, v);
            return Error::kNoMemory;
        }
        ++c.held;
        ++stats_.takes;
        round_robin_ = (ci + 1) % n;
        return payload;
    }
    return Error::kNoData;
}

// The payload of a delivered handle, or nullptr (handle returned) when the
// handle or the publisher-writable header is out of range or already held.
const void* SubscriberImpl::CheckedPayloadLocked(SubConn& c, uint64_t v, uint32_t* size) noexcept
{
    auto seg = c.segments.find(HandleSegment(v));
    uint32_t idx = HandleIndex(v);
    if (seg == c.segments.end() || idx >= seg->second.count) {
        PushReturnLocked(c, v); // the publisher counts it as a bad return
        return nullptr;
    }
    const uint8_t* base = seg->second.map.Data() + idx * seg->second.stride;
    auto* ch = reinterpret_cast<const ChunkHeader*>(base);
    // Read once: the header is in publisher-writable memory.
    uint32_t offset = __atomic_load_n(&ch->payload_offset, __ATOMIC_RELAXED);
    *size = __atomic_load_n(&ch->payload_size, __ATOMIC_RELAXED);
    if (offset < kChunkHeaderSize || static_cast<uint64_t>(offset) + *size > seg->second.stride) {
        PushReturnLocked(c, v);
        return nullptr;
    }
    const void* payload = base + offset;
    if (held_.count(payload) != 0) { // delivered twice while held
        PushReturnLocked(c, v);
        return nullptr;
    }
    return payload;
}

void SubscriberImpl::PushReturnLocked(SubConn& conn, uint64_t handle) noexcept
{
    if (conn.state != SubConn::State::kActive) {
        return; // the publisher is gone
    }
    ConnHeader* h = conn.hdr;
    const uint64_t r = h->return_read.load(std::memory_order_acquire);
    auto* slots = ReturnSlots(h, conn.delivery_slots);
    auto push = [&conn, &r, &slots](uint64_t v) {
        if (conn.return_write - r >= conn.return_slots) {
            return false;
        }
        slots[conn.return_write % conn.return_slots].store(v, std::memory_order_relaxed);
        ++conn.return_write;
        return true;
    };
    while (!conn.return_backlog.empty() && push(conn.return_backlog.front())) {
        conn.return_backlog.pop_front();
    }
    if (!conn.return_backlog.empty() || !push(handle)) {
        // Cannot happen with a well-behaved publisher, which drains before every
        // delivery. Park the handle so the chunk is not lost.
        ++stats_.return_ring_full;
        if (conn.return_backlog.size() < kMaxReturnBacklog) {
            try {
                conn.return_backlog.push_back(handle);
            } catch (...) { // std::bad_alloc: the publisher reclaims it on disconnect
            }
        }
    }
    h->return_write.store(conn.return_write, std::memory_order_release);
}

void SubscriberImpl::Release(const void* userPayload) noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    auto it = held_.find(userPayload);
    if (it == held_.end()) {
        return;
    }
    auto conn = std::move(it->second.conn);
    uint64_t handle = it->second.handle;
    held_.erase(it);
    --conn->held;
    ++stats_.releases;
    PushReturnLocked(*conn, handle);
    if (conn->state == SubConn::State::kOrphan) {
        PruneOrphansLocked();
    }
}

size_t SubscriberImpl::PayloadSize(const void* userPayload) const noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    auto it = held_.find(userPayload);
    return it == held_.end() ? 0 : it->second.size;
}

SubscriberStats SubscriberImpl::Stats() const noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    SubscriberStats s = stats_;
    s.connections = 0;
    for (auto& c : conns_) {
        s.connections += c->state == SubConn::State::kActive ? 1 : 0;
    }
    s.held = static_cast<uint32_t>(held_.size());
    return s;
}

std::shared_ptr<ListenerImpl> SubscriberImpl::AttachedListener() const noexcept
{
    std::lock_guard<std::mutex> lock(listener_mu_);
    return listener_.lock();
}

bool SubscriberImpl::ClaimListener(const std::shared_ptr<ListenerImpl>& listener) noexcept
{
    std::lock_guard<std::mutex> lock(listener_mu_);
    auto current = listener_.lock();
    if (current && current != listener) {
        return false;
    }
    listener_ = listener;
    return true;
}

void SubscriberImpl::ClearListener(const ListenerImpl* listener) noexcept
{
    std::lock_guard<std::mutex> lock(listener_mu_);
    if (listener_.lock().get() == listener) {
        listener_.reset();
    }
}

void SubscriberImpl::SetNotifySlot(uint32_t slot) noexcept
{
    notify_slot_.store(slot, std::memory_order_seq_cst);
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& c : conns_) {
        if (c->hdr != nullptr) {
            c->hdr->notify_slot.store(slot, std::memory_order_seq_cst);
        }
    }
}

} // namespace detail
} // namespace ibmw::selfdev::shm
