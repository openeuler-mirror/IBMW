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
#include <poll.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>

#include "impl.h"

namespace ibmw::selfdev::shm {

// ------------------------------------------------------------------ public

Publisher::Publisher(std::string_view url, const PublisherOptions& options)
{
    auto r = detail::PublisherImpl::Create(url, options);
    if (r) {
        impl_ = std::move(r.value());
    } else {
        init_error_ = r.error();
    }
}

Publisher::~Publisher()
{
    if (impl_) {
        impl_->Shutdown();
    }
}

bool Publisher::Valid() const noexcept
{
    return impl_ != nullptr;
}
Error Publisher::InitError() const noexcept
{
    return init_error_;
}

Result<void*> Publisher::Loan(uint32_t payloadSize, uint32_t alignment) noexcept
{
    if (!impl_) {
        return Error::kNotConnected;
    }
    return impl_->Loan(payloadSize, alignment);
}

bool Publisher::Publish(void* userPayload) noexcept
{
    return impl_ && userPayload != nullptr && impl_->Publish(userPayload);
}

void Publisher::StopBlocking() noexcept
{
    if (impl_) {
        impl_->StopBlocking();
    }
}

bool Publisher::Release(void* userPayload) noexcept
{
    return impl_ && userPayload != nullptr && impl_->Release(userPayload);
}

bool Publisher::HasSubscribers() const noexcept
{
    return impl_ && impl_->HasSubscribers();
}

PublisherStats Publisher::Stats() const noexcept
{
    return impl_ ? impl_->Stats() : PublisherStats{};
}

ChunkView ChunkView::FromUserPayload(const void* userPayload) noexcept
{
    auto* p = static_cast<const uint8_t*>(userPayload);
    uint32_t back;
    std::copy_n(p - sizeof(uint32_t), sizeof(back), reinterpret_cast<uint8_t*>(&back));
    return ChunkView(reinterpret_cast<const ChunkHeader*>(p - back));
}

bool ChunkView::Valid() const noexcept
{
    return header_ != nullptr && header_->magic == kChunkMagic && header_->abi == kAbiVersion;
}

namespace detail {

namespace {

constexpr uint32_t kNumClasses = kMaxClassShift + 1;

uint32_t ClassShiftFor(uint64_t bytes) noexcept
{
    uint32_t shift = kMinClassShift;
    while (shift <= kMaxClassShift && (1ull << shift) < bytes) {
        ++shift;
    }
    return shift;
}

uint32_t InitialChunks(uint32_t classShift) noexcept
{
    if (classShift < 20) {
        return 4; // < 1 MB
    }
    if (classShift < 24) {
        return 2; // < 16 MB
    }
    return 1;
}

bool IsPowerOfTwo(uint32_t v) noexcept
{
    return v != 0 && (v & (v - 1)) == 0;
}

void Log(const char* what, const std::string& url)
{
    detail::Log("publisher", what, url);
}

uint32_t CountBits(const std::vector<std::vector<uint64_t>>& outstanding) noexcept
{
    uint32_t n = 0;
    for (auto& seg : outstanding) {
        for (uint64_t w : seg) {
            n += static_cast<uint32_t>(__builtin_popcountll(w));
        }
    }
    return n;
}

// Polling interval for a quarantined subscriber without pidfd: 10 ms
// doubling to 1 s.
uint32_t PollDelayMs(uint32_t attempt) noexcept
{
    return std::min<uint32_t>(10u << std::min<uint32_t>(attempt, 7), 1000);
}

// Writes the header of a freshly loaned chunk; returns the payload offset.
uint32_t InitChunkHeader(uint8_t* base, uint32_t seg, uint32_t idx, uint32_t generation, uint32_t payloadSize,
                         uint32_t alignment) noexcept
{
    uint32_t offset = kChunkHeaderSize;
    if (alignment > kChunkHeaderSize) {
        auto addr = reinterpret_cast<uintptr_t>(base) + kChunkHeaderSize;
        offset = static_cast<uint32_t>(((addr + alignment - 1) & ~(uintptr_t{alignment} - 1)) -
                                       reinterpret_cast<uintptr_t>(base));
    }
    auto* h = reinterpret_cast<ChunkHeader*>(base);
    h->magic = kChunkMagic;
    h->abi = kAbiVersion;
    h->reserved0 = 0;
    h->segment_id = seg;
    h->chunk_index = idx;
    h->generation = generation;
    h->payload_size = payloadSize;
    h->payload_offset = offset;
    h->payload_alignment = alignment;
    h->sequence = 0;
    h->publish_timestamp_ns = 0;
    std::copy_n(reinterpret_cast<const uint8_t*>(&offset), sizeof(uint32_t), base + offset - sizeof(uint32_t));
    return offset;
}

} // namespace

// Control thread: the pidfd of a quarantined subscriber became readable.
class PeerWatch : public EventHandler {
public:
    PeerWatch(std::weak_ptr<PublisherImpl> pub, uint64_t id) : pub_(std::move(pub)), id_(id) {}
    void OnEvent(uint32_t) noexcept override
    {
        if (auto p = pub_.lock()) {
            p->PeerExited(id_);
        }
    }

private:
    std::weak_ptr<PublisherImpl> pub_;
    uint64_t id_;
};

// --------------------------------------------------------------- creation

Result<std::shared_ptr<PublisherImpl>> PublisherImpl::Create(std::string_view url, const PublisherOptions& options)
{
    if (url.empty() || url.size() > kMaxUrlLength) {
        return Error::kInvalidArg;
    }
    auto* rt = RuntimeImpl::Instance();
    if (rt == nullptr) {
        return RuntimeImpl::LastInitError();
    }

    std::shared_ptr<PublisherImpl> self(new PublisherImpl());
    self->rt_ = rt;
    self->url_ = std::string(url);
    self->hash_ = Hash64(url);
    self->options_ = options;
    self->free_.resize(kNumClasses);
    self->class_chunks_.assign(kNumClasses, 0);

    // Eager pools first, so subscribers see them in the first handshake.
    for (const auto& pc : options.pools) {
        uint32_t shift = ClassShiftFor(std::max<uint32_t>(pc.payload_size, 1));
        if (shift > kMaxClassShift) {
            return Error::kInvalidArg;
        }
        std::lock_guard<std::mutex> lock(self->mu_);
        if (self->class_chunks_[shift] < pc.initial_count) {
            auto g = self->GrowLocked(shift, pc.initial_count - self->class_chunks_[shift]);
            if (!g) {
                return g.error();
            }
        }
    }

    const Error listenError = self->OpenListenSocket();
    if (listenError != Error::kOk) {
        return listenError;
    }
    bool added = false;
    rt->Call([&added, &rt, &self] { added = rt->AddFd(self->listen_.Get(), EPOLLIN, self); });
    if (!added) {
        ::unlink(self->socket_path_.c_str());
        return Error::kSystem;
    }
    return self;
}

Error PublisherImpl::OpenListenSocket()
{
    const std::string name = RuntimeImpl::HashPrefix(hash_) + "." + std::to_string(::getpid()) + "." +
                             HexDigits(static_cast<uint32_t>(RandomU64()), kHexDigitsU32) + ".sock";
    socket_path_ = rt_->ServiceDir() + "/" + name;
    std::string tmpPath = rt_->ServiceDir() + "/." + name + ".tmp";
    struct sockaddr_un addr {};
    if (tmpPath.size() >= sizeof(addr.sun_path)) {
        return Error::kInvalidArg;
    }
    addr.sun_family = AF_UNIX;
    std::copy_n(tmpPath.c_str(), tmpPath.size() + 1, addr.sun_path);

    listen_ = UniqueFd(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!listen_.Valid()) {
        return Error::kSystem;
    }
    ::unlink(tmpPath.c_str());
    if (::bind(listen_.Get(), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        return errno == EACCES ? Error::kPermission : Error::kSystem;
    }
    // Before the rename: a subscriber must never meet a socket it cannot
    // connect to, and a socket left with the wrong group is not a warning.
    if (!rt_->SetSocketAccess(tmpPath.c_str())) {
        Error e = errno == EPERM || errno == EACCES ? Error::kPermission : Error::kSystem;
        ::unlink(tmpPath.c_str());
        return e;
    }
    if (::listen(listen_.Get(), 128) != 0 || ::rename(tmpPath.c_str(), socket_path_.c_str()) != 0) {
        ::unlink(tmpPath.c_str());
        return Error::kSystem;
    }
    return Error::kOk;
}

PublisherImpl::~PublisherImpl() = default;

void PublisherImpl::Shutdown() noexcept
{
    {
        std::unique_lock<std::mutex> lock(mu_);
        if (shutting_down_) {
            return;
        }
        shutting_down_ = true;
        for (auto& c : conns_) {
            if (c->hdr != nullptr) {
                c->hdr->closed.store(1, std::memory_order_release);
            }
            c->state = PubConn::State::kClosed;
            WakeSpace(*c);
        }
        // Blocked Publish() calls see shutting_down_ on their next retry.
        idle_cv_.wait(lock, [this] { return blocked_publishers_ == 0; });
    }
    ::unlink(socket_path_.c_str());
    rt_->Call([this] {
        rt_->RemoveFd(listen_.Get());
        // conns_ only changes on the control thread, and this is it. In place:
        // nothing on this path may allocate, Shutdown() is noexcept.
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& c : conns_) {
            rt_->RemoveFd(c->sock.Get());
            ::shutdown(c->sock.Get(), SHUT_RDWR);
        }
        conns_.clear();
        // No new watches after shutting_down_ (ArmQuarantineLocked).
        for (auto& q : quarantine_) {
            if (q->watched) {
                rt_->RemoveFd(q->pidfd.Get());
            }
            q->watched = false;
        }
    });
}

// ------------------------------------------------------------------ pool

Result<uint32_t> PublisherImpl::GrowLocked(uint32_t classShift, uint32_t exactCount)
{
    if (segments_.size() >= kMaxSegmentsPerPublisher) {
        return Error::kNoMemory;
    }
    uint64_t stride = (1ull << classShift) + kChunkHeaderSize;
    uint32_t count = GrowCountLocked(classShift, exactCount, stride);
    if (count == 0) {
        return Error::kNoMemory;
    }
    uint64_t size = stride * count;
    auto seg = CreateSegment("ibmw_shm_data", size, true, options_.prefault);
    if (!seg) {
        return seg.error();
    }
    if (!seg->read_only_enforced && !AcceptUnsealedLocked()) {
        return Error::kSystem;
    }

    std::unique_ptr<PoolSegment> ps;
    try {
        ps = std::make_unique<PoolSegment>();
        ps->refcount.assign(count, 0);
        ps->generation.assign(count, 0);
        ps->state.assign(count, static_cast<uint8_t>(ChunkState::kFree));
        // Every chunk of the class can be on the free list at once; with the
        // capacity reserved here DropRefLocked() never allocates.
        free_[classShift].reserve(class_chunks_[classShift] + count);
        segments_.reserve(segments_.size() + 1);
    } catch (...) { // std::bad_alloc
        return Error::kNoMemory;
    }
    ps->id = static_cast<uint32_t>(segments_.size());
    ps->class_shift = classShift;
    ps->count = count;
    ps->stride = stride;
    ps->seg = std::move(seg.value());
    read_only_enforced_ = read_only_enforced_ && ps->seg.read_only_enforced;
    for (uint32_t i = count; i-- > 0;) {
        free_[classShift].push_back((static_cast<uint64_t>(ps->id) << 32) | i);
    }
    class_chunks_[classShift] += count;
    segment_bytes_ += size;

    const PoolSegment& ref = *ps;
    segments_.push_back(std::move(ps));
    AnnounceSegmentLocked(ref);
    return ref.id;
}

// Chunks the next segment of the class gets; 0 when the byte budget is out.
uint32_t PublisherImpl::GrowCountLocked(uint32_t classShift, uint32_t exactCount, uint64_t stride) const noexcept
{
    // On demand the class roughly doubles; eager pools ask for an exact size.
    uint32_t want = exactCount != 0 ? exactCount : std::max(InitialChunks(classShift), class_chunks_[classShift]);
    uint64_t budget = options_.max_bytes > segment_bytes_ ? options_.max_bytes - segment_bytes_ : 0;
    uint64_t fit = budget / stride;
    if (exactCount != 0 && fit < exactCount) {
        return 0;
    }
    return static_cast<uint32_t>(std::min<uint64_t>({want, fit, kMaxChunksPerSegment}));
}

bool PublisherImpl::AcceptUnsealedLocked() noexcept
{
    // Kernel without F_SEAL_FUTURE_WRITE: subscribers could map the data
    // writable. Either refuse or carry on and say so, once per publisher:
    // a refused loan is retried on every grow.
    if (!unsealed_logged_) {
        unsealed_logged_ = true;
        detail::LogAlways("publisher",
                          options_.require_read_only
                              ? "F_SEAL_FUTURE_WRITE unavailable and require_read_only is set: not creating the pool"
                              : "warning: F_SEAL_FUTURE_WRITE unavailable, subscribers can write to published chunks",
                          url_);
    }
    if (options_.require_read_only) {
        return false;
    }
    ++stats_.unsealed_segments;
    return true;
}

void PublisherImpl::AnnounceSegmentLocked(const PoolSegment& ref) noexcept
{
    for (auto& c : conns_) {
        try {
            if (fault::Hit(fault::grow_bad_alloc)) {
                throw std::bad_alloc();
            }
            c->outstanding.emplace_back((ref.count + 63) / 64, 0);
            c->segment_acked.push_back(0);
        } catch (...) { // std::bad_alloc: cannot track this connection any more
            c->outstanding.resize(std::min(c->outstanding.size(), segments_.size() - 1));
            Log("out of memory: dropping subscriber", url_);
            // Our failure, not the subscriber's: what it holds stays quarantined.
            CloseConnLocked(*c, false);
            continue;
        }
        if (c->state == PubConn::State::kAwaitConnAck || c->state == PubConn::State::kActive) {
            SendSegmentLocked(*c, ref); // closes the connection on failure
        }
    }
}

bool PublisherImpl::SendSegmentLocked(PubConn& conn, const PoolSegment& seg) noexcept
{
    SegmentAddMsg m{};
    m.h = {kMsgMagic, MsgType::kSegmentAdd};
    m.segment_id = seg.id;
    m.chunk_count = seg.count;
    m.chunk_stride = seg.stride;
    m.segment_size = seg.seg.map.Size();
    // The segment (and its fd) lives as long as the publisher, so a queued
    // message can refer to it.
    return SendLocked(conn, &m, sizeof(m), seg.seg.fd.Get());
}

bool PublisherImpl::SendLocked(PubConn& conn, const void* msg, size_t len, int fd, UniqueFd owned) noexcept
{
    const bool wasEmpty = conn.out.Empty();
    switch (conn.out.Send(conn.sock.Get(), msg, len, fd, std::move(owned))) {
        case SendQueue::Status::kSent:
            return true;
        case SendQueue::Status::kQueued:
            // The subscriber's socket is full: not a fault. EPOLLOUT sends the
            // rest in order (FlushOut). mu_ serialises the ModFd calls.
            ++stats_.deferred_sends;
            if (wasEmpty) {
                rt_->ModFd(conn.sock.Get(), conn.epoll_tag, EPOLLIN | EPOLLRDHUP | EPOLLOUT);
            }
            return true;
        case SendQueue::Status::kOverflow:
            ++stats_.send_queue_overflows;
            Log("subscriber stopped reading control messages (send queue full), dropping it", url_);
            break;
        case SendQueue::Status::kFailed:
            Log("control socket failed, dropping subscriber", url_);
            break;
    }
    CloseConnLocked(conn, false);
    return false;
}

bool PublisherImpl::LocateLocked(void* userPayload, uint32_t* seg, uint32_t* idx) noexcept
{
    auto* p = static_cast<uint8_t*>(userPayload);
    for (auto& s : segments_) {
        if (!s->seg.map.Contains(p)) {
            continue;
        }
        uint64_t off = static_cast<uint64_t>(p - s->seg.map.Data());
        uint32_t i = static_cast<uint32_t>(off / s->stride);
        auto* h = reinterpret_cast<ChunkHeader*>(s->seg.map.Data() + i * s->stride);
        if (h->magic != kChunkMagic || p != reinterpret_cast<uint8_t*>(h) + h->payload_offset) {
            return false;
        }
        *seg = s->id;
        *idx = i;
        return true;
    }
    return false;
}

void PublisherImpl::DropRefLocked(uint32_t seg, uint32_t idx) noexcept
{
    auto& s = *segments_[seg];
    if (s.refcount[idx] == 0) {
        return; // unreachable: Reclaim guards every decrement
    }
    if (--s.refcount[idx] == 0) {
        s.state[idx] = static_cast<uint8_t>(ChunkState::kFree);
        free_[s.class_shift].push_back((static_cast<uint64_t>(seg) << 32) | idx);
    }
}

// The only way a connection gives up its reference: return, eviction and
// hang-up all come here, so a chunk is dropped at most once per connection.
bool PublisherImpl::ReclaimLocked(PubConn& conn, uint64_t handle) noexcept
{
    uint32_t seg = HandleSegment(handle);
    uint32_t idx = HandleIndex(handle);
    if (seg >= segments_.size() || seg >= conn.outstanding.size() || idx >= segments_[seg]->count ||
        segments_[seg]->generation[idx] != HandleGeneration(handle)) {
        ++stats_.bad_returns;
        return false;
    }
    uint64_t& word = conn.outstanding[seg][idx / 64];
    uint64_t bit = 1ull << (idx % 64);
    if ((word & bit) == 0) {
        ++stats_.bad_returns;
        return false;
    }
    word &= ~bit;
    DropRefLocked(seg, idx);
    return true;
}

void PublisherImpl::ReclaimAllLocked(PubConn& conn) noexcept
{
    for (uint32_t seg = 0; seg < conn.outstanding.size(); ++seg) {
        for (size_t w = 0; w < conn.outstanding[seg].size(); ++w) {
            uint64_t bits = conn.outstanding[seg][w];
            while (bits != 0) {
                uint32_t b = static_cast<uint32_t>(__builtin_ctzll(bits));
                bits &= bits - 1;
                DropRefLocked(seg, static_cast<uint32_t>(w * 64 + b));
                ++stats_.reclaimed;
            }
            conn.outstanding[seg][w] = 0;
        }
    }
    conn.pending.clear();
}

void PublisherImpl::DrainReturnsLocked(PubConn& conn) noexcept
{
    if (conn.hdr == nullptr || conn.state != PubConn::State::kActive) {
        return;
    }
    uint64_t w = conn.hdr->return_write.load(std::memory_order_acquire);
    if (w == conn.return_read) {
        return;
    }
    if (w < conn.return_read || w - conn.return_read > conn.return_slots) {
        MarkCorruptLocked(conn);
        return;
    }
    auto* slots = ReturnSlots(conn.hdr, conn.delivery_slots);
    for (uint64_t i = conn.return_read; i < w; ++i) {
        ReclaimLocked(conn, slots[i % conn.return_slots].load(std::memory_order_relaxed));
    }
    conn.return_read = w;
    conn.hdr->return_read.store(w, std::memory_order_release);
}

void PublisherImpl::DrainAllLocked() noexcept
{
    for (auto& c : conns_) {
        DrainReturnsLocked(*c);
    }
}

void PublisherImpl::MarkCorruptLocked(PubConn& conn) noexcept
{
    if (conn.state == PubConn::State::kClosed) {
        return;
    }
    Log("connection corrupted, dropping subscriber", url_);
    conn.corrupted = true;
    ++stats_.corrupted_connections;
    // A proven protocol violation: the subscriber gets no say over our chunks
    // any more, reclaim them now.
    CloseConnLocked(conn, true);
}

void PublisherImpl::CloseConnLocked(PubConn& conn, bool reclaim) noexcept
{
    if (conn.state == PubConn::State::kClosed) {
        return;
    }
    conn.state = PubConn::State::kClosed;
    conn.out = SendQueue(); // undelivered messages and the fds they own
    // closed: the subscriber's release store before it shut its socket down
    // (it stores it only once it holds nothing); acquire makes everything it
    // did before visible.
    if (reclaim || (conn.hdr != nullptr && conn.hdr->closed.load(std::memory_order_acquire) != 0)) {
        ReclaimAllLocked(conn);
    } else {
        QuarantineLocked(conn);
    }
    WakeSpace(conn);
    // The control thread sees the hang-up and unregisters the socket.
    ::shutdown(conn.sock.Get(), SHUT_RDWR);
}

void PublisherImpl::QuarantineLocked(PubConn& conn) noexcept
{
    // Never handed to the subscriber: reuse at once.
    for (uint64_t hd : conn.pending) {
        ReclaimLocked(conn, hd);
    }
    conn.pending.clear();
    uint32_t chunks = CountBits(conn.outstanding);
    if (chunks == 0) {
        return;
    }
    stats_.quarantined += chunks;
    quarantined_now_ += chunks;
    // Allocated when the connection was accepted: chunks must never be lost
    // to the accounting because memory ran out now. Capacity in quarantine_
    // is reserved for every connection as well.
    std::unique_ptr<Quarantine> q = std::move(conn.spare);
    q->id = next_quarantine_id_++;
    q->conn = conn.shared_from_this();
    q->pid = conn.peer.pid;
    q->chunks = chunks;
    // SO_PEERCRED pid 0: the subscriber lives in a pid namespace we cannot
    // see. Our own pid: the subscriber is in this process and only goes away
    // with us. Either way, or with the check turned off, only an orderly
    // close (closed flag) releases.
    const bool verifiable = options_.peer_death_check && q->pid > 0 && q->pid != ::getpid();
    q->verifiable = verifiable;
    if (verifiable) {
        // Opened after the hang-up, so the pid could already belong to another
        // process; that only delays the release (see Quarantine in the docs).
        int fd = PidfdOpen(q->pid);
        if (fd >= 0) {
            q->pidfd = UniqueFd(fd);
        }
    }
    if (PeerGoneLocked(*q)) {
        ReleaseLocked(*q);
        return;
    }
    if (!verifiable) {
        NoteUnverifiableLocked(); // else PeerGoneLocked() did if needed
    }
    FixedText<160> msg;
    msg << "subscriber (pid " << static_cast<int>(q->pid) << ") hung up without closing, " << chunks;
    msg << " chunks quarantined";
    Log(msg.CStr(), url_);
    quarantine_.push_back(std::move(q));
}

void PublisherImpl::NoteUnverifiableLocked() noexcept
{
    ++stats_.unverifiable_peers;
    if (!unverifiable_logged_) {
        unverifiable_logged_ = true;
        Log("lost a subscriber whose process cannot be checked; its chunks stay quarantined", url_);
    }
}

bool PublisherImpl::PeerGoneLocked(Quarantine& q) noexcept
{
    const ConnHeader* h = q.conn->hdr;
    // A late orderly close: the subscriber dropped its last chunk after the
    // connection broke (see SubscriberImpl::RemoveConnLocked).
    if (h != nullptr && h->closed.load(std::memory_order_acquire) != 0) {
        return true;
    }
    if (!q.verifiable) {
        return false;
    }
    if (q.pidfd.Valid()) {
        struct pollfd p {};
        p.fd = q.pidfd.Get();
        p.events = POLLIN;
        return ::poll(&p, 1, 0) > 0;
    }
    // Without pidfd: kill(pid, 0). A zombie still exists, so a subscriber that
    // is our own unreaped child is only seen gone once reaped.
    int gone = PidGone(q.pid);
    if (gone < 0) {
        // EPERM and the like say nothing about the process, and they will not
        // change: stop asking instead of polling for ever.
        q.verifiable = false;
        NoteUnverifiableLocked();
    }
    return gone == 1;
}

void PublisherImpl::ReleaseLocked(Quarantine& q) noexcept
{
    if (q.released) {
        return;
    }
    q.released = true;
    ReclaimAllLocked(*q.conn); // counts them as reclaimed
    quarantined_now_ -= q.chunks;
    exhausted_logged_ = false;
}

void PublisherImpl::ReapQuarantineLocked() noexcept
{
    for (auto it = quarantine_.begin(); it != quarantine_.end();) {
        Quarantine& q = **it;
        if (!q.released && PeerGoneLocked(q)) {
            ReleaseLocked(q);
        }
        if (q.released && !q.watched) {
            it = quarantine_.erase(it);
            continue;
        }
        if (q.released && !q.removing && !shutting_down_) {
            PostWatchRemovalLocked(q);
        }
        ++it;
    }
}

void PublisherImpl::PostWatchRemovalLocked(Quarantine& q) noexcept
{
    // The pidfd watch belongs to the control thread; for a late orderly
    // close it would only fire when the process exits.
    q.removing = true;
    try {
        rt_->Post([w = weak_from_this(), id = q.id] {
            if (auto p = w.lock()) {
                p->PeerExited(id);
            }
        });
    } catch (...) { // std::bad_alloc: the watch goes when the process exits
    }
}

void PublisherImpl::ArmQuarantineLocked() noexcept
{
    if (shutting_down_) {
        return;
    }
    for (auto& q : quarantine_) {
        if (q->armed || q->released) {
            continue;
        }
        q->armed = true;
        if (q->pidfd.Valid()) {
            try {
                q->watched = rt_->AddFd(q->pidfd.Get(), EPOLLIN, std::make_shared<PeerWatch>(weak_from_this(), q->id));
            } catch (...) { // std::bad_alloc: fall back to polling
            }
            if (q->watched) {
                continue;
            }
        }
        if (!q->verifiable) {
            continue; // closed flag only
        }
        try {
            rt_->RunAfter(PollDelayMs(0), [w = weak_from_this(), id = q->id] {
                if (auto p = w.lock()) {
                    p->PollPeer(id, 1);
                }
            });
        } catch (...) { // std::bad_alloc: Loan() and Stats() still check
        }
    }
}

void PublisherImpl::PollPeer(uint64_t id, uint32_t attempt) noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    auto it = std::find_if(quarantine_.begin(), quarantine_.end(), [id](const auto& q) { return q->id == id; });
    if (it == quarantine_.end()) {
        return;
    }
    if (PeerGoneLocked(**it)) {
        ReleaseLocked(**it);
        quarantine_.erase(it);
        return;
    }
    if (shutting_down_ || !(*it)->verifiable) {
        return;
    }
    try {
        rt_->RunAfter(PollDelayMs(attempt), [w = weak_from_this(), id, attempt] {
            if (auto p = w.lock()) {
                p->PollPeer(id, attempt + 1);
            }
        });
    } catch (...) { // std::bad_alloc: Loan() and Stats() still check
    }
}

void PublisherImpl::PeerExited(uint64_t id) noexcept
{
    std::unique_ptr<Quarantine> q;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = std::find_if(quarantine_.begin(), quarantine_.end(), [id](const auto& e) { return e->id == id; });
        if (it == quarantine_.end()) {
            return;
        }
        ReleaseLocked(**it);
        q = std::move(*it);
        quarantine_.erase(it);
        if (!q->watched) {
            return;
        }
        q->watched = false;
    }
    rt_->RemoveFd(q->pidfd.Get());
}

// ---------------------------------------------------------------- loaning

Result<void*> PublisherImpl::Loan(uint32_t payloadSize, uint32_t alignment) noexcept
{
    if (!IsPowerOfTwo(alignment) || alignment > kMaxPayloadAlignment) {
        return Error::kInvalidArg;
    }
    uint64_t need =
        static_cast<uint64_t>(payloadSize) + (alignment > kChunkHeaderSize ? alignment - kChunkHeaderSize : 0);
    uint32_t shift = ClassShiftFor(std::max<uint64_t>(need, 1));
    if (shift > kMaxClassShift) {
        return Error::kInvalidArg;
    }

    std::lock_guard<std::mutex> lock(mu_);
    if (shutting_down_) {
        return Error::kShuttingDown;
    }
    if (loans_ >= kMaxChunksAllocatedPerPublisher) {
        return Error::kTooManyLoans;
    }
    // Reclaim what subscribers returned since the last push first: the free
    // list is LIFO, so the chunk released just now (still in cache) is reused
    // instead of alternating with a cold one. Costs one load per connection
    // when nothing was returned.
    DrainAllLocked();
    // Slow path only: a lost subscriber may have exited since.
    if (free_[shift].empty() && !quarantine_.empty()) {
        ReapQuarantineLocked();
    }
    if (free_[shift].empty()) {
        const Error grown = GrowForLoanLocked(shift);
        if (grown != Error::kOk) {
            return grown;
        }
    }
    uint64_t slot = free_[shift].back();
    free_[shift].pop_back();
    uint32_t seg = static_cast<uint32_t>(slot >> 32);
    uint32_t idx = static_cast<uint32_t>(slot);
    auto& s = *segments_[seg];
    s.refcount[idx] = 1;
    s.state[idx] = static_cast<uint8_t>(ChunkState::kLoaned);
    ++s.generation[idx];
    ++loans_;
    ++stats_.loans;

    uint8_t* base = s.seg.map.Data() + idx * s.stride;
    const uint32_t offset = InitChunkHeader(base, seg, idx, s.generation[idx], payloadSize, alignment);
    return static_cast<void*>(base + offset);
}

Error PublisherImpl::GrowForLoanLocked(uint32_t shift) noexcept
{
    auto g = GrowLocked(shift);
    if (g) {
        return Error::kOk;
    }
    ++stats_.pool_exhausted;
    if (quarantined_now_ != 0 && !exhausted_logged_) {
        exhausted_logged_ = true;
        FixedText<160> msg;
        msg << "pool exhausted while " << quarantined_now_ << " chunks are quarantined (Stats().quarantined_chunks)";
        Log(msg.CStr(), url_);
    }
    return g.error();
}

bool PublisherImpl::Release(void* userPayload) noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    uint32_t seg;
    uint32_t idx;
    if (!LocateLocked(userPayload, &seg, &idx)) {
        return false;
    }
    if (segments_[seg]->state[idx] != static_cast<uint8_t>(ChunkState::kLoaned)) {
        return false;
    }
    --loans_;
    DropRefLocked(seg, idx);
    return true;
}

// -------------------------------------------------------------- delivery

void PublisherImpl::WakeListener(PubConn& conn) noexcept
{
    if (conn.hdr == nullptr || conn.notify == nullptr) {
        return;
    }
    // Pairs with the fence in ListenerImpl::Loop (store-load, Dekker): either
    // we see sleeping == 1 or the listener sees our delivery_write.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    uint32_t slot = conn.hdr->notify_slot.load(std::memory_order_relaxed);
    if (slot >= kMaxListenersPerProcess) {
        return;
    }
    NotifySlot& ns = conn.notify->slot[slot];
    if (ns.sleeping.load(std::memory_order_relaxed) != 0 && ns.sleeping.exchange(0, std::memory_order_acq_rel) != 0) {
        ns.epoch.fetch_add(1, std::memory_order_release);
        FutexWake(&ns.epoch, 1);
    }
}

void PublisherImpl::WakeSpace(PubConn& conn) noexcept
{
    if (conn.hdr == nullptr) {
        return;
    }
    conn.hdr->space_epoch.fetch_add(1, std::memory_order_release);
    FutexWake(&conn.hdr->space_epoch, INT_MAX);
}

bool PublisherImpl::PushRingLocked(PubConn& conn, uint64_t handle, bool* full) noexcept
{
    *full = false;
    // Draining before every push bounds the subscriber's return ring: it never
    // holds more than queue capacity + held handles (see design doc 3.4).
    DrainReturnsLocked(conn);
    if (conn.state != PubConn::State::kActive) {
        return false;
    }
    ConnHeader* h = conn.hdr;
    uint64_t w = conn.delivery_write;
    uint64_t r = h->delivery_read.load(std::memory_order_acquire);
    // read index is subscriber-writable: clamp to [w - capacity, w].
    if (r > w || w - r > conn.capacity) {
        MarkCorruptLocked(conn);
        return false;
    }
    if (w - r == conn.capacity) {
        if (conn.blocking) {
            *full = true;
            return false;
        }
        // Evict the oldest. Whoever wins the CAS on the read index owns it; on
        // failure the subscriber just took it, which also frees a slot.
        if (h->delivery_read.compare_exchange_strong(r, r + 1, std::memory_order_acq_rel)) {
            ReclaimLocked(conn, conn.shadow[r % conn.delivery_slots]);
            ++stats_.evictions;
        }
    }
    // delivery_slots = capacity + 1, so slot w is never the one a consumer
    // holding a stale read index may be loading.
    conn.shadow[w % conn.delivery_slots] = handle;
    DeliverySlots(h)[w % conn.delivery_slots].store(handle, std::memory_order_release);
    conn.delivery_write = w + 1;
    h->delivery_write.store(w + 1, std::memory_order_release);
    return true;
}

void PublisherImpl::FlushPendingLocked(PubConn& conn, bool* delivered) noexcept
{
    *delivered = false;
    while (!conn.pending.empty() && conn.state == PubConn::State::kActive) {
        uint64_t hd = conn.pending.front();
        uint32_t seg = HandleSegment(hd);
        if (seg >= conn.segment_acked.size() || conn.segment_acked[seg] == 0) {
            return;
        }
        bool full = false;
        if (!PushRingLocked(conn, hd, &full)) {
            return;
        }
        conn.pending.pop_front();
        *delivered = true;
    }
}

PublisherImpl::Delivery PublisherImpl::DeliverLocked(PubConn& conn, uint64_t handle) noexcept
{
    if (conn.state != PubConn::State::kActive && conn.state != PubConn::State::kAwaitConnAck) {
        return Delivery::kSkipped;
    }
    uint32_t seg = HandleSegment(handle);
    uint32_t idx = HandleIndex(handle);
    // Older chunks parked for a segment ack go first; space freed by the
    // subscriber is otherwise only noticed on the next control message.
    bool flushed = false;
    if (conn.state == PubConn::State::kActive && !conn.pending.empty()) {
        FlushPendingLocked(conn, &flushed);
    }
    if (conn.state != PubConn::State::kActive && conn.state != PubConn::State::kAwaitConnAck) {
        return Delivery::kSkipped; // flushing found the connection corrupt
    }
    bool ready = conn.state == PubConn::State::kActive && conn.pending.empty() && conn.segment_acked[seg] != 0;
    bool full = false;
    if (ready) {
        if (!PushRingLocked(conn, handle, &full)) {
            if (full) {
                return flushed ? Delivery::kFullFlushed : Delivery::kFull;
            }
            return Delivery::kSkipped;
        }
    } else {
        const Delivery parked = ParkPendingLocked(conn, handle, flushed);
        if (parked != Delivery::kQueued) {
            return parked;
        }
    }
    conn.outstanding[seg][idx / 64] |= 1ull << (idx % 64);
    ++segments_[seg]->refcount[idx];
    ++stats_.deliveries;
    return ready || flushed ? Delivery::kDelivered : Delivery::kQueued;
}

// Returns kQueued once the chunk is parked; anything else ends the delivery.
PublisherImpl::Delivery PublisherImpl::ParkPendingLocked(PubConn& conn, uint64_t handle, bool flushed) noexcept
{
    // Subscriber has not mapped this segment yet: hold the chunk privately.
    // For a lossless subscriber the ring and the private list share one
    // capacity, otherwise a growing pool would buffer up to twice the queue
    // without blocking. A segment ack flushes and wakes blocked producers.
    size_t queued = conn.pending.size();
    if (conn.blocking && conn.state == PubConn::State::kActive) {
        uint64_t r = conn.hdr->delivery_read.load(std::memory_order_acquire);
        uint64_t w = conn.delivery_write;
        if (r > w || w - r > conn.capacity) { // same clamp as PushRingLocked
            MarkCorruptLocked(conn);
            return Delivery::kSkipped;
        }
        queued += static_cast<size_t>(w - r);
    }
    if (queued >= conn.capacity) {
        if (conn.blocking) {
            return flushed ? Delivery::kFullFlushed : Delivery::kFull;
        }
        ReclaimLocked(conn, conn.pending.front());
        conn.pending.pop_front();
        ++stats_.evictions;
    }
    try {
        conn.pending.push_back(handle);
    } catch (...) { // std::bad_alloc: this subscriber misses the sample
        return Delivery::kSkipped;
    }
    return Delivery::kQueued;
}

bool PublisherImpl::Publish(void* userPayload) noexcept
{
    std::vector<std::shared_ptr<PubConn>> wake;
    std::vector<std::shared_ptr<PubConn>> waiting;
    uint32_t seg = 0;
    uint32_t idx = 0;
    uint64_t handle = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!StampPublishLocked(userPayload, &seg, &idx, &handle, wake)) {
            return false;
        }
        if (!shutting_down_) {
            DeliverToAllLocked(handle, wake, waiting);
        }
        if (waiting.empty()) {
            DropRefLocked(seg, idx);
        } else {
            ++stats_.blocked;
            ++blocked_publishers_;
        }
    }
    for (auto& c : wake) {
        WakeListener(*c);
    }
    if (waiting.empty()) {
        return true;
    }

    // Lossless subscribers are full: wait for space without holding the lock.
    const bool forever = options_.block_timeout.count() <= 0;
    const uint64_t deadline = NowNs() + static_cast<uint64_t>(options_.block_timeout.count()) * 1000000ull;
    while (!waiting.empty()) {
        for (auto it = waiting.begin(); it != waiting.end();) {
            if (RetryBlocked(**it, handle, forever, deadline)) {
                it = waiting.erase(it);
                continue;
            }
            ++it;
        }
    }
    std::lock_guard<std::mutex> lock(mu_);
    DropRefLocked(seg, idx);
    // Notify under the lock: once it is released Shutdown() may destroy us.
    if (--blocked_publishers_ == 0) {
        idle_cv_.notify_all();
    }
    return true;
}

// Moves a loaned chunk to published and stamps its header; false leaves it loaned.
// Inlined into Publish(), the only caller: the publish hot path stays one frame.
[[gnu::always_inline]] inline bool PublisherImpl::StampPublishLocked(
    void* userPayload, uint32_t* seg, uint32_t* idx, uint64_t* handle,
    std::vector<std::shared_ptr<PubConn>>& wake) noexcept
{
    if (!LocateLocked(userPayload, seg, idx)) {
        return false;
    }
    auto& s = *segments_[*seg];
    if (s.state[*idx] != static_cast<uint8_t>(ChunkState::kLoaned)) {
        return false;
    }
    // One allocation, as the first push_back did before. `waiting` is only
    // filled when a lossless subscriber is full (rare), so it stays lazy.
    try {
        wake.reserve(conns_.size());
    } catch (...) { // std::bad_alloc: nothing happened, the chunk stays loaned
        return false;
    }
    s.state[*idx] = static_cast<uint8_t>(ChunkState::kPublished);
    --loans_;
    ++stats_.publishes;
    auto* h = reinterpret_cast<ChunkHeader*>(s.seg.map.Data() + *idx * s.stride);
    h->sequence = ++sequence_;
    h->publish_timestamp_ns = NowNs();
    *handle = MakeHandle(*seg, *idx, s.generation[*idx]);
    // Keeps every return ring below its capacity (see design doc 3.4).
    DrainAllLocked();
    return true;
}

// Inlined into Publish() as well.
[[gnu::always_inline]] inline void PublisherImpl::DeliverToAllLocked(
    uint64_t handle, std::vector<std::shared_ptr<PubConn>>& wake,
    std::vector<std::shared_ptr<PubConn>>& waiting) noexcept
{
    for (auto& c : conns_) {
        const Delivery d = DeliverLocked(*c, handle);
        if (d == Delivery::kDelivered || d == Delivery::kFullFlushed) {
            wake.push_back(c);
        }
        if (d != Delivery::kFull && d != Delivery::kFullFlushed) {
            continue;
        }
        if (stop_blocking_) {
            ++stats_.block_timeouts;
            continue;
        }
        try {
            waiting.push_back(c);
        } catch (...) { // std::bad_alloc: cannot wait, as if timed out
            ++stats_.block_timeouts;
        }
    }
}

// One wait round for a full lossless subscriber; true once it is done with
// (delivered, skipped or timed out).
bool PublisherImpl::RetryBlocked(PubConn& c, uint64_t handle, bool forever, uint64_t deadline) noexcept
{
    uint32_t e = c.hdr->space_epoch.load(std::memory_order_acquire);
    c.hdr->space_sleeping.store(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    Delivery d;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (stop_blocking_ && !shutting_down_) {
            ++stats_.block_timeouts;
        }
        d = shutting_down_ || stop_blocking_ ? Delivery::kSkipped : DeliverLocked(c, handle);
    }
    if (d == Delivery::kFullFlushed) {
        WakeListener(c);
    }
    if (d != Delivery::kFull && d != Delivery::kFullFlushed) {
        // space_sleeping is shared by every producer blocked on this
        // subscriber; only the consumer clears it, otherwise we could cancel
        // another producer's announcement and it would never be woken.
        if (d == Delivery::kDelivered) {
            WakeListener(c);
        }
        return true;
    }
    int64_t timeout = -1;
    if (!forever) {
        uint64_t now = NowNs();
        if (now >= deadline) {
            std::lock_guard<std::mutex> lock(mu_);
            ++stats_.block_timeouts;
            return true;
        }
        timeout = static_cast<int64_t>(deadline - now);
    }
    FutexWait(&c.hdr->space_epoch, e, timeout);
    return false;
}

void PublisherImpl::StopBlocking() noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    stop_blocking_ = true;
    for (auto& c : conns_) {
        WakeSpace(*c);
    }
}

bool PublisherImpl::HasSubscribers() const noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& c : conns_) {
        if (c->state == PubConn::State::kActive) {
            return true;
        }
    }
    return false;
}

PublisherStats PublisherImpl::Stats() noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    if (!quarantine_.empty()) {
        ReapQuarantineLocked();
    }
    PublisherStats s = stats_;
    s.quarantined_chunks = quarantined_now_;
    s.connections = 0;
    for (auto& c : conns_) {
        s.connections += c->state == PubConn::State::kActive ? 1 : 0;
    }
    s.segments = static_cast<uint32_t>(segments_.size());
    s.segment_bytes = segment_bytes_;
    s.read_only_enforced = read_only_enforced_;
    return s;
}

// ------------------------------------------------------- control thread

void PublisherImpl::OnEvent(uint32_t) noexcept
{
    for (;;) {
        int fd = ::accept4(listen_.Get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        auto conn = NewConn(fd);
        if (!conn) {
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (shutting_down_) {
                return;
            }
            if (conns_.size() >= kMaxConnectionsPerPublisher) {
                Log("rejected peer: too many connections", url_);
                continue;
            }
            try {
                // Losing a connection must not need memory (QuarantineLocked).
                quarantine_.reserve(quarantine_.size() + conns_.size() + 1);
                conns_.push_back(conn);
            } catch (...) { // std::bad_alloc
                Log("out of memory: connection refused", url_);
                continue;
            }
        }
        uint64_t tag = 0;
        bool added = rt_->AddFd(fd, EPOLLIN | EPOLLRDHUP, conn, &tag);
        std::lock_guard<std::mutex> lock(mu_);
        if (added) {
            conn->epoll_tag = tag; // before any message: those come through epoll
        } else {
            conns_.erase(std::find(conns_.begin(), conns_.end(), conn));
        }
    }
}

// Wraps an accepted socket; nullptr (socket closed) if out of memory or the
// peer is not allowed.
std::shared_ptr<PubConn> PublisherImpl::NewConn(int fd) noexcept
{
    std::shared_ptr<PubConn> conn;
    try {
        conn = std::make_shared<PubConn>();
        conn->spare = std::make_unique<Quarantine>();
    } catch (...) { // std::bad_alloc
        ::close(fd);
        Log("out of memory: connection refused", url_);
        return nullptr;
    }
    conn->sock = UniqueFd(fd);
    conn->pub = weak_from_this();
    if (!GetPeerCredentials(fd, &conn->peer) || !rt_->PeerAllowed(conn->peer, fd)) {
        Log("rejected peer: credentials not allowed", url_);
        return nullptr;
    }
    return conn;
}

void PubConn::OnEvent(uint32_t events) noexcept
{
    auto self = shared_from_this();
    auto p = pub.lock();
    if (!p) {
        return;
    }
    if ((events & EPOLLOUT) != 0) {
        p->FlushOut(self);
    }
    if ((events & EPOLLIN) != 0) {
        alignas(8) uint8_t buf[kMaxMsgSize];
        for (;;) {
            if (!sock.Valid()) {
                return; // HandleHangup ran
            }
            std::vector<UniqueFd> fds;
            ssize_t n = ReceiveMessage(sock.Get(), buf, sizeof(buf), &fds);
            if (n < 0 && errno == EAGAIN) {
                break;
            }
            if (n <= 0) {
                p->HandleHangup(self);
                return;
            }
            p->HandleMessage(self, buf, static_cast<size_t>(n), fds);
        }
    }
    if ((events & (EPOLLHUP | EPOLLERR | EPOLLRDHUP)) != 0) {
        p->HandleHangup(self);
    }
}

void PublisherImpl::DropViolator(const std::shared_ptr<PubConn>& conn) noexcept
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        CloseConnLocked(*conn, true);
    }
    HandleHangup(conn);
}

void PublisherImpl::HandleMessage(const std::shared_ptr<PubConn>& conn, const uint8_t* data, size_t len,
                                  std::vector<UniqueFd>& fds) noexcept
{
    // Not our protocol at all: drop the connection and its chunks.
    MsgHeader mh{};
    if (len < sizeof(mh)) {
        return DropViolator(conn);
    }
    std::copy_n(data, sizeof(mh), reinterpret_cast<uint8_t*>(&mh));
    if (mh.magic != kMsgMagic) {
        return DropViolator(conn);
    }
    if (mh.type < MsgType::kHello || mh.type > MsgType::kReject) {
        // Forward compatibility: a newer subscriber's message we do not know.
        // Ignored; fds that came with it are closed with `fds`.
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.unknown_messages;
        return;
    }
    if (mh.type == MsgType::kHello) {
        return HandleHello(conn, data, len, fds);
    }
    HandleAck(conn, mh, data, len);
}

// Checks a hello; on success maps the subscriber's notify segment into `notify`.
Error PublisherImpl::CheckHello(const HelloMsg& hello, size_t len, std::vector<UniqueFd>& fds,
                                Mapping& notify) const noexcept
{
    constexpr size_t kFixed = offsetof(HelloMsg, url);
    if (hello.abi != kAbiVersion) {
        return Error::kAbiMismatch;
    }
    if (hello.url_length > kMaxUrlLength || len < kFixed + hello.url_length ||
        std::string_view(hello.url, hello.url_length) != url_ || fds.size() != 1) {
        return Error::kInvalidArg;
    }
    auto m = MapSegment(fds[0].Get(), kNotifySegmentSize, true);
    if (!m || reinterpret_cast<NotifySegment*>(m->Data())->magic != kNotifyMagic) {
        return Error::kCorrupted;
    }
    notify = std::move(m.value());
    return Error::kOk;
}

void PublisherImpl::HandleHello(const std::shared_ptr<PubConn>& conn, const uint8_t* data, size_t len,
                                std::vector<UniqueFd>& fds) noexcept
{
    HelloMsg hello{};
    constexpr size_t kFixed = offsetof(HelloMsg, url);
    if (len < kFixed) {
        return DropViolator(conn);
    }
    std::copy_n(data, std::min(len, sizeof(hello)), reinterpret_cast<uint8_t*>(&hello));
    Mapping notify;
    const Error reject = CheckHello(hello, len, fds, notify);
    if (reject != Error::kOk) {
        RejectMsg rm{{kMsgMagic, MsgType::kReject}, static_cast<uint32_t>(reject)};
        SendMessage(conn->sock.Get(), &rm, sizeof(rm), nullptr, 0);
        return HandleHangup(conn);
    }
    uint32_t cap = std::clamp<uint32_t>(hello.queue_capacity, 1, kMaxSubscriberQueueCapacity);
    uint32_t held = std::clamp<uint32_t>(hello.max_held, 1, kMaxChunksHeldPerSubscriber);
    uint32_t dslots = cap + 1;
    uint32_t rslots = cap + held + 1;
    size_t size = ConnSegmentSize(dslots, rslots);
    auto cs = CreateSegment("ibmw_shm_conn", size, false, true);
    if (!cs) {
        return HandleHangup(conn);
    }

    std::lock_guard<std::mutex> lock(mu_);
    if (conn->state != PubConn::State::kAwaitHello || shutting_down_) {
        return;
    }
    conn->conn_seg = std::move(cs.value());
    conn->notify_map = std::move(notify);
    if (!SetUpConnLocked(*conn, hello, cap, dslots, rslots)) {
        return;
    }
    WelcomeMsg wm{};
    wm.h = {kMsgMagic, MsgType::kWelcome};
    wm.abi = kAbiVersion;
    wm.queue_capacity = cap;
    wm.delivery_slots = dslots;
    wm.return_slots = rslots;
    wm.segment_size = size;
    // The queue owns the descriptor and closes it once the subscriber got
    // it; we keep only the mapping.
    bool ok = SendLocked(*conn, &wm, sizeof(wm), -1, std::move(conn->conn_seg.fd));
    for (auto& s : segments_) {
        ok = ok && SendSegmentLocked(*conn, *s);
    }
    if (!ok) {
        return; // SendLocked closed the connection
    }
    conn->state = PubConn::State::kAwaitConnAck;
}

// Lays out the connection segment and the per-segment bookkeeping; false
// (connection closed) when out of memory.
bool PublisherImpl::SetUpConnLocked(PubConn& conn, const HelloMsg& hello, uint32_t cap, uint32_t dslots,
                                    uint32_t rslots) noexcept
{
    conn.hdr = new (conn.conn_seg.map.Data()) ConnHeader{};
    ConnHeader* h = conn.hdr;
    h->magic = kConnMagic;
    h->abi = kAbiVersion;
    h->queue_capacity = cap;
    h->delivery_slots = dslots;
    h->return_slots = rslots;
    h->notify_slot.store(kNoListener, std::memory_order_relaxed);
    conn.notify = reinterpret_cast<NotifySegment*>(conn.notify_map.Data());
    conn.capacity = cap;
    conn.delivery_slots = dslots;
    conn.return_slots = rslots;
    conn.sub_blocking = hello.queue_full == static_cast<uint32_t>(QueueFullPolicy::kBlockProducer);
    conn.blocking = conn.sub_blocking && options_.too_slow == TooSlowPolicy::kWaitForConsumer;
    try {
        conn.shadow.assign(dslots, 0);
        conn.outstanding.clear();
        conn.segment_acked.clear();
        for (auto& s : segments_) {
            conn.outstanding.emplace_back((s->count + 63) / 64, 0);
            conn.segment_acked.push_back(0);
        }
    } catch (...) { // std::bad_alloc: nothing delivered yet
        Log("out of memory: connection dropped", url_);
        CloseConnLocked(conn, true);
        return false;
    }
    return true;
}

void PublisherImpl::HandleAck(const std::shared_ptr<PubConn>& conn, const MsgHeader& mh, const uint8_t* data,
                              size_t len) noexcept
{
    bool delivered = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (mh.type == MsgType::kConnAck && conn->state == PubConn::State::kAwaitConnAck) {
            conn->state = PubConn::State::kActive;
        } else if (mh.type == MsgType::kSegmentAck && len >= sizeof(SegmentAckMsg) &&
                   conn->state != PubConn::State::kClosed) {
            SegmentAckMsg am{};
            std::copy_n(data, sizeof(am), reinterpret_cast<uint8_t*>(&am));
            if (am.segment_id >= conn->segment_acked.size()) {
                MarkCorruptLocked(*conn);
                return;
            }
            conn->segment_acked[am.segment_id] = 1;
        } else {
            MarkCorruptLocked(*conn);
            return;
        }
        FlushPendingLocked(*conn, &delivered);
        if (conn->blocking) {
            WakeSpace(*conn);
        }
    }
    if (delivered) {
        WakeListener(*conn);
    }
}

void PublisherImpl::HandleHangup(const std::shared_ptr<PubConn>& conn) noexcept
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Reclaims after an orderly close, quarantines otherwise.
        CloseConnLocked(*conn, false);
        auto it = std::find(conns_.begin(), conns_.end(), conn);
        if (it != conns_.end()) {
            conns_.erase(it);
        }
        ArmQuarantineLocked();
    }
    rt_->RemoveFd(conn->sock.Get());
    // A quarantined connection lives on; its socket is of no further use.
    // Other threads only touch `sock` under mu_ while the state is not
    // kClosed, and the control thread is this one.
    conn->sock.Reset();
}

void PublisherImpl::FlushOut(const std::shared_ptr<PubConn>& conn) noexcept
{
    std::lock_guard<std::mutex> lock(mu_);
    if (conn->state == PubConn::State::kClosed) {
        return;
    }
    if (!conn->out.Flush(conn->sock.Get())) {
        Log("control socket failed, dropping subscriber", url_);
        CloseConnLocked(*conn, false);
        return;
    }
    if (conn->out.Empty()) {
        rt_->ModFd(conn->sock.Get(), conn->epoll_tag, EPOLLIN | EPOLLRDHUP);
        return;
    }
    if (!conn->out.NoBuffers()) {
        return; // full socket: EPOLLOUT reports space
    }
    // The kernel is out of socket memory, the socket itself has room and
    // EPOLLOUT would fire at once for ever: retry on a timer instead. If even
    // that fails EPOLLOUT stays armed, a busy retry beats a lost message.
    bool timer = false;
    try {
        timer = rt_->RunAfter(kNoBuffersRetryMs, [c = std::weak_ptr<PubConn>(conn)] {
            auto sp = c.lock();
            auto p = sp ? sp->pub.lock() : nullptr;
            if (p) {
                p->FlushOut(sp);
            }
        });
    } catch (...) { // std::bad_alloc
    }
    if (timer) {
        rt_->ModFd(conn->sock.Get(), conn->epoll_tag, EPOLLIN | EPOLLRDHUP);
    }
}

} // namespace detail
} // namespace ibmw::selfdev::shm
